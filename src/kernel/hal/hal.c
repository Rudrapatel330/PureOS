#include "hal.h"
#include "../smp.h"
#include "acpi.h"
#include "apic.h"
#include "cpu.h"
#include "string.h"

extern void print_serial(const char *str);

void hal_init_early() {
  // Initialize GS base MSR to point at BSP cpu_state BEFORE any %gs access.
  // On real hardware, UEFI firmware leaves GS base pointing at unmapped
  // firmware memory; any %gs:offset dereference would triple-fault.
  extern cpu_state_t cpu_state[];
  cpu_state[0].core_id = 0;
  __asm__ volatile("mov $0, %%ax; mov %%ax, %%gs" : : : "rax");
  uint64_t gs_val = (uint64_t)&cpu_state[0];
  __asm__ volatile("wrmsr" : : "c"(0xC0000101),
                   "a"((uint32_t)gs_val), "d"((uint32_t)(gs_val >> 32)));
  __asm__ volatile("wrmsr" : : "c"(0xC0000102),
                   "a"((uint32_t)gs_val), "d"((uint32_t)(gs_val >> 32)));

  print_serial("HAL: Core arch initialization...\n");
  gdt_init();
  idt_init();
  isr_install();
}

extern void kernel_diag_band(uint32_t y_start, uint32_t height, uint32_t color);

void hal_init() {
  print_serial("HAL: Full hardware initialization...\n");

  paging_init();
  kernel_diag_band(235, 15, 0x4B0082); // Indigo: Paging initialized & CR3 switched

  acpi_init();
  kernel_diag_band(250, 15, 0xFFFF00); // Yellow: ACPI parsed (MADT/FADT)

  pic_init();
  lapic_init();
  smp_init();
  kernel_diag_band(265, 15, 0xFF8800); // Orange: APIC & SMP initialized

  print_serial("HAL: Layer Initialized.\n");
}

void hal_enable_interrupts() { __asm__ volatile("sti"); }

void hal_disable_interrupts() { __asm__ volatile("cli"); }

void hal_halt() { __asm__ volatile("hlt"); }
