#include "vfs.h"
#include "fs.h"
#include "page_cache.h"
#include "../kernel/heap.h"
#include "../kernel/spinlock.h"
#include "../kernel/string.h"
#include "../kernel/task.h"

extern void print_serial(const char *);

vfs_dentry_t *vfs_root = 0;
static vfs_files_t boot_files = {
  .fd = {0},
  .fd_flags = {0},
  .refcount = 1,
  .lock = {{0}, 0},
};
static spinlock_irq_t vfs_cache_lock = {{0}, 0};

static void vfs_dentry_put(vfs_dentry_t *d) {
  if (!d) return;
  if (d->inode) {
    uint32_t r = __atomic_load_n(&d->inode->refcount, __ATOMIC_RELAXED);
    while (r > 0 &&
           !__atomic_compare_exchange_n(&d->inode->refcount, &r, r - 1, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
    }
  }
  kfree(d);
}

static vfs_dentry_t *vfs_clone_dentry(vfs_dentry_t *src) {
  if (!src) return 0;
  vfs_dentry_t *c = (vfs_dentry_t *)kmalloc(sizeof(vfs_dentry_t));
  if (!c) return 0;
  memcpy(c, src, sizeof(vfs_dentry_t));
  c->refcount = 1;
  if (c->inode) c->inode->refcount++;
  return c;
}

// ======================== CACHING LAYER (Sprint 4) ========================
#define DCACHE_SIZE 128
typedef struct {
  char name[128];
  uint32_t parent_inode_no;
  vfs_dentry_t *dentry;
  uint32_t valid;
  uint32_t last_used;
} dcache_entry_t;

static dcache_entry_t dcache[DCACHE_SIZE];
static uint32_t dcache_clock = 0;

void dcache_add(vfs_dentry_t *parent, vfs_dentry_t *dentry) {
  if (!parent || !parent->inode || !dentry) return;
  spinlock_irq_acquire(&vfs_cache_lock);
  uint32_t p_ino = parent->inode->inode_no;
  dcache_clock++;
  for (int i = 0; i < DCACHE_SIZE; i++) {
    if (dcache[i].valid && dcache[i].parent_inode_no == p_ino && strcmp(dcache[i].name, dentry->name) == 0) {
      dcache[i].last_used = dcache_clock;
      spinlock_irq_release(&vfs_cache_lock);
      return;
    }
  }
  int lru = 0;
  uint32_t oldest = 0xFFFFFFFF;
  for (int i = 0; i < DCACHE_SIZE; i++) {
    if (!dcache[i].valid) { lru = i; break; }
    if (dcache[i].last_used < oldest) { oldest = dcache[i].last_used; lru = i; }
  }
  // Keep an original copy in cache to prevent caller from freeing it
  vfs_dentry_t *cached_dentry = vfs_clone_dentry(dentry);
  if (!cached_dentry) {
    spinlock_irq_release(&vfs_cache_lock);
    return;
  }
  if (dcache[lru].valid && dcache[lru].dentry) {
    vfs_dentry_put(dcache[lru].dentry);
    dcache[lru].dentry = 0;
  }
  strncpy(dcache[lru].name, dentry->name, 127);
  dcache[lru].name[127] = 0;
  dcache[lru].parent_inode_no = p_ino;
  dcache[lru].dentry = cached_dentry;
  dcache[lru].valid = 1;
  dcache[lru].last_used = dcache_clock;
  spinlock_irq_release(&vfs_cache_lock);
}

vfs_dentry_t *dcache_lookup(vfs_dentry_t *parent, const char *name) {
  if (!parent || !parent->inode || !name) return 0;
  spinlock_irq_acquire(&vfs_cache_lock);
  uint32_t p_ino = parent->inode->inode_no;
  dcache_clock++;
  for (int i = 0; i < DCACHE_SIZE; i++) {
    if (dcache[i].valid && dcache[i].parent_inode_no == p_ino && strcmp(dcache[i].name, name) == 0) {
      dcache[i].last_used = dcache_clock;
      // Clone dentry for caller to own (since vfs_resolve_path frees intermediate nodes)
      vfs_dentry_t *ref = vfs_clone_dentry(dcache[i].dentry);
      spinlock_irq_release(&vfs_cache_lock);
      return ref;
    }
  }
  spinlock_irq_release(&vfs_cache_lock);
  return 0;
}

void dcache_clear(void) {
  spinlock_irq_acquire(&vfs_cache_lock);
  for (int i = 0; i < DCACHE_SIZE; i++) {
    if (dcache[i].valid) {
      if (dcache[i].dentry) {
        vfs_dentry_put(dcache[i].dentry);
        dcache[i].dentry = 0;
      }
      dcache[i].valid = 0;
    }
  }
  spinlock_irq_release(&vfs_cache_lock);
}

#define ICACHE_SIZE 128
typedef struct {
  void *i_ops;
  uint32_t inode_no;
  vfs_inode_t *inode;
  uint32_t valid;
  uint32_t last_used;
} icache_entry_t;

static icache_entry_t icache[ICACHE_SIZE];
static uint32_t icache_clock = 0;

void icache_add(void *i_ops, vfs_inode_t *inode) {
  if (!i_ops || !inode) return;
  spinlock_irq_acquire(&vfs_cache_lock);
  icache_clock++;
  for (int i = 0; i < ICACHE_SIZE; i++) {
    if (icache[i].valid && icache[i].i_ops == i_ops && icache[i].inode_no == inode->inode_no) {
      icache[i].inode = inode;
      icache[i].last_used = icache_clock;
      spinlock_irq_release(&vfs_cache_lock);
      return;
    }
  }
  int lru = 0;
  uint32_t oldest = 0xFFFFFFFF;
  for (int i = 0; i < ICACHE_SIZE; i++) {
    if (!icache[i].valid) { lru = i; break; }
    if (icache[i].last_used < oldest) { oldest = icache[i].last_used; lru = i; }
  }
  icache[lru].i_ops = i_ops;
  icache[lru].inode_no = inode->inode_no;
  icache[lru].inode = inode;
  icache[lru].valid = 1;
  icache[lru].last_used = icache_clock;
  spinlock_irq_release(&vfs_cache_lock);
}

vfs_inode_t *icache_lookup(void *i_ops, uint32_t inode_no) {
  spinlock_irq_acquire(&vfs_cache_lock);
  icache_clock++;
  for (int i = 0; i < ICACHE_SIZE; i++) {
    if (icache[i].valid && icache[i].i_ops == i_ops && icache[i].inode_no == inode_no) {
      icache[i].last_used = icache_clock;
      vfs_inode_t *res = icache[i].inode;
      spinlock_irq_release(&vfs_cache_lock);
      return res;
    }
  }
  spinlock_irq_release(&vfs_cache_lock);
  return 0;
}

// Update a cached inode's size after a successful write so the next open/read
// sees the new file length instead of the stale pre-write size. The dcache
// dentry references the same inode struct, so this one in-place update
// refreshes both caches. No-op when the inode is not cached.
void icache_update_inode(void *i_ops, uint32_t old_inode_no, uint32_t new_inode_no, uint32_t new_size) {
  spinlock_irq_acquire(&vfs_cache_lock);
  for (int i = 0; i < ICACHE_SIZE; i++) {
    if (icache[i].valid && icache[i].i_ops == i_ops &&
        icache[i].inode_no == old_inode_no && icache[i].inode) {
      icache[i].inode->size = new_size;
      icache[i].inode->inode_no = new_inode_no;
      icache[i].inode_no = new_inode_no;
      icache[i].last_used = icache_clock;
      spinlock_irq_release(&vfs_cache_lock);
      return;
    }
  }
  spinlock_irq_release(&vfs_cache_lock);
}

void vfs_handle_get(file_handle_t *fh) {
  if (fh) {
    __atomic_fetch_add(&fh->f_refcount, 1, __ATOMIC_RELAXED);
  }
}

void vfs_handle_put(file_handle_t *fh) {
  if (!fh) return;
  uint32_t prev = __atomic_fetch_sub(&fh->f_refcount, 1, __ATOMIC_ACQ_REL);
  if (prev == 1) {
    if (fh->dentry && fh->dentry->inode && fh->dentry->inode->f_ops &&
        fh->dentry->inode->f_ops->close) {
      fh->dentry->inode->f_ops->close(fh->dentry->inode, fh);
    }
    if (fh->dentry) {
      vfs_dentry_put(fh->dentry);
    }
    kfree(fh);
  }
}

vfs_files_t *vfs_files_alloc(void) {
  vfs_files_t *f = (vfs_files_t *)kmalloc(sizeof(vfs_files_t));
  if (!f) return 0;
  memset(f, 0, sizeof(vfs_files_t));
  f->refcount = 1;
  spinlock_irq_init(&f->lock);
  return f;
}

vfs_files_t *vfs_files_retain(vfs_files_t *files) {
  if (!files) return vfs_files_alloc();
  if (files == &boot_files) return vfs_files_dup(files);
  __atomic_fetch_add(&files->refcount, 1, __ATOMIC_RELAXED);
  return files;
}

vfs_files_t *vfs_files_dup(vfs_files_t *src) {
  vfs_files_t *dst = vfs_files_alloc();
  if (!dst) return 0;
  if (!src) return dst;

  spinlock_irq_acquire(&src->lock);
  for (int i = 0; i < MAX_FD; i++) {
    if (src->fd[i]) {
      vfs_handle_get(src->fd[i]);
      dst->fd[i] = src->fd[i];
      dst->fd_flags[i] = src->fd_flags[i];
    }
  }
  spinlock_irq_release(&src->lock);
  return dst;
}

void vfs_files_put(vfs_files_t *files) {
  if (!files || files == &boot_files) return;
  if (__atomic_fetch_sub(&files->refcount, 1, __ATOMIC_ACQ_REL) == 1) {
    for (int i = 0; i < MAX_FD; i++) {
      if (files->fd[i]) {
        file_handle_t *fh = files->fd[i];
        files->fd[i] = 0;
        files->fd_flags[i] = 0;
        vfs_handle_put(fh);
      }
    }
    kfree(files);
  }
}

vfs_files_t *get_current_files(void) {
  task_t *curr_task = get_current_task();
  if (!curr_task) {
    return &boot_files;
  }
  if (!curr_task->files_tab) {
    vfs_files_t *f = vfs_files_alloc();
    if (!f) return &boot_files;
    curr_task->files_tab = f;
  }
  return curr_task->files_tab;
}

file_handle_t **get_current_fd_table(void) {
  return get_current_files()->fd;
}

static file_handle_t *vfs_fget(vfs_files_t *files, int fd) {
  if (!files || fd < 0 || fd >= MAX_FD) return 0;
  spinlock_irq_acquire(&files->lock);
  file_handle_t *fh = files->fd[fd];
  if (fh) vfs_handle_get(fh);
  spinlock_irq_release(&files->lock);
  return fh;
}

// Mount struct is defined in vfs.h
vfs_mount_t *mount_list = 0;

uint32_t vfs_get_time(void) {
  extern uint32_t get_timer_ticks(void);
  return get_timer_ticks() / 250; // 250Hz PIT -> seconds
}

void vfs_mount(const char *path, vfs_dentry_t *root) {
  if (!path || !root) return;
  size_t plen = strlen(path);
  if (plen == 0 || plen >= 64) return;
  vfs_mount_t *m = (vfs_mount_t *)kmalloc(sizeof(vfs_mount_t));
  if (!m) return;
  strncpy(m->path, path, 63);
  m->path[63] = 0;
  m->fstype[0] = 0; // Will be set by caller if needed
  m->root = root;
  spinlock_irq_acquire(&vfs_cache_lock);
  m->next = mount_list;
  mount_list = m;
  spinlock_irq_release(&vfs_cache_lock);
}

int vfs_get_mount_count(void) {
  int count = 0;
  spinlock_irq_acquire(&vfs_cache_lock);
  vfs_mount_t *m = mount_list;
  while (m) { count++; m = m->next; }
  spinlock_irq_release(&vfs_cache_lock);
  return count;
}

// Normalize path into `out` (always starts with '/', collapses '//' and '/./',
// resolves '/..' clamped at '/', strips trailing '/').
// Returns 0 on success, -1 if path is NULL or exceeds `out_cap - 1`.
static int vfs_normalize_path(const char *in, char *out, int out_cap) {
  if (!in || !out || out_cap < 2) return -1;
  int raw_len = 0;
  while (in[raw_len]) {
    if (raw_len >= out_cap - 1) return -1; // Reject overlong path cleanly
    raw_len++;
  }

  out[0] = '/';
  int out_len = 1;
  int i = 0;

  while (in[i]) {
    while (in[i] == '/') i++;
    if (!in[i]) break;

    int comp_start = i;
    while (in[i] && in[i] != '/') i++;
    int comp_len = i - comp_start;

    if (comp_len == 1 && in[comp_start] == '.') {
      continue;
    }
    if (comp_len == 2 && in[comp_start] == '.' && in[comp_start + 1] == '.') {
      if (out_len > 1) {
        while (out_len > 1 && out[out_len - 1] != '/') out_len--;
        if (out_len > 1 && out[out_len - 1] == '/') out_len--;
      }
      continue;
    }

    if (out_len > 1) {
      if (out_len + 1 >= out_cap) return -1;
      out[out_len++] = '/';
    }
    if (out_len + comp_len >= out_cap) return -1;
    memcpy(out + out_len, in + comp_start, (size_t)comp_len);
    out_len += comp_len;
  }

  out[out_len] = 0;
  return 0;
}

// Resolve parent directory and extract basename from path
// Returns parent dentry (caller must free), puts basename into basename_out
vfs_dentry_t *vfs_resolve_parent(const char *path, char *basename_out, int basename_maxlen) {
  if (!path || !basename_out || basename_maxlen < 2) return 0;

  char norm[256];
  if (vfs_normalize_path(path, norm, sizeof(norm)) != 0) return 0;
  if (strcmp(norm, "/") == 0) return 0; // Root has no basename/parent to mutate

  // Find last slash in normalized path (guaranteed >= 0 because norm[0] == '/')
  int last_slash = 0;
  for (int i = 0; norm[i]; i++) {
    if (norm[i] == '/') last_slash = i;
  }

  // Extract basename
  strncpy(basename_out, norm + last_slash + 1, (size_t)(basename_maxlen - 1));
  basename_out[basename_maxlen - 1] = 0;
  if (basename_out[0] == 0) return 0;

  // Extract parent path
  char parent_path[256];
  if (last_slash == 0) {
    parent_path[0] = '/';
    parent_path[1] = 0;
  } else {
    memcpy(parent_path, norm, (size_t)last_slash);
    parent_path[last_slash] = 0;
  }

  return vfs_resolve_path(parent_path);
}

extern void devfs_init(void);
extern void procfs_init(void);

static vfs_dentry_t *default_root_lookup(vfs_inode_t *dir, const char *name) {
  (void)dir;
  extern int strcasecmp(const char *, const char *);
  spinlock_irq_acquire(&vfs_cache_lock);
  vfs_mount_t *m = mount_list;
  while (m) {
    if (m->path[0] == '/' && (strcmp(m->path + 1, name) == 0 || strcasecmp(m->path + 1, name) == 0)) {
      vfs_dentry_t *clone = vfs_clone_dentry(m->root);
      spinlock_irq_release(&vfs_cache_lock);
      return clone;
    }
    m = m->next;
  }
  spinlock_irq_release(&vfs_cache_lock);
  return 0;
}

static inode_operations_t default_root_iops = {
  default_root_lookup,
  0, 0, 0, 0, 0, 0
};

void vfs_init() {
  memset(&boot_files, 0, sizeof(boot_files));
  boot_files.refcount = 1;
  spinlock_irq_init(&boot_files.lock);

  if (!vfs_root) {
    vfs_inode_t *root_inode = (vfs_inode_t *)kmalloc(sizeof(vfs_inode_t));
    memset(root_inode, 0, sizeof(vfs_inode_t));
    root_inode->mode = VFS_DIRECTORY | 0755;
    root_inode->i_ops = &default_root_iops;

    vfs_root = (vfs_dentry_t *)kmalloc(sizeof(vfs_dentry_t));
    memset(vfs_root, 0, sizeof(vfs_dentry_t));
    strcpy(vfs_root->name, "/");
    vfs_root->flags = VFS_DIRECTORY;
    vfs_root->inode = root_inode;
    vfs_root->refcount = 1;
  }

  devfs_init();
  procfs_init();
  print_serial("VFS INITIALIZED\n");
}

#define VFS_MAX_SYMLINK_DEPTH 8

static vfs_dentry_t *vfs_resolve_path_depth(const char *path, int follow_last, int depth) {
  if (!path || depth >= VFS_MAX_SYMLINK_DEPTH)
    return 0;

  char path_copy[256];
  if (vfs_normalize_path(path, path_copy, sizeof(path_copy)) != 0)
    return 0;

  if (strcmp(path_copy, "/") == 0) {
    return vfs_clone_dentry(vfs_root);
  }

  // Check mount points under lock
  vfs_dentry_t *current = 0;
  char *remaining_path = path_copy;
  int longest_match = 0;
  vfs_dentry_t *mount_root_ref = 0;

  spinlock_irq_acquire(&vfs_cache_lock);
  vfs_mount_t *m = mount_list;
  while (m) {
    int mlen = strlen(m->path);
    if (strncmp(path_copy, m->path, (size_t)mlen) == 0) {
      if (mlen == 1 && m->path[0] == '/') {
        if (mlen > longest_match) {
          longest_match = mlen;
          mount_root_ref = m->root;
        }
      } else if (path_copy[mlen] == '/' || path_copy[mlen] == 0) {
        if (mlen > longest_match) {
          longest_match = mlen;
          mount_root_ref = m->root;
        }
      }
    }
    m = m->next;
  }
  if (mount_root_ref) {
    current = vfs_clone_dentry(mount_root_ref);
  }
  spinlock_irq_release(&vfs_cache_lock);

  if (mount_root_ref) {
    if (!current) return 0;
    remaining_path = path_copy + longest_match;
    if (remaining_path[0] == '/')
      remaining_path++;
  } else {
    current = vfs_clone_dentry(vfs_root);
    if (!current) return 0;
  }

  if (remaining_path[0] == 0) {
    return current;
  }

  char *saveptr = remaining_path;
  char *token = 0;

  while (*saveptr == '/') saveptr++;
  if (*saveptr) {
    token = saveptr;
    while (*saveptr && *saveptr != '/') saveptr++;
    if (*saveptr == '/') {
      *saveptr = 0;
      saveptr++;
    }
  }

  while (token && *token) {
    if (!current->inode || !current->inode->i_ops || !current->inode->i_ops->lookup) {
      vfs_dentry_put(current);
      return 0;
    }

    vfs_dentry_t *next = dcache_lookup(current, token);
    if (!next) {
      next = current->inode->i_ops->lookup(current->inode, token);
      if (next) {
        dcache_add(current, next);
      }
    }

    vfs_dentry_put(current);

    if (!next)
      return 0;

    current = next;

    while (*saveptr == '/') saveptr++;
    int has_more = (*saveptr != 0);

    // Follow symlinks with monotonic global depth bound to prevent loop stack overflow
    if (current->inode && (current->inode->mode & VFS_SYMLINK) &&
        current->inode->symlink_target && (has_more || follow_last)) {
      vfs_dentry_t *resolved = vfs_resolve_path_depth(current->inode->symlink_target, 1, depth + 1);
      vfs_dentry_put(current);
      if (!resolved) return 0;
      current = resolved;
    }

    if (!has_more) {
      token = 0;
    } else {
      token = saveptr;
      while (*saveptr && *saveptr != '/') saveptr++;
      if (*saveptr == '/') {
        *saveptr = 0;
        saveptr++;
      }
    }
  }

  return current;
}

vfs_dentry_t *vfs_resolve_path(const char *path) {
  return vfs_resolve_path_depth(path, 1, 0);
}

int inode_permission(vfs_inode_t *inode, int mask) {
  if (!inode) return 0;
  task_t *curr_task = get_current_task();
  uint32_t current_uid = curr_task ? curr_task->uid : 0;
  
  // Root bypasses all permissions
  if (current_uid == 0) return 1;
  
  int mode = inode->mode & 0777;
  
  if (inode->uid == current_uid) {
    mode >>= 6;
  } else if (inode->gid == (curr_task ? curr_task->gid : 0)) {
    mode >>= 3;
  }
  
  if ((mode & mask) == mask) return 1;
  return 0; // Permission denied
}

int vfs_open_node(vfs_dentry_t *dentry, int flags) {
  if (!dentry || !dentry->inode)
    return -1;

  // Permission check: flags O_RDONLY=0, O_WRONLY=1, O_RDWR=2
  int acc = flags & O_ACCMODE;
  int req_mask = 4; // default to read
  if (acc == O_WRONLY) req_mask = 2; // write
  else if (acc == O_RDWR) req_mask = 6; // read+write
  
  if (!inode_permission(dentry->inode, req_mask)) {
      extern void print_serial(const char*);
      print_serial("VFS: Permission denied\n");
      return -1;
  }

  // Reject O_TRUNC / write access on directories
  int is_dir = (S_ISDIR(dentry->inode->mode) || (dentry->inode->mode & VFS_DIRECTORY)) ? 1 : 0;
  if (is_dir && (acc == O_WRONLY || acc == O_RDWR || (flags & O_TRUNC))) {
    return -1;
  }

  // Truncate if requested and open for writing
  if ((flags & O_TRUNC) && (acc == O_WRONLY || acc == O_RDWR)) {
    extern file_operations_t fat_file_ops;
    extern file_operations_t ramfs_file_ops;
    extern void fat_truncate_inode(vfs_inode_t *inode, const char *name);
    if (dentry->inode->f_ops == &fat_file_ops) {
      fat_truncate_inode(dentry->inode, dentry->name);
    } else if (dentry->inode->f_ops == &ramfs_file_ops) {
      dentry->inode->size = 0;
      extern file_entry_t ramfs_files[];
      extern int ramfs_count;
      if (dentry->inode->impl < (uint32_t)ramfs_count) {
        ramfs_files[dentry->inode->impl].size = 0;
      }
    } else {
      dentry->inode->size = 0;
    }
  }

  file_handle_t *handle = (file_handle_t *)kmalloc(sizeof(file_handle_t));
  if (!handle) return -1;

  handle->dentry = dentry;
  handle->offset = (flags & O_APPEND) ? (dentry->inode ? dentry->inode->size : 0) : 0;
  handle->flags = flags;
  handle->f_refcount = 1;

  if (dentry->inode->f_ops && dentry->inode->f_ops->open) {
    if (dentry->inode->f_ops->open(dentry->inode, handle) < 0) {
      kfree(handle);
      return -1;
    }
  }

  vfs_files_t *files = get_current_files();
  spinlock_irq_acquire(&files->lock);
  for (int i = 0; i < MAX_FD; i++) {
    if (files->fd[i] == 0) {
      files->fd[i] = handle;
      files->fd_flags[i] = (flags & O_CLOEXEC) ? 1 : 0;
      spinlock_irq_release(&files->lock);
      return i;
    }
  }
  spinlock_irq_release(&files->lock);

  if (dentry->inode->f_ops && dentry->inode->f_ops->close) {
    dentry->inode->f_ops->close(dentry->inode, handle);
  }
  kfree(handle);
  return -1;
}

int vfs_open(const char *path, int flags) {
  vfs_dentry_t *node = vfs_resolve_path(path);
  if (node && (flags & O_CREAT) && (flags & O_EXCL)) {
    vfs_dentry_put(node);
    return -1;
  }
  if (!node && (flags & O_CREAT)) {
    if (vfs_create_file(path, 0666) == 0) {
      node = vfs_resolve_path(path);
    }
  }
  if (!node)
    return -1;

  int fd = vfs_open_node(node, flags);
  if (fd < 0) {
    vfs_dentry_put(node);
  }
  return fd;
}

int vfs_read(int fd, uint8_t *buffer, uint32_t size) {
  if (!buffer && size > 0)
    return -1;
  vfs_files_t *files = get_current_files();
  file_handle_t *h = vfs_fget(files, fd);
  if (!h)
    return -1;
  if ((h->flags & O_ACCMODE) == O_WRONLY) {
    vfs_handle_put(h);
    return -1;
  }
  vfs_dentry_t *dentry = h->dentry;
  if (!dentry || !dentry->inode || !dentry->inode->f_ops || !dentry->inode->f_ops->read) {
    vfs_handle_put(h);
    return -1;
  }

  int bytes;
  extern file_operations_t memfd_file_ops;
  extern file_operations_t procfs_file_ops;
  if (S_ISREG(dentry->inode->mode) && dentry->inode->f_ops != &memfd_file_ops &&
      dentry->inode->f_ops != &procfs_file_ops) {
    bytes = page_cache_read(dentry->inode, h, h->offset, size, buffer);
  } else {
    bytes = dentry->inode->f_ops->read(dentry->inode, h, h->offset, size, buffer);
  }
  if (bytes > 0) {
    h->offset += (uint64_t)bytes;
  }
  vfs_handle_put(h);
  return bytes;
}

int vfs_pread(int fd, uint8_t *buffer, uint32_t size, uint32_t offset) {
  if (!buffer && size > 0)
    return -1;
  vfs_files_t *files = get_current_files();
  file_handle_t *h = vfs_fget(files, fd);
  if (!h)
    return -1;
  if ((h->flags & O_ACCMODE) == O_WRONLY) {
    vfs_handle_put(h);
    return -1;
  }
  vfs_dentry_t *dentry = h->dentry;
  if (!dentry || !dentry->inode || !dentry->inode->f_ops || !dentry->inode->f_ops->read) {
    vfs_handle_put(h);
    return -1;
  }

  int bytes;
  extern file_operations_t memfd_file_ops;
  extern file_operations_t procfs_file_ops;
  if (S_ISREG(dentry->inode->mode) && dentry->inode->f_ops != &memfd_file_ops &&
      dentry->inode->f_ops != &procfs_file_ops) {
    bytes = page_cache_read(dentry->inode, h, offset, size, buffer);
  } else {
    bytes = dentry->inode->f_ops->read(dentry->inode, h, offset, size, buffer);
  }
  vfs_handle_put(h);
  return bytes;
}

int vfs_write(int fd, const uint8_t *buffer, uint32_t size) {
  if (!buffer && size > 0)
    return -1;
  vfs_files_t *files = get_current_files();
  file_handle_t *h = vfs_fget(files, fd);
  if (!h)
    return -1;

  if ((fd == 1 || fd == 2) && (!h->dentry || !h->dentry->inode || !h->dentry->inode->f_ops || !h->dentry->inode->f_ops->write)) {
    extern void shell_print_wrapper(int x, int y, const char *str, uint32_t color);
    extern void print_serial(const char *str);
    char temp[128];
    uint32_t offset = 0;
    while (offset < size) {
      uint32_t chunk = size - offset;
      if (chunk > 127) chunk = 127;
      for (uint32_t i = 0; i < chunk; i++) {
        temp[i] = buffer[offset + i];
      }
      temp[chunk] = 0;
      shell_print_wrapper(0, -1, temp, (fd == 2) ? 0xFF0000 : 0xFFFFFF);
      print_serial(temp);
      offset += chunk;
    }
    vfs_handle_put(h);
    return size;
  }

  int acc = h->flags & O_ACCMODE;
  if (acc != O_WRONLY && acc != O_RDWR) {
    vfs_handle_put(h);
    return -1;
  }
  vfs_dentry_t *dentry = h->dentry;
  if (!dentry || !dentry->inode || !dentry->inode->f_ops || !dentry->inode->f_ops->write) {
    vfs_handle_put(h);
    return -1;
  }

  if ((h->flags & O_APPEND) &&
      ((dentry->inode->mode & VFS_FILE) || S_ISREG(dentry->inode->mode))) {
    h->offset = dentry->inode->size;
  }

  int bytes;
  extern file_operations_t memfd_file_ops;
  extern file_operations_t procfs_file_ops;
  if (S_ISREG(dentry->inode->mode) && dentry->inode->f_ops != &memfd_file_ops &&
      dentry->inode->f_ops != &procfs_file_ops) {
    bytes = page_cache_write(dentry->inode, h, h->offset, size, buffer);
  } else {
    bytes = dentry->inode->f_ops->write(dentry->inode, h, h->offset, size, buffer);
  }
  if (bytes > 0) {
    h->offset += (uint64_t)bytes;
  }
  vfs_handle_put(h);
  return bytes;
}

void vfs_close(int fd) {
  vfs_files_t *files = get_current_files();
  if (!files || fd < 0 || fd >= MAX_FD)
    return;

  spinlock_irq_acquire(&files->lock);
  file_handle_t *handle = files->fd[fd];
  files->fd[fd] = 0;
  files->fd_flags[fd] = 0;
  spinlock_irq_release(&files->lock);

  vfs_handle_put(handle);
}

uint64_t vfs_lseek(int fd, uint64_t offset, int whence) {
  vfs_files_t *files = get_current_files();
  file_handle_t *h = vfs_fget(files, fd);
  if (!h)
    return (uint64_t)-1;

  int64_t soff = (int64_t)offset;
  int64_t new_off = 0;
  if (whence == SEEK_SET) {
    new_off = soff;
  } else if (whence == SEEK_CUR) {
    new_off = (int64_t)h->offset + soff;
  } else if (whence == SEEK_END) {
    if (!h->dentry || !h->dentry->inode) {
      vfs_handle_put(h);
      return (uint64_t)-1;
    }
    new_off = (int64_t)h->dentry->inode->size + soff;
  } else {
    vfs_handle_put(h);
    return (uint64_t)-1;
  }

  if (new_off < 0) {
    vfs_handle_put(h);
    return (uint64_t)-1;
  }

  h->offset = (uint64_t)new_off;
  uint64_t res = h->offset;
  vfs_handle_put(h);
  return res;
}

vfs_dentry_t *vfs_readdir(int fd, uint32_t index) {
  vfs_files_t *files = get_current_files();
  file_handle_t *h = vfs_fget(files, fd);
  if (!h)
    return 0;
  vfs_dentry_t *dentry = h->dentry;
  vfs_dentry_t *res = 0;
  if (dentry && dentry->inode && dentry->inode->f_ops && dentry->inode->f_ops->readdir) {
    res = dentry->inode->f_ops->readdir(dentry->inode, index);
  }
  vfs_handle_put(h);
  return res;
}

void vfs_init_task_fds(vfs_files_t *files) {
  if (!files) return;
  for (int i = 0; i < 3; i++) {
    spinlock_irq_acquire(&files->lock);
    int need = (files->fd[i] == NULL);
    spinlock_irq_release(&files->lock);
    if (need) {
      file_handle_t *handle = (file_handle_t *)kmalloc(sizeof(file_handle_t));
      if (handle) {
        memset(handle, 0, sizeof(file_handle_t));
        handle->f_refcount = 1;
        handle->flags = (i == 0) ? O_RDONLY : O_WRONLY; // stdin=RO, stdout/stderr=WO
        spinlock_irq_acquire(&files->lock);
        if (files->fd[i] == NULL) {
          files->fd[i] = handle;
          handle = 0;
        }
        spinlock_irq_release(&files->lock);
        if (handle) kfree(handle);
      }
    }
  }
}

int vfs_files_unshare(void) {
  task_t *cur = get_current_task();
  if (!cur || !cur->files_tab) return 0;
  if (__atomic_load_n(&cur->files_tab->refcount, __ATOMIC_ACQUIRE) <= 1) {
    return 0;
  }
  vfs_files_t *old = cur->files_tab;
  vfs_files_t *dup = vfs_files_dup(old);
  if (!dup) return -12; // -ENOMEM
  cur->files_tab = dup;
  vfs_files_put(old);
  return 0;
}

void vfs_files_close_cloexec(void) {
  vfs_files_t *files = get_current_files();
  file_handle_t *to_close[MAX_FD];
  int close_cnt = 0;

  spinlock_irq_acquire(&files->lock);
  for (int i = 0; i < MAX_FD; i++) {
    if (files->fd[i] && (files->fd_flags[i] & 1)) {
      to_close[close_cnt++] = files->fd[i];
      files->fd[i] = 0;
      files->fd_flags[i] = 0;
    }
  }
  spinlock_irq_release(&files->lock);

  for (int k = 0; k < close_cnt; k++) {
    vfs_handle_put(to_close[k]);
  }
}

int vfs_close_range(uint32_t first, uint32_t last, uint32_t flags) {
  // CLOSE_RANGE_UNSHARE = 2, CLOSE_RANGE_CLOEXEC = 4
  if ((flags & ~(2U | 4U)) != 0 || first > last) {
    return -22; // -EINVAL
  }
  if (flags & 2U) {
    int err = vfs_files_unshare();
    if (err < 0) return err;
  }
  if (first >= MAX_FD) {
    return 0;
  }
  uint32_t end = (last >= MAX_FD) ? (MAX_FD - 1) : last;
  vfs_files_t *files = get_current_files();

  if (flags & 4U) { // CLOSE_RANGE_CLOEXEC
    spinlock_irq_acquire(&files->lock);
    for (uint32_t i = first; i <= end; i++) {
      if (files->fd[i]) {
        files->fd_flags[i] = 1;
      }
    }
    spinlock_irq_release(&files->lock);
    return 0;
  }

  file_handle_t *to_close[MAX_FD];
  int close_cnt = 0;
  spinlock_irq_acquire(&files->lock);
  for (uint32_t i = first; i <= end; i++) {
    if (files->fd[i]) {
      to_close[close_cnt++] = files->fd[i];
      files->fd[i] = 0;
      files->fd_flags[i] = 0;
    }
  }
  spinlock_irq_release(&files->lock);

  for (int k = 0; k < close_cnt; k++) {
    vfs_handle_put(to_close[k]);
  }
  return 0;
}

int vfs_dup2_flags(int oldfd, int newfd, int cloexec) {
  vfs_files_t *files = get_current_files();
  if (!files || oldfd < 0 || oldfd >= MAX_FD || newfd < 0 || newfd >= MAX_FD)
    return -9; // -EBADF

  spinlock_irq_acquire(&files->lock);
  if (!files->fd[oldfd]) {
    spinlock_irq_release(&files->lock);
    return -9; // -EBADF
  }
  if (oldfd == newfd) {
    spinlock_irq_release(&files->lock);
    return newfd;
  }

  file_handle_t *h = files->fd[oldfd];
  vfs_handle_get(h);
  file_handle_t *tofree = files->fd[newfd];
  files->fd[newfd] = h;
  files->fd_flags[newfd] = cloexec ? 1 : 0;
  spinlock_irq_release(&files->lock);

  vfs_handle_put(tofree);
  return newfd;
}

int vfs_dup2(int oldfd, int newfd) {
  return vfs_dup2_flags(oldfd, newfd, 0);
}

int vfs_dup_min(int oldfd, int min_fd, int cloexec) {
  vfs_files_t *files = get_current_files();
  if (!files || oldfd < 0 || oldfd >= MAX_FD) return -9; // -EBADF
  if (min_fd < 0 || min_fd >= MAX_FD) return -22; // -EINVAL

  spinlock_irq_acquire(&files->lock);
  if (!files->fd[oldfd]) {
    spinlock_irq_release(&files->lock);
    return -9; // -EBADF
  }
  for (int i = min_fd; i < MAX_FD; i++) {
    if (files->fd[i] == 0) {
      file_handle_t *h = files->fd[oldfd];
      vfs_handle_get(h);
      files->fd[i] = h;
      files->fd_flags[i] = cloexec ? 1 : 0;
      spinlock_irq_release(&files->lock);
      return i;
    }
  }
  spinlock_irq_release(&files->lock);
  return -24; // -EMFILE
}

int vfs_get_fd_flags(int fd) {
  vfs_files_t *files = get_current_files();
  if (!files || fd < 0 || fd >= MAX_FD) return -9; // -EBADF
  spinlock_irq_acquire(&files->lock);
  if (!files->fd[fd]) {
    spinlock_irq_release(&files->lock);
    return -9; // -EBADF
  }
  int flags = files->fd_flags[fd] & 1;
  spinlock_irq_release(&files->lock);
  return flags;
}

int vfs_set_fd_flags(int fd, int flags) {
  vfs_files_t *files = get_current_files();
  if (!files || fd < 0 || fd >= MAX_FD) return -9; // -EBADF
  spinlock_irq_acquire(&files->lock);
  if (!files->fd[fd]) {
    spinlock_irq_release(&files->lock);
    return -9; // -EBADF
  }
  files->fd_flags[fd] = (flags & 1);
  spinlock_irq_release(&files->lock);
  return 0;
}

int vfs_get_file_flags(int fd) {
  vfs_files_t *files = get_current_files();
  if (!files || fd < 0 || fd >= MAX_FD) return -9; // -EBADF
  spinlock_irq_acquire(&files->lock);
  if (!files->fd[fd]) {
    spinlock_irq_release(&files->lock);
    return -9; // -EBADF
  }
  int flags = (int)files->fd[fd]->flags;
  spinlock_irq_release(&files->lock);
  return flags;
}

int vfs_set_file_flags(int fd, int flags) {
  vfs_files_t *files = get_current_files();
  if (!files || fd < 0 || fd >= MAX_FD) return -9; // -EBADF
  spinlock_irq_acquire(&files->lock);
  if (!files->fd[fd]) {
    spinlock_irq_release(&files->lock);
    return -9; // -EBADF
  }
  const uint32_t settable = (uint32_t)(O_APPEND | 0x800);
  files->fd[fd]->flags = (files->fd[fd]->flags & ~settable) | ((uint32_t)flags & settable);
  spinlock_irq_release(&files->lock);
  return 0;
}

int vfs_stat(const char *path, vfs_stat_t *st) {
  if (!path || !st) return -1;
  vfs_dentry_t *node = vfs_resolve_path(path);
  if (!node) return -1;
  
  memset(st, 0, sizeof(vfs_stat_t));
  
  // Try FS-specific stat first
  if (node->inode && node->inode->i_ops && node->inode->i_ops->stat) {
    int ret = node->inode->i_ops->stat(node->inode, st);
    vfs_dentry_put(node);
    return ret;
  }
  
  // Fill from inode
  if (node->inode) {
    st->st_ino = node->inode->inode_no;
    st->st_mode = node->inode->mode;
    st->st_nlink = node->inode->nlink > 0 ? node->inode->nlink : 1;
    st->st_uid = node->inode->uid;
    st->st_gid = node->inode->gid;
    st->st_size = node->inode->size;
    st->st_blksize = 512;
    st->st_blocks = (node->inode->size + 511) / 512;
    st->st_atime = node->inode->atime;
    st->st_mtime = node->inode->mtime;
    st->st_ctime = node->inode->ctime;
    // Legacy compat
    st->size = node->inode->size;
    st->flags = node->inode->mode;
  }
  
  vfs_dentry_put(node);
  return 0;
}

int vfs_fstat(int fd, vfs_stat_t *st) {
  if (!st) return -1;
  vfs_files_t *files = get_current_files();
  file_handle_t *h = vfs_fget(files, fd);
  if (!h) return -1;
  vfs_dentry_t *dentry = h->dentry;
  if (!dentry || !dentry->inode) {
    vfs_handle_put(h);
    return -1;
  }
  
  memset(st, 0, sizeof(vfs_stat_t));
  vfs_inode_t *inode = dentry->inode;
  st->st_ino = inode->inode_no;
  st->st_mode = inode->mode;
  st->st_nlink = inode->nlink > 0 ? inode->nlink : 1;
  st->st_uid = inode->uid;
  st->st_gid = inode->gid;
  st->st_size = inode->size;
  st->st_blksize = 512;
  st->st_blocks = (inode->size + 511) / 512;
  st->st_atime = inode->atime;
  st->st_mtime = inode->mtime;
  st->st_ctime = inode->ctime;
  st->size = inode->size;
  st->flags = inode->mode;
  vfs_handle_put(h);
  return 0;
}

int vfs_mkdir(const char *path) {
  // Try proper VFS dispatch via parent inode
  char basename[128];
  vfs_dentry_t *parent = vfs_resolve_parent(path, basename, sizeof(basename));
  
  if (parent && parent->inode && parent->inode->i_ops && parent->inode->i_ops->mkdir) {
    int ret = parent->inode->i_ops->mkdir(parent->inode, basename, S_IFDIR | 0755);
    if (parent->inode && parent->inode->refcount > 0) parent->inode->refcount--;
    kfree(parent);
    return ret;
  }
  if (parent) {
    if (parent->inode && parent->inode->refcount > 0) parent->inode->refcount--;
    kfree(parent);
  }
  
  // Fallback: direct FS dispatch for backward compat
  if (strncmp(path, "/ram/", 5) == 0 || strcmp(path, "/ram") == 0) {
    extern int ramfs_mkdir(const char *);
    const char *name = path;
    if (strncmp(path, "/ram/", 5) == 0) name = path + 5;
    return ramfs_mkdir(name);
  }
  extern int fat_mkdir(const char *);
  return fat_mkdir(path);
}

int vfs_unlink(const char *path) {
  char norm[256];
  if (vfs_normalize_path(path, norm, sizeof(norm)) != 0 || strcmp(norm, "/") == 0)
    return -1;

  // Permission check (do not follow trailing symlink: unlink removes the link itself)
  vfs_dentry_t *node = vfs_resolve_path_depth(norm, 0, 0);
  if (!node) return -1;
  
  if (node->inode && !inode_permission(node->inode, 2)) {
    if (node->inode->refcount > 0) node->inode->refcount--;
    kfree(node);
    print_serial("VFS: Permission denied on unlink\n");
    return -1;
  }
  if (node->inode) {
    page_cache_truncate_inode(node->inode->impl, node->inode->inode_no);
    if (node->inode->refcount > 0) node->inode->refcount--;
  }
  kfree(node);

  int ret = -1;
  // Try proper VFS dispatch via parent inode
  char basename[128];
  vfs_dentry_t *parent = vfs_resolve_parent(path, basename, sizeof(basename));
  
  if (parent && parent->inode && parent->inode->i_ops && parent->inode->i_ops->unlink) {
    ret = parent->inode->i_ops->unlink(parent->inode, basename);
    if (parent->inode && parent->inode->refcount > 0) parent->inode->refcount--;
    kfree(parent);
    dcache_clear();
    return ret;
  }
  if (parent) {
    if (parent->inode && parent->inode->refcount > 0) parent->inode->refcount--;
    kfree(parent);
  }

  // Fallback: direct FS dispatch
  if (strncmp(path, "/ram/", 5) == 0 || strcmp(path, "/ram") == 0) {
    extern int ramfs_delete(const char *);
    const char *name = path;
    if (strncmp(path, "/ram/", 5) == 0) name = path + 5;
    ret = ramfs_delete(name) ? 0 : -1;
  } else {
    extern int fat_delete_file(const char *);
    ret = fat_delete_file(path) ? 0 : -1;
  }
  dcache_clear();
  return ret;
}

// Cross-filesystem copy via VFS read/write
int vfs_copy_file(const char *src, const char *dst) {
  print_serial("VFS COPY: src='"); print_serial(src); print_serial("' dst='"); print_serial(dst); print_serial("'\n");

  // Check if both are on same FS (FAT root)
  int src_is_fat = (strncmp(src, "/ram/", 5) != 0 && strncmp(src, "/dev/", 5) != 0 && strncmp(src, "/proc/", 6) != 0 && strncmp(src, "/phone", 6) != 0);
  int dst_is_fat = (strncmp(dst, "/ram/", 5) != 0 && strncmp(dst, "/dev/", 5) != 0 && strncmp(dst, "/proc/", 6) != 0 && strncmp(dst, "/phone", 6) != 0);
  
  if (src_is_fat && dst_is_fat) {
    extern int fat_copy_file(const char *src, const char *dst);
    return fat_copy_file(src, dst);
  }

  // Fast path for RamFS source (content is already contiguous in memory)
  if (strncmp(src, "/ram/", 5) == 0 || strcmp(src, "/ram") == 0) {
    file_entry_t *fe = fs_find(src);
    if (!fe) {
      const char *rname = src;
      if (strncmp(rname, "/ram/", 5) == 0) rname += 5;
      fe = fs_find(rname);
    }
    if (fe) {
      extern int fs_write(const char *, const uint8_t *, uint32_t);
      const uint8_t *content_ptr = fe->size > 0 ? (const uint8_t *)fe->content : (const uint8_t *)"";
      int ret = fs_write(dst, content_ptr, fe->size) ? 0 : -1;
      return ret;
    }
  }

  // General cross-filesystem: read source, write to destination
  vfs_stat_t st;
  if (vfs_stat(src, &st) < 0) return -1;
  
  uint32_t file_size = st.st_size;
  if (file_size == 0) file_size = st.size; // legacy compat

  if (file_size == 0) {
    uint8_t empty = 0;
    extern int fs_write(const char *, const uint8_t *, uint32_t);
    return fs_write(dst, &empty, 0) ? 0 : -1;
  }
  
  uint8_t *buf = (uint8_t *)kmalloc(file_size + 1);
  if (!buf) return -1;
  
  int src_fd = vfs_open(src, O_RDONLY);
  if (src_fd < 0) { kfree(buf); return -1; }
  
  int bytes_read = vfs_read(src_fd, buf, file_size);
  vfs_close(src_fd);
  
  if (bytes_read < 0) { kfree(buf); return -1; }
  
  // Write to destination
  extern int fs_write(const char *, const uint8_t *, uint32_t);
  int ret = fs_write(dst, buf, (uint32_t)bytes_read) ? 0 : -1;
  kfree(buf);
  return ret;
}

int vfs_move_file(const char *src, const char *dst) {
  char norm_src[256], norm_dst[256];
  if (vfs_normalize_path(src, norm_src, sizeof(norm_src)) != 0 ||
      vfs_normalize_path(dst, norm_dst, sizeof(norm_dst)) != 0)
    return -1;
  if (strcmp(norm_src, norm_dst) == 0)
    return 0;

  print_serial("VFS MOVE: src='"); print_serial(src); print_serial("' dst='"); print_serial(dst); print_serial("'\n");

  // Try FAT fast-path (atomic rename within same FS)
  int src_is_fat = (strncmp(src, "/ram/", 5) != 0 && strncmp(src, "/dev/", 5) != 0 && strncmp(src, "/proc/", 6) != 0 && strncmp(src, "/phone", 6) != 0);
  int dst_is_fat = (strncmp(dst, "/ram/", 5) != 0 && strncmp(dst, "/dev/", 5) != 0 && strncmp(dst, "/proc/", 6) != 0 && strncmp(dst, "/phone", 6) != 0);
  
  if (src_is_fat && dst_is_fat) {
    extern int fat_move_file(const char *src, const char *dst);
    int r = fat_move_file(src, dst);
    if (r == 0) dcache_clear();
    return r;
  }
  
  // Cross-filesystem: copy + delete
  if (vfs_copy_file(src, dst) == 0) {
    vfs_unlink(src);
    dcache_clear();
    return 0;
  }
  return -1;
}

int vfs_rename(const char *oldpath, const char *newpath) {
  return vfs_move_file(oldpath, newpath);
}

int vfs_create_file(const char *path, uint32_t mode) {
  // Try proper VFS dispatch via parent inode
  char basename[128];
  vfs_dentry_t *parent = vfs_resolve_parent(path, basename, sizeof(basename));
  
  if (parent && parent->inode && parent->inode->i_ops && parent->inode->i_ops->create) {
    int ret = parent->inode->i_ops->create(parent->inode, basename, S_IFREG | (mode & 0777));
    if (parent->inode && parent->inode->refcount > 0) parent->inode->refcount--;
    kfree(parent);
    return ret;
  }
  if (parent) {
    if (parent->inode && parent->inode->refcount > 0) parent->inode->refcount--;
    kfree(parent);
  }
  
  // Fallback: write empty file
  extern int fs_write(const char *, const uint8_t *, uint32_t);
  uint8_t empty = 0;
  return fs_write(path, &empty, 0) ? 0 : -1;
}

int vfs_chmod(const char *path, uint32_t mode) {
  vfs_dentry_t *node = vfs_resolve_path(path);
  if (!node) return -1;
  
  task_t *curr_task = get_current_task();
  uint32_t current_uid = curr_task ? curr_task->uid : 0;
  
  if (node->inode) {
    // Only owner or root can chmod
    if (current_uid != 0 && current_uid != node->inode->uid) {
      if (node->inode->refcount > 0) node->inode->refcount--;
      kfree(node);
      return -1;
    }
    node->inode->mode = (node->inode->mode & ~0777) | (mode & 0777);
    node->inode->ctime = vfs_get_time();
  }
  
  if (node->inode) {
    page_cache_truncate_inode(node->inode->impl, node->inode->inode_no);
    if (node->inode->refcount > 0) node->inode->refcount--;
  }
  kfree(node);
  return 0;
}

int vfs_chown(const char *path, uint32_t uid, uint32_t gid) {
  vfs_dentry_t *node = vfs_resolve_path(path);
  if (!node) return -1;
  
  task_t *curr_task = get_current_task();
  uint32_t current_uid = curr_task ? curr_task->uid : 0;
  
  if (node->inode) {
    if (current_uid != 0) {
      if (node->inode->refcount > 0) node->inode->refcount--;
      kfree(node);
      return -1;
    }
    node->inode->uid = uid;
    node->inode->gid = gid;
    node->inode->ctime = vfs_get_time();
  }
  
  if (node->inode) {
    page_cache_truncate_inode(node->inode->impl, node->inode->inode_no);
    if (node->inode->refcount > 0) node->inode->refcount--;
  }
  kfree(node);
  return 0;
}


// ======================== SYMLINK SUPPORT ========================

int vfs_symlink(const char *target, const char *linkpath) {
  if (!target || !linkpath) return -1;
  
  // For now, symlinks are stored in ramfs only
  // Create a new inode+dentry for the symlink
  vfs_inode_t *inode = kmalloc(sizeof(vfs_inode_t));
  if (!inode) return -1;
  memset(inode, 0, sizeof(vfs_inode_t));
  inode->mode = VFS_SYMLINK | 0777;
  inode->size = strlen(target);
  inode->refcount = 1;
  
  // Allocate and copy the target path
  inode->symlink_target = kmalloc(strlen(target) + 1);
  if (!inode->symlink_target) {
    kfree(inode);
    return -1;
  }
  strcpy(inode->symlink_target, target);
  
  // For now, store in ramfs if path starts with /ram/
  if (strncmp(linkpath, "/ram/", 5) == 0) {
    extern int ramfs_create_symlink(const char *name, vfs_inode_t *inode);
    int r = ramfs_create_symlink(linkpath + 5, inode);
    if (r == 0) dcache_clear();
    return r;
  }
  
  // If we can't place it, free and fail
  kfree(inode->symlink_target);
  kfree(inode);
  return -1;
}

int vfs_readlink(const char *path, char *buf, uint32_t bufsiz) {
  if (!path || !buf || bufsiz == 0) return -1;
  // Do not follow trailing symlink so readlink reads the symlink's own target
  vfs_dentry_t *node = vfs_resolve_path_depth(path, 0, 0);
  if (!node) return -1;
  
  if (!node->inode || !(node->inode->mode & VFS_SYMLINK) || !node->inode->symlink_target) {
    vfs_dentry_put(node);
    return -1;
  }
  
  uint32_t len = strlen(node->inode->symlink_target);
  if (len > bufsiz) len = bufsiz;
  memcpy(buf, node->inode->symlink_target, len);
  
  vfs_dentry_put(node);
  return len;
}

// ======================== DEVICE REGISTRY ========================

static chrdev_entry_t chrdev_table[MAX_CHRDEV] = {{0}};

int register_chrdev(int major, const char *name, file_operations_t *fops) {
  if (major < 0 || major >= MAX_CHRDEV) return -1;
  if (chrdev_table[major].fops) return -1; // Already registered
  
  chrdev_table[major].name = name;
  chrdev_table[major].fops = fops;
  
  print_serial("CHRDEV: Registered device '");
  print_serial(name);
  print_serial("'\n");
  return 0;
}

file_operations_t *get_chrdev_fops(int major) {
  if (major < 0 || major >= MAX_CHRDEV) return 0;
  return chrdev_table[major].fops;
}
