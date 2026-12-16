#ifndef BUDDY_H
#define BUDDY_H

#include <stdint.h>
#include <stddef.h>
#include "../sched/spinlock.h"

#define BUDDY_MAX_ORDER 11 // Orders 0..10: 4KB (order 0) to 4MB (order 10)

// Flags for page descriptors
#define PAGE_FLAG_FREE     0x0001
#define PAGE_FLAG_BUDDY    0x0002
#define PAGE_FLAG_RESERVED 0x0004
#define PAGE_FLAG_SLAB     0x0008

typedef struct page_desc {
    uint16_t flags;
    uint16_t refcount;
    uint8_t  order;
    uint8_t  zone;     // 0 = ZONE_DMA32 (<4GB), 1 = ZONE_NORMAL (>=4GB)
    uint16_t reserved;
    struct page_desc *next;
    struct page_desc *prev;
} page_desc_t;

typedef struct {
    page_desc_t *free_list;
    uint64_t     nr_free;
} buddy_free_area_t;

typedef struct {
    buddy_free_area_t free_area[BUDDY_MAX_ORDER];
    uint64_t          total_pages;
    uint64_t          free_pages;
    spinlock_irq_t    lock;
} buddy_zone_t;

#define ZONE_DMA32  0
#define ZONE_NORMAL 1
#define MAX_ZONES   2

extern buddy_zone_t g_zones[MAX_ZONES];
extern page_desc_t *g_page_descriptors;
extern uint64_t g_descriptor_count;
extern uint64_t g_phys_mem_base;
extern uint64_t g_phys_mem_top;

void        buddy_init(void);
page_desc_t *buddy_alloc_pages(int zone_type, int order);
void        buddy_free_pages(page_desc_t *page, int order);

// Frame Allocator API (Universal 64-bit physical memory)
uint64_t    kalloc_frame(void);
uint64_t    kalloc_frames(int order);
uint64_t    kalloc_frames_dma(int order); // Guaranteed <4GB physical
void        kfree_frame(uint64_t phys);
void        kfree_frames(uint64_t phys, int order);
void        kframe_ref_inc(uint64_t phys);
uint32_t    kframe_ref_dec(uint64_t phys);
uint32_t    kframe_refcount(uint64_t phys);

// PFN <-> Page Descriptor <-> Physical Address mappings
static inline uint64_t page_desc_to_pfn(page_desc_t *desc) {
    if (!desc || !g_page_descriptors) return 0;
    return (uint64_t)(desc - g_page_descriptors);
}

static inline page_desc_t *pfn_to_page_desc(uint64_t pfn) {
    if (!g_page_descriptors || pfn >= g_descriptor_count) return NULL;
    return &g_page_descriptors[pfn];
}

static inline uint64_t page_desc_to_phys(page_desc_t *desc) {
    return page_desc_to_pfn(desc) << 12;
}

static inline page_desc_t *phys_to_page_desc(uint64_t phys) {
    return pfn_to_page_desc(phys >> 12);
}

#endif
