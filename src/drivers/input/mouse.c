// mouse.c - PS/2 Mouse & Trackpad Driver
#include "mouse.h"
#include "../bus/ports.h"
#include "i2c_hid.h"
#include "../../kernel/sched/task.h"

extern int mouse_x;
extern int mouse_y;
extern int ui_dirty;
extern int screen_width;
extern int screen_height;

extern void print_serial(const char *str);
extern void k_itoa(int n, char *s);
extern void receive_keyboard_byte(uint8_t scancode);

static inline void ps2_io_wait(void) {
  inb(0x80); // standard ~1 microsecond I/O delay
}

static void ps2_wait_input(void) {
  int timeout = 100000;
  while (timeout-- > 0) {
    uint8_t st = inb(0x64);
    if (st == 0xFF)
      return;
    if (!(st & 0x02))
      return;
    ps2_io_wait();
  }
}

// Read command response byte from port 0x60.
// On laptop hardware (especially Lenovo/Synaptics ECs), command ACKs (0xFA), BAT passes (0xAA),
// or Device IDs (0x00/0x03/0x04) arrive in port 0x60 following 0xD4 writes, but bit 5 (0x20)
// on port 0x64 might not be set for synchronous command replies (matching Haiku OS behavior).
// We accept any byte marked with bit 5 OR matching standard PS/2 reply codes as command response,
// while forwarding any normal keystrokes to receive_keyboard_byte() so keys are never lost.
static int ps2_mouse_read_resp(int timeout, uint8_t *out) {
  while (timeout-- > 0) {
    uint8_t status = inb(0x64);
    if (status == 0xFF)
      return 0;
    if (!(status & 0x01)) {
      ps2_io_wait();
      continue;
    }
    uint8_t byte = inb(0x60);
    if ((status & 0x20) || byte == 0xFA || byte == 0xAA || byte == 0x00 ||
        byte == 0x03 || byte == 0x04 || byte == 0xFE || byte == 0xFC) {
      if (out)
        *out = byte;
      return 1;
    } else {
      // Keystroke byte arrived during wait: preserve it!
      receive_keyboard_byte(byte);
    }
  }
  return 0;
}

static void ps2_write_ctrl(uint8_t cmd) {
  ps2_wait_input();
  outb(0x64, cmd);
}

static void ps2_mouse_write(uint8_t data) {
  ps2_wait_input();
  outb(0x64, 0xD4);
  ps2_wait_input();
  outb(0x60, data);
}

// Flush any stale bytes from the 8042 buffer
static void ps2_flush(void) {
  for (int i = 0; i < 64; i++) {
    uint8_t st = inb(0x64);
    if (!(st & 0x01))
      break;
    uint8_t b = inb(0x60);
    if (!(st & 0x20)) {
      receive_keyboard_byte(b);
    }
    ps2_io_wait();
  }
}

// Helper to wait for and consume an ACK (0xFA) or device reply
static int ps2_mouse_expect_ack(const char *cmd_name) {
  uint8_t ack = 0;
  if (ps2_mouse_read_resp(300000, &ack)) {
    if (ack == 0xFA || ack == 0x00 || ack == 0xAA) {
      return 1;
    }
  }
  print_serial("MOUSE: ACK FAIL [");
  print_serial(cmd_name);
  print_serial("] got ");
  char buf[16];
  k_itoa(ack, buf);
  print_serial(buf);
  print_serial("\n");
  return 0;
}

static int ps2_mouse_send_cmd(uint8_t data, const char *name) {
  for (int retry = 0; retry < 3; retry++) {
    ps2_mouse_write(data);
    if (ps2_mouse_expect_ack(name)) {
      return 1;
    }
  }
  return 0;
}

// Global flag
static int has_scroll_wheel = 0;

void init_ps2_mouse(void) {
  uint8_t probe_st = inb(0x64);
  if (probe_st == 0xFF) {
    print_serial("MOUSE: PS/2 Controller not present (open bus 0xFF), skipping.\n");
    return;
  }
  print_serial("MOUSE: Starting Robust Trackpad/Mouse Init...\n");

  // Step 1: Flush stale data
  ps2_flush();

  // Step 2: Read Controller Configuration Byte (CCB).
  // Strictly preserve keyboard configuration and un-gate the mouse port clock & IRQ 12.
  uint8_t ccb = 0;
  ps2_wait_input();
  outb(0x64, 0x20); // Command: Read Configuration Byte
  for (int wait = 0; wait < 100000; wait++) {
    if (inb(0x64) & 0x01) {
      ccb = inb(0x60);
      break;
    }
    ps2_io_wait();
  }

  // If reading CCB timed out or returned 0, use safe default 0x47 (matches Haiku OS ps2_common)
  if (ccb == 0) {
    ccb = 0x47;
  }

  // Un-gate both clocks and enable both IRQs (preserving scancode translation)
  ccb |= 0x03;           // Bit 0 = IRQ 1 (Keyboard), Bit 1 = IRQ 12 (Mouse)
  ccb &= (uint8_t)~0x30; // Clear Bit 4 (enable KB clock) and Bit 5 (enable Mouse clock)
  ccb |= 0x40;           // Bit 6 = Translate Scancodes

  ps2_wait_input();
  outb(0x64, 0x60); // Command: Write Configuration Byte
  ps2_wait_input();
  outb(0x60, ccb);

  // Step 3: Enable both Aux Device (0xA8) and Keyboard Device (0xAE) at controller level
  ps2_write_ctrl(0xA8);
  ps2_write_ctrl(0xAE);

  // Step 4: Device Reset (0xFF)
  ps2_mouse_write(0xFF);
  uint8_t reset_ack = 0;
  if (ps2_mouse_read_resp(500000, &reset_ack)) {
    if (reset_ack == 0xFA) {
      uint8_t bat = 0;
      ps2_mouse_read_resp(500000, &bat);
      uint8_t dev_id = 0;
      ps2_mouse_read_resp(250000, &dev_id);
    }
  }

  // Step 5: Set Defaults (0xF6)
  ps2_mouse_send_cmd(0xF6, "Set Defaults");

  // Step 6: Set Sample Rate (100 packets/sec)
  ps2_mouse_send_cmd(0xF3, "Set Sample Rate");
  ps2_mouse_send_cmd(100, "100 Samples/sec");

  // Step 7: Set Resolution (4 counts/mm)
  ps2_mouse_send_cmd(0xE8, "Set Resolution");
  ps2_mouse_send_cmd(0x02, "Resolution 2");

  // Step 8: Set Scaling 1:1 (0xE6)
  ps2_mouse_send_cmd(0xE6, "Set Scaling 1:1");

  // Step 9: Verify ID (0xF2)
  ps2_mouse_write(0xF2);
  uint8_t mouse_id = 0;
  if (ps2_mouse_read_resp(250000, &mouse_id)) {
    if (mouse_id == 0xFA) {
      ps2_mouse_read_resp(250000, &mouse_id);
    }
    if (mouse_id == 0x03 || mouse_id == 0x04) {
      print_serial("MOUSE: IntelliMouse DETECTED\n");
      has_scroll_wheel = 1;
    } else {
      print_serial("MOUSE: Standard trackpad/mouse (ID ");
      char idbuf[16];
      k_itoa(mouse_id, idbuf);
      print_serial(idbuf);
      print_serial(")\n");
      has_scroll_wheel = 0;
    }
  } else {
    has_scroll_wheel = 0;
  }

  // Step 10: Set Stream Mode (0xEA)
  ps2_mouse_send_cmd(0xEA, "Set Stream Mode");

  // Step 11: Enable Data Reporting (0xF4)
  int rep_ok = ps2_mouse_send_cmd(0xF4, "Enable Reporting");
  if (!rep_ok) {
    // If EC didn't ACK 0xF4, force write 0xF4 directly
    print_serial("MOUSE: Force-writing 0xF4 Enable Reporting...\n");
    ps2_mouse_write(0xF4);
  }

  // Step 12: Register Interrupt Handler (Vector 44 = IRQ 12)
  register_interrupt_handler(44, &mouse_callback);
  print_serial("MOUSE: Trackpad/Mouse Init Complete.\n");

  extern void kernel_diag_band(uint32_t y_start, uint32_t height, uint32_t color);
  kernel_diag_band(418, 3, 0x00FF00); // Lime: PS/2 basic init done

  // Step 13: Probe ACPI for Intel Serial IO I2C Touchpads
  extern void acpi_discover_i2c_devices(void);
  if (!g_i2c_touchpad_active) {
    kernel_diag_band(423, 3, 0x00FFFF); // Cyan: Probing ACPI I2C
    acpi_discover_i2c_devices();
    kernel_diag_band(428, 3, 0xFF00FF); // Magenta: ACPI I2C done
  }
}

uint64_t mouse_callback(registers_t *regs) {
  (void)regs;
  extern volatile uint32_t g_mouse_irq_count;
  g_mouse_irq_count++;
  uint8_t status = inb(0x64);
  if (status == 0xFF)
    return (uint64_t)regs;
  if (status & 0x01) {
    uint8_t byte = inb(0x60);
    if (status & 0x20) {
      receive_mouse_byte(byte);
    } else {
      // Keystroke arrived on IRQ 12 vector: forward to keyboard!
      receive_keyboard_byte(byte);
    }
  }
  return (uint64_t)regs;
}

// Global dispatcher to feed mouse events from any driver (PS/2 or USB HID) to the desktop
void mouse_feed_event(int dx, int dy, int buttons, int scroll) {
  static int last_buttons = 0;
  if (dx != 0 || dy != 0 || buttons != last_buttons || scroll != 0) {
    last_buttons = buttons;

    // Immediately update global mouse coordinates so all rendering contexts
    // (lockscreen, desktop, compositor) reflect movement with zero delay
    extern int mouse_prev_x, mouse_prev_y;
    mouse_prev_x = mouse_x;
    mouse_prev_y = mouse_y;

    extern int mouse_sensitivity;
    int s = mouse_sensitivity > 0 ? mouse_sensitivity : 1;
    int abs_dx = dx < 0 ? -dx : dx;
    int abs_dy = dy < 0 ? -dy : dy;
    int accel = 1;
    if (abs_dx > 4 || abs_dy > 4) accel = 2;
    if (abs_dx > 12 || abs_dy > 12) accel = 3;
    mouse_x += dx * s * accel;
    mouse_y += dy * s * accel; // Standard screen coordinates: +dy moves DOWN, -dy moves UP
    if (mouse_x < 0)
      mouse_x = 0;
    if (mouse_x > screen_width - 12)
      mouse_x = screen_width - 12;
    if (mouse_y < 0)
      mouse_y = 0;
    // Only clicks, scroll, and UI component actions set ui_dirty; raw motion uses fast-path only_mouse cursor
    if (buttons != last_buttons || scroll != 0) {
      ui_dirty = 1;
    }

    msg_t m;
    m.type = MSG_MOUSE_MOVE;
    m.d1 = dx;
    m.d2 = dy;
    m.d3 = buttons;
    m.d4 = scroll;
    msg_send_to_name("desktop", &m);
  }
}

void receive_mouse_byte(uint8_t byte) {
  static uint8_t cycle = 0;
  static uint8_t data[4];
  static uint32_t last_byte_tick = 0;
  extern volatile uint32_t tick;

  // Auto-resync: if more than 200ms (50 ticks at 250Hz) has passed since the last byte,
  // any previous incomplete packet is stale and discarded!
  uint32_t now = tick;
  if (cycle > 0 && (now - last_byte_tick) > 50) {
    cycle = 0;
  }
  last_byte_tick = now;

  // Synchronization check: bit 3 of byte 0 is ALWAYS 1 in standard PS/2 packets
  if (cycle == 0) {
    if (!(byte & 0x08)) {
      return;
    }
  }

  data[cycle++] = byte;

  int packet_size = has_scroll_wheel ? 4 : 3;

  if (cycle >= packet_size) {
    cycle = 0; // Reset for next packet

    // Check for overflow bits (bits 6 and 7). If set, packet is invalid.
    if (data[0] & 0xC0) {
      return;
    }

    // Decode movement (standard 2's complement with sign bit extension)
    int dx = (int)data[1];
    int dy = (int)data[2];
    if (data[0] & 0x10)
      dx -= 256;
    if (data[0] & 0x20)
      dy -= 256;

    int buttons = data[0] & 0x07;
    int scroll = 0;

    if (has_scroll_wheel && packet_size == 4) {
      int8_t z = (int8_t)(data[3] & 0x0F);
      if (z & 0x08)
        z |= 0xF0; // Sign extend 4-bit
      scroll = (int)z;
    }

    // PS/2 reports Cartesian Y (+dy is UP). Negate dy to convert to screen Y (+dy is DOWN).
    mouse_feed_event(dx, -dy, buttons, scroll);
  }
}

void init_mouse(void) {
  // Nothing
}

#include "i2c_hid.c"
