// memfd.c - Linux-compatible page-backed anonymous SHM file (memfd_create) for 1OS
#include "memfd.h"
#include "../kernel/mm/heap.h"
#include "../kernel/string.h"
#include "../kernel/sched/task.h"
#include "../kernel/hal/paging.h"

extern int is_user_range(const void *addr, size_t len);

static file_handle_t **get_current_task_files(void) {
  return get_current_fd_table();
}

static vfs_inode_t *memfd_inode_from_fd(int fd) {
  file_handle_t **table = get_current_task_files();
  if (!table || fd < 0 || fd >= MAX_FD || !table[fd]) return 0;
  vfs_dentry_t *d = table[fd]->dentry;
  if (!d || !d->inode || d->inode->f_ops != &memfd_file_ops) return 0;
  return d->inode;
}

static memfd_state_t *memfd_from_fd(int fd) {
  vfs_inode_t *inode = memfd_inode_from_fd(fd);
  if (!inode) return 0;
  return (memfd_state_t *)inode->fs_data;
}

int linux_helper_is_memfd(int fd) {
  return memfd_from_fd(fd) != 0;
}

void memfd_state_get(memfd_state_t *st) {
  if (st) {
    __atomic_fetch_add(&st->refcount, 1, __ATOMIC_RELAXED);
  }
}

void memfd_state_put(memfd_state_t *st) {
  if (!st) return;
  if (__atomic_fetch_sub(&st->refcount, 1, __ATOMIC_ACQ_REL) == 1) {
    if (st->frames) {
      for (uint32_t i = 0; i < st->frame_count; i++) {
        if (st->frames[i]) {
          frame_ref_dec64(st->frames[i]);
          st->frames[i] = 0;
        }
      }
      kfree(st->frames);
      st->frames = 0;
    }
    kfree(st);
  }
}

memfd_state_t *memfd_get_from_fd(int fd) {
  memfd_state_t *st = memfd_from_fd(fd);
  if (st) {
    memfd_state_get(st);
  }
  return st;
}

static int memfd_ensure_frames_locked(memfd_state_t *st, uint32_t need_frames) {
  uint32_t max_frames = MEMFD_MAX_SIZE >> 12;
  if (need_frames > max_frames) {
    return -12; // -ENOMEM
  }
  if (need_frames <= st->frame_count) {
    return 0;
  }

  if (need_frames > st->frame_cap) {
    uint32_t new_cap = st->frame_cap ? st->frame_cap : 4U;
    while (new_cap < need_frames) {
      new_cap *= 2U;
    }
    if (new_cap > max_frames) {
      new_cap = max_frames;
    }
    uint64_t *new_arr = (uint64_t *)kmalloc((size_t)new_cap * sizeof(uint64_t));
    if (!new_arr) {
      return -12;
    }
    memset(new_arr, 0, (size_t)new_cap * sizeof(uint64_t));
    if (st->frames && st->frame_count > 0) {
      memcpy(new_arr, st->frames, (size_t)st->frame_count * sizeof(uint64_t));
    }
    if (st->frames) {
      kfree(st->frames);
    }
    st->frames = new_arr;
    st->frame_cap = new_cap;
  }

  for (uint32_t i = st->frame_count; i < need_frames; i++) {
    uint64_t phys = frame_alloc64();
    if (!phys) {
      return -12; // -ENOMEM (allocated prefix retained cleanly)
    }
    memset(phys_to_virt(phys), 0, 4096);
    st->frames[i] = phys;
    st->frame_count = i + 1;
  }
  return 0;
}

static int memfd_read(struct vfs_inode *inode, struct file_handle *file,
                      uint32_t offset, uint32_t size, uint8_t *buffer) {
  (void)file;
  if (!inode || !inode->fs_data || !buffer || size == 0) return 0;
  memfd_state_t *st = (memfd_state_t *)inode->fs_data;

  spinlock_acquire(&st->lock);
  if (offset >= st->size) {
    spinlock_release(&st->lock);
    return 0; // EOF
  }

  uint32_t available = st->size - offset;
  uint32_t to_read = (size < available) ? size : available;
  uint32_t done = 0;

  while (done < to_read) {
    uint32_t pos = offset + done;
    uint32_t pg = pos >> 12;
    uint32_t pgoff = pos & 0xFFFU;
    uint32_t chunk = 4096U - pgoff;
    if (chunk > (to_read - done)) {
      chunk = to_read - done;
    }
    if (pg < st->frame_count && st->frames && st->frames[pg]) {
      memcpy(buffer + done, (const uint8_t *)phys_to_virt(st->frames[pg]) + pgoff, chunk);
    } else {
      memset(buffer + done, 0, chunk);
    }
    done += chunk;
  }

  spinlock_release(&st->lock);
  return (int)to_read;
}

static int memfd_write(struct vfs_inode *inode, struct file_handle *file,
                       uint32_t offset, uint32_t size, const uint8_t *buffer) {
  (void)file;
  if (!inode || !inode->fs_data || !buffer || size == 0) return 0;
  memfd_state_t *st = (memfd_state_t *)inode->fs_data;

  if ((uint64_t)offset + (uint64_t)size > MEMFD_MAX_SIZE) {
    return -12; // -ENOMEM
  }

  spinlock_acquire(&st->lock);

  if (st->seals & F_SEAL_WRITE) {
    spinlock_release(&st->lock);
    return -1; // -EPERM
  }

  uint32_t end_pos = offset + size;
  if (end_pos > st->size && (st->seals & F_SEAL_GROW)) {
    spinlock_release(&st->lock);
    return -1; // -EPERM
  }

  uint32_t need_frames = (end_pos + 4095U) >> 12;
  int rc = memfd_ensure_frames_locked(st, need_frames);
  if (rc < 0) {
    spinlock_release(&st->lock);
    return rc;
  }

  uint32_t done = 0;
  while (done < size) {
    uint32_t pos = offset + done;
    uint32_t pg = pos >> 12;
    uint32_t pgoff = pos & 0xFFFU;
    uint32_t chunk = 4096U - pgoff;
    if (chunk > (size - done)) {
      chunk = size - done;
    }
    memcpy((uint8_t *)phys_to_virt(st->frames[pg]) + pgoff, buffer + done, chunk);
    done += chunk;
  }

  if (end_pos > st->size) {
    st->size = end_pos;
    inode->size = end_pos;
  }
  spinlock_release(&st->lock);
  return (int)size;
}

static int memfd_close(struct vfs_inode *inode, struct file_handle *file) {
  (void)file;
  if (!inode || !inode->fs_data) return 0;
  memfd_state_t *st = (memfd_state_t *)inode->fs_data;
  if (inode->refcount <= 1) {
    inode->fs_data = 0;
    memfd_state_put(st);
  }
  return 0;
}

file_operations_t memfd_file_ops = {
    .read = memfd_read,
    .write = memfd_write,
    .open = 0,
    .close = memfd_close,
    .readdir = 0,
};

int linux_helper_memfd_create(const char *name, unsigned int flags) {
  if (flags & ~(MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_HUGETLB | MFD_NOEXEC_SEAL | MFD_EXEC)) {
    return -22; // -EINVAL
  }

  char safe_name[64];
  safe_name[0] = '\0';
  if (name && is_user_range(name, 1)) {
    int i = 0;
    while (i < 63 && is_user_range(name + i, 1) && name[i] != '\0') {
      safe_name[i] = name[i];
      i++;
    }
    safe_name[i] = '\0';
  } else {
    strcpy(safe_name, "memfd");
  }

  memfd_state_t *st = (memfd_state_t *)kmalloc(sizeof(memfd_state_t));
  if (!st) return -12; // -ENOMEM
  memset(st, 0, sizeof(memfd_state_t));

  spinlock_init(&st->lock);
  st->refcount = 1;
  strncpy(st->name, safe_name, 63);
  if (memfd_ensure_frames_locked(st, 1) != 0) {
    memfd_state_put(st);
    return -12;
  }
  st->size = 0;
  st->allow_sealing = (flags & MFD_ALLOW_SEALING) != 0;

  vfs_inode_t *inode = (vfs_inode_t *)kmalloc(sizeof(vfs_inode_t));
  if (!inode) {
    memfd_state_put(st);
    return -12;
  }
  memset(inode, 0, sizeof(vfs_inode_t));
  inode->mode = S_IFREG | 0666;
  inode->refcount = 1;
  inode->size = 0;
  inode->fs_data = st;
  inode->f_ops = &memfd_file_ops;

  vfs_dentry_t *dentry = (vfs_dentry_t *)kmalloc(sizeof(vfs_dentry_t));
  if (!dentry) {
    kfree(inode);
    memfd_state_put(st);
    return -12;
  }
  memset(dentry, 0, sizeof(vfs_dentry_t));
  strcpy(dentry->name, "memfd:");
  strncat(dentry->name, safe_name, 60);
  dentry->inode = inode;

  int open_flags = 2; // O_RDWR
  if (flags & MFD_CLOEXEC) open_flags |= 0x80000;

  extern int vfs_open_node(vfs_dentry_t * node, int flags);
  int fd = vfs_open_node(dentry, open_flags);
  if (fd < 0) {
    kfree(dentry);
    kfree(inode);
    memfd_state_put(st);
    return -24; // -EMFILE
  }

  return fd;
}

int linux_helper_memfd_truncate(int fd, uint64_t new_size) {
  vfs_inode_t *inode = memfd_inode_from_fd(fd);
  if (!inode || !inode->fs_data) return -9; // -EBADF
  if (new_size > MEMFD_MAX_SIZE) return -22; // -EINVAL

  memfd_state_t *st = (memfd_state_t *)inode->fs_data;
  spinlock_acquire(&st->lock);

  uint32_t target = (uint32_t)new_size;
  if (target > st->size && (st->seals & F_SEAL_GROW)) {
    spinlock_release(&st->lock);
    return -1; // -EPERM
  }
  if (target < st->size && (st->seals & F_SEAL_SHRINK)) {
    spinlock_release(&st->lock);
    return -1; // -EPERM
  }
  if (target != st->size && (st->seals & F_SEAL_WRITE)) {
    spinlock_release(&st->lock);
    return -1; // -EPERM
  }

  uint32_t need_frames = (target + 4095U) >> 12;
  if (need_frames > st->frame_count) {
    int rc = memfd_ensure_frames_locked(st, need_frames);
    if (rc < 0) {
      spinlock_release(&st->lock);
      return rc;
    }
  } else if (need_frames < st->frame_count) {
    for (uint32_t i = need_frames; i < st->frame_count; i++) {
      if (st->frames[i]) {
        frame_ref_dec64(st->frames[i]);
        st->frames[i] = 0;
      }
    }
    st->frame_count = need_frames;
  }

  if (target < st->size && (target & 0xFFFU) != 0) {
    uint32_t tail_pg = target >> 12;
    uint32_t tail_off = target & 0xFFFU;
    if (tail_pg < st->frame_count && st->frames[tail_pg]) {
      memset((uint8_t *)phys_to_virt(st->frames[tail_pg]) + tail_off, 0, 4096U - tail_off);
    }
  }

  st->size = target;
  inode->size = target;
  spinlock_release(&st->lock);
  return 0;
}

uint64_t linux_helper_memfd_size(int fd) {
  memfd_state_t *st = memfd_from_fd(fd);
  if (!st) return 0;
  return (uint64_t)st->size;
}

uint64_t linux_helper_memfd_map_page(int fd, uint32_t page_idx, int alloc_if_missing) {
  memfd_state_t *st = memfd_from_fd(fd);
  if (!st) return 0;
  if (page_idx >= (MEMFD_MAX_SIZE >> 12)) return 0;

  spinlock_acquire(&st->lock);
  if (page_idx >= st->frame_count) {
    if (!alloc_if_missing || (st->seals & F_SEAL_GROW)) {
      spinlock_release(&st->lock);
      return 0;
    }
    if (memfd_ensure_frames_locked(st, page_idx + 1) != 0) {
      spinlock_release(&st->lock);
      return 0;
    }
  }
  uint64_t phys = st->frames[page_idx];
  if (phys) {
    frame_ref_inc64(phys);
  }
  spinlock_release(&st->lock);
  return phys;
}

int linux_helper_memfd_add_seals(int fd, unsigned int seals) {
  memfd_state_t *st = memfd_from_fd(fd);
  if (!st) return -22; // -EINVAL
  if (!st->allow_sealing) return -1; // -EPERM

  spinlock_acquire(&st->lock);
  if (st->seals & F_SEAL_SEAL) {
    spinlock_release(&st->lock);
    return -1; // -EPERM
  }
  st->seals |= seals;
  spinlock_release(&st->lock);
  return 0;
}

int linux_helper_memfd_get_seals(int fd) {
  memfd_state_t *st = memfd_from_fd(fd);
  if (!st) return -22; // -EINVAL
  return (int)st->seals;
}
