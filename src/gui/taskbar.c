#include "taskbar.h"
#include "../kernel/acpi_battery.h"
#include "shellbar_color.h"
#include "../drivers/rtc.h"
#include "../drivers/vga.h"
#include "../kernel/config.h"
#include "../kernel/screen.h"
#include "../kernel/string.h"
#include "../kernel/window.h"
#include "../kernel/workspace.h"
#include "startmenu.h"
#include "sysmenu.h"
#include "font.h"
#include "new_icons.h"
#include "tray_icons.h"
#include "desktop_text_icon.h"
#include "plus_icon.h"
extern void compositor_blur_rect(uint32_t *buffer, int x, int y, int w, int h, int radius);
extern uint32_t *backbuffer;

#define TASKBAR_HEIGHT 54
#define ICON_SIZE 36
#define START_BTN_W 48
#define BTN_W 44
#define BTN_GAP 4

// --- Magnification Math ---
static inline float kabs_f(float x) { return x < 0 ? -x : x; }
static float kcos(float x) {
  // Taylor series: 1 - x^2/2! + x^4/4! - x^6/6!
  float x2 = x * x;
  float x4 = x2 * x2;
  float x6 = x4 * x2;
  return 1.0f - (x2 / 2.0f) + (x4 / 24.0f) - (x6 / 720.0f);
}

rtc_time_t cached_time;
uint32_t last_rtc_tick = 0;
extern uint32_t get_timer_ticks(void);
extern int rect_intersect(rect_t a, rect_t b, rect_t *out);
extern window_t windows[];
extern int window_count;
extern void winmgr_bring_to_front(window_t *win);

static taskbar_state_t g_taskbar = {0};
static int taskbar_initialized = 0;

// Draw a stylized Eagle icon ("egal")
static void draw_eagle_icon(int x, int y, uint32_t *buffer) {
  uint32_t col = 0xFFFFFFFF; // White Eagle
  // Body/Head
  vga_draw_rect_lfb(x + 12, y + 4, 6, 8, col, buffer);
  // Beak
  vga_draw_rect_lfb(x + 18, y + 6, 4, 2, 0xFFFFD700, buffer); // Golden beak
  // Wings
  vga_draw_rect_lfb(x + 4, y + 10, 8, 4, col, buffer);   // Left wing top
  vga_draw_rect_lfb(x + 18, y + 10, 8, 4, col, buffer);  // Right wing top
  vga_draw_rect_lfb(x + 2, y + 14, 10, 4, col, buffer);  // Left wing mid
  vga_draw_rect_lfb(x + 18, y + 14, 10, 4, col, buffer); // Right wing mid
  // Tail
  vga_draw_rect_lfb(x + 10, y + 20, 10, 6, col, buffer);
}



// Helper to map app IDs
// NOTE: Apps are launched by calling their init function DIRECTLY (not via
// task_launch_app). This is critical for correct input dispatch.
//
// When task_launch_app() is used, the app's window gets owner_pid set to the
// new child task's PID. The window manager then routes keyboard/mouse events
// via IPC (msg_send) to that PID — but app inits just set up callbacks and
// return immediately (they run no message loop), so the child task becomes
// ZOMBIE and IPC messages are never processed → mouse/keyboard dead.
//
// Calling init() directly (as startmenu and sysmenu do) keeps owner_pid as
// the desktop task PID, so input is dispatched via direct on_key/on_mouse
// callbacks, which always works.
static void launch_app_by_id(int id) {
  extern void terminal_init();
  extern void calculator_init();
  extern void editor_init();
  extern void explorer_init();
  extern void paint_init();
  extern void taskmgr_init();
  extern void settings_init();
  extern void videoplayer_init(const char *path);
  extern void browser_init(void);
  extern void pdfreader_init();
  extern void mail_app_init();
  extern void camera_app_init();
  extern void photos_init();
  extern void recorder_init();
  extern void chat_init();
  extern void phone_init();
  extern void song_app_init();
  extern void purepoint_init();

  switch (id) {
  case 0: terminal_init(); break;
  case 1: calculator_init(); break;
  case 2: editor_init(); break;
  case 3: explorer_init(); break;
  case 4: paint_init(); break;
  case 5: explorer_init(); break;
  case 6: taskmgr_init(); break;
  case 7: browser_init(); break;
  case 8: videoplayer_init(0); break;
  case 9: settings_init(); break;
  case 10: pdfreader_init(); break;
  case 11: camera_app_init(); break;
  case 12: photos_init(); break;
  case 13: mail_app_init(); break;
  case 14: recorder_init(); break;
  case 15: chat_init(); break;
  case 16: phone_init(); break;
  case 17: song_app_init(); break;
  case 19: purepoint_init(); break;
  }
}

static void draw_alpha_bitmap_clip(int dx, int dy, int w, int h, const uint32_t *src, uint32_t *dest,
                                   int clip_x, int clip_y, int clip_w, int clip_h) {
  extern int screen_width, screen_height;
  int x0 = dx < clip_x ? clip_x : dx;
  int y0 = dy < clip_y ? clip_y : dy;
  int x1 = (dx + w) > (clip_x + clip_w) ? (clip_x + clip_w) : (dx + w);
  int y1 = (dy + h) > (clip_y + clip_h) ? (clip_y + clip_h) : (dy + h);

  if (x0 >= x1 || y0 >= y1)
    return;

  for (int py = y0; py < y1; py++) {
    if (py < 0 || py >= screen_height) continue;
    int sy = py - dy;
    for (int px = x0; px < x1; px++) {
      if (px < 0 || px >= screen_width) continue;
      int sx = px - dx;
      uint32_t p = src[sy * w + sx];
      uint32_t a = (p >> 24) & 0xFF;
      if (a == 255) {
        dest[py * screen_width + px] = p;
      } else if (a > 0) {
        uint32_t bg = dest[py * screen_width + px];
        uint32_t r1 = (p >> 16) & 0xFF, g1 = (p >> 8) & 0xFF, b1 = p & 0xFF;
        uint32_t r2 = (bg >> 16) & 0xFF, g2 = (bg >> 8) & 0xFF, b2 = bg & 0xFF;
        uint32_t r = (r1 * a + r2 * (255 - a)) / 255;
        uint32_t g = (g1 * a + g2 * (255 - a)) / 255;
        uint32_t b = (b1 * a + b2 * (255 - a)) / 255;
        dest[py * screen_width + px] = (0xFF << 24) | (r << 16) | (g << 8) | b;
      }
    }
  }
}

static void draw_alpha_bitmap(int dx, int dy, int w, int h, const uint32_t *src, uint32_t *dest) {
  extern int screen_width, screen_height;
  draw_alpha_bitmap_clip(dx, dy, w, h, src, dest, 0, 0, screen_width, screen_height);
}
// Local struct for searching
typedef struct {
  int app_id;
  int is_running;
  int is_pinned;
  window_t *win_ref;
} dock_search_t;

static dock_search_t dock_icons[MAX_DOCK_ICONS];
static int dock_icon_count = 0;

static void add_to_dock_icons(int aid, int pinned, int running, window_t *w) {
  if (dock_icon_count >= MAX_DOCK_ICONS)
    return;
  dock_icons[dock_icon_count].app_id = aid;
  dock_icons[dock_icon_count].is_pinned = pinned;
  dock_icons[dock_icon_count].is_running = running;
  dock_icons[dock_icon_count].win_ref = w;
  dock_icon_count++;
}

// --- Magnification Logic ---
static void taskbar_update_magnification(int mx, int my) {
  extern os_config_t global_config;
  int is_vertical = (global_config.taskbar_position == 1 ||
                     global_config.taskbar_position == 2);

  float max_scale = 1.55f;
  int min_size = 72;

  if (!is_vertical) {
    // 1. Calculate perfectly continuous fractional index (u)
    float u = -1.0f;
    if (g_taskbar.hovered_index != -1) {
      for (int i = 0; i < g_taskbar.icon_count; i++) {
        float sw = 72.0f * g_taskbar.icons[i].scale;
        float left = g_taskbar.icons[i].x - (sw - 72.0f) / 2.0f;
        if (mx >= left && mx < left + sw) {
          float offset = (mx - (left + sw / 2.0f)) / sw;
          u = (float)i + offset;
          break;
        }
      }
    }
    // 2. Apply target scales using Cosine curve based on index distance
    for (int i = 0; i < g_taskbar.icon_count; i++) {
      if (u < 0.0f) {
        g_taskbar.icons[i].target_scale = 1.0f;
      } else {
        float dist = kabs_f((float)i - u);
        float radius = 1.6f;
        if (dist < radius) {
          float angle = (dist / radius) * 1.57079f;
          g_taskbar.icons[i].target_scale = 1.0f + (max_scale - 1.0f) * kcos(angle);
        } else {
          g_taskbar.icons[i].target_scale = 1.0f;
        }
      }
    }

    int total_w = 0;
    for (int i = 0; i < g_taskbar.icon_count; i++) {
      total_w += (int)(min_size * g_taskbar.icons[i].target_scale);
    }

    int cur_dock_w = 276 + total_w;
    int cur_dock_x = (screen_width - cur_dock_w) / 2;
    float start_x = (float)cur_dock_x + 100.0f;
    float cur_x = start_x;
    for (int i = 0; i < g_taskbar.icon_count; i++) {
      float sw = (float)min_size * g_taskbar.icons[i].target_scale;
      g_taskbar.icons[i].target_x = cur_x + (sw - (float)min_size) / 2.0f;
      g_taskbar.icons[i].target_y = 0.0f;
      cur_x += sw;
    }
  } else {
    // 1. Calculate perfectly continuous fractional index (u)
    float u = -1.0f;
    if (g_taskbar.hovered_index != -1) {
      for (int i = 0; i < g_taskbar.icon_count; i++) {
        float sh = 72.0f * g_taskbar.icons[i].scale;
        float top = g_taskbar.icons[i].y - (sh - 72.0f) / 2.0f;
        if (my >= top && my < top + sh) {
          float offset = (my - (top + sh / 2.0f)) / sh;
          u = (float)i + offset;
          break;
        }
      }
    }
    // 2. Apply target scales using Cosine curve based on index distance
    for (int i = 0; i < g_taskbar.icon_count; i++) {
      if (u < 0.0f) {
        g_taskbar.icons[i].target_scale = 1.0f;
      } else {
        float dist = kabs_f((float)i - u);
        float radius = 1.6f;
        if (dist < radius) {
          float angle = (dist / radius) * 1.57079f;
          g_taskbar.icons[i].target_scale = 1.0f + (max_scale - 1.0f) * kcos(angle);
        } else {
          g_taskbar.icons[i].target_scale = 1.0f;
        }
      }
    }

    int total_w = 0;
    for (int i = 0; i < g_taskbar.icon_count; i++) {
      total_w += (int)(min_size * g_taskbar.icons[i].target_scale);
    }

    float start_y = (float)(screen_height - (total_w + 128)) / 2.0f + 16.0f;
    float cur_y = start_y;
    for (int i = 0; i < g_taskbar.icon_count; i++) {
      float sw = (float)min_size * g_taskbar.icons[i].target_scale;
      g_taskbar.icons[i].target_y = cur_y + (sw - (float)min_size) / 2.0f;
      g_taskbar.icons[i].target_x = 0.0f;
      cur_y += sw;
    }
  }
}

static int taskbar_dirty_flag = 0;

void taskbar_invalidate(void) {
  taskbar_dirty_flag = 1;
  extern void compositor_invalidate_rect(int x, int y, int w, int h);
  compositor_invalidate_rect(g_taskbar.dock_x - 32, g_taskbar.dock_y - 32, g_taskbar.dock_w + 64, g_taskbar.dock_h + 64);
}

int taskbar_is_animating(void) {
  // If mouse is not hovering the dock, snap resting discrepancies immediately
  if (g_taskbar.hovered_index == -1) {
    if (kabs_f(g_taskbar.anim_dock_x - g_taskbar.dock_x) < 4.0f) g_taskbar.anim_dock_x = g_taskbar.dock_x;
    if (kabs_f(g_taskbar.anim_dock_y - g_taskbar.dock_y) < 4.0f) g_taskbar.anim_dock_y = g_taskbar.dock_y;
    if (kabs_f(g_taskbar.anim_dock_w - g_taskbar.dock_w) < 4.0f) g_taskbar.anim_dock_w = g_taskbar.dock_w;
    if (kabs_f(g_taskbar.anim_dock_h - g_taskbar.dock_h) < 4.0f) g_taskbar.anim_dock_h = g_taskbar.dock_h;
  }

  // Check dock slide animation (e.g. HUD open/close, auto-hide)
  if (kabs_f(g_taskbar.anim_dock_x - g_taskbar.dock_x) > 0.5f ||
      kabs_f(g_taskbar.anim_dock_y - g_taskbar.dock_y) > 0.5f ||
      kabs_f(g_taskbar.anim_dock_w - g_taskbar.dock_w) > 0.5f ||
      kabs_f(g_taskbar.anim_dock_h - g_taskbar.dock_h) > 0.5f)
    return 1;

  extern os_config_t global_config;
  int is_vertical = (global_config.taskbar_position == 1 ||
                     global_config.taskbar_position == 2);
  for (int i = 0; i < g_taskbar.icon_count; i++) {
    dock_icon_state_t *icon = &g_taskbar.icons[i];
    if (kabs_f(icon->scale - icon->target_scale) > 0.01f)
      return 1;
    if (!is_vertical) {
      if (kabs_f(icon->x - icon->target_x) > 1.0f)
        return 1;
      if (kabs_f(icon->y_offset) > 1.0f)
        return 1;
    } else {
      if (kabs_f(icon->y - icon->target_y) > 1.0f)
        return 1;
      if (kabs_f(icon->x_offset) > 1.0f)
        return 1;
    }
  }
  return 0;
}

void taskbar_tick_animations(float dt) {
  extern os_config_t global_config;
  int is_vertical = (global_config.taskbar_position == 1 ||
                     global_config.taskbar_position == 2);
  int dirty = 0;

  // Track HUD state to trigger redraw when it closes
  static int last_is_hud = 0;
  extern int hudmenu_is_open(void);
  int cur_is_hud = hudmenu_is_open();
  if (cur_is_hud != last_is_hud) {
    dirty = 1;
    taskbar_dirty_flag = 1;
    extern int screen_width, screen_height;
    extern void compositor_invalidate_rect(int x, int y, int w, int h);
    compositor_invalidate_rect(0, 0, screen_width, screen_height);
    last_is_hud = cur_is_hud;
  }

  // Smooth frame-rate-independent lerp factors calibrated to 60 FPS (dt ~ 0.016s)
  float time_scale = (dt > 0.0001f) ? (dt * 60.0f) : 1.0f;
  if (time_scale > 2.5f) time_scale = 2.5f;
  if (time_scale < 0.2f) time_scale = 0.2f;

  float lerp_speed = 0.34f * time_scale;
  if (lerp_speed > 0.85f) lerp_speed = 0.85f;

  float dock_lerp = 0.34f * time_scale;
  if (dock_lerp > 0.85f) dock_lerp = 0.85f;

  float snap_thresh = (g_taskbar.hovered_index == -1) ? 2.0f : 0.5f;

  if (kabs_f(g_taskbar.anim_dock_x - g_taskbar.dock_x) > snap_thresh) {
    g_taskbar.anim_dock_x += (g_taskbar.dock_x - g_taskbar.anim_dock_x) * dock_lerp;
    dirty = 1;
  } else if (g_taskbar.anim_dock_x != g_taskbar.dock_x) {
    g_taskbar.anim_dock_x = g_taskbar.dock_x;
    dirty = 1;
  }

  if (kabs_f(g_taskbar.anim_dock_y - g_taskbar.dock_y) > snap_thresh) {
    g_taskbar.anim_dock_y += (g_taskbar.dock_y - g_taskbar.anim_dock_y) * dock_lerp;
    dirty = 1;
  } else if (g_taskbar.anim_dock_y != g_taskbar.dock_y) {
    g_taskbar.anim_dock_y = g_taskbar.dock_y;
    dirty = 1;
  }

  if (kabs_f(g_taskbar.anim_dock_w - g_taskbar.dock_w) > snap_thresh) {
    g_taskbar.anim_dock_w += (g_taskbar.dock_w - g_taskbar.anim_dock_w) * dock_lerp;
    dirty = 1;
  } else if (g_taskbar.anim_dock_w != g_taskbar.dock_w) {
    g_taskbar.anim_dock_w = g_taskbar.dock_w;
    dirty = 1;
  }

  if (kabs_f(g_taskbar.anim_dock_h - g_taskbar.dock_h) > snap_thresh) {
    g_taskbar.anim_dock_h += (g_taskbar.dock_h - g_taskbar.anim_dock_h) * dock_lerp;
    dirty = 1;
  } else if (g_taskbar.anim_dock_h != g_taskbar.dock_h) {
    g_taskbar.anim_dock_h = g_taskbar.dock_h;
    dirty = 1;
  }

  for (int i = 0; i < g_taskbar.icon_count; i++) {
    dock_icon_state_t *icon = &g_taskbar.icons[i];

    // Lerp scale
    if (kabs_f(icon->scale - icon->target_scale) > 0.005f) {
      icon->scale += (icon->target_scale - icon->scale) * lerp_speed;
      dirty = 1;
    } else if (icon->scale != icon->target_scale) {
      icon->scale = icon->target_scale;
      dirty = 1;
    }

    // Lerp X
    if (kabs_f(icon->x - icon->target_x) > snap_thresh) {
      icon->x += (icon->target_x - icon->x) * lerp_speed;
      dirty = 1;
    } else if (icon->x != icon->target_x) {
      icon->x = icon->target_x;
      dirty = 1;
    }

    // Lerp Y
    if (kabs_f(icon->y - icon->target_y) > snap_thresh) {
      icon->y += (icon->target_y - icon->y) * lerp_speed;
      dirty = 1;
    } else if (icon->y != icon->target_y) {
      icon->y = icon->target_y;
      dirty = 1;
    }

    // Y Bounce (Hop) offset
    float target_y = 0.0f;
    if (!is_vertical && g_taskbar.hovered_index != -1) {
      target_y = -25.0f * (icon->scale - 1.0f);
    }
    if (kabs_f(icon->y_offset - target_y) > snap_thresh) {
      icon->y_offset += (target_y - icon->y_offset) * lerp_speed;
      dirty = 1;
    } else if (icon->y_offset != target_y) {
      icon->y_offset = target_y;
      dirty = 1;
    }

    // X Bounce offset
    float target_x_off = 0.0f;
    if (is_vertical && g_taskbar.hovered_index != -1) {
      float dir = (global_config.taskbar_position == 1) ? 1.0f : -1.0f;
      target_x_off = dir * 25.0f * (icon->scale - 1.0f);
    }
    if (kabs_f(icon->x_offset - target_x_off) > snap_thresh) {
      icon->x_offset += (target_x_off - icon->x_offset) * lerp_speed;
      dirty = 1;
    } else if (icon->x_offset != target_x_off) {
      icon->x_offset = target_x_off;
      dirty = 1;
    }

    // Snap resting state when not hovered
    if (g_taskbar.hovered_index == -1) {
      if (kabs_f(icon->scale - 1.0f) < 0.02f) icon->scale = 1.0f;
      if (!is_vertical) {
        if (kabs_f(icon->x - icon->target_x) < 2.0f) icon->x = icon->target_x;
        if (kabs_f(icon->y_offset) < 2.0f) icon->y_offset = 0.0f;
      } else {
        if (kabs_f(icon->y - icon->target_y) < 2.0f) icon->y = icon->target_y;
        if (kabs_f(icon->x_offset) < 2.0f) icon->x_offset = 0.0f;
      }
    }
  }

  static float prev_anim_x = -1, prev_anim_y = -1, prev_anim_w = -1, prev_anim_h = -1;

  if (dirty) {
    extern int screen_width, screen_height;
    extern void compositor_invalidate_rect(int x, int y, int w, int h);
    if (g_taskbar.edit_mode) {
      compositor_invalidate_rect(0, 0, screen_width, screen_height);
    } else {
      int pad = 28;
      float cur_x = g_taskbar.anim_dock_x;
      float cur_y = g_taskbar.anim_dock_y;
      float cur_w = g_taskbar.anim_dock_w;
      float cur_h = g_taskbar.anim_dock_h;

      if (prev_anim_x < 0) {
        prev_anim_x = cur_x; prev_anim_y = cur_y;
        prev_anim_w = cur_w; prev_anim_h = cur_h;
      }

      float min_x = (cur_x < prev_anim_x) ? cur_x : prev_anim_x;
      float min_y = (cur_y < prev_anim_y) ? cur_y : prev_anim_y;
      float max_x = ((cur_x + cur_w) > (prev_anim_x + prev_anim_w)) ? (cur_x + cur_w) : (prev_anim_x + prev_anim_w);
      float max_y = ((cur_y + cur_h) > (prev_anim_y + prev_anim_h)) ? (cur_y + cur_h) : (prev_anim_y + prev_anim_h);

      int inv_x = (int)min_x - pad;
      int inv_y = (int)min_y - pad;
      int inv_w = (int)(max_x - min_x) + pad * 2;
      int inv_h = (int)(max_y - min_y) + pad * 2;
      compositor_invalidate_rect(inv_x, inv_y, inv_w, inv_h);

      prev_anim_x = cur_x; prev_anim_y = cur_y;
      prev_anim_w = cur_w; prev_anim_h = cur_h;
    }
  } else {
    prev_anim_x = -1;
  }
}


// --- WINDOW ARRANGEMENT MODE SWITCHER ICON (64x64 Squircle) ---
static void dock_draw_layout_switcher(int tile_x, int tile_y, int is_hovered, uint32_t *buffer, rect_t clip) {
  rect_t tile_r = {tile_x, tile_y, 64, 64};
  rect_t dummy;
  if (!rect_intersect(clip, tile_r, &dummy))
    return;

  extern wm_layout_t winmgr_get_layout(void);
  wm_layout_t cur_layout = winmgr_get_layout();

  // 1. Rich sapphire/royal blue squircle base matching dock icons
  uint32_t bg_col = (cur_layout == LAYOUT_FLOATING) ? 0xFF1E3A8A : 0xFF2563EB;
  uint32_t border_col = is_hovered ? 0x90FFFFFF : 0x45FFFFFF;

  // Squircle base (radius 14, 1px frosted glass border)
  vga_draw_rect_blend_lfb_clip(tile_x, tile_y, 64, 64, bg_col, 1, border_col, buffer, 14, clip.x, clip.y, clip.w, clip.h);

  // Top specular reflection & inner depth
  vga_draw_rect_blend_lfb_clip(tile_x + 2, tile_y + 2, 60, 26, 0x3060A5FA, 0, 0, buffer, 12, clip.x, clip.y, clip.w, clip.h);
  vga_draw_rect_blend_lfb_clip(tile_x + 4, tile_y + 3, 56, 11, 0x25FFFFFF, 0, 0, buffer, 10, clip.x, clip.y, clip.w, clip.h);
  vga_draw_rect_blend_lfb_clip(tile_x + 8, tile_y + 58, 48, 2, 0x25000000, 0, 0, buffer, 1, clip.x, clip.y, clip.w, clip.h);

  if (is_hovered) {
    vga_draw_rect_blend_lfb_clip(tile_x, tile_y, 64, 64, 0x20FFFFFF, 0, 0, buffer, 14, clip.x, clip.y, clip.w, clip.h);
  }

  // 2. Graphical miniature layout diagram
  switch (cur_layout) {
    case LAYOUT_MASTER_STACK: {
      // Left Master window pane
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 11, 21, 25, 0xE8FFFFFF, 1, 0x50000000, buffer, 3, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 11, 21, 5, 0xFF1D4ED8, 0, 0, buffer, 2, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 15, tile_y + 12, 2, 2, 0xFFEF4444, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 16, tile_y + 19, 15, 2, 0xFF94A3B8, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 16, tile_y + 24, 11, 2, 0xFFCBD5E1, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 16, tile_y + 29, 14, 2, 0xFFCBD5E1, buffer, clip.x, clip.y, clip.w, clip.h);

      // Right Stack Top pane
      vga_draw_rect_blend_lfb_clip(tile_x + 37, tile_y + 11, 15, 11, 0xD0FFFFFF, 1, 0x50000000, buffer, 2, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 37, tile_y + 11, 15, 3, 0xFF3B82F6, 0, 0, buffer, 1, clip.x, clip.y, clip.w, clip.h);

      // Right Stack Bottom pane
      vga_draw_rect_blend_lfb_clip(tile_x + 37, tile_y + 25, 15, 11, 0xD0FFFFFF, 1, 0x50000000, buffer, 2, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 37, tile_y + 25, 15, 3, 0xFF3B82F6, 0, 0, buffer, 1, clip.x, clip.y, clip.w, clip.h);
      break;
    }
    case LAYOUT_FLOATING: {
      // Back floating window
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 10, 24, 19, 0xA8FFFFFF, 1, 0x40000000, buffer, 3, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 10, 24, 4, 0xFF64748B, 0, 0, buffer, 2, clip.x, clip.y, clip.w, clip.h);

      // Front floating window (overlapping)
      vga_draw_rect_blend_lfb_clip(tile_x + 25, tile_y + 16, 26, 20, 0xF5FFFFFF, 1, 0x60000000, buffer, 3, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 25, tile_y + 16, 26, 5, 0xFF1D4ED8, 0, 0, buffer, 2, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 27, tile_y + 17, 2, 2, 0xFFEF4444, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 30, tile_y + 17, 2, 2, 0xFFF59E0B, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 33, tile_y + 17, 2, 2, 0xFF10B981, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 28, tile_y + 24, 18, 2, 0xFF94A3B8, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 28, tile_y + 29, 13, 2, 0xFF94A3B8, buffer, clip.x, clip.y, clip.w, clip.h);
      break;
    }
    case LAYOUT_GRID: {
      // 4 quadrants
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 11, 18, 11, 0xF0FFFFFF, 1, 0x50000000, buffer, 2, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 11, 18, 3, 0xFF1D4ED8, 0, 0, buffer, 1, clip.x, clip.y, clip.w, clip.h);

      vga_draw_rect_blend_lfb_clip(tile_x + 34, tile_y + 11, 18, 11, 0xC0FFFFFF, 1, 0x50000000, buffer, 2, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 34, tile_y + 11, 18, 3, 0xFF3B82F6, 0, 0, buffer, 1, clip.x, clip.y, clip.w, clip.h);

      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 25, 18, 11, 0xC0FFFFFF, 1, 0x50000000, buffer, 2, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 25, 18, 3, 0xFF3B82F6, 0, 0, buffer, 1, clip.x, clip.y, clip.w, clip.h);

      vga_draw_rect_blend_lfb_clip(tile_x + 34, tile_y + 25, 18, 11, 0xC0FFFFFF, 1, 0x50000000, buffer, 2, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 34, tile_y + 25, 18, 3, 0xFF3B82F6, 0, 0, buffer, 1, clip.x, clip.y, clip.w, clip.h);
      break;
    }
    case LAYOUT_TABBED: {
      // Main pane
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 17, 38, 19, 0xE8FFFFFF, 1, 0x50000000, buffer, 3, clip.x, clip.y, clip.w, clip.h);
      // Tabs
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 11, 14, 7, 0xFFFFFFFF, 1, 0x50000000, buffer, 2, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 11, 14, 2, 0xFF1D4ED8, 0, 0, buffer, 1, clip.x, clip.y, clip.w, clip.h);

      vga_draw_rect_blend_lfb_clip(tile_x + 28, tile_y + 13, 11, 5, 0x90FFFFFF, 0, 0, buffer, 1, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 40, tile_y + 13, 11, 5, 0x90FFFFFF, 0, 0, buffer, 1, clip.x, clip.y, clip.w, clip.h);
      break;
    }
    case LAYOUT_MONOCLE: {
      // Maximized window
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 11, 38, 25, 0xEEFFFFFF, 1, 0x50000000, buffer, 3, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_blend_lfb_clip(tile_x + 13, tile_y + 11, 38, 5, 0xFF1D4ED8, 0, 0, buffer, 2, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 15, tile_y + 12, 2, 2, 0xFFEF4444, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 18, tile_y + 12, 2, 2, 0xFFF59E0B, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 21, tile_y + 12, 2, 2, 0xFF10B981, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 45, tile_y + 12, 3, 3, 0xFFFFFFFF, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 17, tile_y + 20, 28, 2, 0xFF94A3B8, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 17, tile_y + 25, 20, 2, 0xFF94A3B8, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(tile_x + 17, tile_y + 30, 24, 2, 0xFF94A3B8, buffer, clip.x, clip.y, clip.w, clip.h);
      break;
    }
    default:
      break;
  }

  // 3. Crisp Anti-Aliased Typography Badge
  const char *badge = "MST";
  if (cur_layout == LAYOUT_FLOATING) badge = "FLT";
  else if (cur_layout == LAYOUT_GRID) badge = "GRD";
  else if (cur_layout == LAYOUT_TABBED) badge = "TAB";
  else if (cur_layout == LAYOUT_MONOCLE) badge = "MON";

  int str_w = font_get_string_width(badge, 11);
  int pill_w = str_w + 12;
  if (pill_w < 36) pill_w = 36;
  int pill_x = tile_x + (64 - pill_w) / 2;
  int pill_y = tile_y + 44;

  // Frosted dark pill badge
  vga_draw_rect_blend_lfb_clip(pill_x, pill_y, pill_w, 15, 0x55000000, 1, 0x30FFFFFF, buffer, 7, clip.x, clip.y, clip.w, clip.h);

  // Vector-quality anti-aliased text
  int tx = pill_x + (pill_w - str_w) / 2;
  font_draw_string_surface_clip(tx, pill_y + 2, badge, 0xFFFFFFFF, buffer, screen_width, screen_height, 11, clip.x, clip.y, clip.w, clip.h);
}

// --- FLOATING DOCK ---
static void tray_pill_draw(uint32_t *buffer, rect_t clip) {
  if (screen_width < 600 || screen_height < 200) return;
  int pill_w = 356, pill_h = 64, pill_r = 32;
  int pill_x = screen_width - pill_w - 22;
  int pill_y = screen_height - pill_h - 25; // Exact same bottom border level as dock (screen_height - 25)
  rect_t pill_r_box = {pill_x, pill_y, pill_w, pill_h};
  rect_t pill_inter;
  if (!rect_intersect(clip, pill_r_box, &pill_inter)) return;

  int hovered = (g_taskbar.mouse_x >= pill_x && g_taskbar.mouse_x < pill_x + pill_w &&
                 g_taskbar.mouse_y >= pill_y && g_taskbar.mouse_y < pill_y + pill_h);
  uint32_t pill_bg = hovered ? 0xDD222836 : 0xCC141821;
  vga_draw_rect_blend_lfb_clip(pill_x, pill_y, pill_w, pill_h, pill_bg, 0, 0,
                               buffer, pill_r, clip.x, clip.y, clip.w, clip.h);

  int icon_y = pill_y + (pill_h - 18) / 2;
  draw_alpha_bitmap_clip(pill_x + 26,  icon_y, 18, 18, icon_tray_wifi, buffer, clip.x, clip.y, clip.w, clip.h);
  draw_alpha_bitmap_clip(pill_x + 66,  icon_y, 18, 18, icon_tray_bt,   buffer, clip.x, clip.y, clip.w, clip.h);
  draw_alpha_bitmap_clip(pill_x + 106, icon_y, 18, 18, icon_tray_vol,  buffer, clip.x, clip.y, clip.w, clip.h);

  // Live ACPI Battery icon + percentage label
  acpi_battery_state_t bat;
  acpi_battery_get_state(&bat);
  int pct = (bat.present && bat.percent >= 0) ? bat.percent : -1;
  int fill_w = (pct > 0) ? (24 * pct) / 100 : 0;
  if (pct > 0 && fill_w < 1) fill_w = 1;
  if (fill_w > 24) fill_w = 24;

  uint32_t fill_col = 0xFF22C55E;
  if (pct < 0) fill_col = 0xFF475569;
  else if (bat.charging) fill_col = 0xFF22C55E;
  else if (pct <= 10) fill_col = 0xFFEF4444;
  else if (pct <= 25) fill_col = 0xFFF59E0B;

  int bat_x = pill_x + 148, bat_y = pill_y + (pill_h - 16) / 2;
  vga_draw_rect_lfb_clip(bat_x, bat_y, 28, 16, 0xFFCBD5E1, buffer, clip.x, clip.y, clip.w, clip.h);
  vga_draw_rect_lfb_clip(bat_x + 1, bat_y + 1, 26, 14, 0xFF141821, buffer, clip.x, clip.y, clip.w, clip.h);
  if (fill_w > 0) {
    vga_draw_rect_lfb_clip(bat_x + 2, bat_y + 2, fill_w, 12, fill_col, buffer, clip.x, clip.y, clip.w, clip.h);
  }
  if (bat.charging || (bat.ac_online && bat.full)) {
    // Crisp charging bolt indicator centered on battery body
    vga_draw_rect_lfb_clip(bat_x + 13, bat_y + 3, 3, 4, 0xFFFACC15, buffer, clip.x, clip.y, clip.w, clip.h);
    vga_draw_rect_lfb_clip(bat_x + 11, bat_y + 7, 7, 2, 0xFFFACC15, buffer, clip.x, clip.y, clip.w, clip.h);
    vga_draw_rect_lfb_clip(bat_x + 13, bat_y + 9, 3, 4, 0xFFFACC15, buffer, clip.x, clip.y, clip.w, clip.h);
  }
  vga_draw_rect_lfb_clip(bat_x + 28, bat_y + 5, 3, 6, 0xFFCBD5E1, buffer, clip.x, clip.y, clip.w, clip.h);

  char bbuf[8];
  if (pct >= 0) {
    int bi = 0;
    if (pct >= 100) {
      bbuf[bi++] = '1'; bbuf[bi++] = '0'; bbuf[bi++] = '0';
    } else if (pct >= 10) {
      bbuf[bi++] = (char)('0' + (pct / 10));
      bbuf[bi++] = (char)('0' + (pct % 10));
    } else {
      bbuf[bi++] = (char)('0' + pct);
    }
    bbuf[bi++] = '%';
    bbuf[bi] = '\0';
  } else if (bat.ac_online) {
    bbuf[0] = 'A'; bbuf[1] = 'C'; bbuf[2] = '\0';
  } else {
    bbuf[0] = '-'; bbuf[1] = '-'; bbuf[2] = '%'; bbuf[3] = '\0';
  }
  font_draw_string_surface_clip(bat_x + 38, pill_y + 23, bbuf, 0xFFF8FAFC,
                                buffer, screen_width, screen_height, 17,
                                clip.x, clip.y, clip.w, clip.h);

  // Divider
  vga_draw_rect_lfb_clip(pill_x + 248, pill_y + 16, 1, 32, 0x40FFFFFF, buffer, clip.x, clip.y, clip.w, clip.h);

  // Live RTC Time HH:MM
  uint32_t now_tick = get_timer_ticks();
  if (now_tick - last_rtc_tick > 50 || last_rtc_tick == 0) {
    rtc_read(&cached_time);
    last_rtc_tick = now_tick;
  }
  char tbuf[8];
  tbuf[0] = (char)('0' + (cached_time.hour / 10) % 10);
  tbuf[1] = (char)('0' + (cached_time.hour % 10));
  tbuf[2] = ':';
  tbuf[3] = (char)('0' + (cached_time.minute / 10) % 10);
  tbuf[4] = (char)('0' + (cached_time.minute % 10));
  tbuf[5] = '\0';
  font_draw_string_surface_clip(pill_x + 268, pill_y + 23, tbuf, 0xFFF8FAFC,
                                buffer, screen_width, screen_height, 17,
                                clip.x, clip.y, clip.w, clip.h);
}

static void dock_draw(uint32_t *buffer, rect_t clip) {
  extern os_config_t global_config;
  int is_vertical = (global_config.taskbar_position == 1 ||
                     global_config.taskbar_position == 2);

  // Fast bounding box rejection: if the clip rect does not touch the dock area,
  // skip all icon layout calculations, window scans, and drawing passes.
  rect_t dock_bounds = {0, screen_height - 140, screen_width, 140};
  if (is_vertical) {
    dock_bounds.y = 0;
    dock_bounds.h = screen_height;
    dock_bounds.w = 140;
    dock_bounds.x = (global_config.taskbar_position == 1) ? 0 : (screen_width - 140);
  }
  rect_t dummy_inter;
  if (!rect_intersect(clip, dock_bounds, &dummy_inter)) {
    return;
  }

  tray_pill_draw(buffer, clip);

  // 1. Gather all icons to show
  dock_icon_count = 0;

  // Add pinned apps first
  int num = global_config.num_pinned;
  if (num < 0)
    num = 0;
  if (num > 32)
    num = 32;
  for (int i = 0; i < num; i++) {
    int aid = global_config.pinned[i];
    int is_running = 0;
    window_t *win_ref = (void *)0;

    // Check if running (only on current workspace)
    int cur_ws = workspace_get_current();
    for (int j = 0; j < window_count; j++) {
      int widx = window_z_order[j];
      if (widx < 0 || widx >= 32) continue;
      window_t *win = &windows[widx];
      if (win->id != 0 && win->app_type == aid && win->fading_mode != 2 && win->workspace == cur_ws) {
        is_running = 1;
        win_ref = win;
        break;
      }
    }
    add_to_dock_icons(aid, 1, is_running, win_ref);
  }

  // Add open but unpinned apps (only on current workspace)
  int cur_ws = workspace_get_current();
  for (int i = 0; i < window_count; i++) {
    int widx = window_z_order[i];
    if (widx < 0 || widx >= 32) continue;
    window_t *win = &windows[widx];
    if (win->id == 0 || win->fading_mode == 2 || (win->flags & WINDOW_FLAG_WIDGET) || win->workspace != cur_ws)
      continue;

    int already_pinned = 0;
    for (int j = 0; j < global_config.num_pinned; j++) {
      if (win->app_type == global_config.pinned[j]) {
        already_pinned = 1;
        break;
      }
    }

    if (!already_pinned) {
      // Also check if already in dock_icons (from another window)
      int already_in_dock = 0;
      for (int j = 0; j < dock_icon_count; j++) {
        if (dock_icons[j].app_id == win->app_type) {
          already_in_dock = 1;
          break;
        }
      }

      if (!already_in_dock) {
        add_to_dock_icons(win->app_type, 0, 1, win);
      }
    }
  }

  // Update state with icons found - Robust mapping by app_id
  int old_icon_count = g_taskbar.icon_count;
  g_taskbar.icon_count = dock_icon_count;

  for (int i = 0; i < dock_icon_count; i++) {
    int aid = dock_icons[i].app_id;

    // Find existing state for this app_id
    int found = 0;
    for (int j = 0; j < old_icon_count; j++) {
      if (g_taskbar.icons[j].app_id == aid) {
        // Move existing state to new position i
        if (i != j) {
          dock_icon_state_t tmp = g_taskbar.icons[i];
          g_taskbar.icons[i] = g_taskbar.icons[j];
          g_taskbar.icons[j] = tmp;
        }
        found = 1;
        break;
      }
    }

    // Sync transient info
    g_taskbar.icons[i].app_id = aid;
    g_taskbar.icons[i].is_pinned = dock_icons[i].is_pinned;
    g_taskbar.icons[i].is_running = dock_icons[i].is_running;
    g_taskbar.icons[i].win_ref = dock_icons[i].win_ref;

    if (!found) {
      // Initialize new icon
      g_taskbar.icons[i].scale = 1.0f;
      g_taskbar.icons[i].target_scale = 1.0f;
      g_taskbar.icons[i].y_offset = 0.0f;
      g_taskbar.icons[i].x_offset = 0.0f;
      if (!is_vertical) {
        int init_dock_w = 276 + (int)(dock_icon_count * 72.0f);
        int init_dock_x = (screen_width - init_dock_w) / 2;
        float start_x = (float)init_dock_x + 100.0f;
        g_taskbar.icons[i].x = start_x + (i * 72.0f);
        g_taskbar.icons[i].y = 0;
      } else {
        g_taskbar.icons[i].x = 0;
        float start_y = (screen_height - (dock_icon_count * 72.0f)) / 2.0f;
        g_taskbar.icons[i].y = start_y + (i * 72.0f);
      }
    }
  }

  for (int i = dock_icon_count; i < MAX_DOCK_ICONS; i++) {
    memset(&g_taskbar.icons[i], 0, sizeof(dock_icon_state_t));
  }

  // Always recalculate targets to handle app launches/closures correctly
  static int last_known_count = 0;
  if (dock_icon_count != last_known_count || taskbar_dirty_flag || !taskbar_initialized) {
    taskbar_dirty_flag = 0;
    taskbar_update_magnification(g_taskbar.mouse_x, g_taskbar.mouse_y);
    for (int i = 0; i < g_taskbar.icon_count; i++) {
      if (!taskbar_initialized || kabs_f(g_taskbar.icons[i].x - g_taskbar.icons[i].target_x) > 60.0f) {
        g_taskbar.icons[i].x = g_taskbar.icons[i].target_x;
        g_taskbar.icons[i].y = g_taskbar.icons[i].target_y;
      }
    }
    if (!taskbar_initialized) {
      taskbar_initialized = 1;
    }
    last_known_count = dock_icon_count;
  }

  // Calculate dock size
  float total_icon_w = 0.0f;
  for (int i = 0; i < g_taskbar.icon_count; i++)
    total_icon_w += (72.0f * g_taskbar.icons[i].scale);

  int dock_w, dock_h, dock_x, dock_y;
  if (!is_vertical) {
    dock_h = 90;
    dock_w = 276 + (int)total_icon_w; // Room for plus (64), app icons, sysmenu (64), tile mode (64), and balanced gaps
    dock_x = (screen_width - dock_w) / 2;
    dock_y = screen_height - dock_h - 25; // Lifted up
  } else {
    dock_w = 90;
    dock_h = 128 + (int)total_icon_w;
    dock_y = (screen_height - dock_h) / 2;
    dock_x =
        (global_config.taskbar_position == 1) ? 8 : (screen_width - dock_w - 8);
  }

  extern window_t *active_window;
  int is_max = (active_window && active_window->id != 0 && active_window->is_maximized &&
                !(active_window->flags & WINDOW_FLAG_WIDGET));
  
  extern int hudmenu_is_open(void);
  int is_hud = hudmenu_is_open();

  if (global_config.auto_hide_taskbar || is_max) {
      int is_hovering = 0;
      if (!is_vertical) {
          if (g_taskbar.mouse_y >= screen_height - 12 || 
              (g_taskbar.mouse_y >= g_taskbar.anim_dock_y && g_taskbar.mouse_x >= g_taskbar.anim_dock_x && g_taskbar.mouse_x <= g_taskbar.anim_dock_x + g_taskbar.anim_dock_w)) {
              is_hovering = 1;
          }
          if (!is_hovering) dock_y = screen_height + 25;
      } else {
         if (global_config.taskbar_position == 1) { // Left
            if (g_taskbar.mouse_x <= 12 ||
                (g_taskbar.mouse_x <= g_taskbar.anim_dock_x + g_taskbar.anim_dock_w && g_taskbar.mouse_y >= g_taskbar.anim_dock_y && g_taskbar.mouse_y <= g_taskbar.anim_dock_x + g_taskbar.anim_dock_h)) {
                is_hovering = 1;
            }
            if (!is_hovering) dock_x = -dock_w - 25;
         } else { // Right
            if (g_taskbar.mouse_x >= screen_width - 12 ||
                (g_taskbar.mouse_x >= g_taskbar.anim_dock_x && g_taskbar.mouse_y >= g_taskbar.anim_dock_y && g_taskbar.mouse_y <= g_taskbar.anim_dock_x + g_taskbar.anim_dock_h)) {
                is_hovering = 1;
            }
            if (!is_hovering) dock_x = screen_width + 15;
         }
      }
  }

  // HUD menu animation: ALWAYS slide DOWN off the screen
  if (is_hud) {
      dock_y = screen_height + 25;
  }

  g_taskbar.dock_x = dock_x;
  g_taskbar.dock_y = dock_y;
  g_taskbar.dock_w = dock_w;
  g_taskbar.dock_h = dock_h;

  if (!taskbar_initialized || g_taskbar.anim_dock_w == 0 ||
      (g_taskbar.hovered_index == -1 && kabs_f(g_taskbar.anim_dock_w - (float)dock_w) > 40.0f)) {
    g_taskbar.anim_dock_x = dock_x;
    g_taskbar.anim_dock_y = dock_y;
    g_taskbar.anim_dock_w = dock_w;
    g_taskbar.anim_dock_h = dock_h;
  }

  int bd_x = (int)g_taskbar.anim_dock_x;
  int bd_y = (int)g_taskbar.anim_dock_y;
  int bd_w = (int)g_taskbar.anim_dock_w;
  int bd_h = (int)g_taskbar.anim_dock_h;

  rect_t dock_r = {bd_x - 64, bd_y - 64, bd_w + 128, bd_h + 128};
  rect_t overlap;
  if (!rect_intersect(clip, dock_r, &overlap))
    return;

  // 2. Glass Background (Fixed Translucent Black) - Rounded corners
  compositor_blur_rect(backbuffer, bd_x, bd_y, bd_w, bd_h, 0); // Disable blur to avoid ghost corners
  vga_draw_rect_blend_lfb_clip(bd_x, bd_y, bd_w, bd_h, 0xA0000000, 0, 0,
                               buffer, 16, clip.x, clip.y, clip.w, clip.h);

  extern uint32_t desktop_unlock_anim_start;
  int is_unlock_animating = (desktop_unlock_anim_start > 0);
  extern uint64_t get_timer_ms_hires(void);
  uint32_t current_time = (uint32_t)get_timer_ms_hires();
  int sys_stagger = g_taskbar.icon_count * 10;

  extern void draw_icon(int x, int y, int w, int h, int type, uint32_t *target);
  extern void draw_icon_clip(int x, int y, int w, int h, int type, uint32_t *target,
                             int clip_x, int clip_y, int clip_w, int clip_h);
  extern void vga_draw_rect_lfb_clip(int x, int y, int w, int h, uint32_t color,
                                     uint32_t *buffer, int clip_x, int clip_y, int clip_w, int clip_h);

  // 3. SysMenu Icon (FileExplorer PNG) & Separator
  if (!is_vertical) {
    // Multi Desktop Button (Plus Icon)
    int plus_x = bd_x + 12;
    int div1_x = bd_x + 88;
    if (!is_unlock_animating) {
      draw_alpha_bitmap_clip(plus_x, bd_y + 13, 64, 64, icon_plus, buffer, clip.x, clip.y, clip.w, clip.h);
      vga_draw_rect_lfb_clip(div1_x, bd_y + 10, 1, bd_h - 20, 0x50FFFFFF, buffer, clip.x, clip.y, clip.w, clip.h);
    }

    int sep_x = bd_x + 112 + (int)total_icon_w;
    int sys_x = bd_x + 124 + (int)total_icon_w;
    int tile_x = bd_x + 200 + (int)total_icon_w;
    if (!is_unlock_animating) {
      vga_draw_rect_lfb_clip(sep_x, bd_y + 10, 1, bd_h - 20, 0x50FFFFFF, buffer, clip.x, clip.y, clip.w, clip.h);
    }
    
    int sys_w = 64, sys_h = 64, s_x = sys_x, s_y = bd_y + 13;
    if (is_unlock_animating) {
      int icon_start = desktop_unlock_anim_start + sys_stagger;
      if (current_time >= icon_start) {
        int t = current_time - icon_start;
        if (t < 250) {
          int progress = (t * 256) / 250;
          int inv = 256 - progress;
          int ease = 256 - (inv * inv * inv) / 65536; 
          int unlock_scale = 192 + (64 * ease) / 256; 
          sys_w = (64 * unlock_scale) / 256;
          sys_h = (64 * unlock_scale) / 256;
          if (sys_w > 64) sys_w = 64;
          if (sys_h > 64) sys_h = 64;
          s_x = sys_x + (64 - sys_w) / 2;
          s_y = (bd_y + 13) + (64 - sys_h) / 2;
          draw_icon_clip(s_x, s_y, sys_w, sys_h, 18, buffer, clip.x, clip.y, clip.w, clip.h);
        } else {
          draw_icon_clip(s_x, s_y, sys_w, sys_h, 18, buffer, clip.x, clip.y, clip.w, clip.h);
        }
      }
    } else {
      draw_icon_clip(s_x, s_y, sys_w, sys_h, 18, buffer, clip.x, clip.y, clip.w, clip.h);
    }

    // 4. Layout Mode Switcher Icon on Dock (64x64 Squircle, crisp anti-aliased badge)
    if (!is_unlock_animating) {
      int is_hovered = (g_taskbar.mouse_x >= tile_x && g_taskbar.mouse_x < tile_x + 64 &&
                        g_taskbar.mouse_y >= bd_y + 13 && g_taskbar.mouse_y < bd_y + 77);
      dock_draw_layout_switcher(tile_x, bd_y + 13, is_hovered, buffer, clip);
    }
  } else {
    int sys_w = 64, sys_h = 64, s_x = bd_x + 13, s_y = bd_y + 48 + (int)total_icon_w;
    if (is_unlock_animating) {
      int icon_start = desktop_unlock_anim_start + sys_stagger;
      if (current_time >= icon_start) {
        int t = current_time - icon_start;
        if (t < 250) {
          int progress = (t * 256) / 250;
          int inv = 256 - progress;
          int ease = 256 - (inv * inv * inv) / 65536; 
          int unlock_scale = 192 + (64 * ease) / 256; 
          sys_w = (64 * unlock_scale) / 256;
          sys_h = (64 * unlock_scale) / 256;
          if (sys_w > 64) sys_w = 64;
          if (sys_h > 64) sys_h = 64;
          s_x = (bd_x + 13) + (64 - sys_w) / 2;
          s_y = (bd_y + 48 + (int)total_icon_w) + (64 - sys_h) / 2;
          draw_icon_clip(s_x, s_y, sys_w, sys_h, 18, buffer, clip.x, clip.y, clip.w, clip.h);
        } else {
          draw_icon_clip(s_x, s_y, sys_w, sys_h, 18, buffer, clip.x, clip.y, clip.w, clip.h);
        }
      }
    } else {
      draw_icon_clip(s_x, s_y, sys_w, sys_h, 18, buffer, clip.x, clip.y, clip.w, clip.h);
    }
    if (!is_unlock_animating) {
      vga_draw_rect_lfb_clip(bd_x + 10, bd_y + 32 + (int)total_icon_w, bd_w - 20, 1, 0x50FFFFFF, buffer, clip.x, clip.y, clip.w, clip.h);
    }
  }

  // 5. App Icons
  extern window_t *active_window;

  for (int i = 0; i < g_taskbar.icon_count; i++) {
    dock_icon_state_t *icon = &g_taskbar.icons[i];
    int x = (int)icon->x;
    int y = (int)icon->y;

    // Magnified size logic
    int sq_size = (int)(64.0f * icon->scale);
    int sq_x, sq_y;
    if (!is_vertical) {
      sq_x = x + (72 - sq_size) / 2;
      sq_y = (int)(bd_y + (bd_h - sq_size) / 2.0f + icon->y_offset);
    } else {
      sq_x = (int)(bd_x + (bd_w - sq_size) / 2.0f + icon->x_offset);
      sq_y = y + (72 - sq_size) / 2;
    }
    
    // Always update window minimize target position
    if (icon->win_ref) {
      icon->win_ref->taskbar_x = (!is_vertical) ? x + (sq_size/2) : bd_x + (bd_w/2);
      icon->win_ref->taskbar_y = (!is_vertical) ? bd_y + (bd_h/2) : y + (sq_size/2);
    }

    // Check if this icon intersects clip (including padding for scale/dots)
    rect_t icon_full_r = {sq_x - 4, sq_y - 4, sq_size + 8, sq_size + 14};
    rect_t dummy;
    if (!rect_intersect(clip, icon_full_r, &dummy)) {
      continue;
    }

    uint32_t current_time = (uint32_t)get_timer_ms_hires();
    int is_unlock_animating = (desktop_unlock_anim_start > 0);

    if (is_unlock_animating) {
      int icon_start = desktop_unlock_anim_start + (i * 12); // 12ms stagger
      if (current_time < icon_start) continue; // Not time yet
      int t = current_time - icon_start;
      if (t < 250) {
        // Smooth scale-in from 0.75x to 1.0x with cubic ease-out, strictly within dock bounds
        int progress = (t * 256) / 250;
        int inv = 256 - progress;
        int ease = 256 - (inv * inv * inv) / 65536; 
        
        int unlock_scale = 192 + (64 * ease) / 256; 
        int old_sq_size = sq_size;
        sq_size = (sq_size * unlock_scale) / 256;
        if (sq_size > 64) sq_size = 64;
        
        // Keep it centered based on original position inside the dock
        sq_x += (old_sq_size - sq_size) / 2;
        sq_y += (old_sq_size - sq_size) / 2;
      }
    }
    extern os_config_t global_config;

    // Draw selection highlight if in edit mode
    if (g_taskbar.edit_mode) {
      vga_draw_rect_blend_lfb_clip(sq_x, sq_y, sq_size, sq_size, 0x80FFAA55, 0, 0,
                                   buffer, sq_size / 2, clip.x, clip.y, clip.w, clip.h);
    }

    // Draw app icon natively scaled with bilinear filtering and clipping
    draw_icon_clip(sq_x, sq_y, sq_size, sq_size, icon->app_id, buffer, clip.x, clip.y, clip.w, clip.h);

    // Running indicator dot
    if (!is_unlock_animating && icon->is_running) {
      int is_active = (icon->win_ref && icon->win_ref == active_window);
      uint32_t dot_color = is_active ? 0xFFFFFFFF : 0xFF888888;
      if (!is_vertical) {
        vga_draw_rect_lfb_clip(x + 19, bd_y + bd_h - 6, 5, 3, dot_color, buffer, clip.x, clip.y, clip.w, clip.h);
      } else {
        if (global_config.taskbar_position == 1) { // Left
          vga_draw_rect_lfb_clip(bd_x + 6, y + 19, 3, 5, dot_color, buffer, clip.x, clip.y, clip.w, clip.h);
        } else { // Right
          vga_draw_rect_lfb_clip(bd_x + bd_w - 9, y + 19, 3, 5, dot_color, buffer, clip.x, clip.y, clip.w, clip.h);
        }
      }
    }
  }

}

static int dock_handle_mouse(int mx, int my, int buttons) {
  extern int hudmenu_is_active(void);
  if (hudmenu_is_active()) return 1;

  extern os_config_t global_config;
  int is_vertical = (global_config.taskbar_position == 1 ||
                     global_config.taskbar_position == 2);

  int in_dock =
      (mx >= g_taskbar.dock_x && mx <= g_taskbar.dock_x + g_taskbar.dock_w &&
       my >= g_taskbar.dock_y && my <= g_taskbar.dock_y + g_taskbar.dock_h);

  extern int screen_width, screen_height;

  // Handle Bottom-Right Pill Control Bar click / hover
  static int pill_last_btn = 0;
  static int pill_was_hovered = 0;
  int pill_down = (buttons & 1) && !(pill_last_btn & 1);
  pill_last_btn = buttons;
  if (screen_width >= 600 && screen_height >= 200) {
    int pill_w = 356, pill_h = 64;
    int pill_x = screen_width - pill_w - 22;
    int pill_y = screen_height - pill_h - 25;
    int in_pill = (mx >= pill_x && mx < pill_x + pill_w && my >= pill_y && my < pill_y + pill_h);
    if (in_pill != pill_was_hovered) {
      pill_was_hovered = in_pill;
      extern void compositor_invalidate_rect(int x, int y, int w, int h);
      extern int ui_dirty;
      compositor_invalidate_rect(pill_x - 2, pill_y - 2, pill_w + 4, pill_h + 4);
      ui_dirty = 1;
    }
    if (in_pill) {
      g_taskbar.mouse_x = mx;
      g_taskbar.mouse_y = my;
      if (pill_down) {
        extern void action_center_toggle(void);
        action_center_toggle();
      }
      return 1;
    }
  }

  int near_edge = 0;
  extern window_t *active_window;
  int is_max = (active_window && active_window->id != 0 && active_window->is_maximized &&
                !(active_window->flags & WINDOW_FLAG_WIDGET));

  if (global_config.auto_hide_taskbar || is_max) {
      if (is_vertical && global_config.taskbar_position == 1 && mx <= 12) near_edge = 1;
      else if (is_vertical && global_config.taskbar_position == 2 && mx >= screen_width - 12) near_edge = 1;
      else if (!is_vertical && my >= screen_height - 12) near_edge = 1;
  }

  // Fast exit when outside dock: unhover if needed and return 0 so desktop mouse is fast-path weightless
  if (!in_dock && !near_edge) {
    if (g_taskbar.hovered_index != -1) {
      g_taskbar.hovered_index = -1;
      taskbar_update_magnification(-1000, -1000);
      extern int ui_dirty;
      ui_dirty = 1;
    }
    return 0;
  }

  int hovered = -1;
  if (in_dock) {
    for (int i = 0; i < g_taskbar.icon_count; i++) {
      if (!is_vertical) {
        float sw = 72.0f * g_taskbar.icons[i].scale;
        float left = g_taskbar.icons[i].x - (sw - 72.0f) / 2.0f;
        if (mx >= left && mx < left + sw) {
          hovered = i;
          break;
        }
      } else {
        float sh = 72.0f * g_taskbar.icons[i].scale;
        float top = g_taskbar.icons[i].y - (sh - 72.0f) / 2.0f;
        if (my >= top && my < top + sh) {
          hovered = i;
          break;
        }
      }
    }
  }

  int was_near_edge = 0;
  if (global_config.auto_hide_taskbar || is_max) {
      if (is_vertical && global_config.taskbar_position == 1 && g_taskbar.mouse_x <= 12) was_near_edge = 1;
      else if (is_vertical && global_config.taskbar_position == 2 && g_taskbar.mouse_x >= screen_width - 12) was_near_edge = 1;
      else if (!is_vertical && g_taskbar.mouse_y >= screen_height - 12) was_near_edge = 1;
  }

  int force_dirty = (near_edge != was_near_edge);

  static int last_tile_hovered = 0;
  float total_w_chk = 0.0f;
  for (int i = 0; i < g_taskbar.icon_count; i++)
    total_w_chk += (72.0f * g_taskbar.icons[i].scale);
  int cur_tile_x = g_taskbar.dock_x + 200 + (int)total_w_chk;
  int cur_tile_hov = (!is_vertical && in_dock && mx >= cur_tile_x && mx < cur_tile_x + 64 &&
                      my >= g_taskbar.dock_y + 13 && my < g_taskbar.dock_y + 77);
  if (cur_tile_hov != last_tile_hovered) {
    last_tile_hovered = cur_tile_hov;
    force_dirty = 1;
  }

  if (hovered != g_taskbar.hovered_index || force_dirty ||
      (in_dock && (mx != g_taskbar.mouse_x || my != g_taskbar.mouse_y))) {
    g_taskbar.hovered_index = hovered;
    g_taskbar.mouse_x = mx;
    g_taskbar.mouse_y = my;
    taskbar_update_magnification(mx, my);
    if (force_dirty) {
        extern int ui_dirty;
        ui_dirty = 1;
    }
  } else {
      g_taskbar.mouse_x = mx;
      g_taskbar.mouse_y = my;
  }

  static int tb_last_btn = 0;
  int down_edge = (buttons & 1) && !(tb_last_btn & 1);
  int right_down_edge = (buttons & 2) && !(tb_last_btn & 2);
  int left_up = !(buttons & 1) && (tb_last_btn & 1);
  tb_last_btn = buttons;

  if (right_down_edge && in_dock) {
    g_taskbar.edit_mode = !g_taskbar.edit_mode;
    if (!g_taskbar.edit_mode)
      g_taskbar.drag_active = 0;
    extern int screen_width, screen_height;
    extern void compositor_invalidate_rect(int x, int y, int w, int h);
    compositor_invalidate_rect(0, 0, screen_width, screen_height);
    return 1;
  }

  if (g_taskbar.edit_mode) {
    if (down_edge && in_dock) {
      g_taskbar.drag_active = 1;
    }
    if (left_up) {
      g_taskbar.drag_active = 0;
    }
    if (g_taskbar.drag_active) {
      int new_pos = global_config.taskbar_position;
      extern int screen_width, screen_height;

      if (mx < screen_width / 3)
        new_pos = 1; // Left
      else if (mx > (screen_width * 2) / 3)
        new_pos = 2; // Right
      else if (my > (screen_height * 2) / 3)
        new_pos = 0; // Bottom

      if (new_pos != global_config.taskbar_position) {
        global_config.taskbar_position = new_pos;
        extern void config_save(void);
        config_save();
        taskbar_initialized = 0; // Force immediate re-layout
      }
      return 1;
    }
  }

  if (!down_edge)
    return in_dock;



  if (!in_dock)
    return 0;

  if (!is_vertical) {
    if (mx >= g_taskbar.dock_x + 12 && mx < g_taskbar.dock_x + 76 && 
        my >= g_taskbar.dock_y + 13 && my < g_taskbar.dock_y + 77) {
      extern void workspace_add(void);
      workspace_add();
      return 1;
    }
    
    float total_icon_w = 0.0f;
    for (int i = 0; i < g_taskbar.icon_count; i++)
      total_icon_w += (72.0f * g_taskbar.icons[i].scale);

    int sys_x = g_taskbar.dock_x + 124 + (int)total_icon_w;
    if (mx >= sys_x && mx < sys_x + 64 && my >= g_taskbar.dock_y + 13 && my < g_taskbar.dock_y + 77) {
      startmenu_show(sys_x, g_taskbar.dock_y);
      return 1;
    }

    int tile_x = g_taskbar.dock_x + 200 + (int)total_icon_w;
    if (mx >= tile_x && mx < tile_x + 64 && my >= g_taskbar.dock_y + 13 && my < g_taskbar.dock_y + 77) {
      extern void winmgr_cycle_layout(void);
      winmgr_cycle_layout();
      return 1;
    }
  } else {
    if (my >= g_taskbar.dock_y && my < g_taskbar.dock_y + 55) {
      startmenu_show(g_taskbar.dock_x, g_taskbar.dock_y);
      return 1;
    }
  }

  extern int ctrl_pressed;
  for (int i = 0; i < g_taskbar.icon_count; i++) {
    int hit = 0;
    if (!is_vertical) {
      float sw = 72.0f * g_taskbar.icons[i].scale;
      float left = g_taskbar.icons[i].x - (sw - 72.0f) / 2.0f;
      if (mx >= left && mx < left + sw) hit = 1;
    } else {
      float sh = 72.0f * g_taskbar.icons[i].scale;
      float top = g_taskbar.icons[i].y - (sh - 72.0f) / 2.0f;
      if (my >= top && my < top + sh) hit = 1;
    }

    if (hit) {
      if (g_taskbar.icons[i].is_running && g_taskbar.icons[i].win_ref && !ctrl_pressed) {
        window_t *win = g_taskbar.icons[i].win_ref;

        // If the window is on a different workspace, switch to it first
        if (win->workspace != workspace_get_current()) {
          workspace_set_focus_on(win->workspace, win);
          workspace_switch(win->workspace);
        }

        if (win->is_minimized) {
          win->anim_mode = 3; // Restore (Warp)
          float restore_k = 220.0f;
          float restore_d = 24.0f;
          anim_start_spring(&win->anim_scale, 0.01f, 1.0f, restore_k, restore_d);

          // Set pinch direction based on dock position relative to window
          win->pinch_top = (g_taskbar.dock_y < win->y);

          win->is_animating = 1;
          if (!is_vertical) {
            anim_start_spring(&win->anim_x, (float)win->taskbar_x, (float)win->x, restore_k, restore_d);
            anim_start_spring(&win->anim_y, (float)g_taskbar.dock_y, (float)win->y, restore_k, restore_d);
            anim_start_spring(&win->anim_w, 32.0f, (float)win->width, restore_k, restore_d);
            anim_start_spring(&win->anim_h, 32.0f, (float)win->height, restore_k, restore_d);
          } else {
            anim_start_spring(&win->anim_x, (float)g_taskbar.dock_x, (float)win->x, restore_k, restore_d);
            anim_start_spring(&win->anim_y, g_taskbar.icons[i].y, (float)win->y, restore_k, restore_d);
            anim_start_spring(&win->anim_w, 32.0f, (float)win->width, restore_k, restore_d);
            anim_start_spring(&win->anim_h, 32.0f, (float)win->height, restore_k, restore_d);
          }
          win->is_minimized = 0;
        }
        winmgr_bring_to_front(win);
        extern wm_layout_t winmgr_get_layout(void);
        extern void winmgr_tile_recalculate(int animate);
        if (winmgr_get_layout() != LAYOUT_FLOATING && !win->is_floating && !(win->flags & WINDOW_FLAG_WIDGET)) {
          winmgr_tile_recalculate(1);
        }
      } else {
        extern uint32_t get_timer_ticks(void);
        static uint32_t last_launch = 0;
        uint32_t now = get_timer_ticks();
        if (now - last_launch < 50) return 1; // Debounce multiple rapid clicks
        last_launch = now;

        extern int next_anim_origin_x;
        extern int next_anim_origin_y;
        if (!is_vertical) {
          next_anim_origin_x = (int)(g_taskbar.icons[i].x + 32.0f * g_taskbar.icons[i].scale);
          next_anim_origin_y = g_taskbar.dock_y + 20;
        } else {
          next_anim_origin_x = g_taskbar.dock_x + 20;
          next_anim_origin_y = (int)(g_taskbar.icons[i].y + 32.0f * g_taskbar.icons[i].scale);
        }
        launch_app_by_id(g_taskbar.icons[i].app_id);
        // Immediately snap dock animations so the dock is cleanly settled
        // and does NOT continuously invalidate its bounds while the window open animation is playing
        g_taskbar.anim_dock_x = g_taskbar.dock_x;
        g_taskbar.anim_dock_y = g_taskbar.dock_y;
        g_taskbar.anim_dock_w = g_taskbar.dock_w;
        g_taskbar.anim_dock_h = g_taskbar.dock_h;
        for (int k = 0; k < g_taskbar.icon_count; k++) {
          g_taskbar.icons[k].x = g_taskbar.icons[k].target_x;
          g_taskbar.icons[k].y = g_taskbar.icons[k].target_y;
          g_taskbar.icons[k].scale = g_taskbar.icons[k].target_scale;
          g_taskbar.icons[k].y_offset = 0.0f;
          g_taskbar.icons[k].x_offset = 0.0f;
        }
      }
      return 1;
    }
  }
  return in_dock;
}


void shellbar_draw(uint32_t *buffer, rect_t clip) {
  rect_t sidebar_r = {0, 0, 52, screen_height};
  rect_t overlap;
  extern int rect_intersect(rect_t a, rect_t b, rect_t *out);
  if (!rect_intersect(clip, sidebar_r, &overlap))
    return;

  // Background (dynamic color from wallpaper)
  vga_draw_rect_lfb_clip(0, 0, 52, screen_height, g_shellbar_color, buffer, clip.x, clip.y, clip.w, clip.h);

  // Border on the right edge of the shellbar
  vga_draw_rect_lfb_clip(51, 0, 1, screen_height, g_shellbar_border, buffer, clip.x, clip.y, clip.w, clip.h);

  // Top Section Pill Background
  vga_draw_rect_blend_lfb_clip(8, 8, 36, 108, g_shellbar_pill, 0, 0, buffer, 18, clip.x, clip.y, clip.w, clip.h);

  // Terminal icon
  draw_alpha_bitmap_clip(14, 16, 24, 24, icon_terminal_new, buffer, clip.x, clip.y, clip.w, clip.h);

  // Layout mode switcher (3 dots pill section)
  extern wm_layout_t winmgr_get_layout(void);
  extern void winmgr_cycle_layout(void);
  wm_layout_t cur_layout = winmgr_get_layout();
  if (cur_layout != LAYOUT_FLOATING) {
    vga_draw_rect_blend_lfb_clip(10, 52, 32, 50, 0x405B8DEF, 0, 0, buffer, 8, clip.x, clip.y, clip.w, clip.h);
    // Draw layout accent dots
    vga_draw_rect_blend_lfb_clip(22, 58, 8, 8, 0xFF5B8DEF, 0, 0, buffer, 4, clip.x, clip.y, clip.w, clip.h);
    vga_draw_rect_blend_lfb_clip(22, 73, 8, 8, 0xFF5B8DEF, 0, 0, buffer, 4, clip.x, clip.y, clip.w, clip.h);
    vga_draw_rect_blend_lfb_clip(22, 88, 8, 8, 0xFF5B8DEF, 0, 0, buffer, 4, clip.x, clip.y, clip.w, clip.h);
  } else {
    // 3 dots
    vga_draw_rect_blend_lfb_clip(22, 58, 8, 8, 0x50000000, 0, 0, buffer, 4, clip.x, clip.y, clip.w, clip.h);
    vga_draw_rect_blend_lfb_clip(22, 73, 8, 8, 0x50000000, 0, 0, buffer, 4, clip.x, clip.y, clip.w, clip.h);
    vga_draw_rect_blend_lfb_clip(22, 88, 8, 8, 0x50000000, 0, 0, buffer, 4, clip.x, clip.y, clip.w, clip.h);
  }

  vga_draw_rect_lfb_clip(14, 125, 24, 1, 0x20000000, buffer, clip.x, clip.y, clip.w, clip.h);

  // Middle Section (Desktop text - Crisp image)
  int mid_y = screen_height / 2 - 60;
  draw_alpha_bitmap_clip(14, mid_y, 24, 120, icon_desktop_text, buffer, clip.x, clip.y, clip.w, clip.h);

  vga_draw_rect_lfb_clip(14, screen_height - 180, 24, 1, 0x20000000, buffer, clip.x, clip.y, clip.w, clip.h);

  // Bottom Section (Icons)
  draw_alpha_bitmap_clip(14, screen_height - 160, 24, 24, icon_calendar, buffer, clip.x, clip.y, clip.w, clip.h);
  draw_alpha_bitmap_clip(14, screen_height - 120, 24, 24, icon_wifi, buffer, clip.x, clip.y, clip.w, clip.h);
  draw_alpha_bitmap_clip(14, screen_height - 80, 24, 24, icon_bluetooth, buffer, clip.x, clip.y, clip.w, clip.h);
  draw_alpha_bitmap_clip(14, screen_height - 40, 24, 24, icon_power, buffer, clip.x, clip.y, clip.w, clip.h);
}

int shellbar_handle_mouse(int mx, int my, int buttons) {
  if (mx > 52) return 0;
  static int last_btn = 0;
  int down_edge = (buttons & 1) && !(last_btn & 1);
  last_btn = buttons;

  if (!down_edge) return 0;

  if (mx >= 14 && mx <= 38 && my >= 18 && my <= 42) {
    launch_app_by_id(0);
    return 1;
  }
  // Click on layout switcher
  if (mx >= 10 && mx <= 42 && my >= 50 && my <= 104) {
    extern void winmgr_cycle_layout(void);
    winmgr_cycle_layout();
    return 1;
  }
  if (mx >= 14 && mx <= 38 && my >= screen_height - 40 && my <= screen_height - 16) {
    sysmenu_toggle();
    return 1;
  }
  return 0;
}

void taskbar_draw(uint32_t *buffer, rect_t clip) {
    dock_draw(buffer, clip);
}

int taskbar_handle_mouse(int mx, int my, int buttons) {
    return dock_handle_mouse(mx, my, buttons);
}
