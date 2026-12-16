// disk.c - Block device abstraction layer with auto-detection
// Dispatches read/write to the best available storage backend:
//   NVMe (fastest) > AHCI/SATA > ATA PIO (fallback)

#include "disk.h"
#include "../bus/ports.h"
#include <stdint.h>

extern void print_serial(const char *str);

#define SECTOR_SIZE 512

// --- Active backend state ---
static storage_type_t active_type = STORAGE_NONE;

static int (*backend_read)(uint32_t lba, uint32_t count, uint8_t *buf) = 0;
static int (*backend_write)(uint32_t lba, uint32_t count, const uint8_t *buf) = 0;

// --- Fallback snapshot (set when ATA registers) ---
static int (*ata_read_fn)(uint32_t lba, uint32_t count, uint8_t *buf) = 0;
static int (*ata_write_fn)(uint32_t lba, uint32_t count, const uint8_t *buf) = 0;

// --- NVMe failure watchdog ---
static int nvme_fail_count = 0;
#define NVME_DEMOTE_THRESHOLD 3

// Fall back to ATA PIO after repeated NVMe failures. Both VDIs are identical,
// so switching backends does not break filesystem consistency.
static void disk_demote_to_ata(void) {
    if (ata_read_fn && ata_write_fn) {
        active_type = STORAGE_ATA;
        backend_read = ata_read_fn;
        backend_write = ata_write_fn;
        nvme_fail_count = 0;
        print_serial("DISK: NVMe failed, falling back to ATA\n");
    }
}

// --- Backend registration ---
void disk_register_backend(storage_type_t type,
    int (*read_fn)(uint32_t lba, uint32_t count, uint8_t *buf),
    int (*write_fn)(uint32_t lba, uint32_t count, const uint8_t *buf))
{
    // Snapshot the ATA backend so we can fall back to it if NVMe wedges.
    if (type == STORAGE_ATA) {
        ata_read_fn = read_fn;
        ata_write_fn = write_fn;
    }

    // Only upgrade to higher-priority backends
    if (type <= active_type) {
        print_serial("DISK: Ignoring lower-priority backend ");
        print_serial(disk_get_type_name());
        print_serial("\n");
        return;
    }

    active_type = type;
    backend_read = read_fn;
    backend_write = 0; // Strictly read-only: no write backend allowed
    nvme_fail_count = 0;

    print_serial("DISK: Backend switched to ");
    // Print after setting active_type so name is correct
    switch (type) {
        case STORAGE_ATA:  print_serial("ATA PIO (legacy)"); break;
        case STORAGE_AHCI: print_serial("AHCI SATA (DMA)"); break;
        case STORAGE_NVME: print_serial("NVMe SSD (PCIe)"); break;
        default:           print_serial("Unknown"); break;
    }
    print_serial("\n");
}

// Count a backend failure and demote to ATA once the threshold is hit.
static void disk_note_failure(void) {
    if (active_type == STORAGE_NVME && ++nvme_fail_count >= NVME_DEMOTE_THRESHOLD) {
        disk_demote_to_ata();
    }
}

// --- Raw (uncached) read/write — called by bcache internals ---
int disk_read_sectors_raw(uint32_t lba, uint32_t count, uint8_t *buffer) {
    if (!buffer) return 0;
    if (count == 0) return 1;
    if ((uint64_t)lba + (uint64_t)count > 0xFFFFFFFFULL) return 0;
    if (!backend_read) {
        print_serial("DISK: ERROR - No storage backend registered!\n");
        return 0;
    }
    int result = backend_read(lba, count, buffer);
    if (!result)
        disk_note_failure();
    else
        nvme_fail_count = 0;
    return result;
}

int disk_write_sectors_raw(uint32_t lba, uint32_t count, const uint8_t *buffer) {
    (void)lba; (void)count; (void)buffer;
    print_serial("DISK: Physical write BLOCKED (Read-only disk protection active)\n");
    return 0;
}

// --- Public read/write (cached) ---
// Single-sector reads go through the block cache for transparent LRU caching.
// Multi-sector reads bypass the cache and go directly to the backend.

extern int bcache_read_block(int drive, uint32_t block_no, uint8_t *buffer, uint32_t block_size);
extern void bcache_invalidate(int drive, uint32_t block_no, uint32_t count);

// Flag set by bcache_init(); before that, reads go straight to backend
static int bcache_ready = 0;
void disk_set_bcache_ready(void) { bcache_ready = 1; }

int disk_read_sectors(uint32_t lba, uint32_t count, uint8_t *buffer) {
    if (!buffer) return 0;
    if (count == 0) return 1;
    if ((uint64_t)lba + (uint64_t)count > 0xFFFFFFFFULL) return 0;
    if (bcache_ready && count == 1) {
        return bcache_read_block(0, lba, buffer, 512);
    }
    // Multi-sector: read raw, then populate cache for each sector
    int result = disk_read_sectors_raw(lba, count, buffer);
    if (result && bcache_ready) {
        // Populate cache with the sectors we just read
        for (uint32_t i = 0; i < count && i < 16; i++) {
            // Only cache first 16 sectors to avoid excessive overhead on large reads
            bcache_read_block(0, lba + i, buffer + i * 512, 512);
        }
    }
    return result;
}

int disk_write_sectors(uint32_t lba, uint32_t count, const uint8_t *buffer) {
    (void)lba; (void)count; (void)buffer;
    print_serial("DISK: Physical write BLOCKED (Read-only disk protection active)\n");
    return 0;
}

// --- Diagnostics ---
storage_type_t disk_get_active_type(void) {
    return active_type;
}

const char *disk_get_type_name(void) {
    switch (active_type) {
        case STORAGE_ATA:  return "ATA";
        case STORAGE_AHCI: return "AHCI";
        case STORAGE_NVME: return "NVMe";
        default:           return "None";
    }
}

