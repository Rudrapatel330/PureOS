// page_cache.h - High-Performance Unified Inode Page Cache for 1OS / PureOS
// Benchmarked against Linux 6.18.64 (mm/filemap.c, mm/readahead.c, mm/page-writeback.c)
#ifndef PAGE_CACHE_H
#define PAGE_CACHE_H

#include <stdint.h>
#include <stddef.h>
#include "vfs.h"

#define PAGE_CACHE_PAGE_SIZE 4096
#define PAGE_CACHE_SHIFT     12
#define PAGE_CACHE_MASK      4095

// Status flags for cached page
#define PAGE_CACHE_FLAG_VALID     (1 << 0)  // Page contains valid file data
#define PAGE_CACHE_FLAG_DIRTY     (1 << 1)  // Page was modified in RAM and needs writeback
#define PAGE_CACHE_FLAG_LOCKED    (1 << 2)  // Page is locked for I/O
#define PAGE_CACHE_FLAG_ACTIVE    (1 << 3)  // Accessed recently (Active LRU list)

// Maximum cache capacity bounds
#define PAGE_CACHE_BUCKETS        4096
#define PAGE_CACHE_BUCKET_MASK    4095
#define PAGE_CACHE_MAX_ENTRIES    8192      // Up to 32 MB of file cache dynamically allocated

typedef struct page_cache_entry {
    uint32_t device_id;                 // Block device ID / mount ID
    uint32_t inode_no;                  // Owning Inode number
    uint32_t page_index;                // File page offset (file_offset >> 12)
    uint64_t phys_frame;                // Physical frame address (allocated via buddy/pmm)
    void    *page_data;                 // Virtual pointer (phys_to_virt)
    uint32_t flags;                     // PAGE_CACHE_FLAG_*
    uint32_t access_count;              // LFU frequency counter
    uint32_t last_access_tick;          // LRU recency tick
    struct page_cache_entry *hash_next; // Hash bucket collision chain next
    struct page_cache_entry *hash_prev; // Hash bucket collision chain prev
    struct page_cache_entry *lru_next;  // Global LRU list next
    struct page_cache_entry *lru_prev;  // Global LRU list prev
} page_cache_entry_t;

// Telemetry counters
extern volatile uint64_t page_cache_hits;
extern volatile uint64_t page_cache_misses;
extern volatile uint64_t page_cache_cached_pages;
extern volatile uint64_t page_cache_dirty_pages;
extern volatile uint64_t page_cache_evicted_pages;
extern volatile uint64_t page_cache_readahead_pages;

// Core Page Cache Lifecycle
void page_cache_init(void);
page_cache_entry_t *page_cache_lookup(uint32_t device_id, uint32_t inode_no, uint32_t page_index);
page_cache_entry_t *page_cache_get_or_create(uint32_t device_id, uint32_t inode_no, uint32_t page_index);
void page_cache_mark_dirty(page_cache_entry_t *entry);
void page_cache_truncate_inode(uint32_t device_id, uint32_t inode_no);
void page_cache_invalidate_range(uint32_t device_id, uint32_t inode_no, uint32_t start_idx, uint32_t end_idx);
uint32_t page_cache_evict_clean(uint32_t target_count);
int page_cache_sync(void);

// VFS Integration Functions
int page_cache_read(vfs_inode_t *inode, file_handle_t *file, uint32_t offset, uint32_t size, uint8_t *buffer);
int page_cache_write(vfs_inode_t *inode, file_handle_t *file, uint32_t offset, uint32_t size, const uint8_t *buffer);

#endif // PAGE_CACHE_H
