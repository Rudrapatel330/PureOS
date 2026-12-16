// vm.h - Virtual Memory management layer (OSTEP Ch. 18-20)
#ifndef VM_H
#define VM_H

#include "../hal/paging.h"
#include "../hal/tlb.h"
#include <stdint.h>

// Page level descriptors
#define VM_LEVEL_NONE 0
#define VM_LEVEL_4K   1
#define VM_LEVEL_2M   2
#define VM_LEVEL_1G   3

// Generic VM walk callback: return 0 to continue, non-zero to stop
typedef int (*vm_walk_cb)(uint64_t va, uint64_t pa, uint64_t flags, int level, void *arg);

// Lookup PTE information for virtual address `va`.
// Detects 1GB (PS bit at PDPT) and 2MB (PS bit at PD) leaves before falling back to 4KB.
int vm_lookup(pml4_table_t *pml4, uint64_t va, int *present, uint64_t *frame, uint64_t *flags, int *level);

// Check if a virtual address is present in the address space
int vm_is_present(pml4_table_t *pml4, uint64_t va);

// Count present user pages in the virtual address range [start, end)
int vm_count_present(pml4_table_t *pml4, uint64_t start, uint64_t end);

// Unmap a virtual address range [start, start + len) and invalidate TLB on current core
int vm_unmap_range(pml4_table_t *pml4, uint64_t start, uint64_t len);

// Check accessed bit for virtual address `va`
int vm_pte_accessed(pml4_table_t *pml4, uint64_t va);

// Clear accessed bit for virtual address `va` and invalidate TLB
void vm_pte_clear_accessed(pml4_table_t *pml4, uint64_t va);

// Check COW bit for virtual address `va`
int vm_pte_cow(pml4_table_t *pml4, uint64_t va);

// Count present user pages with COW bit set in the address space (< 0xC0000000)
int vm_count_cow(pml4_table_t *pml4);

// Walk present mappings in the address space
int vm_walk(pml4_table_t *pml4, vm_walk_cb cb, void *arg);

// Serial dump of address space and TLB statistics
void vm_print_stats(pml4_table_t *pml4);

// Demand Paging / Lazy Allocation (OSTEP Ch. 21) & File mmap (Ch. 22)
#define VM_MAX_REGIONS 64

#define VMA_ANON     0
#define VMA_FILE     1
#define VMA_DONTFORK 2
#define VMA_SHARED   4
#define VMA_SEALED   8

// Linux / POSIX madvise advice constants
#define MADV_NORMAL      0 /* No further special treatment */
#define MADV_RANDOM      1 /* Expect random page references */
#define MADV_SEQUENTIAL  2 /* Expect sequential page references */
#define MADV_WILLNEED    3 /* Will need these pages (pre-fault) */
#define MADV_DONTNEED    4 /* Don't need these pages (reclaim physical frames) */
#define MADV_FREE        8 /* Free pages only if memory pressure */
#define MADV_REMOVE      9 /* Remove these pages & resources */
#define MADV_DONTFORK   10 /* Don't inherit across fork */
#define MADV_DOFORK     11 /* Do inherit across fork */
#define MADV_MERGEABLE  12 /* KSM */
#define MADV_UNMERGEABLE 13
#define MADV_HUGEPAGE   14
#define MADV_NOHUGEPAGE 15
#define MADV_DONTDUMP   16
#define MADV_DODUMP     17
#define MADV_WIPEONFORK 18
#define MADV_KEEPONFORK 19
#define MADV_COLD       20
#define MADV_PAGEOUT    21

typedef struct {
  uint64_t start;
  uint64_t len;
  uint32_t perms;
  uint32_t flags;
  int fd;
  uint64_t foff;
} vma_t;

struct task;

int vm_region_add(struct task *t, uint64_t start, uint64_t len, uint32_t perms);
int vm_region_add_file(struct task *t, uint64_t start, uint64_t len, uint32_t perms, int fd, uint64_t foff);
int vm_region_add_shared(struct task *t, uint64_t start, uint64_t len, uint32_t perms, int fd, uint64_t foff);
int vm_region_protect(struct task *t, uint64_t start, uint64_t len, uint32_t perms);
int vm_region_seal(struct task *t, uint64_t start, uint64_t len);
int vm_region_remove(struct task *t, uint64_t start);
int vm_region_remove_range(struct task *t, uint64_t start, uint64_t len);
int vm_demand_fault_resolve(struct task *t, uint64_t va);
int vm_count_regions(struct task *t);
int vm_count_file_regions(struct task *t);
uint64_t vm_region_total_bytes(struct task *t);
int vm_is_range_mapped(struct task *t, uint64_t start, uint64_t len);
uint64_t vm_find_free_addr(struct task *t, uint64_t start_hint);
int vm_madvise(struct task *t, uint64_t start, uint64_t len, int advice);

extern volatile uint64_t demand_fault_count;
extern volatile uint64_t demand_page_alloc_count;
extern volatile uint64_t madvise_reclaim_count;
extern volatile uint64_t madvise_call_count;

#endif

