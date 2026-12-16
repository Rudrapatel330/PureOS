#ifndef MEMMAP_H
#define MEMMAP_H

#include <stdint.h>

void memmap_init(void);

extern uint64_t mem_heap_start;
extern uint64_t mem_heap_size;
extern uint64_t mem_frame_start;
extern uint64_t mem_frame_size;
extern uint64_t mem_total_ram;

#endif

