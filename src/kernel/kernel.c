#include "../boot/boot_info.h"
#include "bootlog.h"
#include "../drivers/bga.h"
#include "../drivers/es1370.h"
#include "../drivers/keyboard.h"
#include "../drivers/mouse.h"
#include "../drivers/pci.h"
#include "../drivers/pcnet.h"
#include "../drivers/speaker.h"
#include "../drivers/timer.h"
#include "../drivers/vmsvga.h"
#include "../drivers/wifi.h"
#include "../fs/fs.h"
#include "../net/net.h"
#include "clipboard.h"
#include "compositor.h"
#include "config.h"
#include "desktop.h"
#include "hal/gfx_device.h"
#include "hal/hal.h"
#include "hal/paging.h"
#include "heap.h"
#include "memmap.h"
#include "io.h"
#include "ipc.h"
#include "profiler.h"
#include "screen.h"
#include "smp.h"
#include "string.h"
#include "task.h"
#include "theme.h"
#include "window.h"
#include "workspace.h"
#include <stdint.h>


extern void videoplayer_update();
extern void camera_init();
extern void camera_update();
extern void camera_app_update();
extern void usb_init();
extern void usb_poll();

// Forward declarations
void exit(int status);
void process_input_queue(void);
void print_serial(const char *str);

// Globals
uint32_t *framebuffer = (uint32_t *)0xE0000000;
window_t *sysmon_win = 0;
uint32_t *real_lfb = (uint32_t *)0xE0000000;
uint32_t *backbuffer = 0;
volatile uint64_t desktop_idle_cycles = 0;
int g_is_uefi = 0;

// Isolated kernel BSS copy of boot information (imitate Linux copy_bootdata)
boot_info_t g_boot_info;
boot_info_t *g_boot = &g_boot_info;

void copy_boot_info(boot_info_t *src) {
  if (!src || src->magic != BOOT_INFO_MAGIC) {
    src = (boot_info_t *)BOOT_INFO_ADDR;
  }
  if (src && src->magic == BOOT_INFO_MAGIC) {
    memcpy(&g_boot_info, src, sizeof(boot_info_t));
    print_serial("BOOT: boot_info_t isolated into kernel BSS\n");
  } else {
    print_serial("BOOT: WARNING - Invalid boot_info_t magic!\n");
    memset(&g_boot_info, 0, sizeof(boot_info_t));
  }
}

boot_info_t *get_boot_info(void) {
  if (g_boot_info.magic == BOOT_INFO_MAGIC) {
    return &g_boot_info;
  }
  return (boot_info_t *)BOOT_INFO_ADDR;
}

static inline uint64_t rdtsc_local(void) {
  uint32_t lo, hi;
  __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
  return ((uint64_t)hi << 32) | lo;
}

int screen_width = SCREEN_WIDTH;
int screen_height = SCREEN_HEIGHT;
int screen_pitch = SCREEN_WIDTH * 4;
int screen_bpp = SCREEN_BPP;
int ui_dirty = 1;

// Optimization globals
int last_mouse_x = -1;
int last_mouse_y = -1;
int redraw_pending = 0;

// FPS Counter
int frame_count = 0;
int last_second = 0;

// Mouse globals
int mouse_sensitivity = 1; // Reduced for VirtualBox stability
int mouse_x = 800;
int mouse_y = 450;
int current_cursor_type = 0; // 0 = default, 1 = resize

// Scroll state
#define SCROLL_WHEEL_DELTA 120
#define SCROLL_TIMEOUT_MS 200

typedef struct {
  int accumulated_delta;
  uint32_t last_event_time;
  int scroll_direction;
} scroll_state_t;

static scroll_state_t g_scroll_state = {0, 0, 0};

void flush_scroll_accumulator() {
  g_scroll_state.accumulated_delta = 0;
  g_scroll_state.scroll_direction = 0;
}

void process_scroll_event(int raw_delta) {
  g_scroll_state.accumulated_delta += raw_delta;

  int direction = (raw_delta > 0) ? 1 : -1;
  if (direction != g_scroll_state.scroll_direction) {
    flush_scroll_accumulator();
    g_scroll_state.accumulated_delta = raw_delta;
    g_scroll_state.scroll_direction = direction;
  }

  while (abs(g_scroll_state.accumulated_delta) >= SCROLL_WHEEL_DELTA) {
    int step = (g_scroll_state.accumulated_delta > 0) ? SCROLL_WHEEL_DELTA
                                                      : -SCROLL_WHEEL_DELTA;

    winmgr_handle_scroll(mouse_x, mouse_y, step);

    g_scroll_state.accumulated_delta -= step;
  }
}
// Software Cursor Backbuffer (Backups from BACKBUFFER, not VRAM)
uint32_t mouse_bg[144]; // 12x12
int mouse_visible = 1;
int mouse_moved = 0;
int mouse_prev_x = 800;
int mouse_prev_y = 450;

// 12x12 arrow cursor bitmap (1=white, 2=black outline, 0=transparent)
static const uint8_t cursor_bitmap[12][12] = {
    {2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, {2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0}, {2, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0}, {2, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0}, {2, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 2, 2, 2, 0, 0, 0, 0}, {2, 1, 1, 2, 1, 2, 0, 0, 0, 0, 0, 0},
    {2, 1, 2, 0, 2, 1, 2, 0, 0, 0, 0, 0}, {2, 2, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0},
};

// 20x20 diagonal resize cursor (NW-SE arrow)
static const uint8_t cursor_resize_bitmap[20][20] = {
    {2, 2, 2, 2, 2, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 2, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 2, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 2, 2, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 2, 1, 2, 2},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 1, 1, 1, 2},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 1, 1, 1, 1, 2},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 1, 1, 1, 1, 2},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 2, 2, 2, 2},
};

// 16x16 I-beam text select cursor (hotspot 6, 8)
static const uint8_t cursor_ibeam_bitmap[16][16] = {
    {0, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0, 0, 0, 0},
    {0, 0, 2, 1, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0},
    {0, 0, 2, 2, 2, 1, 1, 1, 2, 2, 2, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 2, 2, 2, 1, 1, 1, 2, 2, 2, 0, 0, 0, 0, 0},
    {0, 0, 2, 1, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0},
    {0, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0, 0, 0, 0},
};

// Smart Drag Globals
int drag_dirty_x = 0;
int drag_dirty_y = 0;
int drag_dirty_w = 0;
int drag_dirty_h = 0;

// External Font Data (8x8)
extern const uint8_t font8x8_basic[256][8];
extern uint32_t tick;

char xhci_status_msg_debug[256] = "xHCI Debug: Not Initialized";

void draw_xhci_debug_vram(void);

void set_xhci_debug_msg(const char* msg) {
    bootlog(msg);
    int i = 0;
    while (msg[i] != '\0' && i < 255) {
        xhci_status_msg_debug[i] = msg[i];
        i++;
    }
    xhci_status_msg_debug[i] = '\0';
    extern int ui_dirty;
    ui_dirty = 1;
    // Paint immediately: during the early color-bar boot phase nothing else
    // redraws the screen, so without this the LOQ shows no progress at all
    // while xHCI init runs (no serial console on that machine).
    
}

void draw_debug_char(int x, int y, char c, uint32_t color) {
    extern uint32_t *framebuffer;
    extern int screen_width;
    extern int screen_height;
    extern int screen_pitch;
    if (!framebuffer) return;
    const uint8_t *glyph = font8x8_basic[(unsigned char)c];
    for (int cy = 0; cy < 8; cy++) {
        for (int cx = 0; cx < 8; cx++) {
            if (glyph[cy] & (1 << (7 - cx))) {
                for (int dy = 0; dy < 2; dy++) {
                    for (int dx = 0; dx < 2; dx++) {
                        int px = x + cx * 2 + dx;
                        int py = y + cy * 2 + dy;
                        if (px >= 0 && px < screen_width && py >= 0 && py < screen_height) {
                            framebuffer[py * (screen_pitch / 4) + px] = color;
                        }
                    }
                }
            }
        }
    }
}

int g_debug_text_y = 300;

void print_debug_line(const char *text, uint32_t color) {
    extern int screen_height;
    extern int screen_width;
    extern int screen_pitch;
    extern uint32_t *framebuffer;
    if (g_debug_text_y > screen_height - 30) {
        g_debug_text_y = 300; // Wrap around
    }
    if (framebuffer) {
        for (int y = g_debug_text_y; y < g_debug_text_y + 24; y++) {
            for (int x = 0; x < screen_width; x++) {
                framebuffer[y * (screen_pitch / 4) + x] = 0xFF000000;
            }
        }
    }
    int x = 10;
    while (*text) {
        draw_debug_char(x, g_debug_text_y, *text, color);
        x += 16;
        text++;
    }
    g_debug_text_y += 24;
}

void draw_xhci_debug_vram(void) {
    return;
}

// Serial helpers
void serial_init(void);
void print_serial(const char *str);

// itoa moved to string.c

// 32bpp text drawing
void draw_char_32bpp(int x, int y, char c, uint32_t color);
void draw_text_32bpp(int x, int y, const char *text, uint32_t color);
void kernel_draw_mouse(int erase_only);

// Function prototypes
void window_handle_key(int key, char c);
void receive_mouse_byte(uint8_t byte);
void receive_keyboard_byte(uint8_t scancode);
void kernel_draw_mouse_to_buffer(uint32_t *target, int mx, int my);

// Fast screen fill
void fast_fill(uint32_t *buffer, uint32_t color, int count) {
  // Fill in chunks for speed
  for (int i = 0; i < count; i += 4) {
    buffer[i] = color;
    if (i + 1 < count)
      buffer[i + 1] = color;
    if (i + 2 < count)
      buffer[i + 2] = color;
    if (i + 3 < count)
      buffer[i + 3] = color;
  }
}

void kernel_diag_band(uint32_t y_start, uint32_t height, uint32_t color) {
  if (framebuffer && screen_width > 0) {
    uint32_t pitch_w = (screen_pitch > 0) ? (screen_pitch / 4) : screen_width;
    for (uint32_t y = y_start; y < y_start + height && y < screen_height; y++) {
      for (uint32_t x = 0; x < screen_width; x++) {
        framebuffer[y * pitch_w + x] = color;
      }
    }
  }
}

// Reboot
void reboot_system(void) {
  uint8_t good = 0x02;
  while (good & 0x02)
    good = inb(0x64);
  outb(0x64, 0xFE);
  __asm__ volatile("hlt");
}

#include "config.h"
// This includes os_config_t and extern global_config

extern void desktop_invalidate(void);
extern void compositor_init(void);
extern void desktop_draw(void);
extern uint32_t bga_width, bga_height;

void screen_set_resolution(int width, int height) {
  if (width < 640 || height < 480)
    return;
  if (width > 1920 || height > 1080)
    return;

  print_serial("KERNEL: Changing resolution to ");
  char buf[16];
  k_itoa(width, buf);
  print_serial(buf);
  print_serial("x");
  k_itoa(height, buf);
  print_serial(buf);
  print_serial("\n");

  // 1. Update hardware
  bga_set_video_mode(width, height, 32, 1, 1);

  // 2. Update globals
  screen_width = width;
  screen_height = height;
  bga_width = width;
  bga_height = height;

  if (current_gfx_device) {
    current_gfx_device->width = width;
    current_gfx_device->height = height;
    current_gfx_device->pitch = width;
  }

  // 3. Reallocate backbuffer
  if (backbuffer)
    kfree(backbuffer);
  backbuffer = (uint32_t *)kmalloc(width * height * 4);
  if (backbuffer) {
    memset(backbuffer, 0, width * height * 4);
  }

  // 4. Update config & theme
  global_config.screen_width = width;
  global_config.screen_height = height;
  config_save();

  // 5. Notify systems
  compositor_init();
  desktop_invalidate();
  desktop_draw(); // Re-render wallpaper to new buffer size

  // 6. Ensure windows are within bounds
  extern window_t windows[];
  extern int window_count;
  for (int i = 0; i < window_count; i++) {
    if (windows[i].id != 0) {
      if (windows[i].x + windows[i].width > width) {
        windows[i].x = width - windows[i].width;
        if (windows[i].x < 0)
          windows[i].x = 0;
      }
      if (windows[i].y + windows[i].height > height) {
        windows[i].y = height - windows[i].height;
        if (windows[i].y < 24)
          windows[i].y = 100; // Below menubar
      }
      windows[i].needs_redraw = 1;
    }
  }

  // 7. Reposition mouse if needed
  if (mouse_x > width - 12)
    mouse_x = width - 12;
  if (mouse_y > height - 12)
    mouse_y = height - 12;

  ui_dirty = 1;
  print_serial("KERNEL: Resolution changed successfully.\n");
}

// Mouse state (Desktop Context)
int mouse_buttons = 0;

// Internal helpers for desktop_process_messages
extern int winmgr_handle_mouse_global(int mx, int my, int buttons);
extern void desktop_click(int mx, int my, int buttons);
extern void desktop_mouse_move(int, int);
extern void desktop_mouse_up(int, int);
extern void winmgr_handle_scroll(int mx, int my, int scroll);

void desktop_process_messages(void) {
  msg_t m;
  while (msg_receive(&m)) {
    if (m.type == MSG_KEYBOARD) {
      receive_keyboard_byte(m.d1);
    } else if (m.type == MSG_MOUSE_MOVE) {
      int dx = m.d1;
      int dy = m.d2;
      int curr_btns = m.d3;
      int curr_scroll = m.d4;

      // Global coordinates mouse_x, mouse_y, mouse_prev_x, mouse_prev_y
      // and screen clamping are already updated immediately in mouse_feed_event().
      // Do not add deltas again here to avoid double-accumulation and reversed direction.

      if (dx != 0 || dy != 0)
        mouse_moved = 1;

      if (curr_scroll != 0) {
        g_scroll_state.last_event_time = get_timer_ticks();
        process_scroll_event(curr_scroll * SCROLL_WHEEL_DELTA);
        ui_dirty = 1;
      }

      if (mouse_moved) {
        desktop_mouse_move(mouse_x, mouse_y);
      }

      static int local_prev_buttons = 0;

      extern void compositor_handle_cube_drag(int mx, int my, int dx, int dy,
                                              int btns);
      if (curr_btns & 1) {
        compositor_handle_cube_drag(mouse_x, mouse_y, dx, -dy, curr_btns);
      } else if (local_prev_buttons & 1) {
        compositor_handle_cube_drag(mouse_x, mouse_y, 0, 0, 0); // Release
      }

      int wm_consumed = 0;
      extern int in_cube_mode;
      if (!in_cube_mode &&
          (curr_btns != local_prev_buttons || dx != 0 || dy != 0)) {
        wm_consumed = winmgr_handle_mouse_global(mouse_x, mouse_y, curr_btns);
        extern window_t *g_gpu_drag_window;
        if (wm_consumed && !g_gpu_drag_window &&
            (curr_btns != local_prev_buttons || curr_btns != 0))
          ui_dirty = 1;
      }

      if (!in_cube_mode && curr_btns && !local_prev_buttons) {
        if (!wm_consumed) {
          desktop_click(mouse_x, mouse_y, curr_btns);
          ui_dirty = 1;
        }
      }
      if (!in_cube_mode && !curr_btns && local_prev_buttons) {
        desktop_mouse_up(mouse_x, mouse_y);
        ui_dirty = 1;
      }
      local_prev_buttons = curr_btns;
      mouse_buttons = curr_btns;
    } else if (m.type == MSG_MOUSE_CLICK) {
      // Direct click event from message queue
      winmgr_handle_mouse_global(m.d1 + mouse_x, m.d2 + mouse_y, m.d3);
    } else if (m.type == MSG_SHOW_SEARCH) {
      extern void desktop_activate_search(void);
      desktop_activate_search();
    } else if (m.type == MSG_SCREENSHOT) {
      extern void capture_screenshot(void);
      capture_screenshot();
    }
  }
  extern void winmgr_process_pending_clipboard(void);
  winmgr_process_pending_clipboard();
}

void xhci_background_task(void) {
  extern uint64_t g_xhci_mmio_base;
  extern int g_xhci_detected;
  if (g_xhci_detected && g_xhci_mmio_base) {
    print_serial("[XHCI TASK] Initializing USB xHCI controller asynchronously (Haiku architecture)...\n");
    extern uint32_t rust_xhci_init(uintptr_t bar_ptr);
    rust_xhci_init((uintptr_t)g_xhci_mmio_base);
    print_serial("[XHCI TASK] USB xHCI controller initialized successfully!\n");
  }
}

void desktop_task() {
  unsigned int last_render_tick = get_timer_ticks();
  uint64_t last_anim_ms = get_timer_ms_hires();
  unsigned int last_second = get_timer_ticks();
  unsigned int frame_count = 0;
  unsigned int last_full_redraw_tick = 0;

  print_serial("DESKTOP THREAD STARTED\n");
  __asm__ volatile("sti");

  extern void lockscreen_show(void);
  extern void compositor_render(void);
  extern void compositor_reset_history(void);

  // Initialize lockscreen BEFORE the first render
  print_serial("Initializing lockscreen...\n");
  lockscreen_show();

  // Initialize compositor state and render
  compositor_reset_history();
  compositor_render();
  
  print_serial("First frame rendered.\n");

  extern volatile int g_acpi_scheduler_ready;
  g_acpi_scheduler_ready = 1;
  extern void acpi_ec_init(void);
  extern void acpi_battery_init(void);
  acpi_ec_init();
  acpi_battery_init();

  ui_dirty = 1;

  print_serial("Bypassing startup sound to test freeze...\n");
  /*
  play_sound(440);
  sleep(5);
  play_sound(554);
  sleep(5);
  play_sound(659);
  sleep(10);
  nosound();
  */
  print_serial("Sound bypassed. Entering main loop...\n");

  while (1) {
    // Report liveness to the hang watchdog (timer.c). If the desktop ever
    // stalls here, the watchdog will stop the stuck app and release shared
    // lwip/audio state so we can make progress again.
    extern void kernel_heartbeat(void);
    kernel_heartbeat();

    // print_serial("Loop start.\n"); // Too spammy, let's just print once
    static int loop_started = 0;
    if (!loop_started) {
      print_serial("Main loop first iteration.\n");
      loop_started = 1;
    }

    usb_poll();
    extern void i2c_hid_poll(void);
    i2c_hid_poll();
    extern uint64_t rust_xhci_handle_irq(const void *regs);
    rust_xhci_handle_irq(NULL);
    desktop_process_messages();
    extern void bt_poll(void);
    bt_poll();
    extern void audio_poll(void);
    audio_poll();

    // Compute animation state early so the network drain and app update
    // slots below can throttle during animations.
    int any_anim = 0;
    {
      extern int window_count;
      extern int window_z_order[];
      extern window_t windows[];
      for (int i = 0; i < window_count; i++) {
        int idx = window_z_order[i];
        if (idx >= 0 && idx < 32) {
          window_t *w = &windows[idx];
          if (w->id != 0 && !w->is_dragging &&
              (w->is_animating || w->fading_mode != 0 ||
               w->vel_x != 0 || w->vel_y != 0 ||
               w->anim_scale.active)) {
            any_anim = 1;
            break;
          }
        }
      }
      if (!any_anim) {
        extern int startmenu_is_animating();
        extern int sysmenu_is_animating(void);
        if (startmenu_is_animating() || sysmenu_is_animating())
          any_anim = 1;
        else {
          extern int taskbar_is_animating(void);
          if (taskbar_is_animating())
            any_anim = 1;
          else {
            extern int desktop_icons_animating(void);
            if (desktop_icons_animating())
              any_anim = 1;
          }
        }
      }
      if (!any_anim) {
        extern int settings_is_animating(void);
        extern int hudmenu_is_animating(void);
        extern int action_center_is_animating(void);
        if (settings_is_animating() || hudmenu_is_animating() || action_center_is_animating())
          any_anim = 1;
      }
    }

    if (!any_anim) {
      extern void acpi_battery_poll(void);
      acpi_battery_poll();
      extern void rust_xhci_poll_hotplug_if_pending(void);
      rust_xhci_poll_hotplug_if_pending();
    }

    // Background Network Polling — drain pending packets per frame.
    // Audio packets from the web span multiple TCP segments; polling only
    // one per frame starves phone_update and causes audio packets to never
    // fully arrive in the TCP receive buffer.
    // PERF: During animations, cap to 8 packets to reduce loop contention
    // on the compositor's CPU core. Remaining packets stay in the NIC ring
    // buffer and are drained once the animation completes.
    {
      static uint8_t net_poll_buf[1600];
      uint16_t net_poll_len;
      int polls = 0;
      int max_polls = any_anim ? 8 : 128;
      while (polls < max_polls && pcnet_poll(net_poll_buf, &net_poll_len) > 0) {
        net_receive(net_poll_buf, net_poll_len);
        polls++;
      }
    }

    {
      /* Poll AX201 RX ring in real time during scan, connect, and active link */
      const wifi_pci_info_t *wv = wifi_get_pci_info();
      if (wv && wv->fw_alive && (wv->scan_running || wv->conn_state >= 1)) {
        int prev_aps = wv->ap_count;
        int prev_done = wv->scan_done;
        int prev_state = wv->conn_state;
        char prev_diag[48];
        strncpy(prev_diag, wv->conn_diag, 47);
        prev_diag[47] = '\0';
        wifi_poll();
        if (wv->ap_count != prev_aps || wv->scan_done != prev_done || !wv->scan_running ||
            wv->conn_state != prev_state || strcmp(wv->conn_diag, prev_diag) != 0) {
          for (int wi = 0; wi < window_count; wi++) {
            if (windows[wi].id != 0 && strcmp(windows[wi].title, "Settings") == 0) {
              windows[wi].needs_redraw = 1;
            }
          }
        }
      }
    }

    static uint64_t last_anim_tick_ns = 0;
    unsigned int now_tick = get_timer_ticks();
    uint64_t now_ns = get_timer_ns_hires();
    uint64_t now_ms = now_ns / 1000000ULL;

    if (last_anim_tick_ns == 0)
      last_anim_tick_ns = now_ns;

    float dt = 0.0f;
    if (now_ms != last_anim_ms) {
      dt = (float)(now_ms - last_anim_ms) * 0.001f;
      if (dt > 0.1f)
        dt = 0.1f;
      last_anim_ms = now_ms;
    }

    // Convert 250 ticks/sec to ms (approx 4ms per tick)
    if ((now_tick - g_scroll_state.last_event_time) * 4 > SCROLL_TIMEOUT_MS) {
      flush_scroll_accumulator();
    }

    // (any_anim was computed above, before the network drain)

    int has_pending_win_redraw = 0;
    for (int i = 0; i < window_count; i++) {
      if (windows[i].id != 0 && windows[i].needs_redraw) {
        has_pending_win_redraw = 1;
        break;
      }
    }

    // Fast-path mouse update: When the mouse moves, restore the 32x32 clean background from backbuffer
    // and draw cursor directly to visible front VRAM in ~200ns with zero compositor overhead.
    // Unconditionally runs at 125-250Hz regardless of window hover states or pending frames (like lockscreen).
    static uint64_t last_mouse_activity_ms = 0;
    if (mouse_moved) {
      last_mouse_activity_ms = now_ms;

      extern int magnifier_enabled;
      extern graphics_device_t *current_gfx_device;
      int use_hw_cursor = (current_gfx_device && current_gfx_device->has_hw_cursor);

      if (use_hw_cursor && !magnifier_enabled) {
        extern void gfx_device_set_cursor_pos(int x, int y);
        gfx_device_set_cursor_pos(mouse_x, mouse_y);
      } else if (!magnifier_enabled) {
        extern int screen_pitch;
        int pitch_bytes = screen_pitch;
        if (pitch_bytes <= 0) pitch_bytes = screen_width * 4;

        uint32_t *base = (current_gfx_device && current_gfx_device->lfb_base)
                             ? current_gfx_device->lfb_base
                             : gfx_device_get_render_buffer();
        if (!base) base = real_lfb;

        extern int bga_triple_buffering_enabled;
        extern int bga_current_page;
        uintptr_t page_stride = (uintptr_t)pitch_bytes * screen_height;
        uint8_t *front_vram = (uint8_t *)base;
        if (bga_triple_buffering_enabled && bga_current_page > 0) {
          front_vram += bga_current_page * page_stride;
        }

        if (front_vram && backbuffer) {
          // 1. Restore old cursor rectangle (32x32) from clean backbuffer to visible front VRAM
          if (last_mouse_x >= -32 && last_mouse_x < screen_width + 32 &&
              last_mouse_y >= -32 && last_mouse_y < screen_height + 32) {
            int rx = last_mouse_x - 10;
            int ry = last_mouse_y - 10;
            int rw = 32;
            int rh = 32;
            if (rx < 0) { rw += rx; rx = 0; }
            if (ry < 0) { ry += ry; ry = 0; }
            if (rx + rw > screen_width) rw = screen_width - rx;
            if (ry + rh > screen_height) rh = screen_height - ry;
            if (rw > 0 && rh > 0) {
              for (int cy = 0; cy < rh; cy++) {
                int py = ry + cy;
                uint8_t *dst = front_vram + py * pitch_bytes + rx * 4;
                const uint32_t *src = &backbuffer[py * screen_width + rx];
                memcpy(dst, src, rw * 4);
              }
            }
          }

          // 2. Draw new cursor directly to visible front VRAM
          extern void kernel_draw_mouse_to_buffer(uint32_t *target, int mx, int my);
          kernel_draw_mouse_to_buffer((uint32_t *)front_vram, mouse_x, mouse_y);
          __asm__ volatile("sfence" ::: "memory");

          // 3. Immediately notify hardware display controller to present damage (instant hardware cursor response)
          int cur_x = mouse_x - 10;
          int cur_y = mouse_y - 10;
          int min_x = (last_mouse_x >= 0 && last_mouse_x - 10 < cur_x) ? (last_mouse_x - 10) : cur_x;
          int min_y = (last_mouse_y >= 0 && last_mouse_y - 10 < cur_y) ? (last_mouse_y - 10) : cur_y;
          int max_x = (last_mouse_x >= 0 && last_mouse_x + 22 > cur_x + 32) ? (last_mouse_x + 22) : (cur_x + 32);
          int max_y = (last_mouse_y >= 0 && last_mouse_y + 22 > cur_y + 32) ? (last_mouse_y + 22) : (cur_y + 32);
          if (min_x < 0) min_x = 0;
          if (min_y < 0) min_y = 0;
          if (max_x > screen_width) max_x = screen_width;
          if (max_y > screen_height) max_y = screen_height;
          if (max_x > min_x && max_y > min_y) {
            extern void gfx_device_update_rect(int x, int y, int w, int h);
            gfx_device_update_rect(min_x, min_y, max_x - min_x, max_y - min_y);
          }
        }
      } else {
        // Magnifier is active: invalidate 160x160 area for compositor
        int inv_size = 160;
        int half_size = inv_size / 2;
        if (last_mouse_x != -1) {
          compositor_invalidate_rect(last_mouse_x - half_size, last_mouse_y - half_size,
                                     inv_size, inv_size);
        }
        compositor_invalidate_rect(mouse_x - half_size, mouse_y - half_size,
                                   inv_size, inv_size);
      }
      last_mouse_x = mouse_x;
      last_mouse_y = mouse_y;
      mouse_moved = 0;
    }

    extern void purewm_poll(void);
    purewm_poll();

    int something_dirty = (redraw_pending || ui_dirty > 0 ||
                           any_anim || compositor_is_dirty() || has_pending_win_redraw);

    // 60.000 Hz phase-locked frame deadline via monotonic nanosecond virtual CRTC clock
    static uint64_t next_frame_ns = 0;
    int tick_elapsed = (next_frame_ns == 0) || (now_ns >= next_frame_ns);
    if (tick_elapsed) {
      if (next_frame_ns == 0) {
        uint64_t vbl_next = 0;
        gfx_device_get_vblank_info(0, 0, &vbl_next);
        next_frame_ns = vbl_next;
      } else {
        next_frame_ns = gfx_device_next_vblank_deadline(next_frame_ns, now_ns);
      }
      extern void purewm_on_vblank(void);
      purewm_on_vblank();
    }

    if (tick_elapsed && something_dirty) {
      frame_count++;
      if (now_tick - last_second > 250) {
        frame_count = 0;
        last_second = now_tick;
      }

      if (any_anim) {
        float frame_dt = (now_ns > last_anim_tick_ns)
                             ? (float)(now_ns - last_anim_tick_ns) * 1e-9f
                             : 0.0f;
        last_anim_tick_ns = now_ns;
        // Allow up to 50ms real elapsed time (integrated in 8ms RK2 substeps)
        // so slow frames never turn open/close animations into slow-motion.
        if (frame_dt > 0.050f)
          frame_dt = 0.050f;
        if (frame_dt < 0.0001f)
          frame_dt = 0.0166667f;

        extern void winmgr_tick_animations(float dt);
        winmgr_tick_animations(frame_dt);
        extern void taskbar_tick_animations(float dt);
        taskbar_tick_animations(frame_dt);
      } else {
        last_anim_tick_ns = now_ns;
      }

      winmgr_flush_updates();
      extern void winmgr_draw_drag_overlay(void);
      winmgr_draw_drag_overlay();
      compositor_render();
      

      // Periodic heap audit to catch corruption early
      if ((frame_count & 255) == 0) {
        extern void heap_audit(void);
        heap_audit();
      }

      redraw_pending = 0;
      ui_dirty = 0;
    } else if (!something_dirty) {
      // TSC-based VM suspend/resume detector:
      // When a VM is paused/resumed or the host sleeps, the hardware TSC advances while
      // the PIT timer was halted. If TSC elapsed time exceeds PIT ticks by >1000ms,
      // a resume has occurred — force a full-screen present to self-heal the VRAM.
      // During normal idle, this check is a cheap 2-cycle rdtsc test and keeps the CPU in hlt,
      // completely eliminating the continuous 7.68MB/s full-screen repaint.
      static uint64_t last_idle_tsc = 0;
      static uint32_t last_idle_tick = 0;
      uint64_t tsc_now = rdtsc_local();
      extern uint64_t get_tsc_freq_ms(void);
      uint64_t tsc_freq = get_tsc_freq_ms();

      int vm_resumed = 0;
      if (last_idle_tsc > 0 && tsc_freq > 0) {
        uint64_t tsc_elapsed_ms = (tsc_now - last_idle_tsc) / tsc_freq;
        uint32_t pit_elapsed_ms = (now_tick - last_idle_tick) * 4;
        if (tsc_elapsed_ms > 1000 && tsc_elapsed_ms > pit_elapsed_ms + 1000) {
          vm_resumed = 1;
        }
      }
      last_idle_tsc = tsc_now;
      last_idle_tick = now_tick;

      if (vm_resumed) {
        last_full_redraw_tick = now_tick;
        extern volatile int force_full_redraw;
        force_full_redraw = 1;
        ui_dirty = 1;
      }
    }

    if (tick_elapsed) {
      extern window_t *sysmon_win, *chat_win, *phone_win, *recorder_win;
      extern window_t *audio_test_win, *pong_win, *song_player_win, *hillclimb_win;
      extern void sysmon_update(window_t *), chat_update(window_t *),
          phone_update(window_t *), recorder_update(window_t *);
      extern void audio_test_update(window_t *), pong_update(window_t *),
          song_player_update(window_t *), hillclimb_update(window_t *);
      // App update slots: interleaved and rate-limited by accel_should_update
      if (sysmon_win && accel_should_update(1, 30))
        sysmon_update(sysmon_win);
      if (chat_win && accel_should_update(2, 30))
        chat_update(chat_win);
      if (phone_win && accel_should_update(3, 30))
        phone_update(phone_win);
      if (recorder_win && accel_should_update(4, 30))
        recorder_update(recorder_win);
      if (audio_test_win && accel_should_update(5, 30)) audio_test_update(audio_test_win);
      if (song_player_win && accel_should_update(7, 30)) song_player_update(song_player_win);
      if (accel_should_update(9, 30)) videoplayer_update();
      if (accel_should_update(10, 30)) camera_update();
      if (accel_should_update(11, 30)) camera_app_update();
      // Games always run (60fps interactive)
      if (pong_win && accel_should_update(6, 60)) pong_update(pong_win);
      if (hillclimb_win && accel_should_update(8, 60)) hillclimb_update(hillclimb_win);
      extern void explorer_tick_all(void);
      explorer_tick_all();
    }

    // Pacing & Yielding:
    // If idle (nothing dirty, no animation, no recent cursor motion), sleep until next interrupt and yield.
    // While waiting for the next 16.667ms phase deadline without active mouse polling, sleep off excess slack
    // (>9ms -> leave 8.5ms headroom for PIT/8ms switch) before a tight pause finish, avoiding 100% spin burn.
    if (!something_dirty) {
      // Keep desktop_task awake on BSP with pause (like lockscreen.c) so
      // polled I2C-HID touchpads and polled xHCI USB mice never stall inside hlt.
      __asm__ volatile("sti; pause");
    } else if (!tick_elapsed) {
      __asm__ volatile("sti; pause");
    } else {
      __asm__ volatile("sti; pause");
    }
  }
}

// Stubs and drivers alignment
void kernel_draw_mouse_to_buffer(uint32_t *target, int mx, int my) {
  if (!target)
    return;

  // Use screen_pitch for stride when drawing to VRAM (pitch may differ from width*4)
  extern int screen_pitch;
  int stride = screen_pitch / 4;
  // Fallback: if screen_pitch not set or zero, use screen_width
  if (stride <= 0) stride = screen_width;

  if (current_cursor_type == 0) {
    for (int cy = 0; cy < 12; cy++) {
      for (int cx = 0; cx < 12; cx++) {
        uint8_t p = cursor_bitmap[cy][cx];
        if (p == 0)
          continue;
        int px = mx + cx;
        int py = my + cy;
        if (px >= 0 && px < screen_width && py >= 0 && py < screen_height) {
          target[py * stride + px] = (p == 1) ? 0xFFFFFFFF : 0xFF000000;
        }
      }
    }
  } else if (current_cursor_type == 1) {
    for (int cy = 0; cy < 20; cy++) {
      for (int cx = 0; cx < 20; cx++) {
        uint8_t p = cursor_resize_bitmap[cy][cx];
        if (p == 0)
          continue;
        int px = mx + cx - 10;
        int py = my + cy - 10;
        if (px >= 0 && px < screen_width && py >= 0 && py < screen_height) {
          target[py * stride + px] = (p == 1) ? 0xFFFFFFFF : 0xFF000000;
        }
      }
    }
  } else if (current_cursor_type == 2) {
    for (int cy = 0; cy < 16; cy++) {
      for (int cx = 0; cx < 16; cx++) {
        uint8_t p = cursor_ibeam_bitmap[cy][cx];
        if (p == 0)
          continue;
        int px = mx + cx - 6;
        int py = my + cy - 8;
        if (px >= 0 && px < screen_width && py >= 0 && py < screen_height) {
          target[py * stride + px] = (p == 1) ? 0xFFFFFFFF : 0xFF000000;
        }
      }
    }
  }

  __asm__ volatile("sfence" ::: "memory");
}


void kernel_draw_mouse(int erase_only) {
  if (erase_only)
    return;
  extern int lockscreen_active;
  if (!lockscreen_active)
    return;
  extern graphics_device_t *current_gfx_device;
  if (current_gfx_device && current_gfx_device->has_hw_cursor)
    return;
  uint32_t *target = gfx_device_get_render_buffer();
  if (!target)
    target = real_lfb;
  kernel_draw_mouse_to_buffer(target, mouse_x, mouse_y);
}

void kernel_poll_events(void) {
  extern task_t *get_current_task(void);
  task_t *cur = get_current_task();
  if (cur && strcmp(cur->name, "desktop") != 0) return;

  static int in_poll = 0;
  if (in_poll)
    return;
  in_poll = 1;

  desktop_process_messages();

  // If we are in a blocking loop (e.g. browser navigation), we still want the
  // screen to update.
  extern int ui_dirty, mouse_moved;
  extern int compositor_needs_render(void);
  if (ui_dirty || mouse_moved || compositor_needs_render()) {
    if (mouse_moved) {
      extern int last_mouse_x, last_mouse_y, mouse_x, mouse_y;
      extern int magnifier_enabled;
      extern graphics_device_t *current_gfx_device;
      int use_hw_cursor = (current_gfx_device && current_gfx_device->has_hw_cursor);

      if (use_hw_cursor && !magnifier_enabled) {
        extern void gfx_device_set_cursor_pos(int x, int y);
        gfx_device_set_cursor_pos(mouse_x, mouse_y);
      } else {
        extern void compositor_invalidate_rect(int x, int y, int w, int h);
        int inv_size = magnifier_enabled ? 160 : 32;
        int half_size = inv_size / 2;
        if (last_mouse_x != -1) {
          compositor_invalidate_rect(last_mouse_x - half_size, last_mouse_y - half_size,
                                     inv_size, inv_size);
        }
        compositor_invalidate_rect(mouse_x - half_size, mouse_y - half_size,
                                   inv_size, inv_size);
      }

      last_mouse_x = mouse_x;
      last_mouse_y = mouse_y;
      mouse_moved = 0;
    }

    extern void winmgr_flush_updates(void);
    winmgr_flush_updates();
    extern void compositor_render(void);
    compositor_render();
    
    ui_dirty = 0;
  }

  in_poll = 0;
}

void kernel_poll_events_only(void) { desktop_process_messages(); }

extern void (*__init_array_start[])(void);
extern void (*__init_array_end[])(void);
extern void (*__ctors_start[])(void);
extern void (*__ctors_end[])(void);

void call_cpp_constructors(void) {
  print_serial("Calling C++ Global Constructors...\n");
  for (void (**p)() = __init_array_start; p < __init_array_end; p++) {
    if (*p) {
      (*p)();
    }
  }
  for (void (**p)() = __ctors_start; p < __ctors_end; p++) {
    if (*p && *p != (void (*)())-1) {
      (*p)();
    }
  }
  print_serial("C++ Global Constructors initialized.\n");
}

void kernel_main(boot_info_t *boot_info, unsigned int addr) {
  (void)addr;
  serial_init();
  print_serial("\n[K1] KERNEL MAIN REACHED\n");

  // Isolate boot parameters into kernel BSS early (imitate Linux copy_bootdata)
  copy_boot_info(boot_info);

  // Rust FFI Test
  extern uint32_t rust_test(void);
  if (rust_test() == 42) {
    print_serial("Rust FFI: OK\n");
  } else {
    print_serial("Rust FFI: FAIL\n");
  }

  // Initialize Rust video acceleration (frame rate limiter + precomputed scale tables)
  extern void vmsvga_video_accel_init(void);
  vmsvga_video_accel_init();

  // 0. VISUAL DEBUG & INIT (Blue Screen Test)
  // Read safely from the isolated kernel BSS structure
  boot_info_t *info = get_boot_info();
  if (info->magic == BOOT_INFO_MAGIC) {
    if (info->boot_method == BOOT_METHOD_UEFI) {
      g_is_uefi = 1;
      // UEFI bootloader (boot.c) maps the physical framebuffer to 0xE0000000 (32MB)
      real_lfb = (uint32_t *)0xE0000000;
    } else {
      real_lfb = (uint32_t*)(uintptr_t)(((uint64_t)info->fb_addr_hi << 32) | info->fb_addr_lo);
      // Legacy BIOS fallback mapping
      if ((uintptr_t)real_lfb >= 0xC0000000ULL && (uintptr_t)real_lfb < 0xC8000000ULL) {
        real_lfb = (uint32_t *)0xE0000000;
      }
    }
    
    if (info->fb_width > 0 && info->fb_height > 0) {
      screen_width = info->fb_width;
      screen_height = info->fb_height;
      if (info->fb_pitch > 0) {
          screen_pitch = info->fb_pitch;
      } else {
          screen_pitch = screen_width * 4;
      }
    }
  } else {
    // Legacy fallback
    uint32_t fb_val = *(uint32_t*)0x6000;
    if (fb_val != 0 && fb_val != 0xFFFFFFFF) {
      real_lfb = (uint32_t *)(uintptr_t)fb_val;
    } else {
      real_lfb = (uint32_t *)0xE0000000;
    }
  }
  framebuffer = real_lfb;

  // Milestone 5 (Bright Green, y: 160-190): kernel_main successfully reached and executing!
  if (framebuffer && screen_width > 0) {
    uint32_t pitch_w = (screen_pitch > 0) ? (screen_pitch / 4) : screen_width;
    for (uint32_t y = 160; y < 190; y++) {
      for (uint32_t x = 0; x < screen_width; x++) {
        framebuffer[y * pitch_w + x] = 0x00FF00; // Bright Green: kernel_main REACHED
      }
    }
  }

  if (info->magic == BOOT_INFO_MAGIC && info->rsdp_addr != 0) {
    extern void AcpiOsSetRootPointer(uint64_t ptr);
    AcpiOsSetRootPointer(info->rsdp_addr);
  }

  // 1. Initialize FPU & SSE (Standard SSE2/3/4 support in 64-bit mode)
  __asm__ volatile(
      "fninit\n"
      "mov %%cr0, %%rax\n"
      "and $0xFFFFFFFFFFFFFFF7, %%rax\n" // Clear TS (bit 3)
      "and $0xFFFFFFFFFFFFFFFB, %%rax\n" // Clear EM (bit 2)
      "or $0x22, %%rax\n"                // Set MP (bit 1), NE (bit 5)
      "mov %%rax, %%cr0\n"
      "mov %%cr4, %%rax\n"
      "or $0x600, %%rax\n" // Set OSFXSR (bit 9), OSXMMEXCPT (bit 10)
      "mov %%rax, %%cr4\n"
      :
      :
      : "rax");

  // Mask floating-point exceptions to prevent Guru Meditation on instability
  uint16_t fpu_cw = 0x37F;
  __asm__ volatile("fldcw %0" : : "m"(fpu_cw));
  uint32_t mxcsr = 0x1F80;
  __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));

  print_serial("\n\n=== PUREOS BOOTING (PHASE 7 - HIGHER HALF) ===\n");

  char addr_str[12];
  print_serial("LFB Phys: 0x");
  k_itoa_hex((uint32_t)(uintptr_t)real_lfb, addr_str);
  print_serial(addr_str);
  print_serial("\n");

  // 1. Initialize HAL (GDT, IDT, ISR)
  hal_init_early();

  // Initialize Profiler
  profiler_init();

  // Milestone 6 (White, y: 190-205): hal_init_early completed
  kernel_diag_band(190, 15, 0xFFFFFF);

  // 2. Memory (Heap & Frame Allocator)
  memmap_init();
  frame_init();
  heap_init();
  print_serial("HEAP OK\n");

  // Milestone 7 (Blue, y: 205-220): Heap and Frame Allocator ready
  kernel_diag_band(205, 15, 0x0000FF);

  // 2.5 C++ Constructors (MUST be after Heap)
  call_cpp_constructors();

  // Milestone 8 (Dark Purple, y: 220-235): C++ Constructors executed
  kernel_diag_band(220, 15, 0x880088);

  // 3. Full Hardware Init (Paging, ACPI, APIC, PIC, SMP)
  hal_init();

  // 3b. Enable CPU Turbo Boost / HWP / AMD CPPC on BSP
  extern void cpu_power_init_core(void);
  cpu_power_init_core();

  // 7. Multitasking & Timer - START BEFORE DRIVERS to support sleep()
  init_multitasking();
  extern void calibrate_tsc(void);
  calibrate_tsc();
  init_timer(250);
  extern void syscall_init(void);
  syscall_init();
  __asm__ volatile("sti"); // Enable interrupts early for timer
  print_serial("TASKING & TIMER & SYSCALL (EARLY) OK\n");

  // Milestone 9 (Magenta, y: 280-295): Timer & Multitasking & STI live
  kernel_diag_band(280, 15, 0xFF00FF);

  // 7b. Release APs into the scheduler (multi-core)
  extern int smp_enabled;
  if (smp_enabled) {
    print_serial("SMP: AP release ENABLED (smp_enabled=1)\n");
    smp_start_aps();
  }

  // Milestone 10 (Cyan, y: 295-310): SMP APs started
  kernel_diag_band(295, 15, 0x00FFFF);

  // 4. PCI & Hardware Drivers
  print_serial("[INIT 4] STORAGE & PCI START\n");
  usb_init();

  // Milestone 11 (Chartreuse, y: 310-314): About to call pci_init()
  kernel_diag_band(310, 4, 0x7FFF00);
  print_serial("[DIAG] PRE pci_init\n");
  pci_init();   // Scans PCI (Safe read-only mode)
  print_serial("[DIAG] POST pci_init\n");

  // Milestone 12 (Lime, y: 345-360): pci_init() returned OK
  kernel_diag_band(345, 15, 0x32CD32);

  camera_init();

  if (!bga_init()) {
      extern int lfb_driver_init(void);
      lfb_driver_init();
  }

  // 5. Filesystem
  print_serial("[INIT 1] FS START\n");
  fs_init();
  print_serial("[INIT 2] FS OK\n");

  // Milestone 13 (Gold, y: 340-355): fs_init() returned OK
  kernel_diag_band(340, 15, 0xFFD700);

  // Load persistent configuration
  extern void config_init(void);
  extern void config_load(void);
  config_init(); // Initialize defaults first
  config_load();
  theme_init();
  print_serial("[INIT 3] CONFIG & THEME OK\n");

  // Milestone 14 (Turquoise, y: 355-370): config & theme loaded
  kernel_diag_band(355, 15, 0x40E0D0);

  // Milestone 15 (White, y: 375-390): Ready for Input Devices
  kernel_diag_band(375, 15, 0xFFFFFF);

  print_serial("[INIT 6] KB/MOUSE START\n");
  kernel_diag_band(395, 15, 0xFFFF00); // Yellow: Before KB/Mouse
  init_keyboard();
  kernel_diag_band(415, 15, 0xFFA500); // Orange: After init_keyboard
  extern volatile int g_ps2_ready;
  g_ps2_ready = 0; // Prevent IRQ1 from stealing CCB/ACK bytes during mouse probe
  init_ps2_mouse();
  extern void keyboard_post_mouse_rearm(void);
  keyboard_post_mouse_rearm();
  kernel_diag_band(435, 15, 0xFF1493); // DeepPink: After init_ps2_mouse

  mouse_sensitivity = 1;

  print_serial("[INIT 7] NETWORK START\n");
  kernel_diag_band(455, 15, 0x00FF00); // Green: Before net
  extern void wifi_init(void);
  wifi_init();
  net_init();
  bt_init();
  kernel_diag_band(475, 15, 0x0000FF); // Blue: After net

  print_serial("[INIT 8] GUI START\n");
  backbuffer = (uint32_t *)kmalloc(screen_width * screen_height * 4);
  if (backbuffer) {
    memset(backbuffer, 0, screen_width * screen_height * 4);
  } else {
    print_serial("CRITICAL: backbuffer allocation FAILED!\n");
  }
  kernel_diag_band(495, 15, 0x00BFFF); // DeepSkyBlue: After backbuffer

  print_serial("Initializing WinMgr...\n");
  winmgr_init();
  workspace_init();
  kernel_diag_band(515, 15, 0xFF69B4); // HotPink: After winmgr & workspace

  shm_init();
  ipc_init();
  wm_init();
  extern void purewm_init(void);
  purewm_init();
  kernel_diag_band(535, 15, 0xFF8C00); // DarkOrange: After IPC & WM

  ttf_init();
  ttf_load_browser_font();
  kernel_diag_band(555, 15, 0x32CD32); // Lime: After TTF

  clipboard_init();
  kernel_diag_band(575, 15, 0xFFD700); // Gold: After clipboard

  print_serial("Initializing Desktop...\n");
  kernel_diag_band(595, 15, 0xEE82EE); // Violet: Calling desktop_init
  desktop_init();
  kernel_diag_band(615, 15, 0x9400D3); // DarkViolet: desktop_init OK

  sysmenu_init();
  compositor_init();
  kernel_diag_band(635, 15, 0x00FF7F); // SpringGreen: Compositor OK
  print_serial("[INIT 9] GUI OK\n");

  // Force lockscreen state active immediately to block desktop rendering while
  // it loads
  extern int lockscreen_active;
  lockscreen_active = 1;

  // Clear backbuffer once to ensure no garbage/desktop is shown initially
  if (backbuffer)
    memset(backbuffer, 0, screen_width * screen_height * 4);

  // Initialize xHCI Driver directly before lockscreen so USB mice & keyboards work immediately
  extern uint64_t g_xhci_mmio_base;
  extern int g_xhci_detected;
  if (g_xhci_detected && g_xhci_mmio_base) {
    print_serial("Initializing USB xHCI Driver directly...\n");
    extern uint32_t rust_xhci_init(uintptr_t bar_ptr);
    rust_xhci_init((uintptr_t)g_xhci_mmio_base);
    print_serial("USB xHCI Driver initialized successfully!\n");
  }

  extern window_t *sysmon_create(void);
  if (global_config.show_sysmon_widget) {
    sysmon_win = sysmon_create();
  }

  print_serial("KERNEL INIT COMPLETE\n");
  heap_stats();

  // Transition the BSP directly into desktop_task()!
  extern task_t *get_current_task(void);
  task_t *cur_boot = get_current_task();
  if (cur_boot) {
    cur_boot->priority = 3;
    cur_boot->mlfq_level = 3;
    cur_boot->time_slice = 10;
    cur_boot->slice_remaining = cur_boot->time_slice;
    strcpy(cur_boot->name, "desktop");
  }

  // Temporarily disabled for real-hardware testing
  // extern void run_kernel_tests();
  // run_kernel_tests();

  print_serial("ENTERING DESKTOP MAIN LOOP ON BSP...\n");
  extern void desktop_task(void);
  desktop_task();

  while (1) {
    __asm__ volatile("hlt");
  }
}

// Implement specific 32bpp char drawing with anti-aliased FONT
// Uses grayscale AA cache with proper alpha blending for smooth text
void draw_char_32bpp(int x, int y, char c, uint32_t color) {
  extern uint8_t font_get_aa_pixel(unsigned char c, int x, int y);

  uint32_t s_r = (color >> 16) & 0xFF;
  uint32_t s_g = (color >> 8) & 0xFF;
  uint32_t s_b = color & 0xFF;

  for (int cy = -1; cy < 9; cy++) {
    for (int cx = -1; cx < 9; cx++) {
      int px = x + cx;
      int py = y + cy;
      if (px < 0 || px >= screen_width || py < 0 || py >= screen_height)
        continue;

      uint8_t alpha = font_get_aa_pixel((unsigned char)c, cx, cy);
      if (alpha <= 4)
        continue;

      if (alpha >= 250) {
        // Fully opaque — skip blending
        backbuffer[py * screen_width + px] =
            0xFF000000 | (s_r << 16) | (s_g << 8) | s_b;
      } else {
        // Alpha-blend with background
        uint32_t dst = backbuffer[py * screen_width + px];
        uint32_t d_r = (dst >> 16) & 0xFF;
        uint32_t d_g = (dst >> 8) & 0xFF;
        uint32_t d_b = dst & 0xFF;
        uint32_t r = d_r + (((int)s_r - (int)d_r) * alpha >> 8);
        uint32_t g = d_g + (((int)s_g - (int)d_g) * alpha >> 8);
        uint32_t b = d_b + (((int)s_b - (int)d_b) * alpha >> 8);
        backbuffer[py * screen_width + px] =
            0xFF000000 | (r << 16) | (g << 8) | b;
      }
    }
  }
}

void draw_text_32bpp(int x, int y, const char *text, uint32_t color) {
  while (*text) {
    draw_char_32bpp(x, y, *text, color);
    x += 8;
    text++;
  }
}

void winmgr_toggle_sysmon(int show) {
  extern window_t *sysmon_win;
  extern window_t *sysmon_create(void);
  extern void winmgr_close_window(window_t *);

  if (show) {
    if (!sysmon_win) {
      sysmon_win = sysmon_create();
    }
  } else {
    if (sysmon_win) {
      sysmon_win->flags &= ~0x80; // Clear WINDOW_FLAG_NO_CLOSE
      winmgr_close_window(sysmon_win);
      sysmon_win = 0;
    }
  }
}

// End of kernel.c
