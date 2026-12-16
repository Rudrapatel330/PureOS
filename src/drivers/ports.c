#include "ports.h"
#include "../kernel/spinlock.h"
#include "../kernel/string.h"
#include "timer.h"
#include <stdarg.h>

static spinlock_irq_t serial_lock = {{0}, 0};
static int serial_lock_initialized = 0;
static int g_com1_present = 1;

#define KLOG_BUF_SIZE (128U * 1024U)
static char g_klog_buf[KLOG_BUF_SIZE];
static uint32_t g_klog_head = 0;
static uint32_t g_klog_total = 0;
static uint8_t g_klog_line_start = 1;

// Output a byte to a port
void outb(uint16_t port, uint8_t val) {
  __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

// Input a byte from a port
uint8_t inb(uint16_t port) {
  uint8_t ret;
  __asm__ volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
  return ret;
}

// Output a word to a port
void outw(uint16_t port, uint16_t val) {
  __asm__ volatile("outw %0, %1" : : "a"(val), "Nd"(port));
}

// Input a word from a port
uint16_t inw(uint16_t port) {
  uint16_t ret;
  __asm__ volatile("inw %1, %0" : "=a"(ret) : "Nd"(port));
  return ret;
}

// Output a long to a port
void outl(uint16_t port, uint32_t val) {
  __asm__ volatile("outl %0, %1" : : "a"(val), "Nd"(port));
}

// Input a long from a port
uint32_t inl(uint16_t port) {
  uint32_t ret;
  __asm__ volatile("inl %1, %0" : "=a"(ret) : "Nd"(port));
  return ret;
}

// Input string word (for ATA)
void insw(uint16_t port, void *addr, uint32_t count) {
  __asm__ volatile("rep insw" : "+D"(addr), "+c"(count) : "d"(port) : "memory");
}

// Output string word (for ATA)
void outsw(uint16_t port, const void *addr, uint32_t count) {
  __asm__ volatile("rep outsw" : "+S"(addr), "+c"(count) : "d"(port));
}

// SERIAL PORT DEBUGGING
#define PORT_COM1 0x3f8

static void serial_ensure_lock(void) {
  if (!serial_lock_initialized) {
    spinlock_irq_init(&serial_lock);
    serial_lock_initialized = 1;
  }
}

void serial_init() {
  outb(PORT_COM1 + 1, 0x00); // Disable all interrupts
  outb(PORT_COM1 + 3, 0x80); // Enable DLAB (set baud rate divisor)
  outb(PORT_COM1 + 0, 0x03); // Set divisor to 3 (lo byte) 38400 baud
  outb(PORT_COM1 + 1, 0x00); //                  (hi byte)
  outb(PORT_COM1 + 3, 0x03); // 8 bits, no parity, one stop bit
  outb(PORT_COM1 + 2, 0xC7); // Enable FIFO, clear them, with 14-byte threshold
  outb(PORT_COM1 + 4, 0x0B); // IRQs enabled, RTS/DSR set
  if (inb(PORT_COM1 + 5) == 0xFF) {
    g_com1_present = 0;
  }
}

void write_serial(char c) {
  // Bochs Debug Port 0xE9 (Writes directly to emulator console/log)
  outb(0xE9, c);

  if (!g_com1_present)
    return;

  // COM1 Output (Wait for transmit empty with timeout; disable if absent)
  uint32_t timeout = 20000;
  while ((inb(PORT_COM1 + 5) & 0x20) == 0 && --timeout > 0)
    ;
  if (timeout > 0) {
    outb(PORT_COM1, c);
  } else {
    g_com1_present = 0;
  }
}

static uint32_t g_klog_len = 0;

static void klog_push_raw(char c) {
  g_klog_buf[g_klog_head] = c;
  g_klog_head = (g_klog_head + 1U) & (KLOG_BUF_SIZE - 1U);
  if (g_klog_len < KLOG_BUF_SIZE)
    g_klog_len++;
  g_klog_total++;
}

static void klog_push_char(char c) {
  if (g_klog_line_start && c != '\n' && c != '\r') {
    uint32_t ms = get_timer_ticks() * 4U;
    char digits[12];
    int d = 0;
    if (ms == 0U) {
      digits[d++] = '0';
    } else {
      while (ms > 0U && d < 10) {
        digits[d++] = (char)('0' + (ms % 10U));
        ms /= 10U;
      }
    }
    klog_push_raw('[');
    for (int pad = d; pad < 6; pad++)
      klog_push_raw(' ');
    for (int i = d - 1; i >= 0; i--)
      klog_push_raw(digits[i]);
    klog_push_raw('m');
    klog_push_raw('s');
    klog_push_raw(']');
    klog_push_raw(' ');
    g_klog_line_start = 0;
  }
  klog_push_raw(c);
  if (c == '\n')
    g_klog_line_start = 1;
}

void print_serial(const char *str) {
  if (!str)
    return;
  serial_ensure_lock();
  spinlock_irq_acquire(&serial_lock);
  while (*str) {
    char c = *str++;
    write_serial(c);
    klog_push_char(c);
  }
  spinlock_irq_release(&serial_lock);
}

void klog_printf(const char *fmt, ...) {
  if (!fmt)
    return;
  char buf[256];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  print_serial(buf);
}

uint32_t klog_copy(char *out, uint32_t max_len) {
  if (!out || max_len == 0U)
    return 0U;
  serial_ensure_lock();
  spinlock_irq_acquire(&serial_lock);
  uint32_t avail = g_klog_len;
  uint32_t start = (avail < KLOG_BUF_SIZE) ? 0U : g_klog_head;
  uint32_t skip = 0U;
  if (avail >= max_len) {
    skip = avail - (max_len - 1U);
  }
  /* Align to next newline if we skipped or wrapped */
  if (avail == KLOG_BUF_SIZE || skip > 0U) {
    while (skip < avail &&
           g_klog_buf[(start + skip) & (KLOG_BUF_SIZE - 1U)] != '\n') {
      skip++;
    }
    if (skip < avail &&
        g_klog_buf[(start + skip) & (KLOG_BUF_SIZE - 1U)] == '\n') {
      skip++;
    }
  }
  uint32_t copied = 0U;
  for (uint32_t i = skip; i < avail && copied < (max_len - 1U); i++) {
    out[copied++] = g_klog_buf[(start + i) & (KLOG_BUF_SIZE - 1U)];
  }
  out[copied] = '\0';
  spinlock_irq_release(&serial_lock);
  return copied;
}

uint32_t klog_copy_tail(char *out, uint32_t max_len, int max_lines,
                        const char *filter) {
  if (!out || max_len == 0U)
    return 0U;
  if (max_lines <= 0)
    max_lines = 1000000;
  serial_ensure_lock();
  spinlock_irq_acquire(&serial_lock);

  uint32_t avail = g_klog_len;
  uint32_t start = (avail < KLOG_BUF_SIZE) ? 0U : g_klog_head;
  uint32_t skip = 0U;
  if (avail == KLOG_BUF_SIZE) {
    while (skip < avail &&
           g_klog_buf[(start + skip) & (KLOG_BUF_SIZE - 1U)] != '\n') {
      skip++;
    }
    if (skip < avail &&
        g_klog_buf[(start + skip) & (KLOG_BUF_SIZE - 1U)] == '\n') {
      skip++;
    }
  }

  int has_filter = (filter && filter[0] != '\0');
  int match_count = 0;
  char line[256];
  int lp = 0;
  for (uint32_t i = skip; i < avail; i++) {
    char c = g_klog_buf[(start + i) & (KLOG_BUF_SIZE - 1U)];
    if (c == '\r')
      continue;
    if (c == '\n') {
      line[lp] = '\0';
      if (lp > 0 && (!has_filter || strcasestr(line, filter) != 0)) {
        match_count++;
      }
      lp = 0;
    } else if (lp < (int)sizeof(line) - 1) {
      line[lp++] = c;
    }
  }
  if (lp > 0) {
    line[lp] = '\0';
    if (!has_filter || strcasestr(line, filter) != 0)
      match_count++;
  }

  int skip_matches = (match_count > max_lines) ? (match_count - max_lines) : 0;
  int seen = 0;
  uint32_t out_pos = 0U;
  lp = 0;
  for (uint32_t i = skip; i < avail && out_pos < (max_len - 1U); i++) {
    char c = g_klog_buf[(start + i) & (KLOG_BUF_SIZE - 1U)];
    if (c == '\r')
      continue;
    if (c == '\n') {
      line[lp] = '\0';
      if (lp > 0 && (!has_filter || strcasestr(line, filter) != 0)) {
        if (seen >= skip_matches) {
          for (int j = 0; j < lp && out_pos < (max_len - 1U); j++)
            out[out_pos++] = line[j];
          if (out_pos < (max_len - 1U))
            out[out_pos++] = '\n';
        }
        seen++;
      }
      lp = 0;
    } else if (lp < (int)sizeof(line) - 1) {
      line[lp++] = c;
    }
  }
  if (lp > 0 && out_pos < (max_len - 1U)) {
    line[lp] = '\0';
    if (!has_filter || strcasestr(line, filter) != 0) {
      if (seen >= skip_matches) {
        for (int j = 0; j < lp && out_pos < (max_len - 1U); j++)
          out[out_pos++] = line[j];
        if (out_pos < (max_len - 1U))
          out[out_pos++] = '\n';
      }
    }
  }
  out[out_pos] = '\0';
  spinlock_irq_release(&serial_lock);
  return out_pos;
}

void klog_clear(void) {
  serial_ensure_lock();
  spinlock_irq_acquire(&serial_lock);
  g_klog_head = 0U;
  g_klog_len = 0U;
  g_klog_line_start = 1U;
  spinlock_irq_release(&serial_lock);
}

uint32_t klog_total_bytes(void) { return g_klog_total; }
