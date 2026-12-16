#include "buddy.h"
#include "early_memblock.h"
#include "../hal/paging.h"
#include "../string.h"

extern void print_serial(const char *);
extern void k_itoa(int n, char s[]);
extern void k_itoa_hex(uint32_t n, char s[]);

buddy_zone_t g_zones[MAX_ZONES];
page_desc_t *g_page_descriptors = NULL;
uint64_t g_descriptor_count = 0;
uint64_t g_phys_mem_base = 0;
uint64_t g_phys_mem_top = 0;

static void print_hex64(uint64_t val) {
    char buf[24];
    uint32_t hi = (uint32_t)(val >> 32);
    uint32_t lo = (uint32_t)(val & 0xFFFFFFFFULL);
    if (hi > 0) {
        k_itoa_hex(hi, buf);
        print_serial(buf);
        print_serial("_");
    }
    k_itoa_hex(lo, buf);
    print_serial(buf);
}

static void list_remove(buddy_free_area_t *area, page_desc_t *page) {
    if (page->prev) {
        page->prev->next = page->next;
    } else {
        area->free_list = page->next;
    }
    if (page->next) {
        page->next->prev = page->prev;
    }
    page->next = NULL;
    page->prev = NULL;
    if (area->nr_free > 0) {
        area->nr_free--;
    }
}

static void list_add(buddy_free_area_t *area, page_desc_t *page) {
    page->next = area->free_list;
    page->prev = NULL;
    if (area->free_list) {
        area->free_list->prev = page;
    }
    area->free_list = page;
    area->nr_free++;
}

static void buddy_free_pages_internal(page_desc_t *page, int order) {
    if (!page || order < 0 || order >= BUDDY_MAX_ORDER) return;
    if (page->flags & PAGE_FLAG_RESERVED) {
        print_serial("[BUDDY] WARN: Attempt to free reserved page ignored!\n");
        return;
    }
    if (page->flags & PAGE_FLAG_FREE) {
        print_serial("[BUDDY] WARN: Double free detected and ignored!\n");
        return;
    }
    int zone_idx = page->zone;
    if (zone_idx >= MAX_ZONES) zone_idx = ZONE_DMA32;
    buddy_zone_t *zone = &g_zones[zone_idx];
    uint64_t pfn = page_desc_to_pfn(page);
    if (order > 0 && (pfn & ((1ULL << order) - 1))) {
        print_serial("[BUDDY] WARN: Unaligned multi-page free ignored!\n");
        return;
    }

    while (order < BUDDY_MAX_ORDER - 1) {
        uint64_t buddy_pfn = pfn ^ (1ULL << order);
        if (buddy_pfn >= g_descriptor_count) break;

        page_desc_t *buddy = pfn_to_page_desc(buddy_pfn);
        if (!buddy) break;
        if (buddy->flags & PAGE_FLAG_RESERVED) break;
        if (!(buddy->flags & PAGE_FLAG_FREE)) break;
        if (buddy->order != order) break;
        if (buddy->zone != zone_idx) break;

        // Buddy is free and matches order: coalesce!
        list_remove(&zone->free_area[order], buddy);
        buddy->flags &= ~(PAGE_FLAG_FREE | PAGE_FLAG_BUDDY);

        pfn = pfn & ~(1ULL << order);
        page = pfn_to_page_desc(pfn);
        order++;
    }

    page->flags |= PAGE_FLAG_FREE | PAGE_FLAG_BUDDY;
    page->order = (uint8_t)order;
    __atomic_store_n(&page->refcount, 0, __ATOMIC_RELEASE);
    list_add(&zone->free_area[order], page);
    zone->free_pages += (1ULL << order);
}

void buddy_init(void) {
    print_serial("[BUDDY] Initializing 11-Order Binary Buddy Allocator...\n");

    for (int z = 0; z < MAX_ZONES; z++) {
        memset(&g_zones[z], 0, sizeof(buddy_zone_t));
        spinlock_irq_init(&g_zones[z].lock);
    }

    uint64_t max_phys = early_memblock_get_max_phys();
    if (max_phys == 0) max_phys = 0x40000000ULL; // 1 GB fallback
    g_phys_mem_top = max_phys;

    g_descriptor_count = (max_phys + 0xFFFULL) >> 12;
    uint64_t desc_size = g_descriptor_count * sizeof(page_desc_t);
    desc_size = (desc_size + 0xFFFULL) & ~0xFFFULL;

    print_serial("[BUDDY] Tracking physical frames: ");
    char buf[24];
    k_itoa((int)g_descriptor_count, buf);
    print_serial(buf);
    print_serial(" (Metadata size: ");
    k_itoa((int)(desc_size / 1024), buf);
    print_serial(buf);
    print_serial(" KB)\n");

    // Allocate page descriptor array from within the first 1GB (< 0x40000000)
    // so it is guaranteed to be mapped by the early bootloader page tables (pure_kernel.asm)
    uint64_t desc_phys = early_memblock_alloc_low(desc_size, 4096, 0x40000000ULL);
    if (!desc_phys) {
        print_serial("[BUDDY] CRITICAL ERROR: Could not allocate page descriptor array!\n");
        return;
    }

    g_page_descriptors = (page_desc_t *)(uintptr_t)desc_phys;
    memset(g_page_descriptors, 0, desc_size);

    print_serial("[BUDDY] Page descriptor array at physical 0x");
    print_hex64(desc_phys);
    print_serial("\n");

    // Initialize all descriptors as reserved
    for (uint64_t i = 0; i < g_descriptor_count; i++) {
        g_page_descriptors[i].flags = PAGE_FLAG_RESERVED;
        g_page_descriptors[i].refcount = 0;
        g_page_descriptors[i].order = 0;
        g_page_descriptors[i].zone = (i < (0x100000000ULL >> 12)) ? ZONE_DMA32 : ZONE_NORMAL;
    }

    // Populate Buddy Allocator with all unreserved physical memory
    uint64_t populated_pages = 0;
    for (uint32_t r = 0; r < g_memblock_memory.count; r++) {
        uint64_t reg_start = g_memblock_memory.regions[r].base;
        uint64_t reg_end   = reg_start + g_memblock_memory.regions[r].size;

        for (uint64_t addr = reg_start; addr < reg_end; addr += 4096) {
            uint64_t pfn = addr >> 12;
            if (pfn >= g_descriptor_count) break;

            if (!early_memblock_is_reserved(addr, 4096)) {
                page_desc_t *p = &g_page_descriptors[pfn];
                p->flags &= ~PAGE_FLAG_RESERVED;
                int z = p->zone;
                g_zones[z].total_pages++;

                spinlock_irq_acquire(&g_zones[z].lock);
                buddy_free_pages_internal(p, 0);
                spinlock_irq_release(&g_zones[z].lock);
                populated_pages++;
            }
        }
    }

    print_serial("[BUDDY] Buddy Allocator Initialized! Free pages: ");
    k_itoa((int)populated_pages, buf);
    print_serial(buf);
    print_serial(" (");
    k_itoa((int)(populated_pages * 4 / 1024), buf);
    print_serial(buf);
    print_serial(" MB free RAM)\n");

    for (int z = 0; z < MAX_ZONES; z++) {
        print_serial(z == ZONE_DMA32 ? "  ZONE_DMA32  " : "  ZONE_NORMAL ");
        print_serial("Free Blocks: [");
        for (int o = 0; o < BUDDY_MAX_ORDER; o++) {
            k_itoa((int)g_zones[z].free_area[o].nr_free, buf);
            print_serial(buf);
            if (o < BUDDY_MAX_ORDER - 1) print_serial(" ");
        }
        print_serial("]\n");
    }
}

page_desc_t *buddy_alloc_pages(int zone_type, int order) {
    if (order < 0 || order >= BUDDY_MAX_ORDER) return NULL;
    if (!g_page_descriptors) return NULL;

    // Search from requested zone (ZONE_NORMAL or ZONE_DMA32) down to 0
    for (int z = zone_type; z >= 0; z--) {
        buddy_zone_t *zone = &g_zones[z];
        spinlock_irq_acquire(&zone->lock);

        int k = order;
        while (k < BUDDY_MAX_ORDER && zone->free_area[k].free_list == NULL) {
            k++;
        }

        if (k < BUDDY_MAX_ORDER) {
            page_desc_t *block = zone->free_area[k].free_list;
            list_remove(&zone->free_area[k], block);

            // Split larger blocks down to requested order
            while (k > order) {
                k--;
                page_desc_t *buddy = block + (1 << k);
                buddy->flags |= PAGE_FLAG_FREE | PAGE_FLAG_BUDDY;
                buddy->order = (uint8_t)k;
                buddy->zone = (uint8_t)z;
                buddy->refcount = 0;
                list_add(&zone->free_area[k], buddy);
            }

            for (uint64_t i = 0; i < (1ULL << order); i++) {
                block[i].flags &= ~(PAGE_FLAG_FREE | PAGE_FLAG_BUDDY);
                block[i].order = (uint8_t)order;
                __atomic_store_n(&block[i].refcount, 1, __ATOMIC_RELEASE);
            }
            zone->free_pages -= (1ULL << order);

            spinlock_irq_release(&zone->lock);
            return block;
        }

        spinlock_irq_release(&zone->lock);
    }

    return NULL; // Out of memory
}

void buddy_free_pages(page_desc_t *page, int order) {
    if (!page || !g_page_descriptors || order < 0 || order >= BUDDY_MAX_ORDER) return;
    int zone_idx = page->zone;
    if (zone_idx >= MAX_ZONES) zone_idx = ZONE_DMA32;
    buddy_zone_t *zone = &g_zones[zone_idx];

    spinlock_irq_acquire(&zone->lock);
    buddy_free_pages_internal(page, order);
    spinlock_irq_release(&zone->lock);
}

static inline void *zero_frame_ptr(uint64_t phys) {
    extern pml4_table_t *kernel_pml4;
    extern uint64_t kernel_pml4_phys;
    if (kernel_pml4 != NULL && kernel_pml4_phys != 0 && phys >= 0xC0000000ULL) {
        return (void *)(phys + 0xFFFF888000000000ULL);
    }
    return (void *)(uintptr_t)phys;
}

uint64_t kalloc_frame(void) {
    extern pml4_table_t *kernel_pml4;
    page_desc_t *p = NULL;
    if (kernel_pml4 == NULL) {
        p = buddy_alloc_pages(ZONE_DMA32, 0);
        if (!p) p = buddy_alloc_pages(ZONE_NORMAL, 0);
    } else {
        p = buddy_alloc_pages(ZONE_NORMAL, 0);
        if (!p) p = buddy_alloc_pages(ZONE_DMA32, 0);
    }
    if (!p) return 0;
    uint64_t phys = page_desc_to_phys(p);
    void *ptr = zero_frame_ptr(phys);
    memset(ptr, 0, 4096);
    return phys;
}

uint64_t kalloc_frames(int order) {
    extern pml4_table_t *kernel_pml4;
    page_desc_t *p = NULL;
    if (kernel_pml4 == NULL) {
        p = buddy_alloc_pages(ZONE_DMA32, order);
        if (!p) p = buddy_alloc_pages(ZONE_NORMAL, order);
    } else {
        p = buddy_alloc_pages(ZONE_NORMAL, order);
        if (!p) p = buddy_alloc_pages(ZONE_DMA32, order);
    }
    if (!p) return 0;
    uint64_t phys = page_desc_to_phys(p);
    void *ptr = zero_frame_ptr(phys);
    memset(ptr, 0, (1ULL << order) * 4096);
    return phys;
}

uint64_t kalloc_frames_dma(int order) {
    page_desc_t *p = buddy_alloc_pages(ZONE_DMA32, order);
    if (!p) return 0;
    uint64_t phys = page_desc_to_phys(p);
    void *ptr = zero_frame_ptr(phys);
    memset(ptr, 0, (1ULL << order) * 4096);
    return phys;
}

void kfree_frame(uint64_t phys) {
    page_desc_t *p = phys_to_page_desc(phys);
    if (!p) return;
    if ((p->flags & PAGE_FLAG_RESERVED) || (p->flags & PAGE_FLAG_FREE)) {
        buddy_free_pages(p, 0);
        return;
    }
    if (__atomic_load_n(&p->refcount, __ATOMIC_ACQUIRE) > 0) {
        kframe_ref_dec(phys);
    } else {
        buddy_free_pages(p, 0);
    }
}

void kfree_frames(uint64_t phys, int order) {
    if (order < 0 || order >= BUDDY_MAX_ORDER) return;
    page_desc_t *p = phys_to_page_desc(phys);
    if (!p) return;
    if ((p->flags & PAGE_FLAG_RESERVED) || (p->flags & PAGE_FLAG_FREE)) {
        buddy_free_pages(p, order);
        return;
    }
    for (uint64_t i = 0; i < (1ULL << order); i++) {
        __atomic_store_n(&p[i].refcount, 0, __ATOMIC_RELEASE);
    }
    buddy_free_pages(p, order);
}

void kframe_ref_inc(uint64_t phys) {
    page_desc_t *p = phys_to_page_desc(phys);
    if (p) {
        __atomic_add_fetch(&p->refcount, 1, __ATOMIC_RELAXED);
    }
}

uint32_t kframe_ref_dec(uint64_t phys) {
    page_desc_t *p = phys_to_page_desc(phys);
    if (!p) return 0;

    uint16_t cur = __atomic_load_n(&p->refcount, __ATOMIC_ACQUIRE);
    while (cur > 0) {
        uint16_t next = cur - 1;
        if (__atomic_compare_exchange_n(&p->refcount, &cur, next, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (next == 0) {
                buddy_free_pages(p, 0);
                return 0;
            }
            return (uint32_t)next;
        }
    }
    return 0;
}

uint32_t kframe_refcount(uint64_t phys) {
    page_desc_t *p = phys_to_page_desc(phys);
    return p ? (uint32_t)__atomic_load_n(&p->refcount, __ATOMIC_ACQUIRE) : 0;
}
