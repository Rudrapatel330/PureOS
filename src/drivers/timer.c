// timer.c
#include "timer.h"
#include "../kernel/hal/isr.h"
#include "../kernel/profiler.h"
#include "../kernel/string.h"
#include "../kernel/task.h"
#include "../kernel/bootlog.h"
#include "../kernel/hang.h"
#include "ports.h"
#include "../kernel/hal/atomic.h"
#include "../kernel/hal/cpu.h"
volatile uint32_t tick = 0;
uint32_t sys_ticks = 0; // Aliased for legacy animation support

static uint64_t tsc_freq_ms = 0;
static uint64_t tsc_boot_start = 0;

static inline uint64_t rdtsc(void) {
  uint32_t lo, hi;
  __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
  return ((uint64_t)hi << 32) | lo;
}

uint32_t get_timer_ticks() {
  if (tsc_freq_ms > 0) {
    uint64_t tsc_now = rdtsc();
    if (tsc_boot_start == 0) tsc_boot_start = tsc_now;
    uint32_t tsc_ticks = (uint32_t)((tsc_now - tsc_boot_start) / (tsc_freq_ms * 4));
    if (tsc_ticks > tick) {
      tick = tsc_ticks;
      sys_ticks = tsc_ticks;
    }
  }
  return tick;
}

void calibrate_tsc() {
  // 1. Try CPUID Leaf 0x16 (Processor Frequency Information)
  uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
  __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0), "c"(0));
  if (eax >= 0x16) {
    uint32_t base_mhz = 0;
    __asm__ volatile("cpuid" : "=a"(base_mhz), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x16), "c"(0));
    if (base_mhz >= 400 && base_mhz <= 10000) {
      tsc_freq_ms = (uint64_t)base_mhz * 1000ULL;
      extern void print_serial(const char *);
      print_serial("TSC: Calibrated via CPUID leaf 0x16: ");
      char buf[32];
      k_itoa((uint32_t)tsc_freq_ms, buf);
      print_serial(buf);
      print_serial(" cycles/ms\n");
      return;
    }
  }

  // 2. Fallback: Calibrate via PIT Channel 2 (PC speaker timer, port 0x42 / 0x61)
  // Disable interrupts during measurement so preemption cannot distort the result!
  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));

  uint8_t orig_61 = inb(0x61);
  outb(0x61, (orig_61 & ~0x02) | 0x01); // Disable speaker (bit 1), enable Channel 2 gate (bit 0)

  // Configure Channel 2: Mode 0 (interrupt on terminal count), binary 16-bit
  outb(0x43, 0xB0);

  // Set count for 30ms (30 * 1193.182 = 35795 ticks)
  uint16_t count = 35795;
  outb(0x42, (uint8_t)(count & 0xFF));
  outb(0x42, (uint8_t)((count >> 8) & 0xFF));

  // Reset gate to start counting: toggle bit 0 low then high
  outb(0x61, orig_61 & ~0x03);
  outb(0x61, (orig_61 & ~0x02) | 0x01);

  uint64_t tsc_start = rdtsc();

  // Poll port 0x61 bit 5 (Channel 2 OUT goes high when counter reaches 0)
  uint32_t pit_timeout = 50000000;
  while ((inb(0x61) & 0x20) == 0 && --pit_timeout > 0) {
    __asm__ volatile("pause");
  }

  uint64_t tsc_end = rdtsc();

  // Restore original port 0x61 state
  outb(0x61, orig_61);

  // Restore interrupt flag
  __asm__ volatile("push %0; popfq" :: "r"(rflags));

  uint32_t ms_elapsed = 30;
  if (tsc_end > tsc_start) {
    tsc_freq_ms = (tsc_end - tsc_start) / ms_elapsed;
  }
  if (tsc_freq_ms < 500000 || tsc_freq_ms > 10000000) {
    tsc_freq_ms = 2000000; // Sensible default: 2.0 GHz
  }

  extern void print_serial(const char *);
  print_serial("TSC: Calibrated via PIT Ch2: ");
  char buf[32];
  k_itoa((uint32_t)tsc_freq_ms, buf);
  print_serial(buf);
  print_serial(" cycles/ms\n");
}

uint64_t get_timer_ms_hires() {
  if (tsc_freq_ms > 0) {
    uint64_t tsc_now = rdtsc();
    if (tsc_boot_start == 0) tsc_boot_start = tsc_now;
    return (tsc_now - tsc_boot_start) / tsc_freq_ms;
  }
  return (uint64_t)tick * 4; // Stable PIT timer (250Hz = 4ms per tick)
}

uint64_t get_timer_ns_hires() {
  if (tsc_freq_ms > 0) {
    uint64_t tsc_now = rdtsc();
    if (tsc_boot_start == 0) tsc_boot_start = tsc_now;
    uint64_t delta = tsc_now - tsc_boot_start;
    uint64_t ms = delta / tsc_freq_ms;
    uint64_t rem_cycles = delta % tsc_freq_ms;
    return ms * 1000000ULL + (rem_cycles * 1000000ULL) / tsc_freq_ms;
  }
  return (uint64_t)tick * 4000000ULL;
}

// Expose the calibrated TSC frequency (cycles per millisecond) so IRQ-off
// code (e.g. bounded spinlock timeouts) can measure real elapsed time even
// when the PIT tick cannot advance.
uint64_t get_tsc_freq_ms() { return tsc_freq_ms; }

static uint64_t timer_callback(registers_t *regs) {
  if (get_core_id() != 0) {
    extern void lapic_eoi(void);
    lapic_eoi();
    return (uint64_t)regs;
  }

  g_timer_raw_irqs++;
  atomic_inc(&tick);
  atomic_inc(&sys_ticks);
  int did_tick = 1;
    
    // Service xHCI event ring: hardware pin INTx interrupts are kept disabled
    // to prevent accidental-PIC lockups on laptop hardware, so the event ring
    // is serviced here via timer tick polling at 250 Hz.
    extern uint64_t rust_xhci_handle_irq(const void *regs);
    rust_xhci_handle_irq(NULL);

#ifndef PUREOS_OS_OWNS_XHCI
    // PS/2 Keyboard polling fallback: On real hardware, IRQ1 may not be routed
    // properly through IOAPIC. Poll the i8042 controller directly.
    // Throttle to every 2nd tick (125Hz) to halve VM-exit overhead from
    // inb(0x60)/inb(0x64) while remaining very responsive.
    if ((tick & 1) == 0)
    {
      extern void receive_keyboard_byte(uint8_t scancode);
      extern int lockscreen_active;
      uint8_t status = inb(0x64);
      // Diagnostic drain: read up to 8 pending bytes per tick REGARDLESS of
      // the AUX flag so OBF can never clog. Every byte is recorded in the tap
      // ring; bit5-set bytes are routed to the mouse parser (its sync filter
      // rejects garbage), clean bytes go to the keyboard pipeline.
      for (int i = 0; i < 8 && (status & 0x01); i++) {
        uint8_t scancode = inb(0x60);
        g_obf_events++;
        ps2_tap_push(status, scancode);
        if (status & 0x20) {
          extern void receive_mouse_byte(uint8_t byte);
          g_aux_flagged++;
          receive_mouse_byte(scancode);
        } else {
          g_kb_last_scancode = scancode;
          if (lockscreen_active) {
            receive_keyboard_byte(scancode);
          } else {
            msg_t m;
            m.type = MSG_KEYBOARD;
            m.d1 = scancode;
            m.d2 = 0;
            m.d3 = 0;
            m.d4 = 0;
            m.ptr = 0;
            msg_send_to_name("desktop", &m);
          }
        }
        status = inb(0x64);
      }
    }
#endif

  // Sample the instruction pointer for the profiler (only when enabled)
  extern int profiler_is_enabled(void);
  if (profiler_is_enabled()) {
    profiler_sample(regs);
  }

  task_t *current = get_current_task();
  if (current) {
    current->cpu_ticks++;
  }

  // --- Hang watchdog: the desktop reports a heartbeat once per main-loop
  // iteration. If it has been silent for HANG_STALL_MS the whole system is
  // stalled (livelock/deadlock on shared lwip/audio state) and we recover.
  if (did_tick && (tick % 125 == 0)) { // every 500ms
    extern uint64_t get_last_heartbeat_ms(void);
    extern void hang_recover(void);
    static uint64_t last_recover_ms = 0;
    uint64_t hb = get_last_heartbeat_ms();
    uint64_t now = get_timer_ms_hires();
    if (hb > 0 && now > hb + HANG_STALL_MS &&
        now > last_recover_ms + HANG_RECOVER_MIN_GAP_MS) {
      last_recover_ms = now;
      hang_recover();
    }
  }

  // Only the core that processed the tick should handle the global stats/switch
  if (did_tick && tick % 250 == 0) {
    extern void update_cpu_stats(void);
    update_cpu_stats();
  }

  // Always send EOI to Local APIC so periodic interrupts continue
  extern void lapic_eoi(void);
  lapic_eoi();

  // Check expired sleepers on EVERY tick with O(1) sorted head peek
  if (did_tick) {
    extern void task_check_sleepers_ns(uint64_t now_ns);
    task_check_sleepers_ns(get_timer_ns_hires());
  }

  // Trigger task switch every 2 ticks (8ms at 250Hz)
  if (did_tick && tick % 2 == 0) {
    extern void mlfq_boost_all(void);
    mlfq_boost_all();
    return task_switch((uint64_t)regs);
  }

  return (uint64_t)regs;
}

void init_timer(uint32_t freq) {
  register_interrupt_handler(32, &timer_callback);

  // Hardened: Ensure frequency is within reasonable bounds (18Hz to 1000Hz)
  if (freq < 18)
    freq = 18;
  if (freq > 1000)
    freq = 1000;

  uint32_t divisor = 1193180 / freq;

  outb(0x43, 0x36);
  uint8_t l = (uint8_t)(divisor & 0xFF);
  uint8_t h = (uint8_t)((divisor >> 8) & 0xFF);

  outb(0x40, l);
  outb(0x40, h);

  // Initialize BSP Local APIC Timer on Vector 32 so modern UEFI hardware ticks!
  extern void lapic_timer_init(uint32_t freq);
  lapic_timer_init(freq);
}

void timer_wait(uint32_t ticks) {
  task_t *t = get_current_task();
  if (t) {
    extern int task_sleep_ns(uint64_t duration_ns, int is_abstime, uint64_t *rem_ns_out);
    task_sleep_ns((uint64_t)ticks * 4000000ULL, 0, 0);
  } else {
    uint32_t start_tick = tick;
    while (tick < start_tick + ticks) {
      __asm__ volatile("pause");
    }
  }
}

// Wrapper to support legacy/external drivers
void sleep(uint32_t ticks) { timer_wait(ticks); }
