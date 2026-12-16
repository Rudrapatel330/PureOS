#include "memmap.h"
#include "early_memblock.h"
#include "../../boot/boot_info.h"
#include "heap.h"
#include "../string.h"

extern void print_serial(const char *);
extern void k_itoa(int n, char s[]);
extern void k_itoa_hex(uint32_t n, char s[]);

typedef struct {
    uint64_t base_addr;
    uint64_t length;
    uint32_t type;
    uint32_t ext_attr;
} __attribute__((packed)) e820_entry_t;

// UEFI 2.10 Section 7.2 Memory Descriptor Layout
typedef struct {
    uint32_t type;
    uint32_t pad;
    uint64_t physical_start;
    uint64_t virtual_start;
    uint64_t number_of_pages;
    uint64_t attribute;
} __attribute__((packed)) efi_memory_descriptor_t;

#define FRAME_REGION_MIN  0x08000000ULL // 128 MB minimum fallback
#define HEAP_MIN_SIZE     0x10000000ULL // 256 MB minimum heap
#define KERNEL_RESERVE_TOP 0x04000000ULL // 64 MB minimum reserve (protects kernel, BSS, and boot structures)
#define EARLY_IDENTITY_LIMIT 0x40000000ULL // 1 GB early identity-mapped ceiling

extern char _kernel_end[];

uint64_t mem_heap_start = HEAP_START_DEFAULT;
uint64_t mem_heap_size = 0x14000000ULL; // Default 320 MB (0x4000000 to 0x18000000)
uint64_t mem_frame_start = 0x18000000ULL; // Default 128 MB (0x18000000 to 0x20000000)
uint64_t mem_frame_size = 0x08000000ULL;
uint64_t mem_total_ram = 0;

static void print_hex64_local(uint64_t val) {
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

static int memblock_memory_contains(uint64_t start, uint64_t size) {
    uint64_t end = start + size;
    for (uint32_t i = 0; i < g_memblock_memory.count; i++) {
        uint64_t r_start = g_memblock_memory.regions[i].base;
        uint64_t r_end = r_start + g_memblock_memory.regions[i].size;
        if (start >= r_start && end <= r_end) {
            return 1;
        }
    }
    return 0;
}

static void find_safe_heap_region(uint64_t min_addr, uint64_t target_size,
                                  uint64_t *out_start, uint64_t *out_size) {
    // Fast-path: preserve standard [min_addr, min_addr + target_size) if completely usable & unreserved
    if (min_addr + target_size <= EARLY_IDENTITY_LIMIT &&
        memblock_memory_contains(min_addr, target_size) &&
        !early_memblock_is_reserved(min_addr, target_size)) {
        *out_start = min_addr;
        *out_size = target_size;
        return;
    }

    // Fallback: scan usable RAM in [min_addr, EARLY_IDENTITY_LIMIT) subtracting sorted reserved regions
    uint64_t best_start = 0;
    uint64_t best_size = 0;

    for (uint32_t i = 0; i < g_memblock_memory.count; i++) {
        uint64_t u_start = g_memblock_memory.regions[i].base;
        uint64_t u_end = u_start + g_memblock_memory.regions[i].size;

        if (u_end <= min_addr || u_start >= EARLY_IDENTITY_LIMIT) continue;
        if (u_start < min_addr) u_start = min_addr;
        if (u_end > EARLY_IDENTITY_LIMIT) u_end = EARLY_IDENTITY_LIMIT;

        uint64_t cursor = u_start;
        for (uint32_t r = 0; r < g_memblock_reserved.count; r++) {
            uint64_t r_start = g_memblock_reserved.regions[r].base;
            uint64_t r_end = r_start + g_memblock_reserved.regions[r].size;

            if (r_end <= cursor) continue;
            if (r_start >= u_end) break;

            if (r_start > cursor) {
                uint64_t gap = r_start - cursor;
                if (gap > best_size) {
                    best_start = cursor;
                    best_size = gap;
                }
            }
            if (r_end > cursor) cursor = r_end;
            if (cursor >= u_end) break;
        }

        if (cursor < u_end) {
            uint64_t gap = u_end - cursor;
            if (gap > best_size) {
                best_start = cursor;
                best_size = gap;
            }
        }
    }

    if (best_size > 0) {
        if (best_size > target_size) best_size = target_size;
        best_size &= ~0xFFFULL;
        *out_start = best_start;
        *out_size = best_size;
        print_serial("MEMMAP: Relocated/resized Kernel Heap to avoid reserved collision.\n");
        return;
    }

    print_serial("MEMMAP: WARNING - No verified unreserved heap region found; using conservative fallback.\n");
    *out_start = min_addr;
    *out_size = 0x04000000ULL;
}

void memmap_init(void) {
    early_memblock_init();

    // 1. Reserve early critical architecture memory:
    // First 1MB: Real-mode IVT, BDA, EBDA, Video/BIOS ROM (0xA0000-0xFFFFF), SMP trampoline at 0x8000
    early_memblock_reserve(0, 0x100000ULL);

    // Kernel text, data, BSS (exact linker _kernel_end) and at least KERNEL_RESERVE_TOP (64MB)
    uint64_t kernel_virt_end = (uint64_t)(uintptr_t)_kernel_end;
    uint64_t kernel_phys_end = (kernel_virt_end > 0xC0000000ULL)
                                   ? ((kernel_virt_end - 0xC0000000ULL + 0xFFFULL) & ~0xFFFULL)
                                   : KERNEL_RESERVE_TOP;
    uint64_t reserve_top = (kernel_phys_end > KERNEL_RESERVE_TOP) ? kernel_phys_end : KERNEL_RESERVE_TOP;
    early_memblock_reserve(0x100000ULL, reserve_top - 0x100000ULL);

    boot_info_t *info = get_boot_info();
    if (info && info->magic == BOOT_INFO_MAGIC) {
        // Reserve Linear Framebuffer if provided
        uint64_t fb_addr = ((uint64_t)info->fb_addr_hi << 32) | info->fb_addr_lo;
        if (fb_addr) {
            uint64_t fb_size = (uint64_t)info->fb_pitch * info->fb_height;
            if (fb_size < 16 * 1024 * 1024) fb_size = 16 * 1024 * 1024; // At least 16MB
            early_memblock_reserve(fb_addr, fb_size);
        }

        // Explicitly reserve ACPI RSDP page if provided by bootloader
        if (info->rsdp_addr != 0) {
            early_memblock_reserve(info->rsdp_addr, 4096ULL);
        }

        // For UEFI boots: reserve RAM-resident data partition and memory map buffer
        if (info->boot_method == BOOT_METHOD_UEFI) {
            if (info->data_present && info->data_size > 0) {
                uint64_t dbase = ((uint64_t)info->data_addr_hi << 32) | info->data_addr_lo;
                if (dbase) {
                    early_memblock_reserve(dbase, (uint64_t)info->data_size);
                }
            }

            if (info->memory_map_addr && info->memory_map_entries && info->memory_map_entry_size) {
                early_memblock_reserve((uint64_t)info->memory_map_addr,
                                       (uint64_t)info->memory_map_entries * info->memory_map_entry_size);
            }
        }
    }

    if (!info || info->magic != BOOT_INFO_MAGIC || info->memory_map_entries == 0 ||
        info->memory_map_entry_size == 0 || info->memory_map_addr == 0) {
        print_serial("MEMMAP: No memory map provided, using conservative defaults.\n");
        early_memblock_add_memory(0x100000ULL, 0x1FE00000ULL); // ~512 MB fallback
        mem_total_ram = early_memblock_get_total_ram();
        return;
    }

    print_serial("MEMMAP: E820/EFI Memory Map Entries: ");
    char buf[16];
    k_itoa(info->memory_map_entries, buf);
    print_serial(buf);
    print_serial("\n");

    uint8_t *map = (uint8_t *)(uintptr_t)info->memory_map_addr;

    for (uint32_t i = 0; i < info->memory_map_entries; i++) {
        uint64_t base = 0;
        uint64_t length = 0;
        int usable = 0;

        if (info->boot_method == BOOT_METHOD_BIOS) {
            e820_entry_t *entry = (e820_entry_t *)(map + i * info->memory_map_entry_size);
            base = entry->base_addr;
            length = entry->length;
            if (entry->type == 1) usable = 1;
        } else if (info->boot_method == BOOT_METHOD_UEFI) {
            efi_memory_descriptor_t *desc = (efi_memory_descriptor_t *)(map + i * info->memory_map_entry_size);
            uint32_t uefi_type = desc->type;
            base = desc->physical_start;
            length = desc->number_of_pages * 4096ULL;

            // Reclaim BootServices & Conventional memory as usable RAM (Linux x86-stub.c pattern)
            // Type 7 = EfiConventionalMemory
            // Type 3 = EfiBootServicesCode
            // Type 4 = EfiBootServicesData
            if (uefi_type == 7 || uefi_type == 3 || uefi_type == 4) {
                usable = 1;
            }
        }

        if (usable) {
            early_memblock_add_memory(base, length);
        } else {
            // Reserve non-RAM regions (ACPI, NVS, MMIO, device-reserved)
            if (base != 0 || length != 0) {
                early_memblock_reserve(base, length);
            }
        }
    }

    mem_total_ram = early_memblock_get_total_ram();

    // Configure the low-memory kernel heap using collision-free memblock verification
    uint64_t heap_avail = (mem_total_ram > reserve_top) ? (mem_total_ram - reserve_top) : 0;
    uint64_t target_heap_size;
    if (heap_avail > 0x1C000000ULL) {
        target_heap_size = 0x1C000000ULL; // 448 MB heap
    } else if (heap_avail > HEAP_MIN_SIZE) {
        target_heap_size = (heap_avail / 2) & ~0xFFFULL;
    } else {
        target_heap_size = 0x04000000ULL; // 64 MB minimum
    }

    find_safe_heap_region(reserve_top, target_heap_size, &mem_heap_start, &mem_heap_size);

    // Reserve the heap memory in memblock so early allocations don't collide
    early_memblock_reserve(mem_heap_start, mem_heap_size);

    // Frame region starts after heap and extends across all remaining RAM
    mem_frame_start = mem_heap_start + mem_heap_size;
    if (g_max_phys_addr > mem_frame_start) {
        mem_frame_size = g_max_phys_addr - mem_frame_start;
    } else {
        mem_frame_size = 0x08000000ULL; // 128 MB default
    }

    early_memblock_dump();

    print_serial("MEMMAP: Configured Kernel Heap [0x");
    print_hex64_local(mem_heap_start);
    print_serial(" - 0x");
    print_hex64_local(mem_heap_start + mem_heap_size);
    print_serial("]\n");

    print_serial("MEMMAP: Configured Frame Region [0x");
    print_hex64_local(mem_frame_start);
    print_serial(" - 0x");
    print_hex64_local(mem_frame_start + mem_frame_size);
    print_serial("]\n");
}
