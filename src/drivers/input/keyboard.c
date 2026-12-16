#include "../../kernel/hal/isr.h"
#include "../../kernel/diag/bootlog.h"
#include "../../kernel/sched/task.h"
#include "../../kernel/wm/window.h"
#include <stdint.h>

extern void print_serial(const char *str);

// Port I/O
static inline void outb(uint16_t port, uint8_t val) {
  __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
  uint8_t ret;
  __asm__ volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
  return ret;
}

static inline void ps2_io_wait(void) {
  inb(0x80); // ~1 microsecond I/O delay
}

static inline uint64_t ps2_irq_save(void) {
  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags) :: "memory");
  return rflags;
}

static inline void ps2_irq_restore(uint64_t rflags) {
  __asm__ volatile("push %0; popfq" :: "r"(rflags) : "memory", "cc");
}

// State
int shift_pressed = 0;
int alt_pressed = 0;
int ctrl_pressed = 0;
int super_pressed = 0;
static int super_combo_used = 0;
static int extended_prefix = 0;
int caps_lock = 0;


// Global key held state (indexed by scancode, 1=held, 0=released)
uint8_t key_state[256] = {0};

// Keyboard Buffer
#define KB_BUFFER_SIZE 256
static char kb_buffer[KB_BUFFER_SIZE];
static int kb_head = 0;
static int kb_tail = 0;

void kb_buffer_push(char c) {
  int next = (kb_tail + 1) % KB_BUFFER_SIZE;
  if (next != kb_head) {
    kb_buffer[kb_tail] = c;
    kb_tail = next;
  }
}

char keyboard_getc() {
  if (kb_head == kb_tail)
    return 0;
  char c = kb_buffer[kb_head];
  kb_head = (kb_head + 1) % KB_BUFFER_SIZE;
  return c;
}

int keyboard_has_char() {
  return kb_head != kb_tail;
}

char *keyboard_get_buffer() {
  // Legacy support: returns pointer to the start of the ring buffer (not ideal
  // but avoids breaks)
  return &kb_buffer[kb_head];
}

void keyboard_reset_buffer() { kb_head = kb_tail = 0; }

// Scancodes (US QWERTY)
const char scancode_ascii_lower[] = {
    0,   27,   '1',  '2', '3',  '4', '5', '6', '7', '8', '9', '0', '-',
    '=', '\b', '\t', 'q', 'w',  'e', 'r', 't', 'y', 'u', 'i', 'o', 'p',
    '[', ']',  '\n', 0,   'a',  's', 'd', 'f', 'g', 'h', 'j', 'k', 'l',
    ';', '\'', '`',  0,   '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',',
    '.', '/',  0,    '*', 0,    ' ', 0,   0,   0,   0,   0,   0,   0,
    0,   0,    0,    0,   0,    0,   0,   0,   0,   '-', 0,   0,   0,
    '+', 0,    0,    0,   0,    0,   0,   0,   0,   0,   0,   0};

const char scancode_ascii_upper[] = {
    0,   27,   '!',  '@', '#', '$', '%', '^', '&', '*', '(', ')', '_',
    '+', '\b', '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P',
    '{', '}',  '\n', 0,   'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L',
    ':', '"',  '~',  0,   '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<',
    '>', '?',  0,    '*', 0,   ' ', 0,   0,   0,   0,   0,   0,   0,
    0,   0,    0,    0,   0,   0,   0,   0,   0,   '-', 0,   0,   0,
    '+', 0,    0,    0,   0,   0,   0,   0,   0,   0,   0,   0};

// Keyboard Handler
// Polling Handler
void receive_keyboard_byte(uint8_t scancode) {
  if (scancode == 0xE0) {
    extended_prefix = 1;
    return;
  }
  if (extended_prefix) {
    extended_prefix = 0;
    if (scancode == 0x5B || scancode == 0x5C) {
      super_pressed = 1;
      super_combo_used = 0;
      return;
    } else if (scancode == 0xDB || scancode == 0xDC) {
      super_pressed = 0;
      if (!super_combo_used) {
        // Super key tapped alone -> toggle menu!
        extern void startmenu_show(int x, int y);
        extern int sysmenu_is_active(void);
        extern void sysmenu_toggle(void);
        if (sysmenu_is_active()) {
          sysmenu_toggle();
        } else {
          startmenu_show(0, 0);
        }
      }
      return;
    }

  }

  if (super_pressed && !(scancode & 0x80)) {
    super_combo_used = 1;
  }

  // Track all key held states
  if (scancode & 0x80) {
    key_state[scancode & 0x7F] = 0; // Key released
  } else {
    key_state[scancode] = 1; // Key pressed
  }

  // Check for Shift Key
  if (scancode == 0x2A || scancode == 0x36) {
    shift_pressed = 1;
  } else if (scancode == 0xAA || scancode == 0xB6) {
    shift_pressed = 0;
  }
  // Alt Key
  else if (scancode == 0x38) {
    alt_pressed = 1;
  } else if (scancode == 0xB8) {
    alt_pressed = 0;
    extern int alt_tab_active;
    if (alt_tab_active) {
      alt_tab_active = 0;
      extern int ui_dirty;
      ui_dirty = 1;
    }
  }

  // MouseKeys navigation: Alt + Arrow keys or Alt + WASD (works for both USB & PS/2)
  if (alt_pressed) {
    extern void mouse_feed_event(int dx, int dy, int buttons, int scroll);
    int step = shift_pressed ? 28 : 12;
    if (!(scancode & 0x80)) {
      if (scancode == 0x48 || scancode == 0x11) { // Up Arrow or 'W'
        mouse_feed_event(0, -step, 0, 0);
        return;
      } else if (scancode == 0x50 || scancode == 0x1F) { // Down Arrow or 'S'
        mouse_feed_event(0, step, 0, 0);
        return;
      } else if (scancode == 0x4B || scancode == 0x1E) { // Left Arrow or 'A'
        mouse_feed_event(-step, 0, 0, 0);
        return;
      } else if (scancode == 0x4D || scancode == 0x20) { // Right Arrow or 'D'
        mouse_feed_event(step, 0, 0, 0);
        return;
      } else if (scancode == 0x39 || scancode == 0x1C) { // Space or Enter -> Left Click
        mouse_feed_event(0, 0, 1, 0);
        return;
      }
    } else {
      uint8_t break_code = scancode & 0x7F;
      if (break_code == 0x39 || break_code == 0x1C) {
        mouse_feed_event(0, 0, 0, 0); // Release click
        return;
      }
    }
  }
  // Ctrl Key
  else if (scancode == 0x1D) {
    ctrl_pressed = 1;
  } else if (scancode == 0x9D) {
    ctrl_pressed = 0;
  }

  // MouseKeys click: Alt + Space or Alt + Enter
  if (alt_pressed) {
    extern void mouse_feed_event(int dx, int dy, int buttons, int scroll);
    int click_btn = shift_pressed ? 2 : 1; // Left Click or Right Click (Shift held)
    if (scancode == 0x39 || scancode == 0x1C) { // Space or Enter pressed
      mouse_feed_event(0, 0, click_btn, 0);
      return;
    } else if (scancode == 0xB9 || scancode == 0x9C) { // Space or Enter released
      mouse_feed_event(0, 0, 0, 0);
      return;
    }
  }

  // Ignore Break Codes (Key Release) for other keys
  else if (!(scancode & 0x80)) {
    // Global shortcuts (intercept before window forwarding)
    if (scancode == 0x32) { // M
      if (alt_pressed && shift_pressed) {
        extern int magnifier_enabled;
        magnifier_enabled = !magnifier_enabled;
        extern void compositor_invalidate_rect(int x, int y, int w, int h);
        extern int screen_width, screen_height;
        compositor_invalidate_rect(0, 0, screen_width, screen_height);
        extern int ui_dirty;
        ui_dirty = 1;
        return;
      }
    }
    if (alt_pressed || super_pressed) {
      if (scancode == 0x3E) { // F4
        extern void winmgr_close_active(void);
        winmgr_close_active();
        extern int ui_dirty;
        ui_dirty = 1;
        return;
      }
      if (scancode == 0x0F) { // Tab (Alt+Tab)
        extern void winmgr_cycle_window(void);
        extern int alt_tab_active;
        alt_tab_active = 1;
        winmgr_cycle_window();
        extern int ui_dirty;
        ui_dirty = 1;
        return;
      }
      if (scancode == 0x39) { // Space
        msg_t m;
        m.type = MSG_SHOW_SEARCH;
        msg_send_to_name("desktop", &m);
        return;
      }

      // === Linux Tiling Shortcuts ===
      if (scancode == 0x14) { // T: Cycle Layout Mode (Float -> Master-Stack -> Grid -> Tabbed -> Monocle)
        extern void winmgr_cycle_layout(void);
        winmgr_cycle_layout();
        return;
      }
      if (scancode == 0x21) { // F: Toggle Active Window Float/Tiled
        extern window_t *active_window;
        extern void winmgr_toggle_floating(window_t *);
        winmgr_toggle_floating(active_window);
        return;
      }
      if (scancode == 0x1C) { // Enter / Return: Promote Active Window to Master Slot
        extern window_t *active_window;
        extern void winmgr_promote_master(window_t *);
        winmgr_promote_master(active_window);
        return;
      }
      if (scancode == 0x24) { // J: Next tile (or Swap if Shift held)
        extern void winmgr_focus_next_tile(int);
        extern void winmgr_swap_tile(int);
        if (shift_pressed) winmgr_swap_tile(1);
        else winmgr_focus_next_tile(1);
        return;
      }
      if (scancode == 0x25) { // K: Prev tile (or Swap if Shift held)
        extern void winmgr_focus_next_tile(int);
        extern void winmgr_swap_tile(int);
        if (shift_pressed) winmgr_swap_tile(-1);
        else winmgr_focus_next_tile(-1);
        return;
      }
      if (scancode == 0x23) { // H: Toggle Bottom HUD Menu (Fn+H / Win+H / Alt+H)
        extern void hudmenu_toggle(void);
        hudmenu_toggle();
        return;
      }
      if (scancode == 0x26) { // L: Expand Master Area Ratio
        extern void winmgr_adjust_master_ratio(float);
        winmgr_adjust_master_ratio(+0.05f);
        return;
      }
      if (scancode == 0x22) { // G: Cycle Gaps (12px -> 4px -> 0px)
        extern void winmgr_cycle_gaps(void);
        winmgr_cycle_gaps();
        return;
      }
    }

    // F3 = Mission Control toggle (no modifier needed)
    if (scancode == 0x3D) {
      extern int mission_control_active;
      mission_control_active = !mission_control_active;
      extern int ui_dirty;
      ui_dirty = 1;
      extern void compositor_invalidate_rect(int x, int y, int w, int h);
      extern int screen_width, screen_height;
      compositor_invalidate_rect(0, 0, screen_width, screen_height);
      return;
    }
    if (ctrl_pressed) {
      if (scancode == 0x23) { // Ctrl+H: Toggle Bottom HUD Menu
        extern void hudmenu_toggle(void);
        hudmenu_toggle();
        return;
      }
      if (scancode == 0x0F) { // Tab (Ctrl+Tab)
        extern void winmgr_cycle_window(void);
        winmgr_cycle_window();
        extern int ui_dirty;
        ui_dirty = 1;
        return;
      }
      // Clipboard Shortcuts & Terminal Interrupt (SIGINT)
      if (scancode == 0x2E) { // C
        extern void print_serial(const char *);
        print_serial("KEYBOARD.C: Ctrl+C detected -> SIGINT.\n");
        extern void winmgr_handle_copy(void);
        winmgr_handle_copy();
        extern int signal_send_pid(int pid, int sig);
        signal_send_pid(0, 2 /* SIGINT */);
        return;
      }
      if (scancode == 0x2F) { // V
        extern void print_serial(const char *);
        print_serial("KEYBOARD.C: Ctrl+V detected.\n");
        extern void winmgr_handle_paste(void);
        winmgr_handle_paste();
        return;
      }
      if (scancode == 0x2D) { // X
        extern void print_serial(const char *);
        print_serial("KEYBOARD.C: Ctrl+X detected.\n");
        extern void winmgr_handle_cut(void);
        winmgr_handle_cut();
        return;
      }
      // Workspace switching: Ctrl+Left (previous), Ctrl+Right (next)
      if (scancode == 0x4B) {
        extern void workspace_switch(int);
        extern int workspace_get_current(void);
        int cur = workspace_get_current();
        if (cur > 0)
          workspace_switch(cur - 1);
        return;
      }
      if (scancode == 0x4D) {
        extern void workspace_switch(int);
        extern int workspace_get_current(void);
        extern int workspace_get_count(void);
        int cur = workspace_get_current();
        if (cur < workspace_get_count() - 1)
          workspace_switch(cur + 1);
        return;
      }
    }

    // Lookup ASCII
    char ascii = 0;

    // Special Key Handling
    if (scancode == 0x1C)
      ascii = '\n'; // Enter
    else if (scancode == 0x0E)
      ascii = '\b'; // Backspace
    else if (scancode < sizeof(scancode_ascii_lower)) {
      if (shift_pressed) {
        ascii = scancode_ascii_upper[scancode];
      } else {
        ascii = scancode_ascii_lower[scancode];
      }
    }

    if (ascii != 0 || scancode == 0x1C || scancode == 0x0E) {
      // Push to keyboard buffer
      kb_buffer_push(ascii);

      // Send to window system
      extern int hudmenu_is_active(void);
      if (hudmenu_is_active()) {
        extern int hudmenu_handle_key(int, char);
        hudmenu_handle_key(scancode, ascii);
        return;
      }
      extern int search_active;
      if (search_active) {
        extern void desktop_handle_search_key(int, char);
        desktop_handle_search_key(scancode, ascii);
      } else {
        window_handle_key(scancode, ascii);
      }
    }
    // Special keys (no ASCII) - still forward scancode
    // Arrows: 0x48, 0x4B (Left), 0x4D (Right), 0x50
    // F-Keys: F1-F10 (0x3B-0x44), F11(0x57), F12(0x58)
    else if ((scancode >= 0x3B && scancode <= 0x44) || scancode == 0x57 ||
             scancode == 0x58 || scancode == 0x48 || scancode == 0x4B ||
             scancode == 0x4D || scancode == 0x50 || scancode == 0x49 ||
             scancode == 0x51 || scancode == 0x47 || scancode == 0x4F ||
             scancode == 0x52 || scancode == 0x53) {
      if (scancode == 0x58) { // F12
        extern void debug_shell();
        debug_shell();
        return;
      }
      if (scancode == 0x44) { // F10
        static int p_enabled = 0;
        p_enabled = !p_enabled;
        extern void profiler_enable(int);
        extern void profiler_dump();
        profiler_enable(p_enabled);
        if (!p_enabled)
          profiler_dump();
        return;
      }
      extern int hudmenu_is_active(void);
      if (hudmenu_is_active()) {
        extern int hudmenu_handle_key(int, char);
        hudmenu_handle_key(scancode, 0);
        return;
      }
      extern int search_active;
      if (search_active) {
        extern void desktop_handle_search_key(int, char);
        desktop_handle_search_key(scancode, 0);
      } else {
        window_handle_key(scancode, 0);
      }
    }
    // Print Screen (0x37)
    if (scancode == 0x37) {
      msg_t m;
      m.type = MSG_SCREENSHOT;
      msg_send_to_name("desktop", &m);
      return;
    }
  }
}

// raw_kb_buffer removed in favor of IPC msg_queue
void keyboard_process_queue(void) {
  // Legacy support for manual processing if needed,
  // but now handled by Desktop task message loop
}

// Gate for PS/2 interrupt handlers: while 0, handlers must NOT consume
// output-buffer bytes because the init code is polling for command
// responses (config byte, ACKs). Without this gate the ISR steals those
// bytes and misreads them as scancodes (the 0x67/0x47 in the boot log).
volatile int g_ps2_ready = 0;

// Wait until the controller input buffer is empty (safe to write).
static int ps2_wait_ibf(void) {
  int timeout = 20000;
  while (timeout-- > 0) {
    uint8_t st = inb(0x64);
    if (st == 0xFF) return 0;
    if (!(st & 0x02)) return 1;
    ps2_io_wait();
  }
  return 0;
}

// Wait until the controller output buffer has data.
static int ps2_wait_obf(void) {
  int timeout = 20000;
  while (timeout-- > 0) {
    uint8_t st = inb(0x64);
    if (st == 0xFF) return 0;
    if (st & 0x01) return 1;
    ps2_io_wait();
  }
  return 0;
}

static void kbd_flush_obf(void) {
  int guard = 64;
  while (guard-- > 0) {
    uint8_t st = inb(0x64);
    if (st == 0xFF || !(st & 0x01))
      break;
    (void)inb(0x60);
    ps2_io_wait();
  }
}

// Wait for a non-AUX byte from port 0x60 within a bounded timeout.
static int kbd_wait_byte(uint8_t *out, int timeout) {
  while (timeout-- > 0) {
    uint8_t st = inb(0x64);
    if (st == 0xFF)
      return 0;
    if (st & 0x01) {
      uint8_t data = inb(0x60);
      if (st & 0x20) {
        // AUX byte arrived while polling KBD; discard so it cannot spoof an ACK.
        ps2_io_wait();
        continue;
      }
      if (out)
        *out = data;
      return 1;
    }
    ps2_io_wait();
  }
  return 0;
}

static int ps2_read_ccb(uint8_t *out) {
  for (int attempt = 0; attempt < 2; attempt++) {
    kbd_flush_obf();
    if (!ps2_wait_ibf())
      return 0;
    outb(0x64, 0x20);
    if (kbd_wait_byte(out, 10000))
      return 1;
  }
  return 0;
}

static int ps2_write_ccb(uint8_t val) {
  if (!ps2_wait_ibf())
    return 0;
  outb(0x64, 0x60);
  if (!ps2_wait_ibf())
    return 0;
  outb(0x60, val);
  return 1;
}

// Send a command byte to the keyboard and wait for ACK (0xFA).
// Retries when the keyboard asks for a resend (0xFE).
static int kbd_send_cmd_retries(uint8_t cmd, int max_attempts) {
  for (int attempt = 0; attempt < max_attempts; attempt++) {
    if (!ps2_wait_ibf())
      return 0;
    outb(0x60, cmd);
    uint8_t resp = 0;
    if (!kbd_wait_byte(&resp, 20000))
      continue;
    if (resp == 0xFA)
      return 1;
    if (resp == 0xFE)
      continue; // keyboard requested resend
    // Drain a stray buffered byte (e.g. scancode) in case ACK follows it.
    if (kbd_wait_byte(&resp, 5000) && resp == 0xFA)
      return 1;
  }
  return 0;
}

static int kbd_send_cmd(uint8_t cmd) {
  return kbd_send_cmd_retries(cmd, 3);
}

// Enable PS/2 keyboard scanning via 0xF4, with bounded fallbacks (0xF5->0xF4,
// then 0xFF reset->0xF4 only if the controller/device actually ACKs 0xFF).
static int kbd_activate_scanning(void) {
  if (kbd_send_cmd_retries(0xF4, 2)) {
    bootlog("KBD: scanning enabled (0xF4)");
    return 1;
  }
  if (kbd_send_cmd_retries(0xF5, 1) && kbd_send_cmd_retries(0xF4, 2)) {
    bootlog("KBD: scanning enabled (0xF5+0xF4)");
    return 1;
  }
  if (ps2_wait_ibf()) {
    outb(0x60, 0xFF);
    uint8_t resp = 0;
    if (kbd_wait_byte(&resp, 20000) && resp == 0xFA) {
      uint8_t bat = 0;
      if (kbd_wait_byte(&bat, 600000) && bat == 0xAA) {
        bootlog("KBD: reset OK");
        kbd_send_cmd_retries(0xF6, 1);
        if (kbd_send_cmd_retries(0xF4, 2)) {
          bootlog("KBD: scanning enabled (0xFF+0xF4)");
          return 1;
        }
      } else {
        bootlogf("KBD WARN: reset BAT 0x%x", bat);
      }
    }
  }
  bootlog("KBD WARN: enable scanning failed");
  return 0;
}

// Shared helper to flush 0x60, enable KBD clock & IRQ1 in CCB (preserving
// translation bit 6 and AUX bits), enable KBD port (0xAE), and activate scanning.
static void ps2_kbd_activate_port(const char *phase) {
  uint64_t rflags = ps2_irq_save();
  g_ps2_ready = 0;

  kbd_flush_obf();

  uint8_t ccb = 0;
  int got_ccb = ps2_read_ccb(&ccb);
  if (got_ccb) {
    // Enable KBD clock (clear bit 4), mask IRQ1 during polled command setup,
    // and preserve bit 6 (translation) + AUX bits (bits 1 and 5).
    uint8_t setup_ccb = (uint8_t)(ccb & (uint8_t)~0x11);
    ps2_write_ccb(setup_ccb);
  }

  if (ps2_wait_ibf()) {
    outb(0x64, 0xAE); // Enable first PS/2 port (keyboard)
  }
  kbd_flush_obf();

  int scan_ok = kbd_activate_scanning();

  uint8_t final_ccb = ccb;
  if (got_ccb) {
    // Enable IRQ1 (bit 0) and KBD clock (clear bit 4), preserving bit 6 & AUX bits.
    final_ccb = (uint8_t)((ccb | 0x01) & (uint8_t)~0x10);
    ps2_write_ccb(final_ccb);
  }

  g_ps2_ready = 1;
  ps2_irq_restore(rflags);

  if (got_ccb) {
    bootlogf("PS/2 KBD %s: ccb 0x%x->0x%x scan=%d", phase, ccb, final_ccb, scan_ok);
  } else {
    bootlogf("PS/2 KBD %s: CCB unreadable scan=%d", phase, scan_ok);
  }
}

uint64_t keyboard_handler(registers_t *regs) {
  // Until init completes, leave output-buffer bytes alone: the polled
  // init sequence owns them. irq_handler still EOIs this interrupt.
  if (!g_ps2_ready)
    return (uint64_t)regs;

  uint8_t status = inb(0x64);
  if (status == 0xFF)
    return (uint64_t)regs;

  if (status & 0x01) {
    if (status & 0x20) {
      extern void receive_mouse_byte(uint8_t byte);
      uint8_t aux_byte = inb(0x60);
      receive_mouse_byte(aux_byte);
      return (uint64_t)regs;
    }
    uint8_t scancode = inb(0x60);

    g_kb_irq_count++;
    g_kb_last_scancode = scancode;
    if (g_kb_irq_count <= 12 || (g_kb_irq_count & 0x3F) == 0) {
      bootlogf("KB IRQ #%u sc=0x%x", g_kb_irq_count, scancode);
    }

    // During lockscreen, process directly (bypass IPC for reliability)
    extern int lockscreen_active;
    if (lockscreen_active) {
      receive_keyboard_byte(scancode);
    } else {
      // Normal mode: Send to Desktop thread via IPC
      msg_t m;
      m.type = MSG_KEYBOARD;
      m.d1 = scancode;
      m.d2 = 0;
      msg_send_to_name("desktop", &m);
    }
  }

  return (uint64_t)regs;
}

void init_keyboard() {
  extern int g_is_uefi;
  if (g_is_uefi) {
    uint8_t probe_st = inb(0x64);
    if (probe_st == 0xFF) {
      print_serial("KBD: UEFI boot - PS/2 Controller not present (open bus 0xFF), using USB HID only.\n");
      bootlog("KBD: PS/2 not present (open bus 0xFF)");
      return;
    }
    print_serial("KBD: UEFI boot - activating PS/2 keyboard alongside USB HID...\n");
    register_interrupt_handler(33, keyboard_handler);
    ps2_kbd_activate_port("uefi-init");
    return;
  }

#ifdef PUREOS_MINIMAL_PS2
  {
  // ===== DIAGNOSTIC VARIANT: minimal-touch init (PUREOS_MINIMAL_PS2) =====
  // Hypothesis under test: firmware/EC already left the 8042 fully
  // configured, and our port-disable + reset + CCB churn is what mutes
  // keystroke delivery. We therefore do NOT send 0xAD/0xA7/0xFF/0xF6 and do
  // NOT rewrite clocks or translation bits - we only enable IRQs and ask
  // the device to scan.
  register_interrupt_handler(33, keyboard_handler);

  // Flush anything stale without disabling anything.
  int guard = 100;
  while ((inb(0x64) & 0x01) && guard-- > 0) {
    inb(0x60);
  }

  uint8_t config = 0;
  for (int attempt = 0; attempt < 3; attempt++) {
    ps2_wait_ibf();
    outb(0x64, 0x20);
    if (ps2_wait_obf()) {
      config = inb(0x60);
      break;
    }
  }
  bootlogf("PS/2(min) CCB read: 0x%x", config);
  if (config) {
    config |= 0x03; // IRQ1 + IRQ12 enable; every other bit kept as-is
    ps2_wait_ibf();
    outb(0x64, 0x60);
    ps2_wait_ibf();
    outb(0x60, config);
  } else {
    bootlog("PS/2(min) WARN: CCB unreadable, not touching it");
  }

  if (kbd_send_cmd(0xF4)) {
    bootlogf("KBD: scanning enabled (minimal)");
  } else {
    bootlog("KBD WARN: enable scanning failed (minimal)");
  }

  g_ps2_ready = 1;
  bootlogf("PS/2 minimal init done, config=0x%x", config);
  return;
  }
#endif

  uint8_t probe_st = inb(0x64);
  if (probe_st == 0xFF) {
    print_serial("KBD: PS/2 Controller not present (open bus 0xFF), skipping.\n");
    bootlog("KBD: PS/2 not present (open bus 0xFF)");
    return;
  }

  // Register keyboard interrupt (IRQ 1 = INT 33). Handler stays gated
  // (g_ps2_ready == 0) until init has finished polling the controller.
  register_interrupt_handler(33, keyboard_handler);

  // 1. Disable both devices
  ps2_wait_ibf();
  outb(0x64, 0xAD); // Disable first PS/2 port (keyboard)
  ps2_wait_ibf();
  outb(0x64, 0xA7); // Disable second PS/2 port (mouse)

  // 2. Flush output buffer
  int guard = 100;
  while ((inb(0x64) & 0x01) && guard-- > 0) {
    inb(0x60);
  }

  // 3. Read controller configuration byte (with retries, no silent
  //    fallback that could program a bogus value)
  uint8_t config = 0;
  int got_config = 0;
  for (int attempt = 0; attempt < 3 && !got_config; attempt++) {
    ps2_wait_ibf();
    outb(0x64, 0x20); // Command: Read Configuration Byte
    if (ps2_wait_obf()) {
      config = inb(0x60);
      got_config = 1;
    }
  }
  if (!got_config) {
    // Conservative default: IRQs off, both clocks gated, translation on.
    config = 0x37;
    bootlogf("PS/2 WARN: CCB read failed, using default");
  }
  bootlogf("PS/2 CCB read: 0x%x", config);

  // Setup phase: enable clocks for BOTH ports (keyboard + touchpad),
  // keep interrupts OFF while we configure devices by polling.
  // Keep the translation bit exactly as firmware left it (bit6 set on
  // Lenovo/QEMU firmware: CCB 0x77 -> working builds end with 0x47).
  config &= (uint8_t)~0x30; // enable port1 + port2 clocks
  config &= (uint8_t)~0x03; // IRQ1/IRQ12 off for now

  ps2_wait_ibf();
  outb(0x64, 0x60); // Command: Write Configuration Byte
  ps2_wait_ibf();
  outb(0x60, config);

  // 4. Enable both ports
  ps2_wait_ibf();
  outb(0x64, 0xAE); // Enable first PS/2 port (keyboard)
  ps2_wait_ibf();
  outb(0x64, 0xA8); // Enable second PS/2 port (touchpad)

  // 5. Reset the keyboard and wait for the full handshake:
  //    ACK (0xFA), then BAT result (0xAA = passed).
  ps2_wait_ibf();
  outb(0x60, 0xFF);
  int reset_ok = 0;
  if (ps2_wait_obf()) {
    uint8_t resp = inb(0x60);
    if (resp == 0xFA) {
      // BAT can legitimately take several hundred ms on real hardware,
      // so use a generous timeout instead of the short ACK timeout.
      int timeout = 1000000;
      while (timeout-- > 0) {
        if (inb(0x64) & 0x01) {
          uint8_t bat = inb(0x60);
          if (bat == 0xAA) {
            reset_ok = 1;
          } else {
            bootlogf("KBD WARN: reset BAT failed 0x%x", bat);
          }
          break;
        }
      }
      if (timeout <= 0)
        bootlogf("KBD WARN: reset BAT timeout");
    } else {
      bootlogf("KBD WARN: reset ack failed 0x%x", resp);
    }
  } else {
    bootlogf("KBD WARN: no response to reset");
  }
  if (reset_ok)
    bootlogf("KBD: reset OK");

  // 6. Load defaults (typematic rate etc.)
  if (kbd_send_cmd(0xF6)) {
    bootlogf("KBD: defaults loaded");
  } else {
    bootlogf("KBD WARN: defaults cmd failed");
  }

  // 7. THE FIX: enable scanning. After a reset every PS/2 keyboard is
  // muted until it receives 0xF4 - without this command real hardware
  // never reports key presses again (VMs hide this bug).
  if (kbd_send_cmd(0xF4)) {
    bootlogf("KBD: scanning enabled");
  } else {
    bootlogf("KBD WARN: enable scanning failed");
  }

  // 8. Everything configured - now enable IRQ1 + IRQ12 and ungate handlers.
  config |= 0x03;
  ps2_wait_ibf();
  outb(0x64, 0x60); // Command: Write Configuration Byte
  ps2_wait_ibf();
  outb(0x60, config);

  g_ps2_ready = 1;
  bootlogf("PS/2 init done, config=0x%x", config);
}

void keyboard_post_mouse_rearm(void) {
  uint8_t probe_st = inb(0x64);
  if (probe_st == 0xFF) {
    return;
  }
  ps2_kbd_activate_port("post-mouse");
}
