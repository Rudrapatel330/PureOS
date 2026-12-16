#include "apic.h"
#include "../../drivers/ports.h"
#include "acpi.h"
#include "ioapic_rust.h"
#include "../bootlog.h"

extern void print_serial(const char *);

static void disable_pic(void) {
  // Disable legacy PIC by masking all interrupts
  outb(0x21, 0xFF);
  outb(0xA1, 0xFF);
}

void lapic_write(uint32_t reg, uint32_t data) {
  if (!local_apic_phys_addr) return;
  // Memory mapped write
  volatile uint32_t *apic =
      (volatile uint32_t *)(uintptr_t)(local_apic_phys_addr + reg);
  *apic = data;
}

uint32_t lapic_read(uint32_t reg) {
  if (!local_apic_phys_addr) return 0;
  // Memory mapped read
  volatile uint32_t *apic =
      (volatile uint32_t *)(uintptr_t)(local_apic_phys_addr + reg);
  return *apic;
}

void lapic_eoi(void) {
  if (!local_apic_phys_addr) return;
  lapic_write(LAPIC_EOI, 0);
}

void lapic_init(void) {
  if (local_apic_phys_addr == 0) {
    print_serial("APIC: Error: Local APIC address not discovered by ACPI\n");
    bootlog("APIC WARN: no LAPIC addr -> PIC-only mode");
    return;
  }

  print_serial("APIC: Initializing Local APIC...\n");
  // PIC will be disabled after IOAPIC is ready

  // Enable APIC via Spurious Interrupt Vector Register
  // Set spurious interrupt vector to 0xFF, and set the APIC Enable bit (bit 8)
  lapic_write(LAPIC_SIVR, 0x100 | 0xFF);

  // Configure timer to mask (we'll keep using PIT or APIC timer later)
  lapic_write(LAPIC_LVT_TIMER, 0x10000); // masked

  // Mask LINT0 since we are using IOAPIC for legacy interrupts
  lapic_write(LAPIC_LVT_LINT0, 0x10000); // Masked
  lapic_write(LAPIC_LVT_LINT1, 0x400); // NMI

  // Mask Error Register
  lapic_write(LAPIC_LVT_ERROR, 0x10000); // masked

  // Clear Error Status Register
  lapic_write(LAPIC_ESR, 0);
  lapic_write(LAPIC_ESR, 0);

  // Ack any pending interrupts
  lapic_write(LAPIC_EOI, 0);

  // Set Task Priority to 0x10 to block APIC vectors < 32 while accepting 32..255 (imitate Linux setup_local_APIC)
  lapic_write(LAPIC_TPR, 0x10);

  print_serial("APIC: Local APIC Initialized & Enabled\n");

  extern uint32_t io_apic_phys_addr;
  if (io_apic_phys_addr) {
    print_serial("APIC: Initializing IOAPIC via Rust...\n");
    // Assuming identity mapping for io_apic_phys_addr, just cast it.
    rs_ioapic_init(io_apic_phys_addr);

    // Route GSI 2 (PIT) to vector 32 on BSP
    int r2 = rs_ioapic_route(2, 32, cpus[0].apic_id, false, false);
    rs_ioapic_set_mask(2, false);

    // Route GSI 1 (Keyboard) to vector 33 on BSP
    int r1 = rs_ioapic_route(1, 33, cpus[0].apic_id, false, false);
    rs_ioapic_set_mask(1, false);

    // Route GSI 12 (Mouse) to vector 44 on BSP
    int r12 = rs_ioapic_route(12, 44, cpus[0].apic_id, false, false);
    rs_ioapic_set_mask(12, false);

    bootlogf("APIC: IOAPIC @0x%x apid=%u routes gsi2=%d gsi1=%d gsi12=%d",
             io_apic_phys_addr, cpus[0].apic_id, r2, r1, r12);

    print_serial("APIC: IOAPIC configured, disabling legacy PIC.\n");
    disable_pic();
  } else {
    bootlog("APIC WARN: no IOAPIC -> PIC stays active");
  }
}

void lapic_send_ipi(uint8_t target_apic_id, uint32_t flags) {
  // Send IPI
  lapic_write(LAPIC_ICR_HIGH, ((uint32_t)target_apic_id) << 24);
  lapic_write(LAPIC_ICR_LOW, flags);

  // Wait for delivery status bit to clear with bounded timeout
  uint32_t timeout = 100000;
  while ((lapic_read(LAPIC_ICR_LOW) & (1 << 12)) && --timeout) {
    __asm__ volatile("pause");
  }
}

void lapic_send_ipi_mask(uint32_t cpu_mask, uint32_t flags) {
  for (int i = 0; i < num_cpus && i < MAX_CPUS; i++) {
    if (cpu_mask & (1 << i)) {
      lapic_send_ipi(cpus[i].apic_id, flags);
    }
  }
}

void lapic_timer_init(uint32_t freq) {
  if (local_apic_phys_addr == 0) return;
  if (freq < 18) freq = 18;
  if (freq > 1000) freq = 1000;

  extern uint64_t get_tsc_freq_ms(void);
  uint64_t tsc_ms = get_tsc_freq_ms();
  if (tsc_ms == 0) tsc_ms = 2000000; // 2.0 GHz default fallback

  // 1. Mask timer during calibration
  lapic_write(LAPIC_LVT_TIMER, 0x10000);
  lapic_write(LAPIC_TIMER_DIV, 0x03); // Divide by 16

  // 2. Calibrate against TSC for 10ms
  lapic_write(LAPIC_TIMER_INITCNT, 0xFFFFFFFF);
  uint32_t lo, hi;
  __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
  uint64_t tsc_start = ((uint64_t)hi << 32) | lo;
  uint64_t tsc_target = tsc_start + tsc_ms * 10;
  while (1) {
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t tsc_cur = ((uint64_t)hi << 32) | lo;
    if (tsc_cur >= tsc_target) break;
    __asm__ volatile("pause");
  }

  uint32_t remaining = lapic_read(LAPIC_TIMER_CURCNT);
  uint32_t elapsed_10ms = 0xFFFFFFFF - remaining;
  uint32_t initcnt = 0;
  if (elapsed_10ms > 0 && elapsed_10ms < 0xF0000000) {
    initcnt = (elapsed_10ms * (1000 / freq)) / 10;
  }
  if (initcnt < 1000) {
    initcnt = 6000; // 24MHz crystal / 16 / 250 = 6000
  }

  print_serial("APIC: Starting BSP Local APIC Timer (Vector 32, Periodic)...\n");
  char buf[32];
  extern void k_itoa(int, char *);
  k_itoa((int)initcnt, buf);
  print_serial("APIC: Timer INITCNT=");
  print_serial(buf);
  print_serial("\n");

  lapic_write(LAPIC_TIMER_DIV, 0x03);
  lapic_write(LAPIC_TIMER_INITCNT, initcnt);
  // Vector 32, Periodic mode (bit 17 = 0x20000)
  lapic_write(LAPIC_LVT_TIMER, 32 | 0x20000);
}

void apic_mask_all(void) {
  // 1. Disable IOAPIC before LAPIC (matches Linux native_machine_shutdown)
  extern uint32_t io_apic_phys_addr;
  if (io_apic_phys_addr) {
    for (uint8_t gsi = 0; gsi < 24; gsi++) {
      if (rs_ioapic_set_mask(gsi, true) < 0) break;
    }
  }

  // 2. Mask Local APIC LVTs and raise TPR
  if (local_apic_phys_addr) {
    lapic_write(LAPIC_LVT_TIMER, 0x10000);
    lapic_write(LAPIC_LVT_LINT0, 0x10000);
    lapic_write(LAPIC_LVT_LINT1, 0x10000);
    lapic_write(LAPIC_LVT_ERROR, 0x10000);
    lapic_write(LAPIC_TPR, 0xFF);
    lapic_write(LAPIC_EOI, 0);
  }

  // 3. Ensure legacy PIC is masked
  disable_pic();
}

