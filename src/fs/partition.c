#include "partition.h"
#include "../drivers/storage/disk.h"
#include "../kernel/string.h"

extern void print_serial(const char *);

typedef struct {
    uint8_t boot_indicator;
    uint8_t start_chs[3];
    uint8_t sys_id;
    uint8_t end_chs[3];
    uint32_t start_lba;
    uint32_t total_sectors;
} __attribute__((packed)) mbr_entry_t;

typedef struct {
    uint8_t signature[8];
    uint32_t revision;
    uint32_t header_size;
    uint32_t header_crc32;
    uint32_t reserved;
    uint64_t my_lba;
    uint64_t alt_lba;
    uint64_t first_usable_lba;
    uint64_t last_usable_lba;
    uint8_t disk_guid[16];
    uint64_t part_entry_lba;
    uint32_t num_part_entries;
    uint32_t part_entry_size;
    uint32_t part_entry_crc32;
} __attribute__((packed)) gpt_header_t;

typedef struct {
    uint8_t type_guid[16];
    uint8_t unique_guid[16];
    uint64_t starting_lba;
    uint64_t ending_lba;
    uint64_t attributes;
    uint16_t name[36];
} __attribute__((packed)) gpt_entry_t;

// Standard Microsoft Basic Data Partition GUID (used for FAT32 data partitions)
static const uint8_t basic_data_guid[16] = {
    0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44, 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7
};

uint32_t partition_find_fat(void) {
    uint8_t sector[512];
    
    if (!disk_read_sector(0, sector)) {
        return 0;
    }
    
    // Check for protective MBR (indicates GPT)
    mbr_entry_t *mbr = (mbr_entry_t *)(sector + 446);
    int is_gpt = 0;
    for (int i = 0; i < 4; i++) {
        if (mbr[i].sys_id == 0xEE) {
            is_gpt = 1;
            break;
        }
    }
    
    if (is_gpt) {
        print_serial("PARTITION: GPT Disk Detected\n");
        if (!disk_read_sector(1, sector)) return 0;
        
        gpt_header_t *gpt = (gpt_header_t *)sector;
        if (memcmp(gpt->signature, "EFI PART", 8) != 0) {
            return 0;
        }
        
        uint64_t entries_lba = gpt->part_entry_lba;
        uint32_t num_entries = gpt->num_part_entries;
        
        uint8_t entry_sector[512];
        for (uint32_t i = 0; i < num_entries; i++) {
            uint32_t sector_offset = (i * sizeof(gpt_entry_t)) / 512;
            uint32_t entry_idx = (i * sizeof(gpt_entry_t)) % 512;
            
            if (entry_idx == 0 || i == 0) {
                disk_read_sector((uint32_t)entries_lba + sector_offset, entry_sector);
            }
            
            gpt_entry_t *entry = (gpt_entry_t *)(entry_sector + entry_idx);
            
            // Basic Data Partition
            if (memcmp(entry->type_guid, basic_data_guid, 16) == 0) {
                // Determine if it's the EFI System Partition or the actual Data partition.
                // PureOS data partition should be large, ESP is usually 32MB.
                uint64_t size_mb = ((entry->ending_lba - entry->starting_lba) * 512) / (1024 * 1024);
                if (size_mb > 50) { 
                    print_serial("PARTITION: Found FAT Data GPT Partition\n");
                    return (uint32_t)entry->starting_lba;
                }
            }
        }
    } else {
        print_serial("PARTITION: MBR Disk Detected\n");
        for (int i = 0; i < 4; i++) {
            // 0x0B = FAT32 (CHS), 0x0C = FAT32 (LBA), 0x01/0x04/0x06 = FAT12/16, 0x0E = FAT16 (LBA)
            uint8_t id = mbr[i].sys_id;
            if (id == 0x0B || id == 0x0C || id == 0x01 || id == 0x04 || id == 0x06 || id == 0x0E) {
                print_serial("PARTITION: Found MBR FAT Partition\n");
                return mbr[i].start_lba;
            }
        }
    }
    
    return 0;
}
