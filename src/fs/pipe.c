#include "pipe.h"
#include "../kernel/mm/heap.h"
#include "../kernel/string.h"
#include "../kernel/sched/task.h"
#include "vfs.h"

#define PIPE_SIZE 4096

typedef struct {
  uint8_t buffer[PIPE_SIZE];
  uint32_t head;
  uint32_t tail;
  uint32_t readers_count;
  uint32_t writers_count;
  spinlock_irq_t lock;
  wait_queue_t readers;   // blocked readers woken by writer/data
  wait_queue_t writers;   // blocked writers woken by reader/space
} pipe_state_t;

static inline pipe_state_t *get_pipe_state(vfs_inode_t *inode) {
  if (!inode) return 0;
  return (pipe_state_t *)(inode->fs_data ? inode->fs_data : (void *)(uint64_t)inode->impl);
}

static int pipe_read(vfs_inode_t *inode, file_handle_t *file, uint32_t offset, uint32_t size,
                     uint8_t *buffer) {
  (void)offset;
  pipe_state_t *p = get_pipe_state(inode);
  if (!p) return -1;
  if (size == 0) return 0;

  extern void epoll_wake_waiters(void);
  extern int signal_has_interrupting_pending(task_t *t);

  int read = 0;
  while (read < (int)size) {
    spinlock_irq_acquire(&p->lock);
    if (p->head != p->tail) {
      int was_full = ((p->head + 1) % PIPE_SIZE == p->tail);
      buffer[read++] = p->buffer[p->tail];
      p->tail = (p->tail + 1) % PIPE_SIZE;
      if (was_full) {
        task_wake(&p->writers); // space just freed
        epoll_wake_waiters();
      }
      spinlock_irq_release(&p->lock);
      continue;
    }

    // Buffer empty
    if (p->writers_count == 0) {
      spinlock_irq_release(&p->lock);
      break; // EOF
    }
    if (read > 0) {
      spinlock_irq_release(&p->lock);
      break;
    }
    if (file && (file->flags & 0x800)) { // O_NONBLOCK
      spinlock_irq_release(&p->lock);
      return -11; // -EAGAIN
    }
    task_t *cur = get_current_task();
    if (cur && signal_has_interrupting_pending(cur)) {
      spinlock_irq_release(&p->lock);
      return -4; // -EINTR
    }

    task_sleep_enqueue(&p->readers); // BLOCKED, still locked
    spinlock_irq_release(&p->lock);
    __asm__ volatile("int $49"); // yield; on resume loop re-checks
  }

  return read;
}

static int pipe_write(vfs_inode_t *inode, file_handle_t *file, uint32_t offset, uint32_t size,
                      const uint8_t *buffer) {
  (void)offset;
  pipe_state_t *p = get_pipe_state(inode);
  if (!p) return -1;
  if (size == 0) return 0;

  extern void epoll_wake_waiters(void);
  extern int signal_has_interrupting_pending(task_t *t);

  int written = 0;
  while (written < (int)size) {
    spinlock_irq_acquire(&p->lock);
    if (p->readers_count == 0) {
      spinlock_irq_release(&p->lock);
      task_t *cur = get_current_task();
      if (cur) {
        signal_send(cur, 13 /* SIGPIPE */, 0);
      }
      return written > 0 ? written : -32; // -EPIPE
    }

    uint32_t next_head = (p->head + 1) % PIPE_SIZE;
    if (next_head != p->tail) {
      int was_empty = (p->head == p->tail);
      p->buffer[p->head] = buffer[written++];
      p->head = next_head;
      if (was_empty) {
        task_wake(&p->readers); // data just arrived
        epoll_wake_waiters();
      }
      spinlock_irq_release(&p->lock);
      continue;
    }

    // Pipe full
    if (written > 0) {
      spinlock_irq_release(&p->lock);
      break;
    }
    if (file && (file->flags & 0x800)) { // O_NONBLOCK
      spinlock_irq_release(&p->lock);
      return -11; // -EAGAIN
    }
    task_t *cur = get_current_task();
    if (cur && signal_has_interrupting_pending(cur)) {
      spinlock_irq_release(&p->lock);
      return -4; // -EINTR
    }

    // Pipe full: sleep until a reader frees space
    task_sleep_enqueue(&p->writers);
    spinlock_irq_release(&p->lock);
    __asm__ volatile("int $49");
  }

  return written;
}

static int pipe_open(vfs_inode_t *inode, file_handle_t *file) {
  (void)file;
  pipe_state_t *p = get_pipe_state(inode);
  if (!p) return -1;
  spinlock_irq_acquire(&p->lock);
  if (inode->mode & 0x10) { // read end
    p->readers_count++;
  } else {                  // write end
    p->writers_count++;
  }
  spinlock_irq_release(&p->lock);
  return 0;
}

static int pipe_close(vfs_inode_t *inode, file_handle_t *file) {
  (void)file;
  pipe_state_t *p = get_pipe_state(inode);
  if (!p) return 0;

  extern void epoll_wake_waiters(void);

  spinlock_irq_acquire(&p->lock);
  if (inode->mode & 0x10) { // read end
    if (p->readers_count > 0) p->readers_count--;
    if (p->readers_count == 0) {
      task_wake(&p->writers); // wake blocked writers to see broken pipe
      epoll_wake_waiters();
    }
  } else {                  // write end
    if (p->writers_count > 0) p->writers_count--;
    if (p->writers_count == 0) {
      task_wake(&p->readers); // wake blocked readers to see EOF
      epoll_wake_waiters();
    }
  }

  int both_closed = (p->readers_count == 0 && p->writers_count == 0);
  spinlock_irq_release(&p->lock);

  // If both closed, free the state
  if (both_closed) {
    kfree(p);
  }
  return 0;
}

static file_operations_t pipe_file_ops = {
  pipe_read,
  pipe_write,
  pipe_open,
  pipe_close,
  0
};

// Returns 0 on success, fills fds[0] (read) and fds[1] (write)
int pipe(int fds[2]) {
  pipe_state_t *state = kmalloc(sizeof(pipe_state_t));
  if (!state) return -1;
  memset(state, 0, sizeof(pipe_state_t));
  spinlock_irq_init(&state->lock);
  wait_queue_init(&state->readers);
  wait_queue_init(&state->writers);

  // Create Read Inode & Dentry
  vfs_inode_t *r_inode = kmalloc(sizeof(vfs_inode_t));
  if (!r_inode) {
    kfree(state);
    return -1;
  }
  memset(r_inode, 0, sizeof(vfs_inode_t));
  r_inode->mode = VFS_FILE | 0x10; // 0x10 custom flag for read end
  r_inode->fs_data = state;
  r_inode->impl = (uint32_t)(uint64_t)state;
  r_inode->f_ops = &pipe_file_ops;

  vfs_dentry_t *r_node = kmalloc(sizeof(vfs_dentry_t));
  if (!r_node) {
    kfree(r_inode);
    kfree(state);
    return -1;
  }
  memset(r_node, 0, sizeof(vfs_dentry_t));
  strcpy(r_node->name, "pipe_read");
  r_node->inode = r_inode;

  // Create Write Inode & Dentry
  vfs_inode_t *w_inode = kmalloc(sizeof(vfs_inode_t));
  if (!w_inode) {
    kfree(r_node);
    kfree(r_inode);
    kfree(state);
    return -1;
  }
  memset(w_inode, 0, sizeof(vfs_inode_t));
  w_inode->mode = VFS_FILE;
  w_inode->fs_data = state;
  w_inode->impl = (uint32_t)(uint64_t)state;
  w_inode->f_ops = &pipe_file_ops;

  vfs_dentry_t *w_node = kmalloc(sizeof(vfs_dentry_t));
  if (!w_node) {
    kfree(w_inode);
    kfree(r_node);
    kfree(r_inode);
    kfree(state);
    return -1;
  }
  memset(w_node, 0, sizeof(vfs_dentry_t));
  strcpy(w_node->name, "pipe_write");
  w_node->inode = w_inode;

  // Open Read End (vfs_open_node invokes pipe_open -> readers_count=1)
  int fd0 = -1, fd1 = -1;
  extern int vfs_open_node(vfs_dentry_t * node, int flags);
  fd0 = vfs_open_node(r_node, 0); // O_RDONLY
  fd1 = vfs_open_node(w_node, 1); // O_WRONLY

  if (fd0 < 0 || fd1 < 0) {
    // Cleanup on failure
    if (fd0 >= 0)
      vfs_close(fd0);
    if (fd1 >= 0)
      vfs_close(fd1);
    kfree(state);
    kfree(r_inode);
    kfree(r_node);
    kfree(w_inode);
    kfree(w_node);
    return -1;
  }

  fds[0] = fd0;
  fds[1] = fd1;
  return 0;
}

int is_pipe_inode(vfs_inode_t *inode) {
  return (inode && inode->f_ops == &pipe_file_ops);
}

int pipe_get_counts(vfs_inode_t *inode, uint32_t *readers, uint32_t *writers) {
  if (!inode || inode->f_ops != &pipe_file_ops) return -1;
  pipe_state_t *p = get_pipe_state(inode);
  if (!p) return -1;
  spinlock_irq_acquire(&p->lock);
  if (readers) *readers = p->readers_count;
  if (writers) *writers = p->writers_count;
  spinlock_irq_release(&p->lock);
  return 0;
}

int pipe_poll(vfs_inode_t *inode, int events) {
  if (!inode || inode->f_ops != &pipe_file_ops) return 0;
  pipe_state_t *p = get_pipe_state(inode);
  if (!p) return 0x0020; // POLLNVAL

  uint32_t rev = 0;
  spinlock_irq_acquire(&p->lock);
  if (inode->mode & 0x10) {
    // Read end
    if (p->head != p->tail) rev |= 0x0001 | 0x0040; // POLLIN | POLLRDNORM
    if (p->writers_count == 0) rev |= 0x0010 | 0x0001; // POLLHUP | POLLIN
  } else {
    // Write end
    if (p->readers_count == 0) {
      rev |= 0x0008; // POLLERR
    } else {
      uint32_t next = (p->head + 1) % PIPE_SIZE;
      if (next != p->tail) rev |= 0x0004 | 0x0100; // POLLOUT | POLLWRNORM
    }
  }
  spinlock_irq_release(&p->lock);
  return (int)(rev & (events | 0x0008 | 0x0010));
}
