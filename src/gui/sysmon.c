#include "../kernel/heap.h"
#include "../kernel/string.h"
#include "../kernel/task.h"
#include "../kernel/window.h"

extern int screen_width, screen_height;

// Constants
#define SYSMON_W 220
#define SYSMON_H 110
#define UPDATE_TICKS 125

static int last_cpu_pct = 0;
static int last_ram_pct = 0;
static uint32_t last_update_tick = 0;

// Simple fixed-point sine approximation for waves
// Returns -128 to 127
static int fast_sine(int x) {
  x = x & 255;
  if (x < 64)
    return (x * 2);
  if (x < 128)
    return (128 - (x - 64) * 2);
  if (x < 192)
    return (-(x - 128) * 2);
  return (-128 + (x - 192) * 2);
}

// Helper to draw a liquid-filled container
static void sysmon_fill_liquid(window_t *win, int x, int y, int w, int h,
                               int pct, uint32_t color1, uint32_t color2) {
  extern uint32_t tick;

  // Background/Border
  winmgr_fill_rect(win, x, y, w, h, 0x44222222);
  winmgr_draw_rect(win, x, y, w, h, 0xFF333333);

  if (pct < 1)
    pct = 1;
  if (pct > 100)
    pct = 100;

  int target_y = y + h - (h * pct) / 100;

  // Draw vertical lines to fill the liquid and create waves
  for (int lx = 0; lx < w; lx++) {
    // Primary Wave (Very Slow, Larger Amp)
    int wave1 = (fast_sine(lx * 3 + tick / 2) * 5) / 128; // Speed 0.5, Amp 5
    // Secondary Wave (Slowest, Larger Amp)
    int wave2 = (fast_sine(lx * 1 - tick / 4) * 3) / 128; // Speed 0.25, Amp 3

    int wave_y = target_y + wave1 + wave2;
    if (wave_y < y)
      wave_y = y;
    if (wave_y > y + h)
      wave_y = y + h;

    int fill_h = (y + h) - wave_y;
    if (fill_h > 0) {
      // Draw liquid column with a slight gradient
      uint32_t col = color1;
      // Fade to color2 at the bottom for depth
      winmgr_fill_rect(win, x + lx, wave_y, 1, fill_h, col);

      // Surface highlight (foam/glare)
      winmgr_fill_rect(win, x + lx, wave_y, 1, 1, 0xAAFFFFFF);
    }
  }
}

void sysmon_draw(void *w) {
  window_t *win = (window_t *)w;
  int ww = win->width;
  int wh = win->height;

  // Background - Frosted look
  winmgr_fill_rect(win, 0, 0, ww, wh, 0xDD111111);
  winmgr_draw_rect(win, 0, 0, ww, wh, 0xFF555555);

  int box_w = (ww - 30) / 2;
  int box_h = wh - 45;

  // CPU Container
  int x1 = 10;
  int y1 = 30;
  sysmon_fill_liquid(win, x1, y1, box_w, box_h, last_cpu_pct, 0xFFFF3300,
                     0xFF881100);
  winmgr_draw_text(win, x1 + 5, 8, "CPU", 0xFFFFFFFF);

  char buf[16];
  k_itoa(last_cpu_pct, buf);
  strcat(buf, "%");
  winmgr_draw_text(win, x1 + box_w - 35, 8, buf, 0xFFFFFF00);

  // RAM Container
  int x2 = x1 + box_w + 10;
  sysmon_fill_liquid(win, x2, y1, box_w, box_h, last_ram_pct, 0xFF00AAFF,
                     0xFF004488);
  winmgr_draw_text(win, x2 + 5, 8, "RAM", 0xFFFFFFFF);

  k_itoa(last_ram_pct, buf);
  strcat(buf, "%");
  winmgr_draw_text(win, x2 + box_w - 35, 8, buf, 0xFFFFFF00);

  // Resize handle (bottom right)
  winmgr_fill_rect(win, ww - 10, wh - 10, 8, 8, 0x88555555);
  winmgr_draw_rect(win, ww - 10, wh - 10, 8, 8, 0xFFAAAAAA);
}

void sysmon_on_mouse(void *w, int mx, int my, int buttons) {
  window_t *win = (window_t *)w;
  static int dragging = 0;
  static int resizing = 0;
  static int off_x = 0, off_y = 0;
  static int start_w = 0, start_h = 0;
  static int prev_sysmon_btn = 0;
  int is_click = (buttons & 1) && !(prev_sysmon_btn & 1);
  prev_sysmon_btn = buttons;

  // Check for resize handle click
  if (buttons & 1) {
    if (mx >= win->width - 10 && my >= win->height - 10 && !dragging) {
      if (!resizing && is_click) {
        resizing = 1;
        off_x = mx;
        off_y = my;
        start_w = win->width;
        start_h = win->height;
      }
    } else if (!resizing) { // Only allow dragging if not resizing
      if (!dragging && is_click) {
        dragging = 1;
        off_x = mx;
        off_y = my;
      }
    }
  } else {
    dragging = 0;
    resizing = 0;
  }

  if (dragging) {
    extern int mouse_x, mouse_y;
    int nx = mouse_x - off_x;
    int ny = mouse_y - off_y;
    if (nx < 10) nx = 10;
    if (nx + win->width > screen_width - 10) nx = screen_width - win->width - 10;
    if (ny < 10) ny = 10;
    if (ny + win->height > screen_height - 60) ny = screen_height - win->height - 60;
    win->x = nx;
    win->y = ny;
    win->is_maximized = 0;
    win->is_snapped = 0;
    extern void compositor_invalidate_rect(int, int, int, int);
    compositor_invalidate_rect(0, 0, screen_width, screen_height);
  } else if (resizing) {
    extern int mouse_x, mouse_y;
    int new_w = start_w + (mouse_x - (win->x + off_x));
    int new_h = start_h + (mouse_y - (win->y + off_y));

    // Clamped sizes: minimum 160x90, maximum 360x200
    if (new_w < 160) new_w = 160;
    if (new_w > 360) new_w = 360;
    if (new_h < 90) new_h = 90;
    if (new_h > 200) new_h = 200;

    win->width = new_w;
    win->height = new_h;
    win->is_maximized = 0;
    win->is_snapped = 0;

    // Safety: Reallocate surface to match new dimensions
    extern int winmgr_resize_surface(window_t *, int, int);
    winmgr_resize_surface(win, new_w, new_h);

    win->needs_redraw = 1; // Request redraw for new size
    extern void compositor_invalidate_rect(int, int, int, int);
    compositor_invalidate_rect(0, 0, screen_width, screen_height);
  }
}

void sysmon_update(window_t *win) {
  if (!win || win->id == 0 || win->is_minimized || win->ws_hidden || win->fading_mode == 2)
    return;

  extern int workspace_get_current(void);
  if (win->workspace != workspace_get_current() && !win->is_sticky)
    return;

  extern uint32_t tick;
  if (tick - last_update_tick >= UPDATE_TICKS) {
    last_update_tick = tick;
    // RAM Stats
    uint32_t total = heap_get_total_bytes();
    uint32_t used = heap_get_used_bytes();
    if (total > 0)
      last_ram_pct = (used * 100) / total;

    // CPU Stats — use desktop_idle_cycles accurately scaled across all active SMP cores.
    extern volatile uint64_t desktop_idle_cycles;
    extern int smp_get_cpu_count(void);
    
    static uint64_t last_update_tsc = 0;
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t current_tsc = ((uint64_t)hi << 32) | lo;
    
    if (last_update_tsc == 0) {
      last_update_tsc = current_tsc;
      __atomic_exchange_n(&desktop_idle_cycles, 0, __ATOMIC_RELAXED);
      return;
    }
    
    uint64_t elapsed_tsc = (current_tsc > last_update_tsc) ? (current_tsc - last_update_tsc) : 0;
    last_update_tsc = current_tsc;

    int num_cpus = smp_get_cpu_count();
    if (num_cpus < 1) num_cpus = 1;

    uint64_t total_cycles = elapsed_tsc * (uint64_t)num_cpus;
    uint64_t idle_cycles = __atomic_exchange_n(&desktop_idle_cycles, 0, __ATOMIC_RELAXED);

    int idle_pct = 100;
    if (total_cycles > 0) {
      if (idle_cycles > total_cycles) idle_cycles = total_cycles;
      idle_pct = (int)((idle_cycles * 100) / total_cycles);
    }
    
    if (idle_pct > 100) idle_pct = 100;
    if (idle_pct < 0) idle_pct = 0;

    int cpu_pct = 100 - idle_pct;
    // Active desktop UI natural baseline (1% minimum when OS is running)
    if (cpu_pct < 1) cpu_pct = 1;
    if (cpu_pct > 100) cpu_pct = 100;

    last_cpu_pct = cpu_pct;
  }

  // Throttle wave animation redraw to save CPU:
  // ~8fps (every 31 ticks ~= 125ms) when active, 2fps (~500ms / 125 ticks) when idle.
  // CRITICAL: Do NOT set force_full_redraw — that forces an 8MB full-screen blit!
  // Instead, use WIN_DIRTY to only invalidate the sysmon window area.
  static uint32_t last_wave_tick = 0;
  uint32_t wave_interval = (last_cpu_pct <= 3) ? 125 : 31;
  if (tick - last_wave_tick >= wave_interval) {
    last_wave_tick = tick;

    // If an active opaque standard window fully covers sysmon, skip dirtying
    extern window_t *active_window;
    if (active_window && active_window->id != 0 && !active_window->is_minimized &&
        !(active_window->flags & WINDOW_FLAG_WIDGET) && active_window->opacity == 255) {
      if (active_window->is_maximized ||
          (active_window->x <= win->x &&
           active_window->y <= win->y &&
           active_window->x + active_window->width >= win->x + win->width &&
           active_window->y + active_window->height >= win->y + win->height)) {
        return;
      }
    }

    WIN_DIRTY(win);
  }
}

window_t *sysmon_create() {
  extern window_t *winmgr_create_widget(int x, int y, int w, int h, const char *title);
  window_t *win = winmgr_create_widget(screen_width - 240, 40, SYSMON_W,
                                       SYSMON_H, "SysMon");
  if (!win)
    return 0;

  win->draw = sysmon_draw;
  win->on_mouse = sysmon_on_mouse;
  win->bg_color = 0x00000000;

  return win;
}
