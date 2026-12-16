#include "early_memblock.h"
#include "../string.h"

extern void print_serial(const char *str);
extern void k_itoa_hex(uint32_t n, char s[]);

early_memblock_table_t g_memblock_memory = {0, 0, {{0}}};
early_memblock_table_t g_memblock_reserved = {0, 0, {{0}}};
uint64_t g_max_phys_addr = 0;

void early_memblock_init(void) {
    memset(&g_memblock_memory, 0, sizeof(g_memblock_memory));
    memset(&g_memblock_reserved, 0, sizeof(g_memblock_reserved));
    g_max_phys_addr = 0;
}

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

static void memblock_merge_sorted(early_memblock_table_t *table) {
    if (table->count == 0) {
        table->total_bytes = 0;
        return;
    }

    uint32_t write_idx = 0;
    for (uint32_t i = 1; i < table->count; i++) {
        uint64_t prev_end = table->regions[write_idx].base + table->regions[write_idx].size;
        uint64_t curr_base = table->regions[i].base;
        uint64_t curr_end = curr_base + table->regions[i].size;

        if (curr_base <= prev_end) {
            if (curr_end > prev_end) {
                table->regions[write_idx].size = curr_end - table->regions[write_idx].base;
            }
        } else {
            write_idx++;
            table->regions[write_idx] = table->regions[i];
        }
    }
    table->count = write_idx + 1;

    uint64_t total = 0;
    for (uint32_t i = 0; i < table->count; i++) {
        total += table->regions[i].size;
    }
    table->total_bytes = total;
}

static void memblock_insert_sorted(early_memblock_table_t *table, uint64_t base, uint64_t size, uint32_t type, const char *name) {
    if (size == 0) return;

    // If table is full, check if new range overlaps/touches an existing entry so merge can absorb it
    if (table->count >= EARLY_MEMBLOCK_MAX_REGIONS) {
        uint64_t end = base + size;
        int merged = 0;
        for (uint32_t i = 0; i < table->count; i++) {
            uint64_t r_base = table->regions[i].base;
            uint64_t r_end = r_base + table->regions[i].size;
            if (base <= r_end && end >= r_base) {
                uint64_t new_base = (base < r_base) ? base : r_base;
                uint64_t new_end = (end > r_end) ? end : r_end;
                table->regions[i].base = new_base;
                table->regions[i].size = new_end - new_base;
                merged = 1;
                break;
            }
        }
        if (!merged) {
            print_serial("[EARLY MEMBLOCK] WARNING: ");
            print_serial(name);
            print_serial(" table overflow!\n");
            return;
        }
        memblock_merge_sorted(table);
        return;
    }

    // Find sorted insertion index by base address
    uint32_t pos = table->count;
    while (pos > 0 && table->regions[pos - 1].base > base) {
        table->regions[pos] = table->regions[pos - 1];
        pos--;
    }
    table->regions[pos].base = base;
    table->regions[pos].size = size;
    table->regions[pos].type = type;
    table->regions[pos].flags = 0;
    table->count++;

    memblock_merge_sorted(table);
}

void early_memblock_add_memory(uint64_t base, uint64_t size) {
    if (size == 0) return;

    // Align base up to 4KB, end down to multiple of 4KB
    uint64_t end = base + size;
    base = (base + 0xFFFULL) & ~0xFFFULL;
    end = end & ~0xFFFULL;
    if (base >= end) return;

    memblock_insert_sorted(&g_memblock_memory, base, end - base, 1, "memory");

    if (g_memblock_memory.count > 0) {
        uint32_t last = g_memblock_memory.count - 1;
        g_max_phys_addr = g_memblock_memory.regions[last].base + g_memblock_memory.regions[last].size;
    }
}

void early_memblock_reserve(uint64_t base, uint64_t size) {
    if (size == 0) return;

    // Align base down to 4KB, end up to 4KB
    uint64_t end = (base + size + 0xFFFULL) & ~0xFFFULL;
    base = base & ~0xFFFULL;
    if (base >= end) return;

    memblock_insert_sorted(&g_memblock_reserved, base, end - base, 2, "reserved");
}

int early_memblock_is_reserved(uint64_t base, uint64_t size) {
    uint64_t end = base + size;
    for (uint32_t i = 0; i < g_memblock_reserved.count; i++) {
        uint64_t r_base = g_memblock_reserved.regions[i].base;
        uint64_t r_end  = r_base + g_memblock_reserved.regions[i].size;
        if (base < r_end && end > r_base) {
            return 1; // Overlaps
        }
    }
    return 0;
}

uint64_t early_memblock_alloc_range(uint64_t size, uint64_t align, uint64_t min_addr, uint64_t max_addr) {
    if (size == 0) return 0;
    if (align == 0) align = 4096;
    size = (size + 0xFFFULL) & ~0xFFFULL;

    // Scan top-down from highest eligible region
    for (int i = (int)g_memblock_memory.count - 1; i >= 0; i--) {
        uint64_t reg_start = g_memblock_memory.regions[i].base;
        uint64_t reg_end   = reg_start + g_memblock_memory.regions[i].size;

        if (reg_start >= max_addr || reg_end <= min_addr) continue;
        if (reg_start < min_addr) reg_start = min_addr;
        if (reg_end > max_addr) reg_end = max_addr;

        if (reg_end < size || reg_end - size < reg_start) continue;

        uint64_t candidate = (reg_end - size) & ~(align - 1);
        while (candidate >= reg_start) {
            if (!early_memblock_is_reserved(candidate, size)) {
                early_memblock_reserve(candidate, size);
                return candidate;
            }
            if (candidate < 4096) break;
            candidate -= 4096;
            candidate &= ~(align - 1);
        }
    }

    return 0; // OOM in requested range
}

uint64_t early_memblock_alloc_low(uint64_t size, uint64_t align, uint64_t max_addr) {
    return early_memblock_alloc_range(size, align, 0, max_addr);
}

uint64_t early_memblock_alloc(uint64_t size, uint64_t align) {
    uint64_t ret = early_memblock_alloc_range(size, align, 0, g_max_phys_addr);
    if (!ret) {
        print_serial("[EARLY MEMBLOCK] ERROR: Failed to allocate early block!\n");
    }
    return ret;
}

uint64_t early_memblock_get_total_ram(void) {
    return g_memblock_memory.total_bytes;
}

uint64_t early_memblock_get_max_phys(void) {
    return g_max_phys_addr;
}

void early_memblock_dump(void) {
    print_serial("\n--- EARLY MEMBLOCK TOPOLOGY ---\n");
    print_serial("Usable Memory Regions (count=");
    char buf[16];
    k_itoa(g_memblock_memory.count, buf);
    print_serial(buf);
    print_serial("):\n");

    for (uint32_t i = 0; i < g_memblock_memory.count; i++) {
        print_serial("  RAM [0x");
        print_hex64(g_memblock_memory.regions[i].base);
        print_serial(" - 0x");
        print_hex64(g_memblock_memory.regions[i].base + g_memblock_memory.regions[i].size);
        print_serial("] Size: ");
        uint64_t mb = g_memblock_memory.regions[i].size / (1024 * 1024);
        k_itoa((int)mb, buf);
        print_serial(buf);
        print_serial(" MB\n");
    }

    print_serial("Reserved Memory Regions (count=");
    k_itoa(g_memblock_reserved.count, buf);
    print_serial(buf);
    print_serial("):\n");

    for (uint32_t i = 0; i < g_memblock_reserved.count; i++) {
        print_serial("  RES [0x");
        print_hex64(g_memblock_reserved.regions[i].base);
        print_serial(" - 0x");
        print_hex64(g_memblock_reserved.regions[i].base + g_memblock_reserved.regions[i].size);
        print_serial("] Size: ");
        uint64_t kb = g_memblock_reserved.regions[i].size / 1024;
        k_itoa((int)kb, buf);
        print_serial(buf);
        print_serial(" KB\n");
    }

    print_serial("Total Usable RAM: ");
    uint64_t total_mb = g_memblock_memory.total_bytes / (1024 * 1024);
    k_itoa((int)total_mb, buf);
    print_serial(buf);
    print_serial(" MB | Max Phys: 0x");
    print_hex64(g_max_phys_addr);
    print_serial("\n-------------------------------\n\n");
}
