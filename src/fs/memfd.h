// memfd.h - Linux-compatible anonymous memory file (memfd_create) for 1OS
#ifndef MEMFD_H
#define MEMFD_H

#include <stdint.h>
#include <stddef.h>
#include "../kernel/sched/spinlock.h"
#include "vfs.h"

// Flags for memfd_create
#define MFD_CLOEXEC         0x0001U
#define MFD_ALLOW_SEALING   0x0002U
#define MFD_HUGETLB         0x0004U
#define MFD_NOEXEC_SEAL     0x0008U
#define MFD_EXEC            0x0010U

// fcntl sealing commands (Linux)
#define F_ADD_SEALS         1033
#define F_GET_SEALS         1034

#define F_SEAL_SEAL         0x0001
#define F_SEAL_SHRINK       0x0002
#define F_SEAL_GROW         0x0004
#define F_SEAL_WRITE        0x0008
#define F_SEAL_FUTURE_WRITE 0x0010

#define MEMFD_MAX_SIZE      (64U * 1024U * 1024U) // 64MB cap per anonymous SHM object

typedef struct memfd_state {
  spinlock_t lock;
  uint32_t refcount;     // Lifetime count: inode open + VMA/compositor pins
  char name[64];
  uint64_t *frames;      // Physical 4KB frame addresses (page-aligned, shareable via MAP_SHARED)
  uint32_t frame_cap;    // Allocated capacity of frames[] array
  uint32_t frame_count;  // Number of backing 4KB physical frames allocated
  uint32_t size;         // Logical byte length (updated by ftruncate / write)
  uint32_t seals;
  int allow_sealing;
} memfd_state_t;

int linux_helper_memfd_create(const char *name, unsigned int flags);
int linux_helper_is_memfd(int fd);
int linux_helper_memfd_add_seals(int fd, unsigned int seals);
int linux_helper_memfd_get_seals(int fd);
int linux_helper_memfd_truncate(int fd, uint64_t new_size);
uint64_t linux_helper_memfd_size(int fd);
uint64_t linux_helper_memfd_map_page(int fd, uint32_t page_idx, int alloc_if_missing);

memfd_state_t *memfd_get_from_fd(int fd);
void memfd_state_get(memfd_state_t *st);
void memfd_state_put(memfd_state_t *st);

extern file_operations_t memfd_file_ops;

#endif // MEMFD_H
