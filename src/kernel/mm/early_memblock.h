#ifndef EARLY_MEMBLOCK_H
#define EARLY_MEMBLOCK_H

#include <stdint.h>
#include <stddef.h>

#define EARLY_MEMBLOCK_MAX_REGIONS 128

typedef struct {
    uint64_t base;
    uint64_t size;
    uint32_t type;  // 1 = Usable RAM, 2 = Reserved, 3 = ACPI, etc.
    uint32_t flags;
} early_memblock_region_t;

typedef struct {
    uint32_t count;
    uint64_t total_bytes;
    early_memblock_region_t regions[EARLY_MEMBLOCK_MAX_REGIONS];
} early_memblock_table_t;

extern early_memblock_table_t g_memblock_memory;
extern early_memblock_table_t g_memblock_reserved;
extern uint64_t g_max_phys_addr;

void     early_memblock_init(void);
void     early_memblock_add_memory(uint64_t base, uint64_t size);
void     early_memblock_reserve(uint64_t base, uint64_t size);
uint64_t early_memblock_alloc(uint64_t size, uint64_t align);
uint64_t early_memblock_alloc_range(uint64_t size, uint64_t align, uint64_t min_addr, uint64_t max_addr);
uint64_t early_memblock_alloc_low(uint64_t size, uint64_t align, uint64_t max_addr);
int      early_memblock_is_reserved(uint64_t base, uint64_t size);
uint64_t early_memblock_get_total_ram(void);
uint64_t early_memblock_get_max_phys(void);
void     early_memblock_dump(void);

#endif
