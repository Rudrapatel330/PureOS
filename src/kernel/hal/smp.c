#include "smp.h"
#include "../../drivers/timer.h"
#include "../heap.h"
#include "../string.h"
#include "../task.h"
#include "acpi.h"
#include "apic.h"
#include "gdt.h"
#include "isr.h"
#include "paging.h"
#include "idt.h"
#include "tlb.h"

extern uint8_t trampoline_start[];
extern uint8_t trampoline_end[];

#define TRAMPOLINE_ADDR 0x8000
#define IPI_HALT_VECTOR 254
#define OFFSET_PML4 8
#define OFFSET_STACK 16
#define OFFSET_ENTRY 24
#define OFFSET_CPUID 32

static volatile int booted_cpus = 1;
static volatile int scheduler_ready = 0;

extern void print_serial(const char *);
extern void timer_wait(uint32_t ticks);

cpu_core_t cpu_cores[MAX_CPUS];
volatile int active_cpus = 1;
volatile uint32_t cpu_online_mask = 1; // Bit 0 = BSP online
int smp_enabled = 1;

// TLB Shootdown telemetry and cross-core synchronization packet
volatile uint64_t tlb_remote_ipi_sent = 0;
volatile uint64_t tlb_remote_ipi_received = 0;
volatile tlb_shootdown_packet_t g_tlb_shootdown_packet = {0};
static volatile uint32_t tlb_shootdown_locked = 0;

uint64_t tlb_shootdown_isr_handler(registers_t *regs) {
  (void)regs;
  int my_id = get_core_id();
  tlb_remote_ipi_received++;

  uint64_t cur_cr3;
  __asm__ volatile("mov %%cr3, %0" : "=r"(cur_cr3));

  // Check if this shootdown applies to the active address space or kernel global
  if (g_tlb_shootdown_packet.target_cr3 == 0 || g_tlb_shootdown_packet.target_cr3 == cur_cr3) {
    if (g_tlb_shootdown_packet.end_va == TLB_SHOOTDOWN_FULL_FLUSH ||
        (g_tlb_shootdown_packet.end_va - g_tlb_shootdown_packet.start_va) > (32 * 4096)) {
      flush_tlb_local();
    } else {
      uint64_t start = g_tlb_shootdown_packet.start_va & ~0xFFFULL;
      uint64_t end = (g_tlb_shootdown_packet.end_va + 0xFFFULL) & ~0xFFFULL;
      for (uint64_t p = start; p < end; p += 4096) {
        invlpg(p);
        tlb_invlpg_count++;
      }
    }
  }

  __asm__ volatile("mfence" ::: "memory");
  __sync_fetch_and_or(&g_tlb_shootdown_packet.ack_mask, (1 << my_id));

  lapic_eoi();
  return (uint64_t)regs;
}

// removed get_core_id and apic_id_map

// Per-CPU throttle counters to match BSP's ~8ms scheduling quantum
static uint8_t ap_tick_throttle[MAX_CPUS];

static uint64_t lapic_timer_scheduling_handler(registers_t *regs) {
  int core = get_core_id();
  task_t *current = cpu_cores[core].current_task;
  if (current) {
    current->cpu_ticks++;
  }

  // DEBUG: report where a Linux process is when its core timer fires
  if (current && current->is_linux_process && (current->cpu_ticks < 40)) {
    char b[32];
    print_serial("[LXT] core=");
    k_itoa(core, b);
    print_serial(b);
    print_serial(" task=");
    print_serial(current->name);
    print_serial(" pid=");
    k_itoa(current->id, b);
    print_serial(b);
    print_serial(" st=");
    k_itoa((int)current->state, b);
    print_serial(b);
    print_serial(" slice=");
    k_itoa((int)current->slice_remaining, b);
    print_serial(b);
    print_serial(" cs=0x");
    k_itoa_hex((uint32_t)regs->cs, b);
    print_serial(b);
    print_serial(" ss=0x");
    k_itoa_hex((uint32_t)regs->ss, b);
    print_serial(b);
    print_serial(" rip=0x");
    k_itoa_hex((uint32_t)regs->rip, b);
    print_serial(b);
    print_serial("\n");
  }

  uint64_t new_rsp;
  uint8_t t = ++ap_tick_throttle[core];
  // Switch every 2nd fire (~8ms) to match BSP PIT cadence
  if ((t & 1) == 0) {
    new_rsp = task_switch((uint64_t)regs);
    if (new_rsp == 0) new_rsp = (uint64_t)regs;
  } else {
    new_rsp = (uint64_t)regs;
  }

  lapic_eoi();
  return new_rsp;
}

// For AP LAPIC timer: calibrate PIT-based to match ~250Hz (4ms period)
// Throttle 2 → ~8ms per task switch, matching BSP cadence
static uint32_t lapic_timer_initcnt_val = 0;

// Software yield handler (int 49). Does not increment ticks, does not EOI.
static uint64_t software_yield_handler(registers_t *regs) {
  extern uint64_t task_yield(uint64_t current_rsp);
  uint64_t new_rsp = task_yield((uint64_t)regs);
  return (new_rsp != 0) ? new_rsp : (uint64_t)regs;
}

extern void irq16(void);
extern struct idt_ptr idtp;

static void ap_init_percpu(int cpu_num) {
  cpu_cores[cpu_num].apic_id = cpus[cpu_num].apic_id;
  cpu_cores[cpu_num].cpu_number = cpu_num;
  cpu_cores[cpu_num].current_task = 0;
  cpu_cores[cpu_num].tss = 0;
  cpu_cores[cpu_num].lapic_timer_freq = 0;

  gdt_init_cpu(cpu_num);
  idt_load((uint64_t)&idtp);

  lapic_write(LAPIC_TPR, 0x10);
  lapic_write(LAPIC_SIVR, 0x100 | 0xFF);
}

static void ap_scheduler_idle(void) {
  while (1) {
    __asm__ volatile("sti; hlt");
  }
}

static void ap_init_fpu_sse(void) {
  uint64_t cr0, cr4;
  __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
  cr0 &= ~(1ULL << 2); // Clear EM
  cr0 |= (1ULL << 1);  // Set MP
  __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");

  __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
  cr4 |= (1ULL << 9) | (1ULL << 10); // Set OSFXSR | OSXMMEXCPT
  __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
}

void ap_kernel_entry_common(int cpu_num) {
  char buf[2] = {'0' + (cpu_num % 10), 0};
  print_serial("AP: CPU ");
  print_serial(buf);
  print_serial(" is online in Long Mode.\n");

  ap_init_percpu(cpu_num);
  ap_init_fpu_sse();
  paging_init_pat_cpu();

  cpu_state[cpu_num].core_id = cpu_num;
  uint64_t ap_cr3;
  __asm__ volatile("mov %%cr3, %0" : "=r"(ap_cr3));
  cpu_state[cpu_num].current_pml4 = ap_cr3;
  
  // Clear GS selector so the CPU explicitly relies on the MSR base.
  __asm__ volatile("mov $0, %%ax; mov %%ax, %%gs" : : : "rax");

  wrmsr(0xC0000101, (uint64_t)&cpu_state[cpu_num]);
  wrmsr(0xC0000102, (uint64_t)&cpu_state[cpu_num]);

  extern void cpu_power_init_core(void);
  cpu_power_init_core();

  // Initialize syscall MSRs before publishing CPU online
  extern void arch_syscall_init(void);
  arch_syscall_init();

  __asm__ volatile("mfence" ::: "memory");
  if (cpu_num >= 0 && cpu_num < 32) {
    __sync_fetch_and_or(&cpu_online_mask, (1U << cpu_num));
  }
  __asm__ volatile("lock incl %0" : "+m"(booted_cpus));

  print_serial("AP: CPU ");
  print_serial(buf);
  print_serial(" waiting for scheduler...\n");

  while (!scheduler_ready) {
    __asm__ volatile("pause; pause; pause");
  }

  print_serial("AP: CPU ");
  print_serial(buf);
  print_serial(" starting LAPIC timer...\n");

  uint32_t lapic_flags = 48 | 0x20000;
  lapic_write(LAPIC_TIMER_DIV, 0x03);
  lapic_write(LAPIC_TIMER_INITCNT, lapic_timer_initcnt_val);
  lapic_write(LAPIC_LVT_TIMER, lapic_flags);

  __asm__ volatile("sti");
  print_serial("AP: CPU ");
  print_serial(buf);
  print_serial(" scheduler active.\n");

  ap_scheduler_idle();
}

// Calibrate the LAPIC timer on BSP using PIT ticks.
// Sets lapic_timer_initcnt_val so APs fire at ~250Hz (~4ms period).
static void calibrate_lapic_timer(void) {
  extern volatile uint32_t tick;
  extern void print_serial(const char *);
  extern void k_itoa(int, char *);

  // One-shot, masked so no stray interrupt fires during calibration
  lapic_write(LAPIC_LVT_TIMER, 48 | 0x10000);
  lapic_write(LAPIC_TIMER_DIV, 0x03);  // Divide by 16

  // Configure PIT for rate generator (Mode 2) to poll
  outb(0x43, 0x34); 
  outb(0x40, 0xFF);
  outb(0x40, 0xFF);

  // Start LAPIC timer with a large INITCNT
  uint32_t test_initcnt = 0x800000;
  lapic_write(LAPIC_TIMER_INITCNT, test_initcnt);

  // Wait ~40ms using PIT polling
  uint32_t target_ticks = 40 * 1193;
  uint32_t elapsed_pit = 0;
  
  outb(0x43, 0x00);
  uint8_t lo = inb(0x40);
  uint8_t hi = inb(0x40);
  uint16_t last_count = (hi << 8) | lo;
  
  uint32_t pit_timeout = 20000000;
  while (elapsed_pit < target_ticks && --pit_timeout > 0) {
      outb(0x43, 0x00);
      lo = inb(0x40);
      hi = inb(0x40);
      uint16_t count = (hi << 8) | lo;
      
      if (count > last_count) {
          elapsed_pit += last_count + (0xFFFF - count);
      } else {
          elapsed_pit += (last_count - count);
      }
      last_count = count;
  }

  // Restore PIT to 250Hz Square Wave Mode (Mode 3)
  outb(0x43, 0x36);
  uint32_t divisor = 1193180 / 250;
  outb(0x40, divisor & 0xFF);
  outb(0x40, (divisor >> 8) & 0xFF);

  uint32_t remaining = lapic_read(LAPIC_TIMER_CURCNT);
  uint32_t elapsed = test_initcnt - remaining;

  // elapsed counts = 40ms of LAPIC timer ticking at bus_freq/16
  // We want a 4ms target period (250Hz rate before throttle)
  // initcnt_4ms = elapsed * 4 / 40 = elapsed / 10
  lapic_timer_initcnt_val = elapsed / 10;

  // Safety floor: must be > 0
  if (lapic_timer_initcnt_val == 0) lapic_timer_initcnt_val = 1;

  // Debug: print bus frequency
  // bus_freq = elapsed * 16 / 0.040 = elapsed * 400
  uint32_t bus_freq_khz = (elapsed * 400) / 1000;
  char buf[32];
  k_itoa((int)bus_freq_khz, buf);
  print_serial("LAPIC: Calibrated bus ~");
  print_serial(buf);
  print_serial(" kHz, INITCNT=");
  k_itoa((int)lapic_timer_initcnt_val, buf);
  print_serial(buf);
  print_serial("\n");
}

void smp_init(void) {
  // Initialize BSP cpu_state
  cpu_state[0].core_id = 0;
  uint64_t bsp_cr3;
  __asm__ volatile("mov %%cr3, %0" : "=r"(bsp_cr3));
  cpu_state[0].current_pml4 = bsp_cr3;
  
  // Clear GS selector so the CPU explicitly relies on the MSR base.
  __asm__ volatile("mov $0, %%ax; mov %%ax, %%gs" : : : "rax");

  wrmsr(0xC0000101, (uint64_t)&cpu_state[0]);
  wrmsr(0xC0000102, (uint64_t)&cpu_state[0]);

  // Register Software Yield handler (needed for int $49 in both single-core and multi-core)
  register_interrupt_handler(49, software_yield_handler);

  // Register Cross-Core TLB Shootdown IPI handler (Vector 253 = 0xFD)
  register_interrupt_handler(IPI_TLB_SHOOTDOWN_VECTOR, tlb_shootdown_isr_handler);

  if (!smp_enabled) {
    print_serial("SMP: Multi-processor disabled via smp_enabled=0.\n");
    return;
  }

  if (num_cpus <= 1) {
    print_serial("SMP: Only 1 CPU detected. Skipping AP initialization.\n");
    return;
  }

  print_serial("SMP: Initializing Multi-Processor support...\n");

  // Register LAPIC timer handler for SMP scheduling
  register_interrupt_handler(48, lapic_timer_scheduling_handler);

  for (int i = 0; i < num_cpus; i++) {
    cpu_cores[i].apic_id = cpus[i].apic_id;
    cpu_cores[i].cpu_number = i;
    cpu_cores[i].current_task = 0;
    if (i > 0) {
      cpu_cores[i].tss = 0;
    }
    cpu_cores[i].lapic_timer_freq = 0;
  }

  cpu_cores[0].apic_id = cpus[0].apic_id;
  cpu_cores[0].cpu_number = 0;

  size_t trampoline_size =
      (uintptr_t)trampoline_end - (uintptr_t)trampoline_start;
  memcpy((void *)TRAMPOLINE_ADDR, trampoline_start, trampoline_size);

  uint64_t current_pml4_val;
  __asm__ volatile("mov %%cr3, %0" : "=r"(current_pml4_val));

  for (int i = 0; i < num_cpus; i++) {
    if (cpus[i].is_bsp) continue;

    print_serial("SMP: Waking up AP ");
    char buf[2] = {'0' + (i % 10), 0};
    print_serial(buf);
    print_serial(" (APIC ID: ");
    char buf2[4] = {'0' + (cpus[i].apic_id % 10), 0};
    print_serial(buf2);
    print_serial(")\n");

    void *ap_stack = kmalloc(16384);
    if (!ap_stack) {
      print_serial("SMP: OOM allocating AP stack!\n");
      continue;
    }
    uint64_t stack_top = (uintptr_t)ap_stack + 16384;

    *(uint32_t *)(uintptr_t)(TRAMPOLINE_ADDR + OFFSET_PML4) =
        (uint32_t)current_pml4_val;
    *(uint64_t *)(uintptr_t)(TRAMPOLINE_ADDR + OFFSET_STACK) = stack_top;
    *(uint64_t *)(uintptr_t)(TRAMPOLINE_ADDR + OFFSET_ENTRY) =
        (uintptr_t)ap_kernel_entry_common;
    *(uint32_t *)(uintptr_t)(TRAMPOLINE_ADDR + OFFSET_CPUID) = i;

    lapic_send_ipi(cpus[i].apic_id, ICR_INIT | ICR_ASSERT | ICR_LEVEL);
    for (volatile int w = 0; w < 500000; w++) __asm__ volatile("pause");

    lapic_send_ipi(cpus[i].apic_id, ICR_STARTUP | 0x08);
    for (volatile int w = 0; w < 100000; w++) __asm__ volatile("pause");

    lapic_send_ipi(cpus[i].apic_id, ICR_STARTUP | 0x08);
    for (volatile int w = 0; w < 100000; w++) __asm__ volatile("pause");

    int expected_booted = booted_cpus + 1;
    int timeout = 10000000;
    while (booted_cpus < expected_booted && timeout > 0) {
      __asm__ volatile("pause");
      timeout--;
    }
    if (booted_cpus < expected_booted) {
      print_serial("SMP: AP boot timeout, skipping offline CPU.\n");
      kfree(ap_stack);
    }
  }

  print_serial("SMP: AP initialization sequence complete.\n");
}

void smp_start_aps(void) {
  print_serial("SMP: Calibrating LAPIC timer...\n");
  calibrate_lapic_timer();

  print_serial("SMP: Releasing APs into scheduler...\n");
  __asm__ volatile("mfence");
  active_cpus = booted_cpus;
  scheduler_ready = 1;
}

int smp_get_cpu_count(void) { return booted_cpus; }

void smp_tlb_shootdown(uint64_t target_cr3, uint64_t va, uint64_t len) {
  // 1. Always invalidate the local CPU's TLB first
  if (len == TLB_SHOOTDOWN_FULL_FLUSH || len > (32 * 4096)) {
    flush_tlb_local();
  } else {
    flush_tlb_range(va, len);
  }

  // 2. Uniprocessor bypass: zero remote overhead if only 1 CPU active or SMP disabled
  if (!smp_enabled || active_cpus <= 1 || num_cpus <= 1) {
    return;
  }

  // 3. Calculate target CPU mask
  int my_id = get_core_id();
  uint32_t target_mask = 0;

  for (int i = 0; i < num_cpus && i < MAX_CPUS; i++) {
    if (i == my_id) continue;
    if (!(cpu_online_mask & (1U << i))) continue;

    if (target_cr3 == 0) {
      // Kernel global address space is shared by all online APs
      target_mask |= (1 << i);
    } else {
      task_t *t = cpu_cores[i].current_task;
      if (t && t->pagedir) {
        uint64_t task_cr3 = virt_to_phys((uint64_t)t->pagedir);
        if (task_cr3 == target_cr3) {
          target_mask |= (1 << i);
        }
      }
    }
  }

  if (target_mask == 0) {
    return; // No other core is running this address space
  }

  // 4. Acquire shootdown lock; only pulse IF if caller entered with interrupts enabled
  uint64_t caller_rflags;
  __asm__ volatile("pushfq\n" "pop %0" : "=r"(caller_rflags) :: "memory");
  int caller_if = (caller_rflags & (1ULL << 9)) ? 1 : 0;

  while (1) {
    if (__sync_bool_compare_and_swap(&tlb_shootdown_locked, 0, 1)) {
      break;
    }
    if (caller_if) {
      __asm__ volatile("sti; pause; cli");
    } else {
      __asm__ volatile("pause");
    }
  }

  // 5. Populate packet
  g_tlb_shootdown_packet.target_cr3 = target_cr3;
  g_tlb_shootdown_packet.start_va = va;
  g_tlb_shootdown_packet.end_va = (len == TLB_SHOOTDOWN_FULL_FLUSH) ? TLB_SHOOTDOWN_FULL_FLUSH : (va + len);
  g_tlb_shootdown_packet.target_mask = target_mask;
  g_tlb_shootdown_packet.ack_mask = 0;
  g_tlb_shootdown_packet.initiator_cpu = my_id;
  __asm__ volatile("mfence" ::: "memory");

  // 6. Send high-priority IPI to all target cores
  tlb_remote_ipi_sent++;
  lapic_send_ipi_mask(target_mask, ICR_FIXED | ICR_ASSERT | ICR_EDGE | IPI_TLB_SHOOTDOWN_VECTOR);

  // 7. Await acknowledgments with bounded cycle timeout
  uint64_t spins = 0;
  while ((g_tlb_shootdown_packet.ack_mask & target_mask) != target_mask) {
    __asm__ volatile("pause");
    if (++spins > 5000000ULL) {
      break; // Bounded timeout to prevent permanent system freeze
    }
  }

  // 8. Release lock
  __asm__ volatile("mfence" ::: "memory");
  tlb_shootdown_locked = 0;
}

void smp_tlb_shootdown_all(uint64_t target_cr3) {
  smp_tlb_shootdown(target_cr3, 0, TLB_SHOOTDOWN_FULL_FLUSH);
}

static uint64_t smp_halt_isr_handler(registers_t *regs) {
  (void)regs;
  int my_id = get_core_id();
  lapic_eoi();
  __sync_fetch_and_and(&cpu_online_mask, ~(1U << my_id));
  __asm__ volatile("mfence" ::: "memory");
  for (;;) {
    __asm__ volatile("cli; hlt");
  }
  return 0;
}

void smp_halt_other_cpus(void) {
  if (!smp_enabled || num_cpus <= 1 || !local_apic_phys_addr) return;
  int my_id = get_core_id();
  uint32_t others = cpu_online_mask & ~(1U << my_id);
  if (!others) return;

  register_interrupt_handler(IPI_HALT_VECTOR, smp_halt_isr_handler);
  lapic_send_ipi_mask(others, ICR_FIXED | ICR_ASSERT | ICR_EDGE | IPI_HALT_VECTOR);

  uint64_t spins = 0;
  while ((cpu_online_mask & ~(1U << my_id)) != 0 && spins < 5000000ULL) {
    __asm__ volatile("pause");
    spins++;
  }
  print_serial("SMP: AP cores halted for shutdown\n");
}
