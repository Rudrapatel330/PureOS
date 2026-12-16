#include "libpure.h"
#include <stdarg.h>
#include <stdint.h>

// === Process Control ===
void pure_exit(int status) {
  pure_syscall(SYS_EXIT, status, 0, 0, 0, 0);
  while (1)
    ;
}

int pure_fork(void) {
  return (int)pure_syscall(SYS_FORK, 0, 0, 0, 0, 0);
}

int pure_waitpid(int pid, int *status, int options) {
  return (int)pure_syscall(SYS_WAITPID, (int64_t)pid, (int64_t)status,
                           (int64_t)options, 0, 0);
}

int pure_getpid(void) {
  return (int)pure_syscall(SYS_GETPID, 0, 0, 0, 0, 0);
}

int pure_execve(const char *path, char *const argv[], char *const envp[]) {
  return (int)pure_syscall(SYS_EXECVE, (int64_t)path, (int64_t)argv,
                           (int64_t)envp, 0, 0);
}

// === Memory ===
void *pure_malloc(size_t size) {
  return (void *)pure_syscall(SYS_MALLOC, (int64_t)size, 0, 0, 0, 0);
}

void pure_free(void *ptr) {
  pure_syscall(SYS_FREE, (int64_t)ptr, 0, 0, 0, 0);
}

void *pure_mmap(void *addr, size_t length) {
  return (void *)pure_syscall(SYS_MMAP, (int64_t)addr, (int64_t)length, 0x3, 0, 0);
}

void *pure_mmap_file(void *addr, size_t length, int fd, uint64_t offset) {
  return (void *)pure_syscall(SYS_MMAP_FILE, (int64_t)addr, (int64_t)length, (int64_t)fd, (int64_t)offset, 0);
}

// === File I/O ===
int pure_open(const char *path, int flags) {
  return (int)pure_syscall(SYS_OPEN, (int64_t)path, (int64_t)flags, 0, 0, 0);
}

int pure_close(int fd) {
  return (int)pure_syscall(SYS_CLOSE, (int64_t)fd, 0, 0, 0, 0);
}

int64_t pure_read(int fd, void *buf, size_t count) {
  return pure_syscall(SYS_READ, (int64_t)fd, (int64_t)buf, (int64_t)count, 0, 0);
}

int64_t pure_write(int fd, const void *buf, size_t count) {
  return pure_syscall(SYS_WRITE, (int64_t)fd, (int64_t)buf, (int64_t)count, 0, 0);
}

int64_t pure_lseek(int fd, int64_t offset, int whence) {
  return pure_syscall(SYS_LSEEK, (int64_t)fd, (int64_t)offset, (int64_t)whence, 0, 0);
}

int pure_creat(const char *path, int mode) {
  return (int)pure_syscall(SYS_CREAT, (int64_t)path, (int64_t)mode, 0, 0, 0);
}

int pure_stat(const char *path, pure_stat_t *buf) {
  return (int)pure_syscall(SYS_STAT, (int64_t)path, (int64_t)buf, 0, 0, 0);
}

int pure_fstat(int fd, pure_stat_t *buf) {
  return (int)pure_syscall(SYS_FSTAT, (int64_t)fd, (int64_t)buf, 0, 0, 0);
}

int pure_mkdir(const char *path) {
  return (int)pure_syscall(SYS_MKDIR, (int64_t)path, 0, 0, 0, 0);
}

int pure_unlink(const char *path) {
  return (int)pure_syscall(SYS_UNLINK, (int64_t)path, 0, 0, 0, 0);
}

int pure_rename(const char *oldpath, const char *newpath) {
  return (int)pure_syscall(SYS_RENAME, (int64_t)oldpath, (int64_t)newpath, 0, 0, 0);
}

int pure_chmod(const char *path, int mode) {
  return (int)pure_syscall(SYS_CHMOD, (int64_t)path, (int64_t)mode, 0, 0, 0);
}

int pure_chown(const char *path, int uid, int gid) {
  return (int)pure_syscall(SYS_CHOWN, (int64_t)path, (int64_t)uid, (int64_t)gid, 0, 0);
}

int pure_pipe(int fds[2]) {
  return (int)pure_syscall(SYS_PIPE, (int64_t)fds, 0, 0, 0, 0);
}

int pure_dup2(int oldfd, int newfd) {
  return (int)pure_syscall(SYS_DUP2, (int64_t)oldfd, (int64_t)newfd, 0, 0, 0);
}

// === Directory ===
pure_dirent_t *pure_readdir(int fd) {
  return (pure_dirent_t *)pure_syscall(SYS_READDIR, (int64_t)fd, 0, 0, 0, 0);
}

// === Identity ===
int pure_getuid(void) {
  return (int)pure_syscall(SYS_GETUID, 0, 0, 0, 0, 0);
}

int pure_getgid(void) {
  return (int)pure_syscall(SYS_GETGID, 0, 0, 0, 0, 0);
}

int pure_setuid(int uid) {
  return (int)pure_syscall(SYS_SETUID, (int64_t)uid, 0, 0, 0, 0);
}

int pure_setgid(int gid) {
  return (int)pure_syscall(SYS_SETGID, (int64_t)gid, 0, 0, 0, 0);
}

// === Time ===
int pure_gettime(pure_time_t *t) {
  return (int)pure_syscall(SYS_GETTIME, (int64_t)t, 0, 0, 0, 0);
}

// === Input ===
int pure_readkey(void) {
  return (int)pure_syscall(SYS_READKEY, 0, 0, 0, 0, 0);
}

// === Shared Memory IPC ===
int pure_shm_create(size_t size) {
  return (int)pure_syscall(SYS_SHM_CREATE, (int64_t)size, 0, 0, 0, 0);
}

void *pure_shm_attach(int shmid) {
  return (void *)pure_syscall(SYS_SHM_ATTACH, (int64_t)shmid, 0, 0, 0, 0);
}

int pure_shm_detach(void *addr) {
  return (int)pure_syscall(SYS_SHM_DETACH, (int64_t)addr, 0, 0, 0, 0);
}

int pure_shm_stat(int shmid, shm_info_t *info) {
  return (int)pure_syscall(SYS_SHM_STAT, (int64_t)shmid, (int64_t)info, 0, 0, 0);
}

// === Unix Domain Sockets ===
int pure_socketpair(int fds[2]) {
  return (int)pure_syscall(SYS_SOCKETPAIR, (int64_t)fds, 0, 0, 0, 0);
}

int pure_sendmsg(int fd, const void *data, size_t len) {
  return (int)pure_syscall(SYS_SENDMSG, (int64_t)fd, (int64_t)data, (int64_t)len, 0, 0);
}

int pure_recvmsg(int fd, void *buf, size_t len) {
  return (int)pure_syscall(SYS_RECVMSG, (int64_t)fd, (int64_t)buf, (int64_t)len, 0, 0);
}

// === Window Server ===
int pure_wm_connect(void) {
  return (int)pure_syscall(SYS_WM_CONNECT, 0, 0, 0, 0, 0);
}

int pure_wm_create_window(int w, int h) {
  return (int)pure_syscall(SYS_WM_CREATE_WINDOW, (int64_t)w, (int64_t)h, 0, 0, 0);
}

int pure_wm_submit_frame(int win_id, void *fb) {
  return (int)pure_syscall(SYS_WM_SUBMIT_FRAME, (int64_t)win_id, (int64_t)fb, 0, 0, 0);
}

int pure_wm_get_event(wm_event_t *ev) {
  return (int)pure_syscall(SYS_WM_GET_EVENT, (int64_t)ev, 0, 0, 0, 0);
}

int pure_wm_get_mouse(int out[3]) {
  return (int)pure_syscall(SYS_WM_GET_MOUSE, (int64_t)out, 0, 0, 0, 0);
}

// === printf-like helper ===
int pure_printf(const char *fmt, ...) {
  char buf[2048];
  va_list args;
  va_start(args, fmt);

  // Simple format string processing
  int i = 0, bi = 0;
  while (fmt[i] && bi < (int)sizeof(buf) - 1) {
    if (fmt[i] == '%') {
      i++;
      switch (fmt[i]) {
      case 'd': {
        int val = va_arg(args, int);
        char tmp[32];
        int neg = 0, ti = 0;
        if (val < 0) {
          neg = 1;
          val = -val;
        }
        if (val == 0)
          tmp[ti++] = '0';
        while (val > 0) {
          tmp[ti++] = '0' + (val % 10);
          val /= 10;
        }
        if (neg)
          tmp[ti++] = '-';
        while (ti > 0)
          buf[bi++] = tmp[--ti];
        break;
      }
      case 's': {
        const char *s = va_arg(args, const char *);
        while (*s && bi < (int)sizeof(buf) - 1)
          buf[bi++] = *s++;
        break;
      }
      case 'x': {
        unsigned int val = va_arg(args, unsigned int);
        char tmp[16];
        int ti = 0;
        if (val == 0)
          tmp[ti++] = '0';
        while (val > 0) {
          int d = val % 16;
          tmp[ti++] = d < 10 ? '0' + d : 'a' + d - 10;
          val /= 16;
        }
        while (ti > 0)
          buf[bi++] = tmp[--ti];
        break;
      }
      case 'c':
        buf[bi++] = (char)va_arg(args, int);
        break;
      case '%':
        buf[bi++] = '%';
        break;
      default:
        buf[bi++] = '%';
        buf[bi++] = fmt[i];
        break;
      }
      i++;
    } else {
      buf[bi++] = fmt[i++];
    }
  }
  va_end(args);
  buf[bi] = '\0';

  pure_write(1, buf, bi);
  return bi;
}

// === BSD Sockets ===
static inline int64_t pure_syscall6(int num, int64_t a1, int64_t a2,
                                    int64_t a3, int64_t a4, int64_t a5,
                                    int64_t a6) {
  int64_t ret;
  __asm__ volatile("mov %1, %%rax\n"
                   "mov %2, %%rbx\n"
                   "mov %3, %%rcx\n"
                   "mov %4, %%rdx\n"
                   "mov %5, %%rsi\n"
                   "mov %6, %%rdi\n"
                   "mov %7, %%r8\n"
                   "int $0x80\n"
                   "mov %%rax, %0"
                   : "=r"(ret)
                   : "r"((int64_t)num), "r"(a1), "r"(a2), "r"(a3), "r"(a4),
                     "r"(a5), "r"(a6)
                   : "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "memory");
  return ret;
}

int pure_socket(int domain, int type, int protocol) {
  return (int)pure_syscall(SYS_SOCKET, domain, type, protocol, 0, 0);
}

int pure_bind(int sockfd, const void *addr, uint32_t addrlen) {
  return (int)pure_syscall(SYS_BIND, sockfd, (int64_t)addr, addrlen, 0, 0);
}

int pure_connect(int sockfd, const void *addr, uint32_t addrlen) {
  return (int)pure_syscall(SYS_CONNECT, sockfd, (int64_t)addr, addrlen, 0, 0);
}

int pure_listen(int sockfd, int backlog) {
  return (int)pure_syscall(SYS_LISTEN, sockfd, backlog, 0, 0, 0);
}

int pure_accept(int sockfd, void *addr, uint32_t *addrlen) {
  return (int)pure_syscall(SYS_ACCEPT, sockfd, (int64_t)addr, (int64_t)addrlen, 0, 0);
}

int64_t pure_send(int sockfd, const void *buf, size_t len, int flags) {
  return pure_syscall(SYS_SEND, sockfd, (int64_t)buf, len, flags, 0);
}

int64_t pure_recv(int sockfd, void *buf, size_t len, int flags) {
  return pure_syscall(SYS_RECV, sockfd, (int64_t)buf, len, flags, 0);
}

int64_t pure_sendto(int sockfd, const void *buf, size_t len, int flags, const void *to, uint32_t tolen) {
  return pure_syscall6(SYS_SENDTO, sockfd, (int64_t)buf, len, flags, (int64_t)to, tolen);
}

int64_t pure_recvfrom(int sockfd, void *buf, size_t len, int flags, void *from, uint32_t *fromlen) {
  return pure_syscall6(SYS_RECVFROM, sockfd, (int64_t)buf, len, flags, (int64_t)from, (int64_t)fromlen);
}

int pure_shutdown(int sockfd, int how) {
  return (int)pure_syscall(SYS_SHUTDOWN, sockfd, how, 0, 0, 0);
}

int pure_setsockopt(int sockfd, int level, int optname, const void *optval, uint32_t optlen) {
  return (int)pure_syscall(SYS_SETSOCKOPT, sockfd, level, optname, (int64_t)optval, optlen);
}

int pure_getsockopt(int sockfd, int level, int optname, void *optval, uint32_t *optlen) {
  return (int)pure_syscall(SYS_GETSOCKOPT, sockfd, level, optname, (int64_t)optval, (int64_t)optlen);
}

int pure_getsockname(int sockfd, void *addr, uint32_t *addrlen) {
  return (int)pure_syscall(SYS_GETSOCKNAME, sockfd, (int64_t)addr, (int64_t)addrlen, 0, 0);
}

int pure_getpeername(int sockfd, void *addr, uint32_t *addrlen) {
  return (int)pure_syscall(SYS_GETPEERNAME, sockfd, (int64_t)addr, (int64_t)addrlen, 0, 0);
}

uint32_t pure_dns_resolve(const char *hostname) {
  return (uint32_t)pure_syscall(SYS_DNS_RESOLVE, (int64_t)hostname, 0, 0, 0, 0);
}

int pure_select(int maxfdp1, void *readset, void *writeset, void *exceptset, void *timeout) {
  return (int)pure_syscall(SYS_SELECT, maxfdp1, (int64_t)readset, (int64_t)writeset, (int64_t)exceptset, (int64_t)timeout);
}

int pure_yield(void) {
  return (int)pure_syscall(SYS_YIELD, 0, 0, 0, 0, 0);
}

__attribute__((weak)) int sched_yield(void) {
  return pure_yield();
}

int pure_sleep(uint64_t ms) {
  return (int)pure_syscall(SYS_SLEEP, (int64_t)ms, 0, 0, 0, 0);
}

// === PureWM Zero-Copy Userland Helpers ===
int pure_memfd_create(const char *name, unsigned int flags) {
  return (int)pure_syscall(SYS_MEMFD_CREATE_NATIVE, (int64_t)name,
                           (int64_t)flags, 0, 0, 0);
}

int pure_ftruncate(int fd, uint64_t len) {
  return (int)pure_syscall(SYS_FTRUNCATE_NATIVE, (int64_t)fd, (int64_t)len,
                           0, 0, 0);
}

int pure_fcntl(int fd, int cmd, uint64_t arg) {
  return (int)pure_syscall(SYS_FCNTL_NATIVE, (int64_t)fd, (int64_t)cmd,
                           (int64_t)arg, 0, 0);
}

void *pure_mmap_memfd(int fd, size_t length, int prot, uint64_t offset) {
  int64_t r = pure_syscall(SYS_MMAP_MEMFD_NATIVE, (int64_t)fd, (int64_t)length,
                           (int64_t)prot, (int64_t)offset, 0);
  return (r < 0) ? (void *)0 : (void *)r;
}

typedef struct {
  uint16_t sun_family;
  char sun_path[108];
} __attribute__((packed)) pure_sockaddr_un_t;

typedef struct {
  void *iov_base;
  size_t iov_len;
} pure_iovec_t;

typedef struct {
  size_t cmsg_len;
  int cmsg_level;
  int cmsg_type;
  int fd;
} __attribute__((packed)) pure_scm_cmsg_t;

typedef struct {
  void *msg_name;
  uint32_t msg_namelen;
  uint32_t __pad1;
  void *msg_iov;
  size_t msg_iovlen;
  void *msg_control;
  size_t msg_controllen;
  int msg_flags;
} pure_msghdr_t;

static void pure_bzero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0; i < n; i++) p[i] = 0;
}

static void pure_bcopy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; i++) d[i] = s[i];
}

int pure_unix_send_with_fd(int sock_fd, const void *buf, size_t len, int pass_fd) {
  pure_iovec_t iov;
  iov.iov_base = (void *)buf;
  iov.iov_len = len;
  pure_scm_cmsg_t cmsg;
  pure_msghdr_t msg;
  pure_bzero(&msg, sizeof(msg));
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  if (pass_fd >= 0) {
    cmsg.cmsg_len = sizeof(cmsg);
    cmsg.cmsg_level = 1; // SOL_SOCKET
    cmsg.cmsg_type = 1;  // SCM_RIGHTS
    cmsg.fd = pass_fd;
    msg.msg_control = &cmsg;
    msg.msg_controllen = sizeof(cmsg);
  }
  return pure_sendmsg(sock_fd, &msg, 0);
}

int purewm_client_connect(void) {
  int fd = pure_socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  pure_sockaddr_un_t addr;
  pure_bzero(&addr, sizeof(addr));
  addr.sun_family = AF_UNIX;
  const char *path = PUREWM_SOCKET_PATH;
  size_t i = 0;
  while (path[i] && i < sizeof(addr.sun_path) - 1) {
    addr.sun_path[i] = path[i];
    i++;
  }
  if (pure_connect(fd, &addr, (uint32_t)(2 + i + 1)) < 0) {
    pure_close(fd);
    return -1;
  }
  return fd;
}

int purewm_client_create_surface(int sock_fd, uint32_t surface_id, int w, int h,
                                 uint32_t flags, const char *title) {
  uint8_t pkt[sizeof(purewm_wire_hdr_t) + sizeof(purewm_wire_create_surface_t)];
  purewm_wire_hdr_t *hdr = (purewm_wire_hdr_t *)pkt;
  purewm_wire_create_surface_t *cs =
      (purewm_wire_create_surface_t *)(pkt + sizeof(purewm_wire_hdr_t));
  hdr->obj_id = surface_id;
  hdr->opcode = PUREWM_REQ_CREATE_SURFACE;
  hdr->size = (uint16_t)sizeof(pkt);
  hdr->serial = 1;
  cs->w = w;
  cs->h = h;
  cs->flags = flags;
  pure_bzero(cs->title, sizeof(cs->title));
  if (title) {
    for (size_t i = 0; title[i] && i < sizeof(cs->title) - 1; i++) {
      cs->title[i] = title[i];
    }
  }
  return (int)pure_write(sock_fd, pkt, sizeof(pkt));
}

int purewm_client_create_pool(int sock_fd, uint32_t pool_id, int memfd_fd,
                              uint32_t size_bytes) {
  uint8_t pkt[sizeof(purewm_wire_hdr_t) + sizeof(uint32_t)];
  purewm_wire_hdr_t *hdr = (purewm_wire_hdr_t *)pkt;
  uint32_t *sz = (uint32_t *)(pkt + sizeof(purewm_wire_hdr_t));
  hdr->obj_id = pool_id;
  hdr->opcode = PUREWM_REQ_CREATE_POOL;
  hdr->size = (uint16_t)sizeof(pkt);
  hdr->serial = 0;
  *sz = size_bytes;
  return pure_unix_send_with_fd(sock_fd, pkt, sizeof(pkt), memfd_fd);
}

int purewm_client_commit_buffer(int sock_fd, uint32_t surface_id, uint32_t pool_id,
                                uint32_t offset, int w, int h, int stride,
                                int dmg_x, int dmg_y, int dmg_w, int dmg_h,
                                uint64_t serial) {
  uint8_t apkt[sizeof(purewm_wire_hdr_t) + sizeof(purewm_wire_attach_t)];
  purewm_wire_hdr_t *ah = (purewm_wire_hdr_t *)apkt;
  purewm_wire_attach_t *ab = (purewm_wire_attach_t *)(apkt + sizeof(purewm_wire_hdr_t));
  ah->obj_id = surface_id;
  ah->opcode = PUREWM_REQ_ATTACH_BUFFER;
  ah->size = (uint16_t)sizeof(apkt);
  ah->serial = 0;
  ab->pool_id = pool_id;
  ab->offset = offset;
  ab->w = w;
  ab->h = h;
  ab->stride = stride;
  ab->blend_mode = 2; // COVERAGE
  ab->scaling_filter = 0;
  ab->opacity = 255;
  ab->pad = 0;
  if (pure_write(sock_fd, apkt, sizeof(apkt)) < 0) return -1;

  uint8_t dpkt[sizeof(purewm_wire_hdr_t) + sizeof(purewm_wire_damage_t)];
  purewm_wire_hdr_t *dh = (purewm_wire_hdr_t *)dpkt;
  purewm_wire_damage_t *dm = (purewm_wire_damage_t *)(dpkt + sizeof(purewm_wire_hdr_t));
  dh->obj_id = surface_id;
  dh->opcode = PUREWM_REQ_DAMAGE;
  dh->size = (uint16_t)sizeof(dpkt);
  dh->serial = 0;
  dm->x = dmg_x;
  dm->y = dmg_y;
  dm->w = dmg_w;
  dm->h = dmg_h;
  if (pure_write(sock_fd, dpkt, sizeof(dpkt)) < 0) return -1;

  purewm_wire_hdr_t ch;
  ch.obj_id = surface_id;
  ch.opcode = PUREWM_REQ_COMMIT;
  ch.size = (uint16_t)sizeof(ch);
  ch.serial = serial;
  return (int)pure_write(sock_fd, &ch, sizeof(ch));
}

int purewm_client_poll_event(int sock_fd, purewm_wire_hdr_t *out_hdr,
                             void *out_payload, size_t max_payload) {
  if (!out_hdr) return -1;
  int64_t n = pure_read(sock_fd, out_hdr, sizeof(purewm_wire_hdr_t));
  if (n <= 0) return (int)n;
  if (n != (int64_t)sizeof(purewm_wire_hdr_t) || out_hdr->size < sizeof(purewm_wire_hdr_t)) {
    return -1;
  }
  size_t plen = (size_t)out_hdr->size - sizeof(purewm_wire_hdr_t);
  if (plen > 0) {
    uint8_t discard[256];
    void *dst = (out_payload && plen <= max_payload) ? out_payload : discard;
    size_t want = (plen <= sizeof(discard) || dst != discard) ? plen : sizeof(discard);
    if (pure_read(sock_fd, dst, want) < 0) return -1;
    if (dst == discard && plen > sizeof(discard)) {
      uint8_t extra[256];
      pure_bcopy(extra, discard, sizeof(extra));
    }
  }
  return 1;
}
