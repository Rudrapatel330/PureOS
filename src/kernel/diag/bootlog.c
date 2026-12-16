#include "bootlog.h"
#include "../string.h"

extern void print_serial(const char *str);

#define BOOTLOG_MAX_LINES 32
#define BOOTLOG_LINE_LEN 96

static char log_lines[BOOTLOG_MAX_LINES][BOOTLOG_LINE_LEN];
static int lines_written = 0;
static int next_slot = 0;

volatile uint32_t g_kb_irq_count = 0;
volatile uint32_t g_xhci_irq_count = 0;
volatile uint8_t g_kb_last_scancode = 0;
volatile uint8_t g_ps2_status_snapshot = 0;

/* ==== Bare-metal keyboard diagnostics (Phase A) ==== */
volatile uint32_t g_mouse_irq_count = 0;
volatile uint32_t g_obf_events = 0;
volatile uint32_t g_aux_flagged = 0;
volatile uint32_t g_timer_raw_irqs = 0;

ps2_sample_t g_ps2_tap[PS2_TAP_RING];
static int tap_write = 0;   /* next slot to overwrite */
static int tap_valid = 0;   /* number of valid samples (saturates at ring size) */

void ps2_tap_push(uint8_t status, uint8_t data) {
  g_ps2_tap[tap_write].status = status;
  g_ps2_tap[tap_write].data = data;
  tap_write = (tap_write + 1) % PS2_TAP_RING;
  if (tap_valid < PS2_TAP_RING)
    tap_valid++;
}

int ps2_tap_snapshot(ps2_sample_t *out, int max) {
  int start = (tap_valid < PS2_TAP_RING) ? 0 : tap_write;
  int n = (tap_valid < max) ? tap_valid : max;
  for (int i = 0; i < n; i++) {
    out[i] = g_ps2_tap[(start + i) % PS2_TAP_RING];
  }
  return n;
}

void bootlog(const char *msg) {
  if (!msg)
    return;

  print_serial("[BL] ");
  print_serial(msg);
  print_serial("\n");

  int i = 0;
  while (msg[i] != '\0' && msg[i] != '\n' && i < BOOTLOG_LINE_LEN - 1) {
    log_lines[next_slot][i] = msg[i];
    i++;
  }
  log_lines[next_slot][i] = '\0';

  next_slot = (next_slot + 1) % BOOTLOG_MAX_LINES;
  if (lines_written < BOOTLOG_MAX_LINES)
    lines_written++;
}

void bootlogf(const char *fmt, ...) {
  char tmp[BOOTLOG_LINE_LEN];
  va_list args;
  va_start(args, fmt);
  vsnprintf(tmp, sizeof(tmp), fmt, args);
  va_end(args);
  bootlog(tmp);
}

int bootlog_count(void) { return lines_written; }

const char *bootlog_line(int index) {
  if (index < 0 || index >= lines_written)
    return 0;
  int oldest = (lines_written < BOOTLOG_MAX_LINES) ? 0 : next_slot;
  return log_lines[(oldest + index) % BOOTLOG_MAX_LINES];
}
