// tlb.h - TLB invalidation and flush helpers (OSTEP Ch. 18-20)
#ifndef TLB_H
#define TLB_H

#include <stdint.h>

// TLB telemetry counters (defined in hal/paging.c and smp.c)
extern volatile uint64_t tlb_invlpg_count;
extern volatile uint64_t tlb_full_flush_count;
extern volatile uint64_t tlb_context_switch_flush_count;
extern volatile uint64_t tlb_remote_ipi_sent;
extern volatile uint64_t tlb_remote_ipi_received;

#define IPI_TLB_SHOOTDOWN_VECTOR 253
#define TLB_SHOOTDOWN_FULL_FLUSH ((uint64_t)-1)

typedef struct {
  volatile uint64_t target_cr3;     // CR3 of target process (0 = Kernel Global)
  volatile uint64_t start_va;       // Start virtual address
  volatile uint64_t end_va;         // End virtual address (or TLB_SHOOTDOWN_FULL_FLUSH)
  volatile uint32_t target_mask;    // Bitmask of target core IDs
  volatile uint32_t ack_mask;       // Bitmask of acknowledged core IDs
  volatile uint32_t initiator_cpu;  // Core ID of the initiator
} tlb_shootdown_packet_t;

extern volatile tlb_shootdown_packet_t g_tlb_shootdown_packet;

void smp_tlb_shootdown(uint64_t target_cr3, uint64_t va, uint64_t len);
void smp_tlb_shootdown_all(uint64_t target_cr3);

// Invalidate TLB entry for a specific virtual address
static inline void invlpg(uint64_t addr) {
    __asm__ volatile("invlpg (%0)" : : "r"(addr) : "memory");
}

// Local full TLB flush via CR3 reload
static inline void flush_tlb_local(void) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
    tlb_full_flush_count++;
}

// Local full TLB flush including global pages via CR4.PGE toggle (imitate Linux __native_tlb_flush_global)
static inline void flush_tlb_global(void) {
    uint64_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    if (cr4 & (1ULL << 7)) { // CR4.PGE is bit 7
        __asm__ volatile("mov %0, %%cr4" : : "r"(cr4 & ~(1ULL << 7)) : "memory");
        __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
    } else {
        uint64_t cr3;
        __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
        __asm__ volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
    }
    tlb_full_flush_count++;
}

// Invalidate a range of virtual addresses using invlpg
static inline void flush_tlb_range(uint64_t addr, uint64_t len) {
    if (len == 0) return;
    uint64_t start = addr & ~0xFFFULL;
    uint64_t end = (addr + len + 0xFFFULL) & ~0xFFFULL;
    for (uint64_t curr = start; curr < end; curr += 0x1000) {
        invlpg(curr);
        tlb_invlpg_count++;
    }
}

#endif
