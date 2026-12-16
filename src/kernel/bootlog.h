#ifndef BOOTLOG_H
#define BOOTLOG_H

#include <stdint.h>

void bootlog(const char *msg);
void bootlogf(const char *fmt, ...);
int bootlog_count(void);
const char *bootlog_line(int index);

extern volatile uint32_t g_kb_irq_count;
extern volatile uint32_t g_xhci_irq_count;
extern volatile uint8_t g_kb_last_scancode;
extern volatile uint8_t g_ps2_status_snapshot;

/* ==== Bare-metal keyboard diagnostics (Phase A) ==== */
extern volatile uint32_t g_mouse_irq_count;   /* IRQ12 deliveries          */
extern volatile uint32_t g_obf_events;        /* any byte drained from OBF */
extern volatile uint32_t g_aux_flagged;       /* of those, bit5-set bytes  */
extern volatile uint32_t g_timer_raw_irqs;    /* IRQ0 deliveries on BSP    */

#define PS2_TAP_RING 8
typedef struct {
  uint8_t status;
  uint8_t data;
} ps2_sample_t;

extern ps2_sample_t g_ps2_tap[PS2_TAP_RING];
void ps2_tap_push(uint8_t status, uint8_t data);
/* Copy up to max samples oldest-first; returns how many were copied. */
int ps2_tap_snapshot(ps2_sample_t *out, int max);

#endif
