// paging.h - 64-bit 4-level paging
#ifndef PAGING_H
#define PAGING_H

#include "isr.h"
#include <stdint.h>
#include "../buddy.h"

#define PAGE_OFFSET 0xFFFF888000000000ULL
#define MMIO_WC_OFFSET 0xFFFF890000000000ULL

typedef enum {
  PAGING_CACHE_WB = 0,
  PAGING_CACHE_WC = 1,
  PAGING_CACHE_UC_MINUS = 2,
  PAGING_CACHE_UC = 3
} paging_cache_mode_t;

static inline void *phys_to_virt(uint64_t phys) {
    return (void *)(phys + PAGE_OFFSET);
}

static inline uint64_t virt_to_phys(const void *virt) {
    return (uint64_t)virt - PAGE_OFFSET;
}

static inline void *page_table_virt(uint64_t phys) {
    if (phys < 0xC0000000ULL) {
        return (void *)(uintptr_t)phys;
    }
    return phys_to_virt(phys);
}


typedef struct page {
  uint64_t present : 1;
  uint64_t rw : 1;
  uint64_t user : 1;
  uint64_t pwt : 1;
  uint64_t pcd : 1;
  uint64_t accessed : 1;
  uint64_t dirty : 1;
  uint64_t pat : 1;
  uint64_t global : 1;
  uint64_t shared : 1;    // bit 9 (software MAP_SHARED / zero-copy SHM)
  uint64_t prot_none : 1; // bit 10 (software PROT_NONE mapped user page: present=1, user=0)
  uint64_t cow : 1;       // bit 11 (software Copy-on-Write)
  uint64_t frame : 40;
  uint64_t unused2 : 11;
  uint64_t nx : 1;
} page_t;

typedef struct page_table {
  page_t pages[512];
} page_table_t;

typedef struct page_directory {
  uint64_t tables_physical[512]; // PD entries
} __attribute__((aligned(4096))) page_directory_t;

typedef struct page_directory_pointer {
  uint64_t directories_physical[512]; // PDPT entries
} __attribute__((aligned(4096))) page_directory_pointer_t;

typedef struct pml4_table {
  uint64_t pdpt_physical[512]; // PML4 entries
} __attribute__((aligned(4096))) pml4_table_t;

void paging_init();
void switch_page_directory(pml4_table_t *new_dir);
pml4_table_t *copy_page_directory(pml4_table_t *src);
void enter_user_mode(void *entry_point);
void return_to_kernel();
uint64_t page_fault_handler(registers_t *regs);
page_t *get_page(uint64_t address, int make, pml4_table_t *pml4);
pml4_table_t *paging_create_user_address_space();
#define PAGING_FLAG_RW     0x2
#define PAGING_FLAG_EXEC   0x4
#define PAGING_FLAG_SHARED 0x8
void paging_map_user_page(pml4_table_t *pml4, uint64_t virtual_addr,
                          uint64_t physical_addr, int flags);
void paging_update_user_page_perms(pml4_table_t *pml4, uint64_t virtual_addr, int flags);
void paging_unmap_user_page(pml4_table_t *pml4, uint64_t virtual_addr);
void paging_free_address_space(pml4_table_t *pml4);

// Device MMIO Mapping
extern pml4_table_t *kernel_pml4;
int paging_init_pat_cpu(void);
uint64_t paging_read_pat_msr(void);
void *paging_map_mmio(uint64_t physical_addr, uint64_t size);
void *paging_map_mmio_mode(uint64_t physical_addr, uint64_t size,
                           paging_cache_mode_t mode);
void *paging_map_wc(uint64_t physical_addr, uint64_t size);
void  paging_unmap_mmio(void *virt_addr, uint64_t size);
void  paging_unmap_wc(void *virt_addr, uint64_t size);

// COW (Copy-on-Write) helpers & telemetry
int cow_break_page(pml4_table_t *pml4, uint64_t va);
extern volatile uint64_t cow_fork_count;
extern volatile uint64_t cow_shared_pages;
extern volatile uint64_t cow_break_count;

// Physical Frame Allocator & Refcounting API (OSTEP Ch. 18, 23)
void     frame_init(void);
uint32_t frame_alloc(void);
uint64_t frame_alloc64(void);
uint32_t frame_alloc_contig(uint32_t n);
void     frame_free(uint32_t phys);
void     frame_free64(uint64_t phys);
void     frame_ref_inc(uint32_t phys);
void     frame_ref_dec(uint32_t phys);
uint32_t frame_refcount(uint32_t phys);
void     frame_ref_inc64(uint64_t phys);
void     frame_ref_dec64(uint64_t phys);
uint32_t frame_refcount64(uint64_t phys);
int      frame_in_region(uint64_t phys);
void     setup_direct_physical_map(pml4_table_t *pml4);

// Frame Allocator & Teardown Telemetry
extern volatile uint64_t frame_alloc_count;
extern volatile uint64_t frame_free_count;
extern volatile uint64_t frame_live;
extern volatile uint64_t as_teardown_count;

extern int in_user_mode;

extern int smap_enabled;

// SMAP user access helpers
static inline void stac(void) {
  if (smap_enabled) {
    __asm__ volatile(".byte 0x0f, 0x01, 0xcb" ::: "cc");
  }
}
static inline void clac(void) {
  if (smap_enabled) {
    __asm__ volatile(".byte 0x0f, 0x01, 0xca" ::: "cc");
  }
}

#endif
