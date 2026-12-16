#ifndef DISK_H
#define DISK_H

#include <stdint.h>

// Storage backend types (priority order: higher = preferred)
typedef enum {
    STORAGE_NONE = 0,
    STORAGE_ATA  = 1,   // Legacy PIO (fallback)
    STORAGE_AHCI = 2,   // SATA DMA
    STORAGE_NVME = 3    // NVMe PCIe (fastest)
} storage_type_t;

// Register a storage backend - only upgrades to higher-priority types
// read_fn:  reads 'count' sectors starting at 'lba' into 'buf', returns 1 on success
// write_fn: writes 'count' sectors starting at 'lba' from 'buf', returns 1 on success
void disk_register_backend(storage_type_t type,
    int (*read_fn)(uint32_t lba, uint32_t count, uint8_t *buf),
    int (*write_fn)(uint32_t lba, uint32_t count, const uint8_t *buf));

// Read/write sectors (dispatches to active backend)
int disk_read_sectors(uint32_t lba, uint32_t count, uint8_t *buffer);
int disk_write_sectors(uint32_t lba, uint32_t count, const uint8_t *buffer);

// Convenience macros (unchanged from original)
#define disk_read_sector(lba, buf)    disk_read_sectors((lba), 1, (buf))
#define disk_write_sector(lba, buf)   disk_write_sectors((lba), 1, (buf))

// Raw (uncached) read/write — used internally by the block cache
int disk_read_sectors_raw(uint32_t lba, uint32_t count, uint8_t *buffer);
int disk_write_sectors_raw(uint32_t lba, uint32_t count, const uint8_t *buffer);

// Diagnostics
storage_type_t disk_get_active_type(void);
const char *disk_get_type_name(void);

#endif
