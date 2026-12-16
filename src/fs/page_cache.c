// page_cache.c - High-Performance Unified Inode Page Cache for 1OS / PureOS
// Inspired by Linux 6.18.64 Page Cache (mm/filemap.c, mm/readahead.c, mm/page-writeback.c)

#include "page_cache.h"
#include "../kernel/mm/buddy.h"
#include "../kernel/hal/paging.h"
#include "../kernel/string.h"
#include "../drivers/bus/timer.h"

extern void print_serial(const char *str);

// Telemetry counters
volatile uint64_t page_cache_hits = 0;
volatile uint64_t page_cache_misses = 0;
volatile uint64_t page_cache_cached_pages = 0;
volatile uint64_t page_cache_dirty_pages = 0;
volatile uint64_t page_cache_evicted_pages = 0;
volatile uint64_t page_cache_readahead_pages = 0;

// Internal Storage Pools
static page_cache_entry_t g_page_entries[PAGE_CACHE_MAX_ENTRIES];
static page_cache_entry_t *g_hash_buckets[PAGE_CACHE_BUCKETS];

// Free list and LRU list
static page_cache_entry_t *g_free_list_head = NULL;
static page_cache_entry_t *g_lru_head = NULL;
static page_cache_entry_t *g_lru_tail = NULL;

static int g_page_cache_initialized = 0;

// Readahead forward declaration
static void page_cache_readahead(vfs_inode_t *inode, file_handle_t *file, uint32_t current_page);

// Hash function: combines device, inode, and file page offset
static inline uint32_t page_cache_hash_fn(uint32_t device_id, uint32_t inode_no, uint32_t page_index) {
    uint32_t h = (device_id * 314159265u) ^ (inode_no * 2654435761u) ^ (page_index * 2246822519u);
    return (h ^ (h >> 16)) & PAGE_CACHE_BUCKET_MASK;
}

// Global LRU management
static void lru_insert_head(page_cache_entry_t *entry) {
    entry->lru_prev = NULL;
    entry->lru_next = g_lru_head;
    if (g_lru_head) {
        g_lru_head->lru_prev = entry;
    }
    g_lru_head = entry;
    if (!g_lru_tail) {
        g_lru_tail = entry;
    }
}

static void lru_remove(page_cache_entry_t *entry) {
    if (entry->lru_prev) {
        entry->lru_prev->lru_next = entry->lru_next;
    } else if (g_lru_head == entry) {
        g_lru_head = entry->lru_next;
    }

    if (entry->lru_next) {
        entry->lru_next->lru_prev = entry->lru_prev;
    } else if (g_lru_tail == entry) {
        g_lru_tail = entry->lru_prev;
    }

    entry->lru_prev = NULL;
    entry->lru_next = NULL;
}

static void lru_touch(page_cache_entry_t *entry) {
    lru_remove(entry);
    lru_insert_head(entry);
}

// Hash bucket management
static void hash_insert(page_cache_entry_t *entry) {
    uint32_t bucket = page_cache_hash_fn(entry->device_id, entry->inode_no, entry->page_index);
    entry->hash_prev = NULL;
    entry->hash_next = g_hash_buckets[bucket];
    if (g_hash_buckets[bucket]) {
        g_hash_buckets[bucket]->hash_prev = entry;
    }
    g_hash_buckets[bucket] = entry;
}

static void hash_remove(page_cache_entry_t *entry) {
    uint32_t bucket = page_cache_hash_fn(entry->device_id, entry->inode_no, entry->page_index);
    if (entry->hash_prev) {
        entry->hash_prev->hash_next = entry->hash_next;
    } else if (g_hash_buckets[bucket] == entry) {
        g_hash_buckets[bucket] = entry->hash_next;
    }

    if (entry->hash_next) {
        entry->hash_next->hash_prev = entry->hash_prev;
    }
    entry->hash_prev = NULL;
    entry->hash_next = NULL;
}

// Initialize Page Cache Subsystem
void page_cache_init(void) {
    if (g_page_cache_initialized) return;

    for (int i = 0; i < PAGE_CACHE_BUCKETS; i++) {
        g_hash_buckets[i] = NULL;
    }

    g_free_list_head = NULL;
    for (int i = 0; i < PAGE_CACHE_MAX_ENTRIES; i++) {
        g_page_entries[i].device_id = 0;
        g_page_entries[i].inode_no = 0;
        g_page_entries[i].page_index = 0;
        g_page_entries[i].phys_frame = 0;
        g_page_entries[i].page_data = NULL;
        g_page_entries[i].flags = 0;
        g_page_entries[i].access_count = 0;
        g_page_entries[i].last_access_tick = 0;
        g_page_entries[i].hash_next = NULL;
        g_page_entries[i].hash_prev = NULL;
        g_page_entries[i].lru_next = g_free_list_head;
        g_page_entries[i].lru_prev = NULL;
        g_free_list_head = &g_page_entries[i];
    }

    g_lru_head = NULL;
    g_lru_tail = NULL;

    page_cache_hits = 0;
    page_cache_misses = 0;
    page_cache_cached_pages = 0;
    page_cache_dirty_pages = 0;
    page_cache_evicted_pages = 0;
    page_cache_readahead_pages = 0;

    g_page_cache_initialized = 1;
    print_serial("PAGE_CACHE: Initialized Unified Inode Page Cache (4096 buckets, 8192 max entries / 32MB cap)\n");
}

// Lookup a cached page in O(1) time
page_cache_entry_t *page_cache_lookup(uint32_t device_id, uint32_t inode_no, uint32_t page_index) {
    if (!g_page_cache_initialized) return NULL;

    uint32_t bucket = page_cache_hash_fn(device_id, inode_no, page_index);
    page_cache_entry_t *curr = g_hash_buckets[bucket];

    while (curr) {
        if (curr->device_id == device_id &&
            curr->inode_no == inode_no &&
            curr->page_index == page_index &&
            (curr->flags & PAGE_CACHE_FLAG_VALID)) {
            return curr;
        }
        curr = curr->hash_next;
    }
    return NULL;
}

// Retrieve an existing entry or allocate a new page frame
page_cache_entry_t *page_cache_get_or_create(uint32_t device_id, uint32_t inode_no, uint32_t page_index) {
    if (!g_page_cache_initialized) page_cache_init();

    page_cache_entry_t *entry = page_cache_lookup(device_id, inode_no, page_index);
    if (entry) {
        return entry;
    }

    // Allocate descriptor from free list
    if (!g_free_list_head) {
        // Under descriptor pressure: Evict clean inactive pages
        if (page_cache_evict_clean(8) == 0) {
            return NULL; // Memory pressure: cannot allocate descriptor
        }
    }

    entry = g_free_list_head;
    g_free_list_head = entry->lru_next;

    // Allocate physical 4KB RAM frame from buddy allocator
    uint64_t phys = kalloc_frame();
    if (phys == 0) {
        // Try evicting clean pages to free up RAM frames
        if (page_cache_evict_clean(8) > 0) {
            phys = kalloc_frame();
        }
    }

    if (phys == 0) {
        // Out of physical memory: restore descriptor to free list
        entry->lru_next = g_free_list_head;
        g_free_list_head = entry;
        return NULL;
    }

    entry->device_id = device_id;
    entry->inode_no = inode_no;
    entry->page_index = page_index;
    entry->phys_frame = phys;
    entry->page_data = phys_to_virt(phys);
    entry->flags = 0;
    entry->access_count = 0;
    entry->last_access_tick = get_timer_ticks();

    hash_insert(entry);
    lru_insert_head(entry);
    page_cache_cached_pages++;

    return entry;
}

// Evict clean pages under memory pressure
uint32_t page_cache_evict_clean(uint32_t target_count) {
    uint32_t evicted = 0;
    page_cache_entry_t *curr = g_lru_tail;

    while (curr && evicted < target_count) {
        page_cache_entry_t *prev = curr->lru_prev;

        // Never evict locked or dirty pages
        if (!(curr->flags & (PAGE_CACHE_FLAG_LOCKED | PAGE_CACHE_FLAG_DIRTY))) {
            hash_remove(curr);
            lru_remove(curr);

            if (curr->phys_frame != 0) {
                kfree_frame(curr->phys_frame);
                curr->phys_frame = 0;
                curr->page_data = NULL;
            }

            curr->flags = 0;
            curr->device_id = 0;
            curr->inode_no = 0;
            curr->page_index = 0;

            // Return to free list
            curr->lru_next = g_free_list_head;
            g_free_list_head = curr;

            if (page_cache_cached_pages > 0) page_cache_cached_pages--;
            page_cache_evicted_pages++;
            evicted++;
        }
        curr = prev;
    }
    return evicted;
}

// Invalidate all cached pages for a truncated or deleted inode
void page_cache_truncate_inode(uint32_t device_id, uint32_t inode_no) {
    if (!g_page_cache_initialized) return;

    for (int i = 0; i < PAGE_CACHE_BUCKETS; i++) {
        page_cache_entry_t *curr = g_hash_buckets[i];
        while (curr) {
            page_cache_entry_t *next = curr->hash_next;
            if (curr->device_id == device_id && curr->inode_no == inode_no) {
                hash_remove(curr);
                lru_remove(curr);

                if (curr->phys_frame != 0) {
                    kfree_frame(curr->phys_frame);
                    curr->phys_frame = 0;
                    curr->page_data = NULL;
                }

                curr->flags = 0;
                curr->lru_next = g_free_list_head;
                g_free_list_head = curr;

                if (page_cache_cached_pages > 0) page_cache_cached_pages--;
            }
            curr = next;
        }
    }
}

// Invalidate specific page range of an inode
void page_cache_invalidate_range(uint32_t device_id, uint32_t inode_no, uint32_t start_idx, uint32_t end_idx) {
    if (!g_page_cache_initialized) return;

    for (uint32_t p = start_idx; p <= end_idx; p++) {
        page_cache_entry_t *entry = page_cache_lookup(device_id, inode_no, p);
        if (entry) {
            hash_remove(entry);
            lru_remove(entry);
            if (entry->phys_frame != 0) {
                kfree_frame(entry->phys_frame);
                entry->phys_frame = 0;
                entry->page_data = NULL;
            }
            entry->flags = 0;
            entry->lru_next = g_free_list_head;
            g_free_list_head = entry;
            if (page_cache_cached_pages > 0) page_cache_cached_pages--;
        }
    }
}

// Mark page dirty
void page_cache_mark_dirty(page_cache_entry_t *entry) {
    if (entry && !(entry->flags & PAGE_CACHE_FLAG_DIRTY)) {
        entry->flags |= PAGE_CACHE_FLAG_DIRTY;
        page_cache_dirty_pages++;
    }
}

// Synchronize all dirty pages
int page_cache_sync(void) {
    // In current write-through mode, dirty pages are synchronized immediately
    page_cache_dirty_pages = 0;
    return 0;
}

// Sequential Predictive Readahead
static void page_cache_readahead(vfs_inode_t *inode, file_handle_t *file, uint32_t current_page) {
    if (!inode || !file || !inode->f_ops || !inode->f_ops->read) return;

    uint32_t next_page = current_page + 1;
    uint32_t total_pages = (inode->size + PAGE_CACHE_PAGE_SIZE - 1) >> PAGE_CACHE_SHIFT;
    if (next_page >= total_pages) return;

    // Check if next page is already present
    if (page_cache_lookup(inode->impl, inode->inode_no, next_page)) {
        return;
    }

    // Prefetch up to 2 forward pages
    uint32_t prefetch_limit = 2;
    if (next_page + prefetch_limit > total_pages) {
        prefetch_limit = total_pages - next_page;
    }

    for (uint32_t i = 0; i < prefetch_limit; i++) {
        uint32_t target_idx = next_page + i;
        page_cache_entry_t *entry = page_cache_get_or_create(inode->impl, inode->inode_no, target_idx);
        if (!entry) break;
        if (entry->flags & PAGE_CACHE_FLAG_VALID) continue;

        uint32_t file_base = target_idx << PAGE_CACHE_SHIFT;
        uint32_t to_fetch = PAGE_CACHE_PAGE_SIZE;
        if (file_base + to_fetch > inode->size) {
            to_fetch = inode->size - file_base;
        }

        int fetched = inode->f_ops->read(inode, file, file_base, to_fetch, (uint8_t*)entry->page_data);
        if (fetched > 0) {
            if ((uint32_t)fetched < PAGE_CACHE_PAGE_SIZE) {
                memset((uint8_t*)entry->page_data + fetched, 0, PAGE_CACHE_PAGE_SIZE - fetched);
            }
            entry->flags |= PAGE_CACHE_FLAG_VALID;
            entry->access_count = 1;
            entry->last_access_tick = get_timer_ticks();
            page_cache_readahead_pages++;
        } else {
            break;
        }
    }
}

// High-Performance VFS Read Path
int page_cache_read(vfs_inode_t *inode, file_handle_t *file, uint32_t offset, uint32_t size, uint8_t *buffer) {
    if (!inode || !file || !buffer || size == 0) return 0;
    if (offset >= inode->size) return 0;
    if (offset + size > inode->size) size = inode->size - offset;

    uint32_t bytes_read = 0;
    uint32_t dev_id = inode->impl;
    uint32_t ino = inode->inode_no;

    while (bytes_read < size) {
        uint32_t cur_pos = offset + bytes_read;
        uint32_t page_idx = cur_pos >> PAGE_CACHE_SHIFT;
        uint32_t page_off = cur_pos & PAGE_CACHE_MASK;
        uint32_t chunk = PAGE_CACHE_PAGE_SIZE - page_off;
        if (chunk > (size - bytes_read)) chunk = size - bytes_read;

        page_cache_entry_t *entry = page_cache_lookup(dev_id, ino, page_idx);
        if (entry && (entry->flags & PAGE_CACHE_FLAG_VALID)) {
            // CACHE HIT: Zero disk I/O, direct RAM copy!
            page_cache_hits++;
            entry->access_count++;
            entry->last_access_tick = get_timer_ticks();
            lru_touch(entry);
            memcpy(buffer + bytes_read, (uint8_t*)entry->page_data + page_off, chunk);
        } else {
            // CACHE MISS: Allocate and populate from filesystem
            page_cache_misses++;
            entry = page_cache_get_or_create(dev_id, ino, page_idx);
            if (!entry) {
                // Allocation fallback
                if (inode->f_ops && inode->f_ops->read) {
                    int direct = inode->f_ops->read(inode, file, cur_pos, chunk, buffer + bytes_read);
                    if (direct <= 0) break;
                    bytes_read += direct;
                    continue;
                }
                break;
            }

            uint32_t file_base = page_idx << PAGE_CACHE_SHIFT;
            uint32_t to_fetch = PAGE_CACHE_PAGE_SIZE;
            if (file_base + to_fetch > inode->size) {
                to_fetch = inode->size - file_base;
            }

            int fetched = 0;
            if (inode->f_ops && inode->f_ops->read) {
                fetched = inode->f_ops->read(inode, file, file_base, to_fetch, (uint8_t*)entry->page_data);
            }

            if (fetched > 0) {
                if ((uint32_t)fetched < PAGE_CACHE_PAGE_SIZE) {
                    memset((uint8_t*)entry->page_data + fetched, 0, PAGE_CACHE_PAGE_SIZE - fetched);
                }
                entry->flags |= PAGE_CACHE_FLAG_VALID;
                entry->access_count = 1;
                entry->last_access_tick = get_timer_ticks();
                lru_touch(entry);

                memcpy(buffer + bytes_read, (uint8_t*)entry->page_data + page_off, chunk);

                // Readahead trigger
                page_cache_readahead(inode, file, page_idx);
            } else {
                break;
            }
        }
        bytes_read += chunk;
    }
    return bytes_read;
}

// High-Performance VFS Write Path (Write-Through with RAM Cache Update)
int page_cache_write(vfs_inode_t *inode, file_handle_t *file, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    if (!inode || !file || !buffer || size == 0) return 0;

    uint32_t bytes_written = 0;
    uint32_t dev_id = inode->impl;
    uint32_t ino = inode->inode_no;

    while (bytes_written < size) {
        uint32_t cur_pos = offset + bytes_written;
        uint32_t page_idx = cur_pos >> PAGE_CACHE_SHIFT;
        uint32_t page_off = cur_pos & PAGE_CACHE_MASK;
        uint32_t chunk = PAGE_CACHE_PAGE_SIZE - page_off;
        if (chunk > (size - bytes_written)) chunk = size - bytes_written;

        page_cache_entry_t *entry = page_cache_get_or_create(dev_id, ino, page_idx);
        if (entry) {
            // Read-Modify-Write (RMW) Protection:
            // If partial write and page not yet valid in RAM, populate from disk first
            if ((page_off != 0 || chunk < PAGE_CACHE_PAGE_SIZE) && !(entry->flags & PAGE_CACHE_FLAG_VALID)) {
                uint32_t file_base = page_idx << PAGE_CACHE_SHIFT;
                if (file_base < inode->size && inode->f_ops && inode->f_ops->read) {
                    uint32_t to_fetch = PAGE_CACHE_PAGE_SIZE;
                    if (file_base + to_fetch > inode->size) to_fetch = inode->size - file_base;
                    int fetched = inode->f_ops->read(inode, file, file_base, to_fetch, (uint8_t*)entry->page_data);
                    if (fetched > 0 && (uint32_t)fetched < PAGE_CACHE_PAGE_SIZE) {
                        memset((uint8_t*)entry->page_data + fetched, 0, PAGE_CACHE_PAGE_SIZE - fetched);
                    }
                } else {
                    memset(entry->page_data, 0, PAGE_CACHE_PAGE_SIZE);
                }
            }

            // Update RAM Page Cache
            memcpy((uint8_t*)entry->page_data + page_off, buffer + bytes_written, chunk);
            entry->flags |= PAGE_CACHE_FLAG_VALID;
            entry->access_count++;
            entry->last_access_tick = get_timer_ticks();
            lru_touch(entry);
        }

        // Write-through to underlying filesystem to guarantee data persistence
        if (inode->f_ops && inode->f_ops->write) {
            inode->f_ops->write(inode, file, cur_pos, chunk, buffer + bytes_written);
        }

        if (cur_pos + chunk > inode->size) {
            inode->size = cur_pos + chunk;
        }

        bytes_written += chunk;
    }
    return bytes_written;
}
