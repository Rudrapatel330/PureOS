#ifndef BOOT_INFO_H
#define BOOT_INFO_H

#include <stdint.h>

#define BOOT_INFO_ADDR  0x6000
#define BOOT_INFO_MAGIC 0x505552454F530000ULL  // "PUREOS\0\0"

#define BOOT_METHOD_BIOS 0
#define BOOT_METHOD_UEFI 1

typedef struct {
    uint64_t magic;              // BOOT_INFO_MAGIC
    uint32_t boot_method;        // 0=BIOS, 1=UEFI
    uint32_t fb_addr_lo;         // Framebuffer physical address (low 32)
    uint32_t fb_addr_hi;         // Framebuffer physical address (high 32)
    uint32_t fb_width;           // Framebuffer width in pixels
    uint32_t fb_height;          // Framebuffer height in pixels
    uint32_t fb_pitch;           // Bytes per scanline
    uint32_t fb_bpp;             // Bits per pixel
    uint32_t memory_map_addr;    // Physical address of E820/UEFI memory map
    uint32_t memory_map_entries; // Number of entries
    uint32_t memory_map_entry_size; // Size of each entry
    uint32_t data_addr_lo;       // Physical address of RAM-resident data partition (low 32)
    uint32_t data_addr_hi;       // Physical address of RAM-resident data partition (high 32)
    uint32_t data_size;          // Size of the data partition image in bytes
    uint32_t data_present;       // 1 = bootloader loaded a data partition into RAM
    uint64_t rsdp_addr;          // Physical address of ACPI RSDP (if found via UEFI)
    uint32_t fb_red_mask;        // Red color mask (Linux screen_info pattern)
    uint32_t fb_green_mask;      // Green color mask
    uint32_t fb_blue_mask;       // Blue color mask
    uint32_t fb_pixel_format;    // Pixel format: 0=RGB, 1=BGR, 2=Bitmask
    uint8_t  reserved[168];      // Pad to exactly 256 bytes (88 bytes header + 168 bytes reserved = 256)
} __attribute__((packed)) boot_info_t;

_Static_assert(sizeof(boot_info_t) == 256, "boot_info_t must be exactly 256 bytes");
typedef char __boot_info_size_check[(sizeof(boot_info_t) == 256) ? 1 : -1];

extern boot_info_t g_boot_info;
extern boot_info_t *g_boot;

boot_info_t *get_boot_info(void);
void copy_boot_info(boot_info_t *src);

#endif
