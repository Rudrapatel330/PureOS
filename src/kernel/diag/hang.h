#ifndef HANG_H
#define HANG_H

#include <stdint.h>

// How long the desktop may go without a heartbeat before the watchdog treats
// the system as stalled.
#define HANG_STALL_MS 2000

// Minimum gap between two hang recoveries (avoids a recovery storm).
#define HANG_RECOVER_MIN_GAP_MS 5000

// Best-effort recovery from a system-wide stall (livelock/deadlock on shared
// lwip/audio state). Called from the timer IRQ (core 0). IRQ-safe: no
// blocking calls, no heap allocation. Stops the longest-stuck app task and
// resets shared locks so the desktop can continue.
void hang_recover(void);

#endif
