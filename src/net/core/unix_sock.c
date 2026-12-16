// unix_sock.c - Linux-compatible AF_UNIX / AF_LOCAL domain sockets for 1OS
#include "unix_sock.h"
#include "../../kernel/mm/heap.h"
#include "../../kernel/string.h"
#include "../../kernel/sched/task.h"
#include "../../kernel/sched/spinlock.h"
#include "../../kernel/sched/signal.h"

extern void print_serial(const char *);
extern int is_user_range(const void *addr, size_t len);
extern int signal_has_interrupting_pending(task_t *t);
extern void epoll_wake_waiters(void);
extern uint32_t task_get_uid(void);

#define MAX_UNIX_BINDINGS 64

typedef struct unix_binding {
  int is_active;
  int is_abstract;
  char path[UNIX_PATH_MAX];
  int path_len;
  unix_sock_t *sock;
} unix_binding_t;

static unix_binding_t g_unix_bindings[MAX_UNIX_BINDINGS];
static spinlock_t g_unix_bind_lock;
static int g_unix_bind_inited = 0;

static void unix_bind_init_if_needed(void) {
  if (!g_unix_bind_inited) {
    memset(g_unix_bindings, 0, sizeof(g_unix_bindings));
    spinlock_init(&g_unix_bind_lock);
    g_unix_bind_inited = 1;
  }
}

static file_handle_t **get_task_fd_table(task_t *t) {
  if (!t || !t->files_tab) return 0;
  return t->files_tab->fd;
}

static unix_sock_t *unix_sock_from_fd(int fd) {
  task_t *cur = get_current_task();
  if (!cur || fd < 0 || fd >= MAX_FD) return 0;
  file_handle_t **table = get_task_fd_table(cur);
  if (!table || !table[fd]) return 0;
  vfs_dentry_t *d = table[fd]->dentry;
  if (!d || !d->inode || d->inode->f_ops != &unix_sock_file_ops) return 0;
  return (unix_sock_t *)d->inode->fs_data;
}

int linux_helper_is_unix_sock(int fd) {
  return unix_sock_from_fd(fd) != 0;
}

static unix_sock_t *unix_sock_alloc_struct(int type, int flags) {
  unix_sock_t *sock = (unix_sock_t *)kmalloc(sizeof(unix_sock_t));
  if (!sock) return 0;
  memset(sock, 0, sizeof(unix_sock_t));

  spinlock_init(&sock->lock);
  wait_queue_init(&sock->read_wq);
  wait_queue_init(&sock->write_wq);
  sock->type = type;
  sock->flags = flags;
  sock->refcount = 1;

  task_t *cur = get_current_task();
  if (cur) {
    sock->cred.pid = cur->id;
    sock->cred.uid = task_get_uid();
    sock->cred.gid = cur->gid;
  }
  return sock;
}

static int unix_sock_wrap_fd(unix_sock_t *sock, int flags) {
  vfs_inode_t *inode = (vfs_inode_t *)kmalloc(sizeof(vfs_inode_t));
  if (!inode) {
    kfree(sock);
    return -12; // -ENOMEM
  }
  memset(inode, 0, sizeof(vfs_inode_t));
  inode->mode = S_IFSOCK | 0666;
  inode->refcount = 1;
  inode->fs_data = sock;
  inode->f_ops = &unix_sock_file_ops;

  vfs_dentry_t *dentry = (vfs_dentry_t *)kmalloc(sizeof(vfs_dentry_t));
  if (!dentry) {
    kfree(inode);
    kfree(sock);
    return -12; // -ENOMEM
  }
  memset(dentry, 0, sizeof(vfs_dentry_t));
  strcpy(dentry->name, "socket:[unix]");
  dentry->inode = inode;

  int open_flags = 2; // O_RDWR
  if (flags & UNIX_SOCK_NONBLOCK) open_flags |= 0x800;
  if (flags & UNIX_SOCK_CLOEXEC)  open_flags |= 0x80000;

  int fd = vfs_open_node(dentry, open_flags);
  if (fd < 0) {
    kfree(dentry);
    kfree(inode);
    kfree(sock);
    return -24; // -EMFILE
  }
  return fd;
}

int linux_helper_unix_socket(int type, int protocol) {
  (void)protocol;
  int sock_type = type & 0xF;
  int flags = type & ~0xF;
  if (sock_type != UNIX_SOCK_STREAM &&
      sock_type != UNIX_SOCK_DGRAM &&
      sock_type != UNIX_SOCK_SEQPACKET) {
    return -22; // -EINVAL
  }

  unix_sock_t *sock = unix_sock_alloc_struct(sock_type, flags);
  if (!sock) return -12; // -ENOMEM

  return unix_sock_wrap_fd(sock, flags);
}

int linux_helper_unix_socketpair(int type, int protocol, int sv[2]) {
  (void)protocol;
  if (!sv || !is_user_range(sv, 2 * sizeof(int))) {
    return -14; // -EFAULT
  }

  int sock_type = type & 0xF;
  int flags = type & ~0xF;
  if (sock_type != UNIX_SOCK_STREAM &&
      sock_type != UNIX_SOCK_DGRAM &&
      sock_type != UNIX_SOCK_SEQPACKET) {
    return -22; // -EINVAL
  }

  unix_sock_t *sockA = unix_sock_alloc_struct(sock_type, flags);
  if (!sockA) return -12;

  unix_sock_t *sockB = unix_sock_alloc_struct(sock_type, flags);
  if (!sockB) {
    kfree(sockA);
    return -12;
  }

  // Back-to-back peer linking
  sockA->peer = sockB;
  sockB->peer = sockA;
  sockA->state = 2; // Connected
  sockB->state = 2; // Connected
  sockA->peer_cred = sockB->cred;
  sockB->peer_cred = sockA->cred;

  int fd0 = unix_sock_wrap_fd(sockA, flags);
  if (fd0 < 0) {
    kfree(sockB);
    return fd0;
  }

  int fd1 = unix_sock_wrap_fd(sockB, flags);
  if (fd1 < 0) {
    extern void vfs_close(int fd);
    vfs_close(fd0);
    return fd1;
  }

  sv[0] = fd0;
  sv[1] = fd1;
  return 0;
}

static int unix_calc_path_len(const sockaddr_un_t *un, uint32_t addrlen,
                              int *out_is_abstract) {
  int raw_len = (int)addrlen - 2;
  if (raw_len < 0) raw_len = 0;
  if (raw_len > UNIX_PATH_MAX) raw_len = UNIX_PATH_MAX;
  int is_abstract = (raw_len > 0 && un->sun_path[0] == '\0');
  if (out_is_abstract) *out_is_abstract = is_abstract;
  if (!is_abstract) {
    int nlen = 0;
    while (nlen < raw_len && un->sun_path[nlen] != '\0') {
      nlen++;
    }
    return nlen;
  }
  return raw_len;
}

static uint32_t unix_sock_consume_buf_locked(unix_sock_t *sock, uint32_t size,
                                             uint8_t *buffer) {
  uint32_t to_read = (size < sock->count) ? size : sock->count;
  // Preserve SOCK_STREAM SCM_RIGHTS control-message boundaries
  if (sock->type == UNIX_SOCK_STREAM && sock->scm_head) {
    scm_bundle_t *boundary = (sock->total_read < sock->scm_head->byte_pos)
                                 ? sock->scm_head
                                 : sock->scm_head->next;
    if (boundary && boundary->byte_pos > sock->total_read) {
      uint64_t max_before_scm = boundary->byte_pos - sock->total_read;
      if ((uint64_t)to_read > max_before_scm) {
        to_read = (uint32_t)max_before_scm;
      }
    }
  }
  for (uint32_t i = 0; i < to_read; i++) {
    buffer[i] = sock->buf[sock->head];
    sock->head = (sock->head + 1) % UNIX_SOCK_BUF_SIZE;
  }
  sock->count -= to_read;
  sock->total_read += to_read;
  return to_read;
}

static int unix_sock_read(struct vfs_inode *inode, struct file_handle *file,
                          uint32_t offset, uint32_t size, uint8_t *buffer) {
  (void)offset;
  if (!inode || !inode->fs_data || !buffer || size == 0) return 0;
  unix_sock_t *sock = (unix_sock_t *)inode->fs_data;
  int nonblock = (file->flags & 0x800) || (sock->flags & UNIX_SOCK_NONBLOCK);
  task_t *cur = get_current_task();

  while (1) {
    spinlock_acquire(&sock->lock);
    if (sock->count > 0) {
      uint32_t to_read = unix_sock_consume_buf_locked(sock, size, buffer);

      // Wake writer on peer
      if (sock->peer) {
        task_wake(&sock->peer->write_wq);
      }
      task_wake(&sock->write_wq);
      spinlock_release(&sock->lock);
      epoll_wake_waiters();
      return (int)to_read;
    }

    // Buffer is empty: check peer disconnected or read shutdown
    if (sock->shut_rd || !sock->peer || (sock->peer && sock->peer->shut_wr)) {
      spinlock_release(&sock->lock);
      return 0; // EOF
    }

    if (nonblock) {
      spinlock_release(&sock->lock);
      return -11; // -EAGAIN
    }

    if (cur && signal_has_interrupting_pending(cur)) {
      spinlock_release(&sock->lock);
      return -4; // -EINTR
    }

    task_sleep_enqueue(&sock->read_wq);
    spinlock_release(&sock->lock);
    __asm__ volatile("int $49");
  }
}

static int unix_sock_write(struct vfs_inode *inode, struct file_handle *file,
                           uint32_t offset, uint32_t size, const uint8_t *buffer) {
  (void)offset;
  if (!inode || !inode->fs_data || !buffer || size == 0) return 0;
  unix_sock_t *sock = (unix_sock_t *)inode->fs_data;
  int nonblock = (file->flags & 0x800) || (sock->flags & UNIX_SOCK_NONBLOCK);
  task_t *cur = get_current_task();

  if (sock->shut_wr) {
    if (cur) signal_send(cur, 13, 0); // SIGPIPE
    return -32; // -EPIPE
  }

  while (1) {
    spinlock_acquire(&sock->lock);
    unix_sock_t *peer = sock->peer;
    if (!peer || peer->shut_rd) {
      spinlock_release(&sock->lock);
      if (cur) signal_send(cur, 13, 0); // SIGPIPE
      return -32; // -EPIPE
    }

    spinlock_acquire(&peer->lock);
    uint32_t space = UNIX_SOCK_BUF_SIZE - peer->count;
    if (space > 0) {
      uint32_t to_write = (size < space) ? size : space;
      for (uint32_t i = 0; i < to_write; i++) {
        peer->buf[peer->tail] = buffer[i];
        peer->tail = (peer->tail + 1) % UNIX_SOCK_BUF_SIZE;
      }
      peer->count += to_write;
      peer->total_written += to_write;

      task_wake(&peer->read_wq);
      spinlock_release(&peer->lock);
      spinlock_release(&sock->lock);
      epoll_wake_waiters();
      return (int)to_write;
    }

    spinlock_release(&peer->lock);
    if (nonblock) {
      spinlock_release(&sock->lock);
      return -11; // -EAGAIN
    }

    if (cur && signal_has_interrupting_pending(cur)) {
      spinlock_release(&sock->lock);
      return -4; // -EINTR
    }

    task_sleep_enqueue(&sock->write_wq);
    spinlock_release(&sock->lock);
    __asm__ volatile("int $49");
  }
}

static void unix_sock_teardown(unix_sock_t *sock) {
  if (!sock) return;

  spinlock_acquire(&sock->lock);
  sock->state = 3; // Closed
  sock->shut_rd = 1;
  sock->shut_wr = 1;

  unix_sock_t *peer = sock->peer;
  if (peer) {
    sock->peer = 0;
    spinlock_acquire(&peer->lock);
    peer->peer = 0;
    task_wake(&peer->read_wq);
    task_wake(&peer->write_wq);
    spinlock_release(&peer->lock);
  }

  task_wake(&sock->read_wq);
  task_wake(&sock->write_wq);

  // If bound in global table, remove binding
  unix_bind_init_if_needed();
  spinlock_acquire(&g_unix_bind_lock);
  for (int i = 0; i < MAX_UNIX_BINDINGS; i++) {
    if (g_unix_bindings[i].is_active && g_unix_bindings[i].sock == sock) {
      memset(&g_unix_bindings[i], 0, sizeof(unix_binding_t));
      break;
    }
  }
  spinlock_release(&g_unix_bind_lock);

  // Free queued SCM bundles and decrement passed file refcounts
  scm_bundle_t *bundle = sock->scm_head;
  while (bundle) {
    scm_bundle_t *next = bundle->next;
    for (int i = 0; i < bundle->count; i++) {
      if (bundle->files[i]) {
        vfs_handle_put((file_handle_t *)bundle->files[i]);
      }
    }
    kfree(bundle);
    bundle = next;
  }
  sock->scm_head = 0;
  sock->scm_tail = 0;
  sock->scm_count = 0;

  spinlock_release(&sock->lock);
  epoll_wake_waiters();
}

static int unix_sock_close(struct vfs_inode *inode, struct file_handle *file) {
  (void)file;
  if (!inode || !inode->fs_data) return 0;
  unix_sock_teardown((unix_sock_t *)inode->fs_data);
  return 0;
}

file_operations_t unix_sock_file_ops = {
    .read = unix_sock_read,
    .write = unix_sock_write,
    .open = 0,
    .close = unix_sock_close,
    .readdir = 0,
};

static int unix_sock_bind_internal(unix_sock_t *sock, const sockaddr_un_t *un,
                                   uint32_t addrlen) {
  if (!sock || !un || addrlen < 2) return -22;
  if (un->sun_family != AF_UNIX_FAMILY) return -22; // -EINVAL

  unix_bind_init_if_needed();
  spinlock_acquire(&g_unix_bind_lock);

  if (sock->is_bound) {
    spinlock_release(&g_unix_bind_lock);
    return -22; // -EINVAL (already bound)
  }

  int is_abstract = 0;
  int path_len = unix_calc_path_len(un, addrlen, &is_abstract);
  if (path_len <= 0) {
    spinlock_release(&g_unix_bind_lock);
    return -22;
  }

  // Check collision
  for (int i = 0; i < MAX_UNIX_BINDINGS; i++) {
    if (g_unix_bindings[i].is_active &&
        g_unix_bindings[i].is_abstract == is_abstract &&
        g_unix_bindings[i].path_len == path_len &&
        memcmp(g_unix_bindings[i].path, un->sun_path, path_len) == 0) {
      spinlock_release(&g_unix_bind_lock);
      return -98; // -EADDRINUSE
    }
  }

  int slot = -1;
  for (int i = 0; i < MAX_UNIX_BINDINGS; i++) {
    if (!g_unix_bindings[i].is_active) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    spinlock_release(&g_unix_bind_lock);
    return -12; // -ENOMEM
  }

  g_unix_bindings[slot].is_active = 1;
  g_unix_bindings[slot].is_abstract = is_abstract;
  g_unix_bindings[slot].path_len = path_len;
  memcpy(g_unix_bindings[slot].path, un->sun_path, path_len);
  g_unix_bindings[slot].sock = sock;

  spinlock_acquire(&sock->lock);
  sock->is_bound = 1;
  sock->is_abstract = is_abstract;
  sock->addr_len = (int)addrlen;
  memcpy(&sock->addr, un, (addrlen < sizeof(sockaddr_un_t)) ? addrlen : sizeof(sockaddr_un_t));
  spinlock_release(&sock->lock);

  spinlock_release(&g_unix_bind_lock);
  return 0;
}

int linux_helper_unix_bind(int fd, const void *addr, uint32_t addrlen) {
  unix_sock_t *sock = unix_sock_from_fd(fd);
  if (!sock) return -9; // -EBADF
  if (!addr || addrlen < 2 || !is_user_range(addr, addrlen)) return -14; // -EFAULT
  return unix_sock_bind_internal(sock, (const sockaddr_un_t *)addr, addrlen);
}

int linux_helper_unix_listen(int fd, int backlog) {
  (void)backlog;
  unix_sock_t *sock = unix_sock_from_fd(fd);
  if (!sock) return -9; // -EBADF
  if (!sock->is_bound) return -22; // -EINVAL
  if (sock->type != UNIX_SOCK_STREAM && sock->type != UNIX_SOCK_SEQPACKET) {
    return -95; // -EOPNOTSUPP
  }

  spinlock_acquire(&sock->lock);
  sock->state = 1; // Listening
  spinlock_release(&sock->lock);
  return 0;
}

int linux_helper_unix_connect(int fd, const void *addr, uint32_t addrlen) {
  unix_sock_t *client = unix_sock_from_fd(fd);
  if (!client) return -9; // -EBADF
  if (!addr || addrlen < 2 || !is_user_range(addr, addrlen)) return -14; // -EFAULT

  const sockaddr_un_t *un = (const sockaddr_un_t *)addr;
  if (un->sun_family != AF_UNIX_FAMILY) return -22; // -EINVAL

  unix_bind_init_if_needed();
  spinlock_acquire(&g_unix_bind_lock);

  int is_abstract = 0;
  int path_len = unix_calc_path_len(un, addrlen, &is_abstract);

  unix_sock_t *listener = 0;
  for (int i = 0; i < MAX_UNIX_BINDINGS; i++) {
    if (g_unix_bindings[i].is_active &&
        g_unix_bindings[i].is_abstract == is_abstract &&
        g_unix_bindings[i].path_len == path_len &&
        memcmp(g_unix_bindings[i].path, un->sun_path, path_len) == 0) {
      listener = g_unix_bindings[i].sock;
      break;
    }
  }

  if (!listener || listener->state != 1) {
    spinlock_release(&g_unix_bind_lock);
    return -111; // -ECONNREFUSED
  }

  spinlock_acquire(&listener->lock);
  if (listener->accept_count >= 16) {
    spinlock_release(&listener->lock);
    spinlock_release(&g_unix_bind_lock);
    return -11; // -EAGAIN
  }

  // Allocate server-side counterpart socket inheriting listener credentials
  unix_sock_t *server = unix_sock_alloc_struct(client->type, client->flags);
  if (!server) {
    spinlock_release(&listener->lock);
    spinlock_release(&g_unix_bind_lock);
    return -12; // -ENOMEM
  }

  server->cred = listener->cred;
  client->peer = server;
  server->peer = client;
  client->state = 2; // Connected
  server->state = 2; // Connected
  client->peer_cred = server->cred;
  server->peer_cred = client->cred;

  listener->accept_queue[listener->accept_tail] = server;
  listener->accept_tail = (listener->accept_tail + 1) % 16;
  listener->accept_count++;

  task_wake(&listener->read_wq);
  spinlock_release(&listener->lock);
  spinlock_release(&g_unix_bind_lock);

  epoll_wake_waiters();
  return 0;
}

int linux_helper_unix_accept4(int fd, void *addr, uint32_t *addrlen, int flags) {
  unix_sock_t *listener = unix_sock_from_fd(fd);
  if (!listener) return -9; // -EBADF
  if (listener->state != 1) return -22; // -EINVAL

  task_t *cur = get_current_task();
  file_handle_t **table = get_task_fd_table(cur);
  int nonblock = (listener->flags & UNIX_SOCK_NONBLOCK) ||
                 (table && table[fd] && (table[fd]->flags & 0x800)) ||
                 (flags & 0x800);

  while (1) {
    spinlock_acquire(&listener->lock);
    if (listener->accept_count > 0) {
      unix_sock_t *conn = listener->accept_queue[listener->accept_head];
      listener->accept_head = (listener->accept_head + 1) % 16;
      listener->accept_count--;
      spinlock_release(&listener->lock);

      int new_fd = unix_sock_wrap_fd(conn, flags);
      if (new_fd < 0) return new_fd;

      if (addr && addrlen && is_user_range(addrlen, sizeof(uint32_t))) {
        uint32_t max_len = *addrlen;
        if (max_len > 0 && is_user_range(addr, max_len)) {
          sockaddr_un_t ret_un;
          memset(&ret_un, 0, sizeof(ret_un));
          ret_un.sun_family = AF_UNIX_FAMILY;
          uint32_t to_copy = (max_len < sizeof(ret_un)) ? max_len : sizeof(ret_un);
          memcpy(addr, &ret_un, to_copy);
          *addrlen = to_copy;
        }
      }
      return new_fd;
    }

    if (listener->state == 3) {
      spinlock_release(&listener->lock);
      return -22; // -EINVAL
    }

    if (nonblock) {
      spinlock_release(&listener->lock);
      return -11; // -EAGAIN
    }

    if (cur && signal_has_interrupting_pending(cur)) {
      spinlock_release(&listener->lock);
      return -4; // -EINTR
    }

    task_sleep_enqueue(&listener->read_wq);
    spinlock_release(&listener->lock);
    __asm__ volatile("int $49");
  }
}

int linux_helper_unix_shutdown(int fd, int how) {
  unix_sock_t *sock = unix_sock_from_fd(fd);
  if (!sock) return -9; // -EBADF

  spinlock_acquire(&sock->lock);
  if (how == 0 /* SHUT_RD */) {
    sock->shut_rd = 1;
    task_wake(&sock->read_wq);
  } else if (how == 1 /* SHUT_WR */) {
    sock->shut_wr = 1;
    task_wake(&sock->write_wq);
    if (sock->peer) task_wake(&sock->peer->read_wq);
  } else if (how == 2 /* SHUT_RDWR */) {
    sock->shut_rd = 1;
    sock->shut_wr = 1;
    task_wake(&sock->read_wq);
    task_wake(&sock->write_wq);
    if (sock->peer) task_wake(&sock->peer->read_wq);
  } else {
    spinlock_release(&sock->lock);
    return -22; // -EINVAL
  }
  spinlock_release(&sock->lock);
  epoll_wake_waiters();
  return 0;
}

int linux_helper_unix_getsockname(int fd, void *addr, uint32_t *addrlen) {
  unix_sock_t *sock = unix_sock_from_fd(fd);
  if (!sock) return -9;
  if (!addr || !addrlen || !is_user_range(addrlen, sizeof(uint32_t))) return -14;
  uint32_t max_len = *addrlen;
  if (!is_user_range(addr, max_len)) return -14;

  uint32_t to_copy = (max_len < (uint32_t)sock->addr_len) ? max_len : (uint32_t)sock->addr_len;
  if (to_copy == 0) {
    sockaddr_un_t un;
    memset(&un, 0, sizeof(un));
    un.sun_family = AF_UNIX_FAMILY;
    to_copy = (max_len < sizeof(uint16_t)) ? max_len : sizeof(uint16_t);
    memcpy(addr, &un, to_copy);
    *addrlen = to_copy;
    return 0;
  }
  memcpy(addr, &sock->addr, to_copy);
  *addrlen = to_copy;
  return 0;
}

int linux_helper_unix_getpeername(int fd, void *addr, uint32_t *addrlen) {
  unix_sock_t *sock = unix_sock_from_fd(fd);
  if (!sock) return -9;
  if (!sock->peer) return -107; // -ENOTCONN
  if (!addr || !addrlen || !is_user_range(addrlen, sizeof(uint32_t))) return -14;
  uint32_t max_len = *addrlen;
  if (!is_user_range(addr, max_len)) return -14;

  unix_sock_t *peer = sock->peer;
  uint32_t to_copy = (max_len < (uint32_t)peer->addr_len) ? max_len : (uint32_t)peer->addr_len;
  if (to_copy == 0) {
    sockaddr_un_t un;
    memset(&un, 0, sizeof(un));
    un.sun_family = AF_UNIX_FAMILY;
    to_copy = (max_len < sizeof(uint16_t)) ? max_len : sizeof(uint16_t);
    memcpy(addr, &un, to_copy);
    *addrlen = to_copy;
    return 0;
  }
  memcpy(addr, &peer->addr, to_copy);
  *addrlen = to_copy;
  return 0;
}

int linux_helper_unix_getsockopt(int fd, int level, int optname, void *optval, uint32_t *optlen) {
  unix_sock_t *sock = unix_sock_from_fd(fd);
  if (!sock) return -9;
  if (!optval || !optlen || !is_user_range(optlen, sizeof(uint32_t))) return -14;

  if (level == SOL_SOCKET && optname == SO_PEERCRED) {
    if (*optlen < sizeof(ucred_t)) return -22;
    if (!is_user_range(optval, sizeof(ucred_t))) return -14;
    memcpy(optval, &sock->peer_cred, sizeof(ucred_t));
    *optlen = sizeof(ucred_t);
    return 0;
  }

  // Socket error query (SO_ERROR = 4)
  if (level == SOL_SOCKET && optname == 4) {
    if (*optlen < sizeof(int)) return -22;
    if (!is_user_range(optval, sizeof(int))) return -14;
    *(int *)optval = 0;
    *optlen = sizeof(int);
    return 0;
  }

  return 0;
}

int linux_helper_unix_setsockopt(int fd, int level, int optname, const void *optval, uint32_t optlen) {
  unix_sock_t *sock = unix_sock_from_fd(fd);
  if (!sock) return -9;
  (void)level; (void)optname; (void)optval; (void)optlen;
  return 0;
}

// 64-bit Linux struct cmsghdr
typedef struct linux_cmsghdr {
  size_t cmsg_len;
  int cmsg_level;
  int cmsg_type;
} linux_cmsghdr_t;

// Linux struct msghdr (64-bit)
typedef struct linux_msghdr {
  void *msg_name;
  uint32_t msg_namelen;
  uint32_t __pad1;
  void *msg_iov;
  size_t msg_iovlen;
  void *msg_control;
  size_t msg_controllen;
  int msg_flags;
} linux_msghdr_t;

typedef struct linux_iovec {
  void *iov_base;
  size_t iov_len;
} linux_iovec_t;

static void unix_scm_free_bundle(scm_bundle_t *bundle) {
  if (!bundle) return;
  for (int i = 0; i < bundle->count; i++) {
    if (bundle->files[i]) {
      vfs_handle_put((file_handle_t *)bundle->files[i]);
    }
  }
  kfree(bundle);
}

int64_t linux_helper_unix_sendmsg(int fd, const void *msg_ptr, uint32_t flags) {
  unix_sock_t *sock = unix_sock_from_fd(fd);
  if (!sock) return -9; // -EBADF
  if (!msg_ptr || !is_user_range(msg_ptr, sizeof(linux_msghdr_t))) return -14;

  const linux_msghdr_t *msg = (const linux_msghdr_t *)msg_ptr;

  // Parse SCM_RIGHTS if present
  scm_bundle_t *bundle = 0;
  if (msg->msg_control && msg->msg_controllen >= sizeof(linux_cmsghdr_t)) {
    if (is_user_range(msg->msg_control, msg->msg_controllen)) {
      size_t offset = 0;
      while (offset + sizeof(linux_cmsghdr_t) <= msg->msg_controllen) {
        const linux_cmsghdr_t *cmsg = (const linux_cmsghdr_t *)((const uint8_t *)msg->msg_control + offset);
        if (cmsg->cmsg_len < sizeof(linux_cmsghdr_t) || offset + cmsg->cmsg_len > msg->msg_controllen) {
          break;
        }
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
          size_t fds_bytes = cmsg->cmsg_len - sizeof(linux_cmsghdr_t);
          int fd_count = (int)(fds_bytes / sizeof(int));
          if (fd_count > SCM_MAX_FD_PASS) {
            if (bundle) unix_scm_free_bundle(bundle);
            return -22; // -EINVAL
          }
          if (fd_count > 0 && !bundle) {
            const int *passed_fds = (const int *)((const uint8_t *)cmsg + sizeof(linux_cmsghdr_t));
            bundle = (scm_bundle_t *)kmalloc(sizeof(scm_bundle_t));
            if (!bundle) return -12; // -ENOMEM
            memset(bundle, 0, sizeof(scm_bundle_t));
            vfs_files_t *cur_files = get_current_files();
            int bad_fd = 0;
            spinlock_irq_acquire(&cur_files->lock);
            for (int i = 0; i < fd_count; i++) {
              int s_fd = passed_fds[i];
              if (s_fd >= 0 && s_fd < MAX_FD && cur_files->fd[s_fd]) {
                file_handle_t *fh = cur_files->fd[s_fd];
                vfs_handle_get(fh);
                bundle->files[bundle->count++] = fh;
              } else {
                bad_fd = 1;
                break;
              }
            }
            spinlock_irq_release(&cur_files->lock);
            if (bad_fd) {
              unix_scm_free_bundle(bundle);
              return -9; // -EBADF
            }
            if (bundle->count == 0) {
              kfree(bundle);
              bundle = 0;
            }
          }
        }
        size_t next_off = (cmsg->cmsg_len + 7) & ~7ULL; // 8-byte alignment
        if (next_off <= offset) break;
        offset = next_off;
      }
    }
  }

  // Capture peer stream offset where this message's payload begins
  uint64_t msg_start_pos = 0;
  spinlock_acquire(&sock->lock);
  if (sock->peer) {
    spinlock_acquire(&sock->peer->lock);
    if (bundle && sock->peer->scm_count >= UNIX_MAX_INFLIGHT_SCM) {
      spinlock_release(&sock->peer->lock);
      spinlock_release(&sock->lock);
      unix_scm_free_bundle(bundle);
      return -105; // -ENOBUFS
    }
    msg_start_pos = sock->peer->total_written;
    spinlock_release(&sock->peer->lock);
  }
  spinlock_release(&sock->lock);

  // Send payload bytes
  int64_t total_sent = 0;
  if (msg->msg_iov && msg->msg_iovlen > 0) {
    if (!is_user_range(msg->msg_iov, msg->msg_iovlen * sizeof(linux_iovec_t))) {
      unix_scm_free_bundle(bundle);
      return -14;
    }
    const linux_iovec_t *iov = (const linux_iovec_t *)msg->msg_iov;
    for (size_t i = 0; i < msg->msg_iovlen; i++) {
      if (iov[i].iov_len > 0 && iov[i].iov_base) {
        if (!is_user_range(iov[i].iov_base, iov[i].iov_len)) {
          unix_scm_free_bundle(bundle);
          return (total_sent > 0) ? total_sent : -14;
        }
        // Write slice
        struct file_handle dummy_fh;
        dummy_fh.flags = flags;
        vfs_inode_t dummy_inode;
        dummy_inode.fs_data = sock;
        int written = unix_sock_write(&dummy_inode, &dummy_fh, 0, (uint32_t)iov[i].iov_len, (const uint8_t *)iov[i].iov_base);
        if (written < 0) {
          unix_scm_free_bundle(bundle);
          return (total_sent > 0) ? total_sent : written;
        }
        total_sent += written;
      }
    }
  }

  // Queue SCM bundle on peer tagged at msg_start_pos
  if (bundle) {
    spinlock_acquire(&sock->lock);
    unix_sock_t *peer = sock->peer;
    if (peer) {
      spinlock_acquire(&peer->lock);
      if (peer->scm_count >= UNIX_MAX_INFLIGHT_SCM) {
        spinlock_release(&peer->lock);
        spinlock_release(&sock->lock);
        unix_scm_free_bundle(bundle);
        return (total_sent > 0) ? total_sent : -105;
      }
      bundle->byte_pos = msg_start_pos;
      bundle->next = 0;
      if (peer->scm_tail) {
        peer->scm_tail->next = bundle;
        peer->scm_tail = bundle;
      } else {
        peer->scm_head = bundle;
        peer->scm_tail = bundle;
      }
      peer->scm_count++;
      task_wake(&peer->read_wq);
      spinlock_release(&peer->lock);
      epoll_wake_waiters();
    } else {
      unix_scm_free_bundle(bundle);
    }
    spinlock_release(&sock->lock);
  }

  return total_sent;
}

int64_t linux_helper_unix_recvmsg(int fd, void *msg_ptr, uint32_t flags) {
  unix_sock_t *sock = unix_sock_from_fd(fd);
  if (!sock) return -9; // -EBADF
  if (!msg_ptr || !is_user_range(msg_ptr, sizeof(linux_msghdr_t))) return -14;

  linux_msghdr_t *msg = (linux_msghdr_t *)msg_ptr;

  // Read payload bytes
  int64_t total_read = 0;
  if (msg->msg_iov && msg->msg_iovlen > 0) {
    extern int is_user_write_range(const void *addr, size_t len);
    if (!is_user_range(msg->msg_iov, msg->msg_iovlen * sizeof(linux_iovec_t))) return -14;
    linux_iovec_t *iov = (linux_iovec_t *)msg->msg_iov;
    for (size_t i = 0; i < msg->msg_iovlen; i++) {
      if (iov[i].iov_len > 0 && iov[i].iov_base) {
        if (!is_user_write_range(iov[i].iov_base, iov[i].iov_len)) return -14;
        struct file_handle dummy_fh;
        dummy_fh.flags = flags;
        vfs_inode_t dummy_inode;
        dummy_inode.fs_data = sock;
        int r = unix_sock_read(&dummy_inode, &dummy_fh, 0, (uint32_t)iov[i].iov_len, (uint8_t *)iov[i].iov_base);
        if (r < 0) {
          if (total_read > 0) break;
          return r;
        }
        total_read += r;
        if ((size_t)r < iov[i].iov_len) break; // Partial read
      }
    }
  }

  // Dequeue SCM bundle only when stream read has reached its byte offset
  spinlock_acquire(&sock->lock);
  scm_bundle_t *bundle = 0;
  if (sock->scm_head && sock->scm_head->byte_pos <= sock->total_read) {
    bundle = sock->scm_head;
    sock->scm_head = bundle->next;
    if (!sock->scm_head) sock->scm_tail = 0;
    if (sock->scm_count > 0) sock->scm_count--;
  }
  spinlock_release(&sock->lock);

  if (bundle) {
    if (msg->msg_control && msg->msg_controllen >= sizeof(linux_cmsghdr_t) + bundle->count * sizeof(int) &&
        is_user_range(msg->msg_control, msg->msg_controllen)) {
      linux_cmsghdr_t *cmsg = (linux_cmsghdr_t *)msg->msg_control;
      size_t needed = sizeof(linux_cmsghdr_t) + bundle->count * sizeof(int);
      cmsg->cmsg_len = needed;
      cmsg->cmsg_level = SOL_SOCKET;
      cmsg->cmsg_type = SCM_RIGHTS;

      vfs_files_t *rx_files = get_current_files();
      int *out_fds = (int *)((uint8_t *)cmsg + sizeof(linux_cmsghdr_t));
      for (int i = 0; i < bundle->count; i++) {
        file_handle_t *fh = (file_handle_t *)bundle->files[i];
        // Find lowest free slot in receiver's file table under lock
        int free_slot = -1;
        spinlock_irq_acquire(&rx_files->lock);
        for (int f = 3; f < MAX_FD; f++) {
          if (!rx_files->fd[f]) {
            free_slot = f;
            rx_files->fd[f] = fh;
            rx_files->fd_flags[f] = (flags & MSG_CMSG_CLOEXEC) ? 1 : 0;
            break;
          }
        }
        spinlock_irq_release(&rx_files->lock);
        if (free_slot >= 0) {
          out_fds[i] = free_slot;
        } else {
          out_fds[i] = -1;
          vfs_handle_put(fh);
        }
      }
      msg->msg_controllen = needed;
      kfree(bundle);
    } else {
      msg->msg_flags |= MSG_CTRUNC;
      msg->msg_controllen = 0;
      unix_scm_free_bundle(bundle);
    }
  } else {
    msg->msg_controllen = 0;
  }

  return total_read;
}

int linux_helper_unix_sock_poll(int fd, int events) {
  unix_sock_t *sock = unix_sock_from_fd(fd);
  if (!sock) return 0x0020; // POLLNVAL

  int revents = 0;
  spinlock_acquire(&sock->lock);

  // Listening socket
  if (sock->state == 1) {
    if (sock->accept_count > 0) revents |= 0x0001; // POLLIN
    spinlock_release(&sock->lock);
    return revents & (events | 0x0008 | 0x0010);
  }

  // Connected socket: check read or SCM_RIGHTS availability
  if (sock->count > 0 || sock->scm_head) {
    revents |= 0x0001; // POLLIN
  }
  if (sock->shut_rd) {
    revents |= 0x0001; // POLLIN (EOF)
  }

  // Check write availability on peer
  unix_sock_t *peer = sock->peer;
  if (!peer) {
    revents |= 0x0010; // POLLHUP
  } else {
    if (peer->shut_rd || sock->shut_wr) {
      revents |= 0x0008; // POLLERR
    } else if (UNIX_SOCK_BUF_SIZE - peer->count > 0) {
      revents |= 0x0004; // POLLOUT
    }
  }

  spinlock_release(&sock->lock);
  return revents & (events | 0x0008 | 0x0010);
}

unix_sock_t *unix_sock_listen_kernel(const char *path) {
  if (!path || path[0] == '\0') return 0;
  size_t plen = strlen(path);
  if (plen == 0 || plen >= UNIX_PATH_MAX) return 0;

  unix_sock_t *sock = unix_sock_alloc_struct(UNIX_SOCK_STREAM, UNIX_SOCK_NONBLOCK);
  if (!sock) return 0;

  sockaddr_un_t un;
  memset(&un, 0, sizeof(un));
  un.sun_family = AF_UNIX_FAMILY;
  memcpy(un.sun_path, path, plen);

  if (unix_sock_bind_internal(sock, &un, (uint32_t)(2 + plen + 1)) < 0) {
    kfree(sock);
    return 0;
  }
  spinlock_acquire(&sock->lock);
  sock->state = 1; // Listening
  spinlock_release(&sock->lock);
  return sock;
}

unix_sock_t *unix_sock_accept_kernel(unix_sock_t *listener) {
  if (!listener || listener->state != 1) return 0;
  spinlock_acquire(&listener->lock);
  unix_sock_t *conn = 0;
  if (listener->accept_count > 0) {
    conn = listener->accept_queue[listener->accept_head];
    listener->accept_head = (listener->accept_head + 1) % 16;
    listener->accept_count--;
    conn->flags |= UNIX_SOCK_NONBLOCK;
  }
  spinlock_release(&listener->lock);
  return conn;
}

int unix_sock_read_kernel(unix_sock_t *sock, uint8_t *buf, uint32_t size,
                          file_handle_t **out_files, int *out_file_count,
                          int max_files) {
  if (out_file_count) *out_file_count = 0;
  if (!sock || !buf || size == 0) return -22;

  spinlock_acquire(&sock->lock);
  if (sock->count == 0) {
    int eof = (sock->shut_rd || !sock->peer || (sock->peer && sock->peer->shut_wr));
    spinlock_release(&sock->lock);
    return eof ? 0 : -11; // 0=EOF, -11=-EAGAIN
  }

  uint32_t got = unix_sock_consume_buf_locked(sock, size, buf);

  scm_bundle_t *bundle = 0;
  if (sock->scm_head && sock->scm_head->byte_pos <= sock->total_read) {
    bundle = sock->scm_head;
    sock->scm_head = bundle->next;
    if (!sock->scm_head) sock->scm_tail = 0;
    if (sock->scm_count > 0) sock->scm_count--;
  }

  if (sock->peer) {
    task_wake(&sock->peer->write_wq);
  }
  task_wake(&sock->write_wq);
  spinlock_release(&sock->lock);
  epoll_wake_waiters();

  if (bundle) {
    int copied = 0;
    for (int i = 0; i < bundle->count; i++) {
      file_handle_t *fh = bundle->files[i];
      if (!fh) continue;
      if (out_files && copied < max_files) {
        out_files[copied++] = fh;
        bundle->files[i] = 0; // Ownership transferred cleanly to caller
      }
    }
    if (out_file_count) *out_file_count = copied;
    unix_scm_free_bundle(bundle);
  }

  return (int)got;
}

int unix_sock_write_kernel(unix_sock_t *sock, const uint8_t *buf, uint32_t size) {
  if (!sock || !buf || size == 0) return 0;
  if (sock->shut_wr) return -32;

  spinlock_acquire(&sock->lock);
  unix_sock_t *peer = sock->peer;
  if (!peer || peer->shut_rd) {
    spinlock_release(&sock->lock);
    return -32; // -EPIPE
  }

  spinlock_acquire(&peer->lock);
  uint32_t space = UNIX_SOCK_BUF_SIZE - peer->count;
  if (space == 0) {
    spinlock_release(&peer->lock);
    spinlock_release(&sock->lock);
    return -11; // -EAGAIN
  }
  uint32_t to_write = (size < space) ? size : space;
  for (uint32_t i = 0; i < to_write; i++) {
    peer->buf[peer->tail] = buf[i];
    peer->tail = (peer->tail + 1) % UNIX_SOCK_BUF_SIZE;
  }
  peer->count += to_write;
  peer->total_written += to_write;

  task_wake(&peer->read_wq);
  spinlock_release(&peer->lock);
  spinlock_release(&sock->lock);
  epoll_wake_waiters();
  return (int)to_write;
}

void unix_sock_close_kernel(unix_sock_t *sock) {
  if (!sock) return;
  unix_sock_teardown(sock);
  kfree(sock);
}
