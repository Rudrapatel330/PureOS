#include "window.h"
#include "../gui/startmenu.h"
#include "../gui/taskbar.h"
#include "crash.h"
#include "hal/gfx_device.h"

window_t *active_window = 0;
window_t *g_mouse_captured_win = NULL;
extern int ui_dirty;

#include "anim.h"
#include "clipboard.h"
#include "compositor.h"
#include "config.h"
#include "heap.h"
#include "screen.h"
#include "string.h"
#include "task.h"
#include "theme.h"
#include <stddef.h>
#include "dragdrop.h"

// Integer-based Supersampled SDF alpha mask helper (4x4)
static uint8_t get_corner_alpha_int(int x, int y, int r) {
  int total = 0;
  // 4x4 supersampling is sufficient and much faster than 8x8
  for (int sy = 0; sy < 4; sy++) {
    for (int sx = 0; sx < 4; sx++) {
      int dx = r * 8 - (x * 8 + sx * 2 + 1);
      int dy = r * 8 - (y * 8 + sy * 2 + 1);
      if (dx * dx + dy * dy <= r * r * 64)
        total++;
    }
  }
  return (uint8_t)(total * 255 / 16);
}

// Apply smooth 4x4 supersampled SDF corner mask to all 4 corners of window surface
static void apply_corner_mask(window_t *win, int radius) {
  if (!win || !win->surface || win->surface_w <= 0 || win->surface_h <= 0 || radius <= 0)
    return;
  if (win->is_maximized || (win->flags & WINDOW_FLAG_NO_BORDER))
    return;

  for (int y = 0; y < radius; y++) {
    for (int x = 0; x < radius; x++) {
      uint8_t mask = get_corner_alpha_int(x, y, radius);

      int tx = x, ty = y;
      int trx = win->width - 1 - x, try_ = y;
      int blx = x, bly = win->height - 1 - y;
      int brx = win->width - 1 - x, bry = win->height - 1 - y;

      if (tx < win->surface_w && ty < win->surface_h)
        win->surface[ty * win->surface_w + tx] =
            (mask << 24) | (win->surface[ty * win->surface_w + tx] & 0x00FFFFFF);

      if (trx >= 0 && trx < win->surface_w && try_ >= 0 && try_ < win->surface_h)
        win->surface[try_ * win->surface_w + trx] =
            (mask << 24) | (win->surface[try_ * win->surface_w + trx] & 0x00FFFFFF);

      if (blx < win->surface_w && bly >= 0 && bly < win->surface_h)
        win->surface[bly * win->surface_w + blx] =
            (mask << 24) | (win->surface[bly * win->surface_w + blx] & 0x00FFFFFF);

      if (brx >= 0 && brx < win->surface_w && bry >= 0 && bry < win->surface_h)
        win->surface[bry * win->surface_w + brx] =
            (mask << 24) | (win->surface[bry * win->surface_w + brx] & 0x00FFFFFF);
    }
  }
}

// Helper to blend color (used for SDF masking)
static inline uint32_t blend_color(uint32_t src, uint32_t dst, uint8_t alpha) {
  if (alpha == 255)
    return src;
  if (alpha == 0)
    return dst;

  uint32_t s_r = (src >> 16) & 0xFF;
  uint32_t s_g = (src >> 8) & 0xFF;
  uint32_t s_b = src & 0xFF;

  uint32_t d_r = (dst >> 16) & 0xFF;
  uint32_t d_g = (dst >> 8) & 0xFF;
  uint32_t d_b = dst & 0xFF;

  uint32_t r = ((s_r - d_r) * alpha >> 8) + d_r;
  uint32_t g = ((s_g - d_g) * alpha >> 8) + d_g;
  uint32_t b = ((s_b - d_b) * alpha >> 8) + d_b;

  return 0xFF000000 | (r << 16) | (g << 8) | b;
}

// Forward declarations

void winmgr_bring_to_front(window_t *win);
void start_window_anim(window_t *win, int sx, int sy, int sw, int sh, int ex,
                       int ey, int ew, int eh, float duration, int type);
void start_window_spring(window_t *win, int sx, int sy, int sw, int sh, int ex,
                         int ey, int ew, int eh, float stiffness,
                         float damping);

// Hack for header issue
void compositor_invalidate_window(window_t *win);
void compositor_invalidate_union_rect(rect_t a, rect_t b, int pad);

// Supersampled SDF alpha mask helper (REPLACED BY INTEGER VERSION)
// (Function removed to save space and prevent FPU use)

// 16bpp Window Manager Drawing - use backbuffer for compositing
extern uint32_t *backbuffer;

// 16bpp Text Drawing from Kernel
extern void draw_text_16bpp(int x, int y, const char *text, uint16_t color);
extern void vga_draw_scaled_bitmap(int dx, int dy, int dw, int dh,
                                   uint32_t *src_buf, int sw, int sh,
                                   uint32_t *dest_buf, int dest_w, int dest_h);
extern void print_serial(const char *);

// Accept 32-bit ARGB colors directly
static uint32_t validate_color_32(uint32_t color) {
  // If no alpha specified, assume opaque
  if (color <= 0xFFFFFF)
    return 0xFF000000 | color;
  return color;
}

// Helper to draw pixel efficiently in 32bpp
void put_pixel_32(int x, int y, uint32_t color) {
  if (x >= 0 && x < screen_width && y >= 0 && y < screen_height) {
    backbuffer[y * screen_width + x] = color;
  }
}

// Draw rect 32bpp
void draw_rect_32(int x, int y, int w, int h, uint32_t color) {
  // Clip to screen
  if (x >= screen_width || y >= screen_height)
    return;
  if (x + w < 0 || y + h < 0)
    return;

  if (x < 0) {
    w += x;
    x = 0;
  }
  if (y < 0) {
    h += y;
    y = 0;
  }

  if (x + w > screen_width)
    w = screen_width - x;
  if (y + h > screen_height)
    h = screen_height - y;

  if (w <= 0 || h <= 0)
    return;

  for (int cy = 0; cy < h; cy++) {
    uint32_t offset = (y + cy) * screen_width + x;
    uint32_t *dest = &backbuffer[offset];
    for (int cx = 0; cx < w; cx++) {
      dest[cx] = color;
    }
  }
}

// Simple implementation globals
window_t windows[MAX_WINDOWS];
int window_z_order[MAX_WINDOWS]; // Array of indices into windows[]
int window_count = 0;

// Removed local str_cpy to use standard strcpy from string.h

int str_len(const char *str) {
  int len = 0;
  while (str[len])
    len++;
  return len;
}

int next_anim_origin_x = -1;
int next_anim_origin_y = -1;
static wm_layout_t g_current_layout = LAYOUT_MASTER_STACK; // Default to Master & Stack tiling layout
static float g_master_ratio = 0.58f; // 58% width for Master window
static int g_outer_gap = 12;         // Margin around screen/dock/shellbar
static int g_inner_gap = 10;         // Spacing between adjacent tiles

void winmgr_init() {
  window_count = 0;
  for (int i = 0; i < MAX_WINDOWS; i++) {
    windows[i].id = 0;
    window_z_order[i] = -1;
  }
  g_current_layout = LAYOUT_MASTER_STACK;
}

static uint32_t winmgr_compute_surface_bg(window_t *win) {
  uint32_t bg32 = validate_color_32(win->bg_color);
  if (win->blur_enabled && (win->flags & (WINDOW_FLAG_TRANSPARENT | WINDOW_FLAG_WIDGET))) {
    if ((bg32 >> 24) == 0xFF) {
      bg32 = (bg32 & 0x00FFFFFF) | 0x33000000;
    }
  } else {
    bg32 |= 0xFF000000;
  }
  return bg32;
}

static void winmgr_reset_commit_state(window_t *win) {
  if (!win) return;
  win->surface = 0;
  win->surface_w = 0;
  win->surface_h = 0;
  win->committed_surface = 0;
  win->committed_w = 0;
  win->committed_h = 0;
  win->staging_surface = 0;
  win->staging_w = 0;
  win->staging_h = 0;
  win->retired_surface = 0;
  win->scanout_refs = 0;
  win->commit_seq = 0;
  win->commit_lock = (spinlock_irq_t){{0}, 0};
}

void winmgr_free_window_surfaces(window_t *win) {
  if (!win) return;
  uint32_t *p_surf = 0;
  uint32_t *p_comm = 0;
  uint32_t *p_stag = 0;
  uint32_t *p_ret = 0;

  spinlock_irq_acquire(&win->commit_lock);
  p_surf = win->surface;
  p_comm = win->committed_surface;
  p_stag = win->staging_surface;
  p_ret = win->retired_surface;

  win->surface = 0;
  win->surface_w = 0;
  win->surface_h = 0;

  if (win->scanout_refs > 0 && p_comm) {
    // Keep committed scanout alive until active compositor pass finishes
    if (!p_ret) {
      win->retired_surface = p_comm;
      p_ret = 0;
    } else if (p_ret != p_comm) {
      // Cannot leak: both held; free p_comm only after release in reclaim
    }
    p_comm = 0;
  } else {
    win->retired_surface = 0;
  }

  win->committed_surface = 0;
  win->committed_w = 0;
  win->committed_h = 0;
  win->staging_surface = 0;
  win->staging_w = 0;
  win->staging_h = 0;
  spinlock_irq_release(&win->commit_lock);

  // Deduplicate pointers before kfree to prevent double-free
  if (p_surf) {
    if (p_comm == p_surf) p_comm = 0;
    if (p_stag == p_surf) p_stag = 0;
    if (p_ret == p_surf) p_ret = 0;
    kfree(p_surf);
  }
  if (p_comm) {
    if (p_stag == p_comm) p_stag = 0;
    if (p_ret == p_comm) p_ret = 0;
    kfree(p_comm);
  }
  if (p_stag) {
    if (p_ret == p_stag) p_ret = 0;
    kfree(p_stag);
  }
  if (p_ret) {
    kfree(p_ret);
  }
}

void winmgr_reclaim_retired_surfaces(void) {
  for (int i = 0; i < MAX_WINDOWS; i++) {
    window_t *w = &windows[i];
    if (!w->retired_surface) continue;
    uint32_t *to_free = 0;
    spinlock_irq_acquire(&w->commit_lock);
    if (w->retired_surface && w->scanout_refs == 0) {
      if (w->retired_surface != w->surface &&
          w->retired_surface != w->committed_surface &&
          w->retired_surface != w->staging_surface) {
        to_free = w->retired_surface;
      }
      w->retired_surface = 0;
    }
    spinlock_irq_release(&w->commit_lock);
    if (to_free) {
      kfree(to_free);
    }
  }
}

uint32_t *winmgr_acquire_committed_surface(window_t *win, int *out_w, int *out_h) {
  if (!win) return 0;
  spinlock_irq_acquire(&win->commit_lock);
  uint32_t *surf = win->committed_surface ? win->committed_surface : win->surface;
  int sw = win->committed_surface ? win->committed_w : win->surface_w;
  int sh = win->committed_surface ? win->committed_h : win->surface_h;
  if (surf && sw > 0 && sh > 0) {
    win->scanout_refs++;
    if (out_w) *out_w = sw;
    if (out_h) *out_h = sh;
  } else {
    surf = 0;
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
  }
  spinlock_irq_release(&win->commit_lock);
  return surf;
}

void winmgr_release_committed_surface(window_t *win) {
  if (!win) return;
  spinlock_irq_acquire(&win->commit_lock);
  if (win->scanout_refs > 0) {
    win->scanout_refs--;
  }
  spinlock_irq_release(&win->commit_lock);
}

int winmgr_prepare_staging_surface(window_t *win, int w, int h) {
  if (!win) return 0;
  if (w < 1) w = 1;
  if (h < 1) h = 1;
  if (w > 32768 || h > 32768 || (uint64_t)w * h > 0x3FFFFFFFULL) return 0;

  spinlock_irq_acquire(&win->commit_lock);
  if (win->surface && win->surface != win->committed_surface &&
      win->surface_w == w && win->surface_h == h) {
    win->staging_surface = win->surface;
    win->staging_w = w;
    win->staging_h = h;
    spinlock_irq_release(&win->commit_lock);
    return 1;
  }
  uint32_t *existing_stag = win->staging_surface;
  int existing_sw = win->staging_w;
  int existing_sh = win->staging_h;
  uint32_t *comm = win->committed_surface;
  spinlock_irq_release(&win->commit_lock);

  uint32_t *target_buf = 0;
  uint32_t *stale_to_free = 0;
  if (existing_stag && existing_stag != comm &&
      existing_sw == w && existing_sh == h) {
    target_buf = existing_stag;
  } else {
    target_buf = (uint32_t *)kmalloc((size_t)w * (size_t)h * 4U);
    if (!target_buf) {
      return 0; // Preserve committed_surface intact on OOM
    }
    extern void simd_fill_32(uint32_t *dest, uint32_t value, size_t count);
    simd_fill_32(target_buf, winmgr_compute_surface_bg(win), (size_t)w * (size_t)h);
  }

  spinlock_irq_acquire(&win->commit_lock);
  if (win->surface && win->surface != win->committed_surface &&
      win->surface != target_buf) {
    stale_to_free = win->surface;
  }
  if (win->staging_surface && win->staging_surface != win->committed_surface &&
      win->staging_surface != target_buf && win->staging_surface != stale_to_free) {
    if (stale_to_free) {
      uint32_t *extra = win->staging_surface;
      win->staging_surface = target_buf;
      win->staging_w = w;
      win->staging_h = h;
      win->surface = target_buf;
      win->surface_w = w;
      win->surface_h = h;
      spinlock_irq_release(&win->commit_lock);
      kfree(extra);
      kfree(stale_to_free);
      return 1;
    }
    stale_to_free = win->staging_surface;
  }
  win->staging_surface = target_buf;
  win->staging_w = w;
  win->staging_h = h;
  win->surface = target_buf;
  win->surface_w = w;
  win->surface_h = h;
  spinlock_irq_release(&win->commit_lock);

  if (stale_to_free) {
    kfree(stale_to_free);
  }
  return 1;
}

int winmgr_commit_surface(window_t *win) {
  if (!win) return 0;
  uint32_t *to_free = 0;

  spinlock_irq_acquire(&win->commit_lock);
  if (!win->surface) {
    spinlock_irq_release(&win->commit_lock);
    return 0;
  }

  uint32_t *old_comm = win->committed_surface;
  int old_w = win->committed_w;
  int old_h = win->committed_h;

  win->committed_surface = win->surface;
  win->committed_w = win->surface_w;
  win->committed_h = win->surface_h;
  win->commit_seq++;

  if (old_comm && old_comm != win->surface) {
    if (win->scanout_refs == 0 &&
        old_w == win->committed_w && old_h == win->committed_h) {
      // Ping-pong recycle matching-size buffer for zero-malloc subsequent redraws
      if (win->staging_surface && win->staging_surface != win->surface &&
          win->staging_surface != old_comm) {
        to_free = win->staging_surface;
      }
      win->staging_surface = old_comm;
      win->staging_w = old_w;
      win->staging_h = old_h;
    } else {
      if (win->staging_surface == win->surface) {
        win->staging_surface = 0;
        win->staging_w = 0;
        win->staging_h = 0;
      }
      if (win->retired_surface && win->retired_surface != old_comm &&
          win->scanout_refs == 0) {
        to_free = win->retired_surface;
        win->retired_surface = old_comm;
      } else if (!win->retired_surface) {
        win->retired_surface = old_comm;
      } else if (win->scanout_refs == 0) {
        to_free = old_comm;
      }
    }
  } else {
    if (win->staging_surface == win->surface) {
      win->staging_surface = 0;
      win->staging_w = 0;
      win->staging_h = 0;
    }
  }
  spinlock_irq_release(&win->commit_lock);

  if (to_free) {
    kfree(to_free);
  }
  return 1;
}

void winmgr_abort_staged_draw(window_t *win) {
  if (!win) return;
  spinlock_irq_acquire(&win->commit_lock);
  if (win->committed_surface) {
    win->surface = win->committed_surface;
    win->surface_w = win->committed_w;
    win->surface_h = win->committed_h;
  }
  spinlock_irq_release(&win->commit_lock);
}

uint32_t *winmgr_begin_ipc_staging(window_t *win, int *out_w, int *out_h) {
  if (!win) return 0;
  int w = (win->width > 0) ? win->width : win->surface_w;
  int h = (win->height > 0) ? win->height : win->surface_h;
  if (!winmgr_prepare_staging_surface(win, w, h)) {
    return 0;
  }
  if (out_w) *out_w = win->surface_w;
  if (out_h) *out_h = win->surface_h;
  return win->surface;
}

int winmgr_commit_ipc_frame(window_t *win) {
  if (!win || !win->surface) return 0;
  winmgr_render_titlebar(win);
  apply_corner_mask(win, 14);
  if (!winmgr_commit_surface(win)) return 0;
  spinlock_irq_acquire(&win->commit_lock);
  win->needs_redraw = 0;
  win->sub_dirty_active = 0;
  spinlock_irq_release(&win->commit_lock);
  compositor_invalidate_window(win);
  return 1;
}

int winmgr_resize_surface(window_t *win, int new_w, int new_h) {
  if (new_w == win->surface_w && new_h == win->surface_h && win->surface)
    return 1;

  // Safety
  if (new_w < 1)
    new_w = 1;
  if (new_h < 1)
    new_h = 1;
  if (new_w > 32768 || new_h > 32768 || (uint64_t)new_w * new_h > 0x3FFFFFFF) {
    return 0;
  }

  // Stage allocation first — committed_surface remains intact on OOM AND
  // until winmgr_render_window() finishes rendering and commits atomically!
  int total = new_w * new_h;
  uint32_t *new_surface = (uint32_t *)kmalloc(total * 4);

  if (!new_surface) {
    print_serial("WINMGR: surface allocation FAILED for size ");
    char num[16];
    k_itoa(new_w * new_h * 4, num);
    print_serial(num);
    print_serial("\n");
    return 0;
  }

  uint32_t bg32 = winmgr_compute_surface_bg(win);
  extern void simd_fill_32(uint32_t *dest, uint32_t value, size_t count);
  simd_fill_32(new_surface, bg32, total);

  uint32_t *old_uncommitted_surf = 0;
  uint32_t *old_uncommitted_stag = 0;

  spinlock_irq_acquire(&win->commit_lock);
  if (win->surface && win->surface != win->committed_surface) {
    old_uncommitted_surf = win->surface;
  }
  if (win->staging_surface && win->staging_surface != win->committed_surface &&
      win->staging_surface != old_uncommitted_surf) {
    old_uncommitted_stag = win->staging_surface;
  }

  win->surface = new_surface;
  win->surface_w = new_w;
  win->surface_h = new_h;

  if (!win->committed_surface) {
    // Initial window/widget creation: publish immediately as initial committed buffer
    win->committed_surface = new_surface;
    win->committed_w = new_w;
    win->committed_h = new_h;
    win->staging_surface = 0;
    win->staging_w = 0;
    win->staging_h = 0;
    win->commit_seq++;
  } else {
    // Live resize: keep prior committed_surface intact for compositor scanout
    // until winmgr_render_window() finishes drawing the resized frame.
    win->staging_surface = new_surface;
    win->staging_w = new_w;
    win->staging_h = new_h;
  }
  win->needs_redraw = 1;
  spinlock_irq_release(&win->commit_lock);

  if (old_uncommitted_surf) kfree(old_uncommitted_surf);
  if (old_uncommitted_stag) kfree(old_uncommitted_stag);
  return 1;
}

extern void print_serial(const char *);

// ============================================================
// Window Querying Helpers
// ============================================================

window_t *winmgr_get_window_by_app_type(int app_type) {
  for (int i = 0; i < window_count; i++) {
    int idx = window_z_order[i];
    if (idx < 0 || idx >= MAX_WINDOWS) continue;
    if (windows[idx].id != 0 && windows[idx].app_type == app_type &&
        windows[idx].fading_mode != 2) {
      return &windows[idx];
    }
  }
  return 0; // null pointer
}

void winmgr_invalidate_rect(window_t *win, int x, int y, int w, int h) {
  if (!win || win->id == 0)
    return;

  rect_t r = {x, y, w, h};
  if (!win->sub_dirty_active) {
    win->sub_dirty = r;
    win->sub_dirty_active = 1;
  } else {
    // Union
    int x1 = (win->sub_dirty.x < r.x) ? win->sub_dirty.x : r.x;
    int y1 = (win->sub_dirty.y < r.y) ? win->sub_dirty.y : r.y;
    int x2 = (win->sub_dirty.x + win->sub_dirty.w > r.x + r.w)
                 ? win->sub_dirty.x + win->sub_dirty.w
                 : r.x + r.w;
    int y2 = (win->sub_dirty.y + win->sub_dirty.h > r.y + r.h)
                 ? win->sub_dirty.y + win->sub_dirty.h
                 : r.y + r.h;
    win->sub_dirty.x = x1;
    win->sub_dirty.y = y1;
    win->sub_dirty.w = x2 - x1;
    win->sub_dirty.h = y2 - y1;
  }

  // Also notify compositor of global change
  extern void compositor_invalidate_rect(int x, int y, int w, int h);
  compositor_invalidate_rect(win->x + x, win->y + y, w, h);
}

window_t *winmgr_create_window(int x, int y, int w, int h, const char *title) {
  // print_serial("WINMGR: create_window start\n");

  // Find empty slot
  window_t *win = 0;
  int slot_idx = -1;
  for (int i = 0; i < MAX_WINDOWS; i++) {
    if (windows[i].id == 0) {
      win = &windows[i];
      slot_idx = i;
      win->id = i + 1; // Use 1-based ID
      extern task_t *get_current_task();
      win->owner_pid = get_current_task()->id;
      break;
    }
  }

  if (!win) {
    // print_serial("WINMGR: max windows reached!\n");
    return 0;
  }

  // Add the new window's index to the top of the Z-order
  window_z_order[window_count] = slot_idx;
  window_count++;

  // print_serial("WINMGR: got window slot\n");
  win->app_type = -1; // Default
  win->draw = 0;      // Important: clear reused slot
  win->on_mouse = 0;
  win->on_key = 0;
  win->on_scroll = 0;
  win->on_copy = 0;
  win->on_cut = 0;
  win->on_paste = 0;
  win->on_close = 0;  // CRITICAL: Clear stale on_close from reused slot
  win->user_data = 0; // CRITICAL: Clear stale user_data from reused slot
  win->exists = 1;    // Mark slot as in use
  extern int workspace_get_current(void);
  win->workspace = workspace_get_current(); // Open on current workspace
  win->ws_hidden = 0; // Visible by default
  win->is_sticky = 0; // Not sticky by default
  win->flags = WINDOW_FLAG_OPAQUE; // Default to OPAQUE window
  if (title && (strcmp(title, "Calculator") == 0 || strcmp(title, "Screenshot") == 0 || strcmp(title, "About") == 0 || strstr(title, "Canvas") != 0)) {
    win->flags |= WINDOW_FLAG_FIXED_SIZE;
  }
  win->always_on_top = 0;
  extern int screen_width;
  extern int screen_height;

  // Handle auto-centering
  if (x == -1 && y == -1) {
    x = (screen_width - w) / 2;
    y = (screen_height - h) / 2;
  }

  win->x = x;
  win->y = y;
  win->prev_x = x;
  win->prev_y = y;
  win->width = w;
  win->height = h;
  win->bg_color = 0xFFC0C0C0; // Default Gray (32bpp)

  extern os_config_t global_config;
  if (global_config.theme_mode == 1) {
    win->style = STYLE_DEFAULT; // Light Mode
  } else {
    win->style = STYLE_DARK; // Dark Mode
  }

  win->is_dragging = 0;
  win->drag_offset_x = 0;
  win->drag_offset_y = 0;
  win->is_resizing = 0;
  win->resize_edge = 0;
  win->min_w = 0;
  win->min_h = 0;
  win->max_w = 0;
  win->max_h = 0;

  // Init States
  win->is_maximized = 0;
  win->sub_dirty_active = 0;
  win->sub_dirty = (rect_t){0, 0, 0, 0};
  win->always_on_top = 0;
  win->in_frame_render = 0;

  // CRITICAL: Initialize opacity, blend mode, and scaling defaults
  win->opacity = 255;
  win->blend_mode = WIN_BLEND_COVERAGE;
  win->scaling_filter = WIN_SCALE_FILTER_BILINEAR;
  win->scale = 1.0f;
  win->fading_mode = 0;
  win->anim_opacity.active = 0;
  win->anim_scale.active = 0;

  // Ensure surface state is reset before resizing to prevent invalid reuse
  winmgr_reset_commit_state(win);

  if (!winmgr_resize_surface(win, w, h)) {
    // If resize fails, we MUST abort window creation.
    // Otherwise we have a window with a NULL surface that will cause OOB/glitches.
    print_serial("WINMGR: create_window ABORTED (surface alloc failed)\n");
    win->id = 0;
    win->exists = 0;
    return 0;
  }
  win->is_snapped = 0;
  win->is_floating = ((win->flags & WINDOW_FLAG_FIXED_SIZE) || (title && (strcmp(title, "Calculator") == 0 || strstr(title, "Canvas") != 0))) ? 1 : 0;

  win->saved_x = x;
  win->saved_y = y;
  win->saved_w = w;
  win->saved_h = h;

  // Init Buffer
  win->text_buffer[0] = 0;
  win->cursor_pos = 0;
  win->needs_redraw = 1;

  // Init Animation State
  win->is_animating = 1;
  win->watchdog = 0; // RESET WATCHDOG
  win->taskbar_x = -1;
  win->taskbar_y = -1;
  win->launch_x = -1;
  win->launch_y = -1;

  // Start "Pop-in" Open Animation - Smooth scale up and spring
  int sx = x + w / 2;
  int sy = y + h; // Bottom anchored by default for "rising up"
  int sw = 0;
  int sh = 0;

  extern int next_anim_origin_x;
  extern int next_anim_origin_y;
  extern int screen_width;

  if (next_anim_origin_x >= 0) {
    win->taskbar_x = next_anim_origin_x;
    win->taskbar_y = next_anim_origin_y >= 0 ? next_anim_origin_y : y + h;
    win->launch_x = win->taskbar_x;
    win->launch_y = win->taskbar_y;
    // Perfect Fountain bounds mapping to Dock location
    sx = win->taskbar_x;
    sy = win->taskbar_y;

    // Reset for next launch
    next_anim_origin_x = -1;
    next_anim_origin_y = -1;
  } else {
    // Default taskbar-centered fountain fallback for Start Menu / CLI launches
    win->taskbar_x = screen_width / 2;
    win->taskbar_y = screen_height;
    win->launch_x = win->taskbar_x;
    win->launch_y = win->taskbar_y;
    sx = win->taskbar_x;
    sy = win->taskbar_y;
  }

  // Snappy, modern critically-damped spring open (~150ms, 8-10 smooth frames)
  float kw = 280.0f;
  float dw = 30.0f;

  extern int screen_height;
  win->pinch_top = (win->launch_y >= 0 && win->launch_y < screen_height / 2);

  // Initialize mesh arrays to valid window coordinates before animation starts
  winmgr_init_mesh(win);

  // Start with a natural 35% scale pop-in centered or from dock origin
  float start_scale = 0.35f;
  int start_w = (int)(w * start_scale);
  int start_h = (int)(h * start_scale);
  int start_x = x + (w - start_w) / 2;
  int start_y = y + (h - start_h) / 2;
  if (win->launch_x >= 0) {
    start_x = sx - start_w / 2;
    start_y = sy - start_h / 2;
  }

  // Scaled zoom animation (mode 3)
  win->anim_mode = 3;
  win->scale = start_scale;
  win->is_animating = 1;
  win->watchdog = 0;
  anim_start_spring(&win->anim_x, (float)start_x, (float)x, kw, dw);
  anim_start_spring(&win->anim_y, (float)start_y, (float)y, kw, dw);
  anim_start_spring(&win->anim_w, (float)start_w, (float)w, kw, dw);
  anim_start_spring(&win->anim_h, (float)start_h, (float)h, kw, dw);
  anim_start_spring(&win->anim_scale, start_scale, 1.0f, kw, dw);

  // Phase 1: Allocate Surface
  win->opacity = 255;
  win->fading_mode = 0; // Fully opaque from start to prevent blend artifacts
  win->anim_opacity.active = 0;

  // Phase 3: Blur Support (Disabled by default for standard opaque windows)
  win->blur_enabled = 0;
  win->blur_strength = 0;

  // Init Momentum
  win->vel_x = 0;
  win->vel_y = 0;

  win->scroll_position = 0;
  win->content_height = 0;
  win->visible_height = h;
  win->max_scroll = 0;
  win->scroll_line_height = 16;

  // Surface allocation with retry on heap-fragmentation failure.
  // Each attempt reduces dimensions by ~10%, down to a 64-pixel floor.
  {
    int alloc_w = w;
    int alloc_h = h;
    int attempts = 0;
    while (!winmgr_resize_surface(win, alloc_w, alloc_h) && attempts < 3) {
      print_serial("WINMGR: surface alloc failed, retrying smaller...\n");
      alloc_w = alloc_w * 9 / 10;
      alloc_h = alloc_h * 9 / 10;
      if (alloc_w < 64) alloc_w = 64;
      if (alloc_h < 64) alloc_h = 64;
      attempts++;
    }
    if (!win->surface) {
      print_serial("WINMGR: create failed, surface OOM after retries\n");
      win->id = 0; // Reclaim slot
      return 0;
    }
    // If we settled on a smaller size, update the window's geometry to match
    if (alloc_w != w || alloc_h != h) {
      print_serial("WINMGR: window created at reduced size due to heap pressure\n");
      win->width        = alloc_w;
      win->height       = alloc_h;
      win->saved_w      = alloc_w;
      win->saved_h      = alloc_h;
      win->visible_height = alloc_h;

      // CRITICAL: Restart animations targeting the actual (smaller) size.
      anim_start_spring(&win->anim_w, 0.0f, (float)alloc_w, kw, dw);
      anim_start_spring(&win->anim_h, 0.0f, (float)alloc_h, kw, dw);

      // Re-anchor position so the smaller window is still centered at (x,y)
      int new_sx = x + alloc_w / 2; // Default center anchor
      if (win->launch_x >= 0) {
        extern int screen_width;
        if (win->launch_x < screen_width / 3)
          new_sx = x;
        else if (win->launch_x > (2 * screen_width) / 3)
          new_sx = x + alloc_w;
        else
          new_sx = x + alloc_w / 2;
      }
      int new_sy = (win->launch_y >= 0) ? win->launch_y : y + alloc_h;
      anim_start_spring(&win->anim_x, (float)new_sx, (float)x, kw, dw);
      anim_start_spring(&win->anim_y, (float)new_sy, (float)y, kw, dw);
    }
  }

  // Use standard strncpy to prevent overflow
  strncpy(win->title, title, 31);
  win->title[31] = 0;
  // print_serial("WINMGR: title set\n");

  // Auto-focus new window
  extern void winmgr_bring_to_front(window_t * win);
  winmgr_bring_to_front(win);

  // NOTE: Do NOT call winmgr_render_window() here!
  // The app must set its draw callback first, then trigger a redraw.
  // Calling render here before draw callback is set results in blank windows!
  win->needs_redraw = 1;

  // Force compositor to do a full redraw after window creation
  // This helps ensure the window renders correctly after app close/open cycles
  extern void compositor_reset_history();
  // Automatically recalculate tiling layout if tiling mode is enabled
  if (winmgr_get_layout() != LAYOUT_FLOATING && !win->is_floating && !(win->flags & (WINDOW_FLAG_WIDGET | WINDOW_FLAG_FIXED_SIZE)) && (title && strcmp(title, "Calculator") != 0 && strstr(title, "Canvas") == 0)) {
    winmgr_tile_recalculate(1);
  }

  taskbar_invalidate();
  // print_serial("WINMGR: create_window done\n");
  return win;
}

window_t *winmgr_create_widget(int x, int y, int w, int h, const char *title) {
  // Find empty slot
  window_t *win = 0;
  int slot_idx = -1;
  for (int i = 0; i < MAX_WINDOWS; i++) {
    if (windows[i].id == 0) {
      win = &windows[i];
      slot_idx = i;
      win->id = i + 1;
      extern task_t *get_current_task();
      win->owner_pid = get_current_task()->id;
      break;
    }
  }

  if (!win)
    return 0;

  // Insert widget at the bottom of the Z-order (index 0) so desktop widgets remain beneath all app windows
  for (int i = window_count; i > 0; i--) {
    window_z_order[i] = window_z_order[i - 1];
  }
  window_z_order[0] = slot_idx;
  window_count++;

  win->app_type = -1;
  win->draw = 0;
  win->on_mouse = 0;
  win->on_key = 0;
  win->on_scroll = 0;
  win->on_copy = 0;
  win->on_cut = 0;
  win->on_paste = 0;
  win->on_close = 0;
  win->user_data = 0;
  win->exists = 1;
  extern int workspace_get_current(void);
  win->workspace = workspace_get_current();
  win->ws_hidden = 0;
  win->is_sticky = 1; // Widgets persist across all workspaces
  win->flags = WINDOW_FLAG_NO_TITLEBAR | WINDOW_FLAG_WIDGET | WINDOW_FLAG_NO_CLOSE | WINDOW_FLAG_FIXED_SIZE;
  win->always_on_top = 0; // Desktop layer

  win->x = x;
  win->y = y;
  win->prev_x = x;
  win->prev_y = y;
  win->width = w;
  win->height = h;
  win->bg_color = 0x00000000; // Transparent

  win->style = STYLE_DARK;
  win->is_dragging = 0;
  win->drag_offset_x = 0;
  win->drag_offset_y = 0;
  win->is_resizing = 0;
  win->resize_edge = 0;

  win->is_maximized = 0;
  win->sub_dirty_active = 0;
  win->sub_dirty = (rect_t){0, 0, 0, 0};
  win->in_frame_render = 0;

  win->opacity = 255;
  win->scale = 1.0f;
  win->fading_mode = 0;
  win->anim_opacity.active = 0;
  win->anim_scale.active = 0;

  winmgr_reset_commit_state(win);

  if (!winmgr_resize_surface(win, w, h)) {
    win->id = 0;
    win->exists = 0;
    return 0;
  }
  win->is_snapped = 0;
  win->is_floating = 1;

  win->saved_x = x;
  win->saved_y = y;
  win->saved_w = w;
  win->saved_h = h;

  win->text_buffer[0] = 0;
  win->cursor_pos = 0;
  win->needs_redraw = 1;

  // Crucial: Widgets are static UI elements, NEVER play pop-in/genie animations
  win->is_animating = 0;
  win->anim_mode = 0;
  win->watchdog = 0;
  win->taskbar_x = -1;
  win->taskbar_y = -1;
  win->launch_x = -1;
  win->launch_y = -1;

  win->blur_enabled = 1;
  win->blur_strength = 12;

  win->vel_x = 0;
  win->vel_y = 0;

  win->scroll_position = 0;
  win->content_height = 0;
  win->visible_height = h;
  win->max_scroll = 0;
  win->scroll_line_height = 16;

  strncpy(win->title, title, 31);
  win->title[31] = 0;

  // IMPORTANT:
  // - Never call winmgr_bring_to_front
  // - Never set active_window to a widget
  // - Never call winmgr_tile_recalculate

  return win;
}

void winmgr_blit(window_t *dst, int dx, int dy, const uint32_t *src, int sw,
                 int sh, int sx, int sy, int w, int h) {
  if (!dst || !dst->surface || !src || w <= 0 || h <= 0)
    return;

  int min_y = (!(dst->flags & WINDOW_FLAG_NO_TITLEBAR) && !dst->in_frame_render) ? 32 : 0;

  // Clip to destination surface & titlebar boundary
  if (dx < 0) {
    w += dx;
    sx -= dx;
    dx = 0;
  }
  if (dy < min_y) {
    int diff = min_y - dy;
    h -= diff;
    sy += diff;
    dy = min_y;
  }
  if (dx + w > dst->surface_w)
    w = dst->surface_w - dx;
  if (dy + h > dst->surface_h)
    h = dst->surface_h - dy;

  // Clip to source surface
  if (sx < 0) {
    w += sx;
    dx -= sx;
    sx = 0;
  }
  if (sy < 0) {
    h += sy;
    dy -= sy;
    sy = 0;
  }
  if (sx + w > sw)
    w = sw - sx;
  if (sy + h > sh)
    h = sh - sy;

  if (w <= 0 || h <= 0)
    return;

  extern void blit_copy_rect_32(uint32_t *dst, int dst_stride,
                                const uint32_t *src, int src_stride, int dx,
                                int dy, int sx, int sy, int w, int h);
  blit_copy_rect_32(dst->surface, dst->surface_w, src, sw, dx, dy, sx, sy, w,
                    h);
  winmgr_invalidate_rect(dst, dx, dy, w, h);
}

void winmgr_blend_blit(window_t *dst, int dx, int dy, const uint32_t *src,
                       int sw, int sh, int sx, int sy, int w, int h,
                       uint8_t alpha) {
  if (!dst || !dst->surface || !src || w <= 0 || h <= 0 || alpha == 0)
    return;

  int min_y = (!(dst->flags & WINDOW_FLAG_NO_TITLEBAR) && !dst->in_frame_render) ? 32 : 0;

  // Generic clipping (same as winmgr_blit)
  if (dx < 0) {
    w += dx;
    sx -= dx;
    dx = 0;
  }
  if (dy < min_y) {
    int diff = min_y - dy;
    h -= diff;
    sy += diff;
    dy = min_y;
  }
  if (dx + w > dst->surface_w)
    w = dst->surface_w - dx;
  if (dy + h > dst->surface_h)
    h = dst->surface_h - dy;
  if (sx < 0) {
    w += sx;
    dx -= sx;
    sx = 0;
  }
  if (sy < 0) {
    h += sy;
    dy -= sy;
    sy = 0;
  }
  if (sx + w > sw)
    w = sw - sx;
  if (sy + h > sh)
    h = sh - sy;

  if (w <= 0 || h <= 0)
    return;

  extern void blit_blend_rect_32(
      uint32_t *dst, int dst_stride, const uint32_t *src, int src_stride,
      int dx, int dy, int sx, int sy, int w, int h, uint8_t alpha);
  blit_blend_rect_32(dst->surface, dst->surface_w, src, sw, dx, dy, sx, sy, w,
                     h, alpha);
  winmgr_invalidate_rect(dst, dx, dy, w, h);
}

/* winmgr_scroll_content:
 * GPU-accelerated vertical scrolling of a content rectangle within a window.
 * dy > 0: Scroll content UP by dy pixels (bottom strip is exposed)
 * dy < 0: Scroll content DOWN by -dy pixels (top strip is exposed)
 */
void winmgr_scroll_content(window_t *win, int rx, int ry, int rw, int rh, int dy) {
  if (!win || !win->surface || rw <= 0 || rh <= 0 || dy == 0)
    return;

  int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR)) ? 32 : 0;
  if (ry < min_y) {
    int diff = min_y - ry;
    rh -= diff;
    ry = min_y;
  }

  // Clip to window surface
  if (rx < 0) { rw += rx; rx = 0; }
  if (ry < 0) { rh += ry; ry = 0; }
  if (rx + rw > win->surface_w) rw = win->surface_w - rx;
  if (ry + rh > win->surface_h) rh = win->surface_h - ry;
  if (rw <= 0 || rh <= 0) return;

  // If scrolling exceeds entire region, invalidate all and return
  if (dy >= rh || dy <= -rh) {
    winmgr_invalidate_rect(win, rx, ry, rw, rh);
    return;
  }

  int move_h = (dy > 0) ? (rh - dy) : (rh + dy);
  int exposed_y = (dy > 0) ? (ry + rh - dy) : ry;
  int exposed_h = (dy > 0) ? dy : -dy;

  // 1. Shift pixels in win->surface (RAM)
  if (dy > 0) {
    for (int y = 0; y < move_h; y++) {
      uint32_t *dst = &win->surface[(ry + y) * win->surface_w + rx];
      const uint32_t *src = &win->surface[(ry + y + dy) * win->surface_w + rx];
      memcpy(dst, src, rw * 4);
    }
  } else {
    int abs_dy = -dy;
    for (int y = move_h - 1; y >= 0; y--) {
      uint32_t *dst = &win->surface[(ry + abs_dy + y) * win->surface_w + rx];
      const uint32_t *src = &win->surface[(ry + y) * win->surface_w + rx];
      memcpy(dst, src, rw * 4);
    }
  }

  // Clear exposed strip in win->surface to window background color
  extern void simd_fill_32(uint32_t *dest, uint32_t value, size_t count);
  uint32_t bg = win->bg_color ? win->bg_color : 0xFF000000;
  for (int y = 0; y < exposed_h; y++) {
    uint32_t *line = &win->surface[(exposed_y + y) * win->surface_w + rx];
    simd_fill_32(line, bg, rw);
  }

  // 2. Check if GPU Hardware Scroll (RECT_COPY) can shift the on-screen display directly
  extern graphics_device_t *current_gfx_device;
  extern void gfx_device_sync(void);
  extern uint32_t *backbuffer;
  extern int screen_width, screen_height;
  extern int start_menu_open, alt_tab_active, lockscreen_active;
  #include "../ui/ctxmenu.h"

  int scr_x = win->x + rx;
  int scr_y = win->y + ry;

  int is_top_window = 0;
  int win_z = -1;
  for (int i = 0; i < window_count; i++) {
    if (window_z_order[i] >= 0 && window_z_order[i] < MAX_WINDOWS && &windows[window_z_order[i]] == win) {
      win_z = i;
      break;
    }
  }

  int occluded = 0;
  if (win_z >= 0) {
    if (win_z == window_count - 1) {
      is_top_window = 1;
    }
    // Check if any visible window above win in z-order overlaps the scroll rectangle
    for (int i = win_z + 1; i < window_count; i++) {
      int idx = window_z_order[i];
      if (idx >= 0 && idx < MAX_WINDOWS) {
        window_t *top = &windows[idx];
        if (!top->is_minimized && !top->ws_hidden) {
          if (scr_x < top->x + top->width && scr_x + rw > top->x &&
              scr_y < top->y + top->height && scr_y + rh > top->y) {
            occluded = 1;
            break;
          }
        }
      }
    }
  }

  // Check context menu overlap
  if (context_menu.visible) {
    if (scr_x < context_menu.x + context_menu.width && scr_x + rw > context_menu.x &&
        scr_y < context_menu.y + context_menu.height && scr_y + rh > context_menu.y) {
      occluded = 1;
    }
  }

  int can_hw_scroll = (current_gfx_device && current_gfx_device->copy_rect &&
                       is_top_window && !occluded &&
                       !win->is_minimized && !win->ws_hidden &&
                       win->opacity == 255 && win->scale == 1.0f &&
                       !(win->flags & WINDOW_FLAG_TRANSPARENT) &&
                       !win->blur_enabled && !win->is_animating &&
                       !start_menu_open && !alt_tab_active && !lockscreen_active &&
                       backbuffer != 0);

  if (can_hw_scroll) {
    if (scr_x >= 0 && scr_y >= 0 &&
        scr_x + rw <= screen_width && scr_y + rh <= screen_height) {
      if (dy > 0) {
        // Shift backbuffer (RAM)
        for (int y = 0; y < move_h; y++) {
          uint32_t *dst = &backbuffer[(scr_y + y) * screen_width + scr_x];
          const uint32_t *src = &backbuffer[(scr_y + y + dy) * screen_width + scr_x];
          memcpy(dst, src, rw * 4);
        }
        // Shift VRAM via GPU command (SVGA_CMD_RECT_COPY)
        current_gfx_device->copy_rect(scr_x, scr_y + dy, scr_x, scr_y, rw, move_h);
      } else {
        int abs_dy = -dy;
        for (int y = move_h - 1; y >= 0; y--) {
          uint32_t *dst = &backbuffer[(scr_y + abs_dy + y) * screen_width + scr_x];
          const uint32_t *src = &backbuffer[(scr_y + y) * screen_width + scr_x];
          memcpy(dst, src, rw * 4);
        }
        // Shift VRAM via GPU command (SVGA_CMD_RECT_COPY)
        current_gfx_device->copy_rect(scr_x, scr_y, scr_x, scr_y + abs_dy, rw, move_h);
      }

      // Synchronize GPU to ensure RECT_COPY executes in VRAM before exposed strip is drawn
      gfx_device_sync();

      // Recomposite ONLY the newly revealed strip!
      winmgr_invalidate_rect(win, rx, exposed_y, rw, exposed_h);
      return;
    }
  }

  // Fallback: invalidate entire content region
  winmgr_invalidate_rect(win, rx, ry, rw, rh);
}

extern const uint8_t font8x8_basic[256][8];

void winmgr_fill_rect(window_t *win, int x, int y, int w, int h,
                      uint32_t color) {
  if (!win || !win->surface)
    return;

  int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && !win->in_frame_render) ? 32 : 0;

  // Clip to Surface & titlebar boundary
  if (x >= win->surface_w || y >= win->surface_h)
    return;
  if (x + w < 0 || y + h < min_y)
    return;

  if (x < 0) {
    w += x;
    x = 0;
  }
  if (y < min_y) {
    h -= (min_y - y);
    y = min_y;
  }

  if (x + w > win->surface_w)
    w = win->surface_w - x;
  if (y + h > win->surface_h)
    h = win->surface_h - y;

  if (w <= 0 || h <= 0)
    return;

  uint32_t c32 = validate_color_32(color);
  int stride = win->surface_w;

  extern void simd_fill_32(uint32_t *dest, uint32_t value, size_t count);

  for (int cy = 0; cy < h; cy++) {
    uint32_t *line = &win->surface[(y + cy) * stride + x];
    simd_fill_32(line, c32, w);
  }

  winmgr_invalidate_rect(win, x, y, w, h);
}

static int int_sqrt(int n) {
  if (n <= 0)
    return 0;
  int x = n;
  int y = (x + 1) / 2;
  while (y < x) {
    x = y;
    y = (x + n / x) / 2;
  }
  return x;
}

void winmgr_draw_rounded_rect_ex(window_t *win, int x, int y, int w, int h,
                                 uint32_t bg_color, int border_thickness,
                                 uint32_t border_color, int radius) {
  if (!win || !win->surface || w <= 0 || h <= 0)
    return;

  int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && !win->in_frame_render) ? 32 : 0;
  if (y < min_y) {
    h -= (min_y - y);
    y = min_y;
  }
  if (w <= 0 || h <= 0)
    return;

  uint32_t bg_a = (bg_color >> 24) & 0xFF;
  uint32_t bd_a = (border_color >> 24) & 0xFF;

  if (bg_a > 0) {
    gfx_fill_rounded_rect(win->surface, win->surface_w, win->surface_h, win->surface_w,
                          x, y, w, h, radius, bg_color);
  }

  if (border_thickness > 0 && bd_a > 0) {
    gfx_draw_rounded_rect(win->surface, win->surface_w, win->surface_h, win->surface_w,
                          x, y, w, h, radius, border_color);
  }

  winmgr_invalidate_rect(win, x, y, w, h);
}

void winmgr_fill_rect_gradient_v(window_t *win, int x, int y, int w, int h,
                                 uint32_t col_top, uint32_t col_bot) {
  if (!win || !win->surface || w <= 0 || h <= 0)
    return;

  int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && !win->in_frame_render) ? 32 : 0;
  if (y < min_y) {
    h -= (min_y - y);
    y = min_y;
  }
  if (w <= 0 || h <= 0)
    return;

  gfx_fill_gradient_v(win->surface, win->surface_w, win->surface_h, win->surface_w,
                      x, y, w, h, col_top, col_bot);
  winmgr_invalidate_rect(win, x, y, w, h);
}

void winmgr_fill_rect_gradient_h(window_t *win, int x, int y, int w, int h,
                                 uint32_t col_left, uint32_t col_right) {
  if (!win || !win->surface || w <= 0 || h <= 0)
    return;

  int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && !win->in_frame_render) ? 32 : 0;
  if (y < min_y) {
    h -= (min_y - y);
    y = min_y;
  }
  if (w <= 0 || h <= 0)
    return;

  gfx_fill_gradient_h(win->surface, win->surface_w, win->surface_h, win->surface_w,
                      x, y, w, h, col_left, col_right);
  winmgr_invalidate_rect(win, x, y, w, h);
}

void winmgr_fill_rect_gradient_radial(window_t *win, int cx, int cy, int radius,
                                      uint32_t col_center, uint32_t col_edge) {
  if (!win || !win->surface || radius <= 0)
    return;

  int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && !win->in_frame_render) ? 32 : 0;
  if (cy - radius < min_y)
    return;

  gfx_fill_gradient_radial(win->surface, win->surface_w, win->surface_h, win->surface_w,
                          cx, cy, radius, col_center, col_edge);
  winmgr_invalidate_rect(win, cx - radius - 1, cy - radius - 1, 2 * radius + 3, 2 * radius + 3);
}

void winmgr_fill_rect_gradient_angle(window_t *win, int cx, int cy, int radius,
                                     uint32_t col_start, uint32_t col_end) {
  if (!win || !win->surface || radius <= 0)
    return;

  int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && !win->in_frame_render) ? 32 : 0;
  if (cy - radius < min_y)
    return;

  gfx_fill_gradient_angle(win->surface, win->surface_w, win->surface_h, win->surface_w,
                         cx, cy, radius, col_start, col_end);
  winmgr_invalidate_rect(win, cx - radius - 1, cy - radius - 1, 2 * radius + 3, 2 * radius + 3);
}

void winmgr_draw_rect(window_t *win, int x, int y, int w, int h,
                      uint32_t color) {
  // Outline
  winmgr_fill_rect(win, x, y, w, 1, color);         // Top
  winmgr_fill_rect(win, x, y, 1, h, color);         // Left
  winmgr_fill_rect(win, x, y + h - 1, w, 1, color); // Bottom
  winmgr_fill_rect(win, x + w - 1, y, 1, h, color); // Right
}

// Bresenham Line for Window
void winmgr_draw_line(window_t *win, int x1, int y1, int x2, int y2,
                      uint32_t color) {
  int start_x = x1, start_y = y1;
  int end_x = x2, end_y = y2;

  int dx = (x2 > x1) ? (x2 - x1) : (x1 - x2);
  int dy = (y2 > y1) ? (y2 - y1) : (y1 - y2);
  int sx = (x1 < x2) ? 1 : -1;
  int sy = (y1 < y2) ? 1 : -1;
  int err = dx - dy;

  while (1) {
    winmgr_put_pixel(win, x1, y1, color);
    if (x1 == x2 && y1 == y2)
      break;
    int e2 = err * 2;
    if (e2 > -dy) {
      err -= dy;
      x1 += sx;
    }
    if (e2 < dx) {
      err += dx;
      y1 += sy;
    }
  }

  int bx = (start_x < end_x) ? start_x : end_x;
  int by = (start_y < end_y) ? start_y : end_y;
  int bw = abs(end_x - start_x) + 1;
  int bh = abs(end_y - start_y) + 1;
  winmgr_invalidate_rect(win, bx, by, bw, bh);
}

void winmgr_put_pixel(window_t *win, int x, int y, uint32_t color) {
  if (!win || !win->surface)
    return;
  int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && !win->in_frame_render) ? 32 : 0;
  if (x < 0 || x >= win->surface_w || y < min_y || y >= win->surface_h)
    return;

  win->surface[y * win->surface_w + x] = validate_color_32(color);
}

// Anti-aliasing helper: blend a pixel with alpha (0-255)
static void winmgr_put_pixel_aa(window_t *win, int x, int y, uint32_t color,
                                uint8_t alpha) {
  if (!win || !win->surface || alpha == 0)
    return;
  int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && !win->in_frame_render) ? 32 : 0;
  if (x < 0 || x >= win->surface_w || y < min_y || y >= win->surface_h)
    return;

  if (alpha == 255) {
    win->surface[y * win->surface_w + x] = validate_color_32(color);
    return;
  }

  uint32_t dst = win->surface[y * win->surface_w + x];
  uint32_t src = validate_color_32(color);

  // Extract channels
  uint32_t s_r = (src >> 16) & 0xFF;
  uint32_t s_g = (src >> 8) & 0xFF;
  uint32_t s_b = src & 0xFF;

  uint32_t d_r = (dst >> 16) & 0xFF;
  uint32_t d_g = (dst >> 8) & 0xFF;
  uint32_t d_b = dst & 0xFF;

  // Blend
  uint32_t r = ((s_r - d_r) * alpha >> 8) + d_r;
  uint32_t g = ((s_g - d_g) * alpha >> 8) + d_g;
  uint32_t b = ((s_b - d_b) * alpha >> 8) + d_b;

  // We set the pixel with full alpha (0xFF) because we are blending INTO the
  // surface If we wanted to preserve surface alpha, we'd blend the alpha
  // channel too.
  win->surface[y * win->surface_w + x] = 0xFF000000 | (r << 16) | (g << 8) | b;
}

// Xiaolin Wu's Anti-Aliased Line (delegated to gfx_2d)
void winmgr_draw_line_aa(window_t *win, int x1, int y1, int x2, int y2,
                         uint32_t color) {
  if (!win || !win->surface)
    return;

  gfx_draw_line_aa(win->surface, win->surface_w, win->surface_h, win->surface_w,
                   x1, y1, x2, y2, color);

  int bx = (x1 < x2) ? x1 : x2;
  int by = (y1 < y2) ? y1 : y2;
  int bw = abs(x2 - x1) + 2; // +2 for AA spillover
  int bh = abs(y2 - y1) + 2;
  winmgr_invalidate_rect(win, bx, by, bw, bh);
}

// Solid Arc for corners (used before masking)
void winmgr_draw_arc_solid(window_t *win, int cx, int cy, int radius,
                           int quadrant, uint32_t color) {
  uint32_t c32 = validate_color_32(color);
  for (int y = 0; y <= radius; y++) {
    for (int x = 0; x <= radius; x++) {
      if (x * x + y * y <= radius * radius) {
        int px = 0, py = 0;
        if (quadrant == 0) {
          px = cx - x;
          py = cy - y;
        } // TL
        else if (quadrant == 1) {
          px = cx + x;
          py = cy - y;
        } // TR
        else if (quadrant == 2) {
          px = cx - x;
          py = cy + y;
        } // BL
        else if (quadrant == 3) {
          px = cx + x;
          py = cy + y;
        } // BR
        if (px >= 0 && px < win->surface_w && py >= 0 && py < win->surface_h) {
          win->surface[py * win->surface_w + px] = c32;
        }
      }
    }
  }
}

void winmgr_draw_char_scaled(window_t *win, int x, int y, char c, uint32_t color,
                             int scale) {
  if (!win || !win->surface)
    return;

  extern uint8_t font_get_aa_pixel(unsigned char c, int x, int y);
  extern uint8_t font_get_aa_pixel_16(unsigned char c, int x, int y);
  extern int font_get_width_16(unsigned char c);
  uint32_t c_rgb = color & 0x00FFFFFF;

  // For scales <= 9, bilinear interpolate from the 8x8 AA cache (10x10 grid)
  // For scales >= 10, bilinear interpolate from the 16x16 pre-rendered font
  if (scale >= 10) {
    int glyph_w = font_get_width_16((unsigned char)c);
    if (glyph_w <= 0) glyph_w = 8;
    int draw_w = (glyph_w * scale + 8) / 16;
    if (draw_w < 1) draw_w = 1;

    for (int cy = 0; cy < scale; cy++) {
      int py = y + cy;
      if (py < 0 || py >= win->surface_h) continue;

      int src_y_fp = (cy * (16 << 8)) / scale;
      if (src_y_fp > (15 << 8)) src_y_fp = 15 << 8;
      int sy = src_y_fp >> 8;
      int fy = src_y_fp & 0xFF;

      for (int cx = 0; cx < draw_w; cx++) {
        int px = x + cx;
        if (px < 0 || px >= win->surface_w) continue;

        int src_x_fp = (cx * (glyph_w << 8)) / draw_w;
        if (src_x_fp > ((glyph_w - 1) << 8)) src_x_fp = (glyph_w - 1) << 8;
        int sx = src_x_fp >> 8;
        int fx = src_x_fp & 0xFF;

        // Bilinear interpolation of 4 nearest 16x16 samples
        uint8_t a00 = font_get_aa_pixel_16((unsigned char)c, sx,     sy);
        uint8_t a10 = font_get_aa_pixel_16((unsigned char)c, sx + 1, sy);
        uint8_t a01 = font_get_aa_pixel_16((unsigned char)c, sx,     sy + 1);
        uint8_t a11 = font_get_aa_pixel_16((unsigned char)c, sx + 1, sy + 1);

        int top    = a00 + ((a10 - a00) * fx >> 8);
        int bottom = a01 + ((a11 - a01) * fx >> 8);
        int alpha  = top  + ((bottom - top) * fy >> 8);

        if (alpha <= 4) continue;
        if (alpha > 255) alpha = 255;

        winmgr_put_pixel_aa(win, px, py, c_rgb, (uint8_t)alpha);
      }
    }
  } else {
    // Use 8x8 AA cache (10x10 grid covering -1..8) for small scales
    for (int cy = 0; cy < scale; cy++) {
      int py = y + cy;
      if (py < 0 || py >= win->surface_h) continue;

      int src_y_fp = (cy * (10 << 8)) / scale - (1 << 8);
      if (src_y_fp < -(1 << 8)) src_y_fp = -(1 << 8);
      if (src_y_fp > (8 << 8)) src_y_fp = (8 << 8);
      int sy = src_y_fp >> 8;
      int fy = src_y_fp & 0xFF;

      for (int cx = 0; cx < scale; cx++) {
        int px = x + cx;
        if (px < 0 || px >= win->surface_w) continue;

        int src_x_fp = (cx * (10 << 8)) / scale - (1 << 8);
        if (src_x_fp < -(1 << 8)) src_x_fp = -(1 << 8);
        if (src_x_fp > (8 << 8)) src_x_fp = (8 << 8);
        int sx = src_x_fp >> 8;
        int fx = src_x_fp & 0xFF;

        uint8_t a00 = font_get_aa_pixel((unsigned char)c, sx,     sy);
        uint8_t a10 = font_get_aa_pixel((unsigned char)c, sx + 1, sy);
        uint8_t a01 = font_get_aa_pixel((unsigned char)c, sx,     sy + 1);
        uint8_t a11 = font_get_aa_pixel((unsigned char)c, sx + 1, sy + 1);

        int top    = a00 + ((a10 - a00) * fx >> 8);
        int bottom = a01 + ((a11 - a01) * fx >> 8);
        int alpha  = top  + ((bottom - top) * fy >> 8);

        if (alpha <= 4) continue;
        if (alpha > 255) alpha = 255;

        winmgr_put_pixel_aa(win, px, py, c_rgb, (uint8_t)alpha);
      }
    }
  }
}

int winmgr_get_mono_cell_width(void) {
  extern int ui_get_font_scale(void);
  int scale = ui_get_font_scale();
  int default_font = ttf_get_default_font();
  if (default_font >= 0) {
    extern int ttf_get_mono_cell_width(int font_slot, float font_size);
    return ttf_get_mono_cell_width(default_font, (float)scale);
  }
  return (scale >= 10) ? ((scale * 8 + 8) / 16) : 8;
}

int winmgr_measure_text_mono(const char *text) {
  if (!text) return 0;
  extern int ui_get_font_scale(void);
  int scale = ui_get_font_scale();
  int default_font = ttf_get_default_font();
  if (default_font >= 0) {
    extern int ttf_text_width_mono(const char *text, float font_size);
    return ttf_text_width_mono(text, (float)scale);
  }
  int cell_w = (scale >= 10) ? ((scale * 8 + 8) / 16) : 8;
  int count = 0;
  while (*text) {
    if (*text == '\t') count += 4;
    else count++;
    text++;
  }
  return count * cell_w;
}

// 16bpp Text Drawing - Render to Surface
void winmgr_draw_text(window_t *win, int x, int y, const char *text,
                      uint32_t color) {
  if (!win || !text)
    return;

  extern int ui_get_font_scale(void);
  int scale = ui_get_font_scale();
  int default_font = ttf_get_default_font();
  if (default_font >= 0) {
      extern void ttf_draw_text_size_style(void *win_ptr, int font_slot, float font_size, int x, int y, const char *text, uint32_t color, int bold);
      ttf_draw_text_size_style((void*)win, default_font, (float)scale, x, y, text, color, global_config.font_style);
      
      extern int ttf_measure_text(const char *text, int font_size);
      extern int ttf_font_height(int font_slot);
      int w = ttf_measure_text(text, scale); 
      int h = ttf_font_height(default_font);
      if (h <= 0) h = scale;
      winmgr_invalidate_rect(win, x, y, w, h);
      return;
  }

  int start_x = x;
  int safety = 0;
  extern int font_get_width_16(unsigned char c);
  while (*text && safety < 1024) {
    unsigned char c = (unsigned char)*text++;
    if (c == ' ') {
      int space_w = (scale >= 10) ? ((7 * scale + 8) / 16) : ((scale * 3) / 4);
      if (space_w < 4) space_w = 4;
      x += space_w;
    } else {
      winmgr_draw_char_scaled(win, x, y, c, color, scale);
      int cw = (scale >= 10) ? ((font_get_width_16(c) * scale + 8) / 16) : scale;
      if (cw < 1) cw = 1;
      x += cw + 1; // +1px inter-character tracking for clean separation
    }
    safety++;
  }

  winmgr_invalidate_rect(win, start_x, y, (x - start_x), scale);
}

void winmgr_draw_text_mono(window_t *win, int x, int y, const char *text,
                           uint32_t color) {
  if (!win || !text)
    return;
  extern int ui_get_font_scale(void);
  int scale = ui_get_font_scale();
  int default_font = ttf_get_default_font();
  if (default_font >= 0) {
    extern void ttf_draw_text_mono_size_style(void *win, int font_slot, float font_size, int x, int y,
                                              const char *text, uint32_t color, int bold);
    extern int ttf_text_width_mono(const char *text, float font_size);
    extern int ttf_font_height(int font_slot);
    ttf_draw_text_mono_size_style((void*)win, default_font, (float)scale, x, y, text, color, global_config.font_style);
    int w = ttf_text_width_mono(text, (float)scale);
    int h = ttf_font_height(default_font);
    if (h <= 0) h = scale;
    winmgr_invalidate_rect(win, x, y, w, h);
    return;
  }
  int cell_w = (scale >= 10) ? ((scale * 8 + 8) / 16) : 8;
  int cur_x = x;
  while (*text) {
    if (*text == '\n') break;
    if (*text == '\t') { cur_x += cell_w * 4; text++; continue; }
    if (*text == ' ') { cur_x += cell_w; text++; continue; }
    winmgr_draw_char_scaled(win, cur_x, y, *text, color, scale);
    cur_x += cell_w;
    text++;
  }
  winmgr_invalidate_rect(win, x, y, cur_x - x, scale);
}

// Crisp monospace character drawing routing through true font system
void winmgr_draw_char_mono(window_t *win, int x, int y, unsigned char c, uint32_t color) {
  if (!win || !win->surface)
    return;
  char str[2] = { (char)c, 0 };
  winmgr_draw_text_mono(win, x, y, str, color);
}

int winmgr_measure_text(const char *text) {
  if (!text) return 0;
  extern int ui_get_font_scale(void);
  int scale = ui_get_font_scale();
  int default_font = ttf_get_default_font();
  if (default_font >= 0) {
      return ttf_measure_text(text, scale);
  }
  
  extern int font_get_width_16(unsigned char c);
  int w = 0;
  while (*text) {
    unsigned char c = (unsigned char)*text++;
    if (c == ' ') {
      int space_w = (scale >= 10) ? ((7 * scale + 8) / 16) : ((scale * 3) / 4);
      if (space_w < 4) space_w = 4;
      w += space_w;
    } else {
      int cw = (scale >= 10) ? ((font_get_width_16(c) * scale + 8) / 16) : scale;
      if (cw < 1) cw = 1;
      w += cw + 1;
    }
  }
  return w;
}

void winmgr_draw_button(window_t *win, int x, int y, int w, int h,
                        const char *label) {
  // Button Body
  winmgr_fill_rect(win, x, y, w, h, 0xFFCE79CE); // Grayish
  // Button Border (High/Low for 3D effect)
  winmgr_fill_rect(win, x, y, w, 1, 0xFFFFFFFF);         // Top
  winmgr_fill_rect(win, x, y, 1, h, 0xFFFFFFFF);         // Left
  winmgr_fill_rect(win, x, y + h - 1, w, 1, 0xFF424242); // Bottom
  winmgr_fill_rect(win, x + w - 1, y, 1, h, 0xFF424242); // Right

  // Label
  int txt_w = winmgr_measure_text(label);
  int txt_x = x + (w - txt_w) / 2;
  int txt_y = y + (h - 14) / 2; // Assuming ~14px height for default text
  winmgr_draw_text(win, txt_x, txt_y, label, 0x0000); // Black
}

void winmgr_draw_circle_solid(window_t *win, int cx, int cy, int radius, uint32_t color) {
  if (!win || !win->surface || radius <= 0) return;
  gfx_fill_circle_aa(win->surface, win->surface_w, win->surface_h, win->surface_w, cx, cy, radius, color);
  winmgr_invalidate_rect(win, cx - radius - 1, cy - radius - 1, 2 * radius + 3, 2 * radius + 3);
}

void winmgr_draw_circle_aa(window_t *win, int cx, int cy, int radius, uint32_t color) {
  if (!win || !win->surface || radius <= 0) return;
  gfx_draw_circle_aa(win->surface, win->surface_w, win->surface_h, win->surface_w, cx, cy, radius, color);
  winmgr_invalidate_rect(win, cx - radius - 2, cy - radius - 2, 2 * radius + 5, 2 * radius + 5);
}

void winmgr_fill_rounded_rect(window_t *win, int x, int y, int w, int h, int radius, uint32_t color) {
  if (!win || !win->surface || w <= 0 || h <= 0) return;
  int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && !win->in_frame_render) ? 32 : 0;
  if (y < min_y) {
    h -= (min_y - y);
    y = min_y;
  }
  if (w <= 0 || h <= 0) return;
  gfx_fill_rounded_rect(win->surface, win->surface_w, win->surface_h, win->surface_w, x, y, w, h, radius, color);
  winmgr_invalidate_rect(win, x, y, w, h);
}

void winmgr_draw_rounded_rect(window_t *win, int x, int y, int w, int h, int radius, uint32_t color) {
  if (!win || !win->surface || w <= 0 || h <= 0) return;
  int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && !win->in_frame_render) ? 32 : 0;
  if (y < min_y) {
    h -= (min_y - y);
    y = min_y;
  }
  if (w <= 0 || h <= 0) return;
  gfx_draw_rounded_rect(win->surface, win->surface_w, win->surface_h, win->surface_w, x, y, w, h, radius, color);
  winmgr_invalidate_rect(win, x, y, w, h);
}

void winmgr_fill_polygon(window_t *win, const gfx_point_t *points, int count, uint32_t color) {
  if (!win || !win->surface || !points || count < 3) return;
  gfx_fill_polygon(win->surface, win->surface_w, win->surface_h, win->surface_w, points, count, color);
  int min_x = points[0].x, max_x = points[0].x;
  int min_y = points[0].y, max_y = points[0].y;
  for (int i = 1; i < count; i++) {
    if (points[i].x < min_x) min_x = points[i].x;
    if (points[i].x > max_x) max_x = points[i].x;
    if (points[i].y < min_y) min_y = points[i].y;
    if (points[i].y > max_y) max_y = points[i].y;
  }
  winmgr_invalidate_rect(win, min_x, min_y, max_x - min_x + 1, max_y - min_y + 1);
}

void winmgr_draw_circle_filled_alpha(window_t *win, int cx, int cy, int radius, uint32_t color, uint8_t alpha) {
  if (!win || !win->surface || radius <= 0) return;
  uint32_t col = (color & 0x00FFFFFF) | ((uint32_t)alpha << 24);
  gfx_fill_circle_aa(win->surface, win->surface_w, win->surface_h, win->surface_w, cx, cy, radius, col);
  winmgr_invalidate_rect(win, cx - radius - 1, cy - radius - 1, 2 * radius + 3, 2 * radius + 3);
}

void winmgr_render_titlebar(window_t *win) {
  if (!win || !win->surface || (win->flags & WINDOW_FLAG_NO_TITLEBAR))
    return;

  win->in_frame_render = 1;

  const theme_t *theme = theme_get();
  uint32_t glass_edge = theme->border;
  int radius = 14;

  // Title bar colors (Forced Dark for Terminal, Glass for Transparent)
  uint32_t title_col;
  if (win->app_type == 0) {
    title_col = (win == active_window) ? 0xFF181825 : 0xFF313244;
  } else if (win->flags & WINDOW_FLAG_TRANSPARENT) {
    title_col = (win == active_window) ? 0x4812121A : 0x30101018;
  } else {
    title_col = (win == active_window) ? theme->titlebar : theme->titlebar_inactive;
  }
  winmgr_fill_rect(win, 0, 0, win->width, 32, title_col);

  // Top and upper side borders (subtle, no harsh accent highlight on corners)
  uint32_t border_col = glass_edge;
  if (win->flags & WINDOW_FLAG_TRANSPARENT) {
    border_col = 0x18FFFFFF;
  }
  winmgr_draw_line(win, radius + 2, 0, win->width - 1 - radius - 2, 0, border_col); // Top
  winmgr_draw_line(win, 0, radius + 2, 0, 31, border_col); // Left titlebar
  winmgr_draw_line(win, win->width - 1, radius + 2, win->width - 1, 31, border_col); // Right titlebar

  // === Window Buttons (macOS Traffic Light Style on Left) ===
  int btn_y = 10; // Centered in 32px title bar
  int btn_sz = 12;
  int btn_spacing = 8;
  int start_x = 12;

  // Red (Close)
  uint32_t close_col = (win->hover_btn == 3) ? 0xFFFF6666 : 0xFFFF5F57;
  winmgr_draw_circle_solid(win, start_x + btn_sz/2, btn_y + btn_sz/2, btn_sz/2, close_col);
  if (win->hover_btn == 3) {
      // Subtle 'x' when hovered
      winmgr_draw_text(win, start_x + 3, btn_y + 1, "x", 0x80000000);
  }

  // Yellow (Minimize)
  uint32_t min_col = (win->hover_btn == 1) ? 0xFFFFFF00 : 0xFFFEBC2E;
  winmgr_draw_circle_solid(win, start_x + btn_sz + btn_spacing + btn_sz/2, btn_y + btn_sz/2, btn_sz/2, min_col);
  if (win->hover_btn == 1) {
      // Subtle '-' when hovered
      winmgr_draw_text(win, start_x + btn_sz + btn_spacing + 3, btn_y + 1, "-", 0x80000000);
  }

  // Green (Maximize)
  uint32_t max_col;
  if (win->flags & WINDOW_FLAG_FIXED_SIZE) {
    max_col = (theme_get_mode() == THEME_DARK) ? 0xFF3E424B : 0xFFCCCCCC; // Disabled for fixed-size
  } else {
    max_col = (win->hover_btn == 2) ? 0xFF00FF00 : 0xFF28C840;
  }
  winmgr_draw_circle_solid(win, start_x + (btn_sz + btn_spacing)*2 + btn_sz/2, btn_y + btn_sz/2, btn_sz/2, max_col);
  if (win->hover_btn == 2 && !(win->flags & WINDOW_FLAG_FIXED_SIZE)) {
      // Subtle '+' when hovered
      winmgr_draw_text(win, start_x + (btn_sz + btn_spacing)*2 + 3, btn_y + 1, "+", 0x80000000);
  }

  // === Title Text (with shadow, centered) ===
  int title_w = winmgr_measure_text(win->title);
  int title_x = (win->width - title_w) / 2;
  if (title_x < 75) title_x = 75; // Don't overlap traffic lights

  winmgr_draw_text(win, title_x + 1, 9, win->title, 0x80101010); // Subtle dark shadow
  uint32_t title_text_col = (win->app_type == 0) ? 0xFFFFFFFF : theme->titlebar_text;
  winmgr_draw_text(win, title_x, 8, win->title, title_text_col); // Theme or Fixed text color

  // In tiling mode, draw a subtle badge on the right of title bar (only for tileable windows)
  if (winmgr_get_layout() != LAYOUT_FLOATING && !(win->flags & WINDOW_FLAG_FIXED_SIZE) && (win->title && strcmp(win->title, "Calculator") != 0)) {
    const char *badge = win->is_floating ? "[Float]" : "[Tile]";
    uint32_t b_col = win->is_floating ? 0xFFE5A50A : 0xFF7AA2F7;
    int bw = winmgr_measure_text(badge);
    if (win->width > bw + 80) {
      winmgr_draw_text(win, win->width - bw - 14, 10, badge, b_col);
    }
  }

  // Corner mask for top corners
  for (int y = 0; y < radius; y++) {
    for (int x = 0; x < radius; x++) {
      uint8_t mask = get_corner_alpha_int(x, y, radius);
      int tx = x, ty = y;
      int trx = win->width - 1 - x, try_ = y;
      if (tx < win->surface_w && ty < win->surface_h)
        win->surface[ty * win->surface_w + tx] =
            (mask << 24) |
            (win->surface[ty * win->surface_w + tx] & 0x00FFFFFF);
      if (trx >= 0 && trx < win->surface_w && try_ >= 0 && try_ < win->surface_h)
        win->surface[try_ * win->surface_w + trx] =
            (mask << 24) |
            (win->surface[try_ * win->surface_w + trx] & 0x00FFFFFF);
    }
  }

  win->in_frame_render = 0;
}

void winmgr_render_window(window_t *win) {
  if (!win || win->id == 0 || win->fading_mode == 2 ||
      (!win->surface && !win->committed_surface)) {
    return;
  }

  if (win->app_type == 99) {
    // External / IPC Framebuffer surface (Cairo / Pixman / WebKit)
    if (win->surface && win->surface != win->committed_surface) {
      winmgr_render_titlebar(win);
      apply_corner_mask(win, 14);
      winmgr_commit_surface(win);
    }
    spinlock_irq_acquire(&win->commit_lock);
    win->needs_redraw = 0;
    win->sub_dirty_active = 0;
    spinlock_irq_release(&win->commit_lock);
    return;
  }

  // Partial Redraw Logic (in-place on committed surface when no full redraw pending)
  if (win->sub_dirty_active && !win->needs_redraw) {
    spinlock_irq_acquire(&win->commit_lock);
    if (win->committed_surface && win->surface != win->committed_surface) {
      win->surface = win->committed_surface;
      win->surface_w = win->committed_w;
      win->surface_h = win->committed_h;
    }
    spinlock_irq_release(&win->commit_lock);
    if (!win->surface || win->surface_w <= 0 || win->surface_h <= 0) return;

    win->in_frame_render = 0;
    if (win->opacity < 255) {
      winmgr_fill_rect(win, win->sub_dirty.x, win->sub_dirty.y,
                       win->sub_dirty.w, win->sub_dirty.h, 0);
    }

    if (win->draw) {
      if (crash_guard_begin(win, win->owner_pid, "draw")) {
        crash_guard_end();
        return; // window torn down by crash recovery
      } else {
        win->draw(win);
        crash_guard_end();
      }
    } else {
      print_serial("WINMGR: draw cb NULL (partial)\n");
    }

    if (!(win->flags & WINDOW_FLAG_NO_TITLEBAR)) {
      winmgr_render_titlebar(win);
    }
    apply_corner_mask(win, 14);

    spinlock_irq_acquire(&win->commit_lock);
    win->sub_dirty_active = 0;
    win->commit_seq++;
    spinlock_irq_release(&win->commit_lock);
    return;
  }

  spinlock_irq_acquire(&win->commit_lock);
  win->needs_redraw = 0;
  win->sub_dirty_active = 0;
  spinlock_irq_release(&win->commit_lock);

  // Stage into isolated back/staging surface while committed_surface remains
  // intact for concurrent compositor/GPU scanout until winmgr_commit_surface().
  int staged_ok = winmgr_prepare_staging_surface(win, win->width, win->height);
  if (!staged_ok && (!win->surface || win->surface_w <= 0 || win->surface_h <= 0)) {
    return;
  }

  // Full Redraw Logic
  if (win->flags & WINDOW_FLAG_NO_TITLEBAR) {
    // Frameless: Fill base and call app draw immediately
    win->in_frame_render = 1;
    winmgr_fill_rect(win, 0, 0, win->width, win->height, win->bg_color);
    win->in_frame_render = 0;
    if (win->draw) {
      if (crash_guard_begin(win, win->owner_pid, "draw")) {
        crash_guard_end();
        winmgr_abort_staged_draw(win);
        return; // window torn down by crash recovery
      } else {
        win->draw(win);
        crash_guard_end();
      }
    }
    apply_corner_mask(win, 14);
    winmgr_commit_surface(win);
    return;
  }

  // === Opaque Window Frame (Perfect Rounded 14px) ===
  const theme_t *theme = theme_get();
  uint32_t glass_edge = theme->border;
  int radius = 14;

  win->in_frame_render = 1;
  if (!(win->flags & WINDOW_FLAG_TRANSPARENT)) {
    // 1. Fill base frame (background beneath content area)
    winmgr_fill_rect(win, 0, 0, win->width, win->height, theme->bg);

    // === Content Area (Fully Opaque) ===
    if (win->app_type == 0) {
      // Terminal ALWAYS black regardless of theme
      winmgr_fill_rect(win, 2, 32, win->width - 4, win->height - 34, 0xFF000000);
    } else if (win->app_type == 2) {
      // Editor uses theme input_bg (staying dark for now or following theme)
      winmgr_fill_rect(win, 2, 32, win->width - 4, win->height - 34, theme->input_bg);
    } else {
      // Solid base from theme
      winmgr_fill_rect(win, 2, 32, win->width - 4, win->height - 34, theme->bg);
    }
  } else {
    // For transparent / blurred windows, clear surface to 0 so translucent app colors blend
    extern void simd_fill_32(uint32_t *dest, uint32_t value, size_t count);
    simd_fill_32(win->surface, 0, win->surface_w * win->surface_h);
  }

  // === App Draw Callback (strictly clipped to y >= 32) ===
  win->in_frame_render = 0;
  if (win->draw) {
    if (crash_guard_begin(win, win->owner_pid, "draw")) {
      crash_guard_end();
      winmgr_abort_staged_draw(win);
      return; // window torn down by crash recovery
    } else {
      win->draw(win);
      crash_guard_end();
    }
  } else {
    print_serial("WINMGR: draw cb NULL (full) - window will be blank!\n");
  }

  // === Window Frame Overlay (drawn AFTER app to always be on top) ===
  win->in_frame_render = 1;
  uint32_t border_col = glass_edge;
  if (win->flags & WINDOW_FLAG_TRANSPARENT) {
    border_col = 0x18FFFFFF;
  }
  winmgr_draw_line(win, radius + 2, win->height - 1,
                   win->width - 1 - radius - 2, win->height - 1,
                   border_col); // Bottom
  winmgr_draw_line(win, 0, 32, 0, win->height - 1 - radius - 2,
                   border_col); // Left body
  winmgr_draw_line(win, win->width - 1, 32, win->width - 1,
                   win->height - 1 - radius - 2, border_col); // Right body

  // Render titlebar overlay on top
  winmgr_render_titlebar(win);

  // Text Buffer Draw
  if (win->text_buffer[0] != 0 || win->cursor_pos >= 0) {
    int cx = 6;
    int cy = 34;
    char *ptr = win->text_buffer;
    while (*ptr) {
      char c = *ptr++;
      char s[2] = {c, 0};
      if (c == '\n') {
        cx = 6;
        cy += 10;
      } else {
        uint32_t txt_col =
            (win->bg_color == 0xFF000000) ? 0xFF00FF00 : 0xFF000000;
        winmgr_draw_text(win, cx, cy, s, txt_col);
        cx += 10;
        if (cx > win->width - 16) {
          cx = 6;
          cy += 10;
        }
      }
    }
  }

  // === Perfectionist SDF Corner Masking (4x4 Supersampled) ===
  apply_corner_mask(win, 14);

  win->in_frame_render = 0;
  winmgr_commit_surface(win);
}

void winmgr_set_blur(window_t *win, int enabled, uint8_t strength) {
  if (!win)
    return;
  win->blur_enabled = enabled ? 1 : 0;
  if (strength > 16)
    strength = 16;
  win->blur_strength = strength;
  win->needs_redraw = 1;
}

void winmgr_init_mesh(window_t *win) {
  if (!win)
    return;
  float base_x = (win->width > 0) ? (float)win->x : 0.0f;
  float base_w = (win->width > 0) ? (float)win->width : 100.0f;
  for (int i = 0; i < 64; i++) {
    win->mesh_lx[i] = base_x;
    win->mesh_rx[i] = base_x + base_w;
    win->mesh_ty[i] = (float)i / 63.0f;
  }
}

// Pre-calculate 64-slice mesh for Genie effect warping
static float genie_bezier(float t, float p1, float p2) {
  float u = 1.0f - t;
  return 3.0f * u * u * t * p1 + 3.0f * u * t * t * p2 + t * t * t;
}

void winmgr_update_genie_mesh(window_t *win) {
  if (!win->is_animating)
    return;

  int cur_w = (int)win->anim_w.current_val;
  int cur_h = (int)win->anim_h.current_val;

  // progress 0=full window, 1=icon
  float progress = 0.0f;
  if (win->width > 0)
    progress = 1.0f - (float)(cur_w) / (float)win->width;
  if (progress < 0) progress = 0;
  if (progress > 1) progress = 1;

  float wp = progress * progress * (3.0f - 2.0f * progress);

  // Vertical scaling bounds for compression logic
  float R = (float)cur_h / (float)win->height;
  float optimal_p = R / 3.0f;
  if (optimal_p > 0.8f) optimal_p = 0.8f;
  float p1_sy, p2_sy;
  if (!win->pinch_top) {
      p1_sy = optimal_p; p2_sy = 0.05f;
  } else {
      p1_sy = 0.95f; p2_sy = 1.0f - optimal_p;
  }

  int tx = (win->launch_x >= 0) ? win->launch_x : win->taskbar_x;
  float rel_x = 0.5f;
  if (tx >= 0 && win->width > 0) {
    rel_x = (float)(tx - win->x) / (float)win->width;
    if (rel_x < 0.0f) rel_x = 0.0f;
    if (rel_x > 1.0f) rel_x = 1.0f;
  }

  float bend_limit = (float)win->width * 0.6f;

  for (int i = 0; i < 64; i++) {
    float ty_raw = (float)i / 63.0f;
    
    // Calculate Textured Y (curved)
    win->mesh_ty[i] = genie_bezier(ty_raw, p1_sy, p2_sy);

    float ty_funnel = win->pinch_top ? (1.0f - ty_raw) : ty_raw;

    // S-curve Sigmoid approximation (Double-smoothstep)
    float ss = ty_funnel * ty_funnel * (3.0f - 2.0f * ty_funnel);
    float ty_s = ss * ss * (3.0f - 2.0f * ss);

    float eval_t = ty_s + (wp * 2.0f) - 1.0f;
    if (eval_t < 0.0f) eval_t = 0.0f;
    if (eval_t > 1.0f) eval_t = 1.0f;

    float target_w_ratio = 32.0f / (float)win->width;
    if (target_w_ratio < 0.01f)
      target_w_ratio = 0.01f;

    // S-curve width scaling
    float st_w = eval_t * eval_t * (3.0f - 2.0f * eval_t);
    st_w = st_w * st_w * (3.0f - 2.0f * st_w);

    float row_scale = 1.0f + st_w * (target_w_ratio - 1.0f);
    int rw = (int)((float)win->width * row_scale);
    if (rw < 2) rw = 2;

    float base_rx = (float)win->x + (float)(win->width - rw) * rel_x;
    float bend_target = (tx - 16.0f) - ((float)win->x + (float)(win->width - 32) * rel_x);

    float st_b = eval_t * eval_t * (3.0f - 2.0f * eval_t);
    st_b = st_b * st_b * (3.0f - 2.0f * st_b);

    float bend_factor = st_b * bend_target;
    if (bend_factor > bend_limit) bend_factor = bend_limit;
    if (bend_factor < -bend_limit) bend_factor = -bend_limit;

    win->mesh_lx[i] = base_rx + bend_factor;
    win->mesh_rx[i] = win->mesh_lx[i] + (float)rw;
  }
}

void winmgr_invalidate_genie_bounds(window_t *win) {
  if (win->anim_mode != 1 && win->anim_mode != 2) return;
  winmgr_update_genie_mesh(win);
  int cur_w = (int)win->anim_w.current_val;
  float progress = 0.0f;
  if (win->width > 0)
    progress = 1.0f - (float)(cur_w) / (float)win->width;
  if (progress < 0) progress = 0;
  if (progress > 1) progress = 1;
  float p2 = progress * progress;
  float p5 = p2 * p2 * progress;
  float inv_p = 1.0f - progress;
  float inv_p2 = inv_p * inv_p;
  float inv_p5 = inv_p2 * inv_p2 * inv_p;
  float prog_top, prog_bot;
  if (win->pinch_top) {
      prog_top = 1.0f - inv_p5;
      prog_bot = p5;
  } else {
      prog_top = p5;
      prog_bot = 1.0f - inv_p5;
  }
  extern int screen_height;
  int ty_target = (win->launch_y >= 0) ? win->launch_y : win->taskbar_y;
  if (ty_target < 0) ty_target = screen_height;
  int tx_target = (win->launch_x >= 0) ? win->launch_x : win->taskbar_x;
  int start_y = win->y;
  int start_bottom = win->y + win->height;
  int target_y = ty_target - 16;
  int target_bottom = ty_target + 16;
  int cur_y = start_y + (int)((target_y - start_y) * prog_top);
  int cur_bottom = start_bottom + (int)((target_bottom - start_bottom) * prog_bot);
  int cur_h = cur_bottom - cur_y;
  int cur_x_left = (int)win->mesh_lx[0];
  int cur_x_right = (int)win->mesh_rx[0];
  for(int m=1; m<64; m++) {
      if (win->mesh_lx[m] < cur_x_left) cur_x_left = (int)win->mesh_lx[m];
      if (win->mesh_rx[m] > cur_x_right) cur_x_right = (int)win->mesh_rx[m];
  }
  extern void compositor_invalidate_rect(int x, int y, int w, int h);
  // Invalidate the ENTIRE warp region: the 63 strips span vertically from the
  // stretched cur_y..cur_bottom and horizontally across the widest mesh row
  // (which is where the funnel bends outward). Covering the full vertical
  // extent ensures no stale/blank strip is left between partial frames.
  compositor_invalidate_rect(cur_x_left - 8, cur_y - 8, (cur_x_right - cur_x_left) + 16, cur_h + 16);
  compositor_invalidate_rect(tx_target - 24, ty_target - 24, 48, 48);
}

void winmgr_tick_animations(float dt) {
  extern int ui_dirty;
  extern int disable_animations;
  int any_active = 0;

  if (disable_animations) {
    for (int i = 0; i < window_count; i++) {
      window_t *win = &windows[i];
      if (win->id == 0)
        continue;

      if (win->is_animating) {
        win->is_animating = 0;
        if (win->anim_mode == 2) {
          win->is_minimized = 1;
        } else {
          win->is_minimized = 0;
          win->x = (int)win->anim_x.end_val;
          win->y = (int)win->anim_y.end_val;
          win->width = (int)win->anim_w.end_val;
          win->height = (int)win->anim_h.end_val;
          winmgr_resize_surface(win, win->width, win->height);
          win->needs_redraw = 1;
        }
        win->anim_x.active = win->anim_y.active = win->anim_w.active =
            win->anim_h.active = 0;
        win->anim_x.current_val = win->anim_x.end_val;
        win->anim_y.current_val = win->anim_y.end_val;
        win->anim_w.current_val = win->anim_w.end_val;
        win->anim_h.current_val = win->anim_h.end_val;
      }

      if (win->fading_mode != 0) {
        if (win->fading_mode == 2) {
          // Immediately destroy
          if (win->on_close) {
            if (crash_guard_begin(win, win->owner_pid, "on_close")) {
              crash_guard_end();
              continue; // window already torn down by crash recovery
            } else {
              win->on_close(win);
              crash_guard_end();
            }
          }
          // Safety-net: free user_data if app forgot to
          if (win->user_data) {
            kfree(win->user_data);
            win->user_data = 0;
          }
          if (win->surface || win->committed_surface || win->staging_surface || win->retired_surface) {
            winmgr_free_window_surfaces(win);
          }
          win->id = 0;
          win->fading_mode = 0;
          win->is_animating = 0;
          win->anim_mode = 0;
          win->draw = 0;
          win->on_mouse = 0;
          win->on_key = 0;
          win->on_scroll = 0;
          win->on_copy = 0;
          win->on_cut = 0;
          win->on_paste = 0;
          win->on_close = 0;
          win->exists = 0;
          // Shrink window_count if trailing slots are empty
          while (window_count > 0 && windows[window_count - 1].id == 0) {
            window_count--;
          }
          if (active_window == win) {
            active_window = NULL;
            for (int k = window_count - 1; k >= 0; k--) {
              if (windows[k].id != 0 && windows[k].fading_mode != 2 &&
                  !windows[k].is_minimized) {
                active_window = &windows[k];
                break;
              }
            }
          }
        } else {
          win->opacity = 255;
          win->fading_mode = 0;
        }
        win->anim_opacity.active = 0;
        win->anim_opacity.current_val = win->anim_opacity.end_val;
      }

      if (win->anim_scale.active) {
        win->scale = win->anim_scale.end_val;
        win->anim_scale.active = 0;
        win->anim_scale.current_val = win->anim_scale.end_val;
      }

      if (win->vel_x != 0 || win->vel_y != 0) {
        // Snap momentum to stop
        win->vel_x = 0;
        win->vel_y = 0;
      }
    }
    ui_dirty = 1;
    return;
  }

  for (int i = 0; i < window_count; i++) {
    int win_idx = window_z_order[i];
    if (win_idx < 0 || win_idx >= MAX_WINDOWS) continue;
    window_t *win = &windows[win_idx];
    if (!win->is_animating && win->fading_mode == 0 && win->vel_x == 0 &&
        win->vel_y == 0 && !win->anim_scale.active)
      continue;

    any_active = 1;


    // --- Opacity Animation ---
    if (win->fading_mode != 0) {
      uint8_t prev_op = win->opacity;
      anim_tick(&win->anim_opacity, dt);
      float op_val = win->anim_opacity.current_val;
      if (op_val < 0.0f) op_val = 0.0f;
      if (op_val > 255.0f) op_val = 255.0f;
      if (win->fading_mode == 2 && (uint8_t)op_val > prev_op) {
        op_val = (float)prev_op; // Never flash opacity back upward while closing
      }
      win->opacity = (uint8_t)op_val;
      if (!win->is_animating) {
        compositor_invalidate_window(win);
      }

      if (!win->anim_opacity.active) {
        if (win->fading_mode == 2) {
          if (win->is_animating &&
              (win->anim_x.active || win->anim_y.active ||
               win->anim_w.active || win->anim_h.active ||
               win->anim_scale.active)) {
            if (win->scale > 0.40f) {
              float op_f = 255.0f * (win->scale - 0.40f) / 0.60f;
              if (op_f < 0.0f) op_f = 0.0f;
              if (op_f > (float)prev_op) op_f = (float)prev_op;
              win->opacity = (uint8_t)op_f;
            } else {
              // Keep is_animating=1 for this tick so the spatial block below
              // invalidates the full (old U final) union before tearing down.
              win->opacity = 0;
              win->anim_x.active = win->anim_y.active = win->anim_w.active =
                  win->anim_h.active = win->anim_scale.active = 0;
            }
          } else {
          // Fade Out Complete -> Destroy Window
          if (win->on_close) {
            if (crash_guard_begin(win, win->owner_pid, "on_close")) {
              crash_guard_end();
              continue; // window already torn down by crash recovery
            } else {
              win->on_close(win);
              crash_guard_end();
            }
          }

          // Safety-net: free user_data if app forgot to
          if (win->user_data) {
            kfree(win->user_data);
            win->user_data = 0;
          }

          // FREE the surface memory (this was the memory leak!)
          if (win->surface || win->committed_surface || win->staging_surface || win->retired_surface) {
            winmgr_free_window_surfaces(win);
          }

          // Remove from Z-order
          int z_idx_to_remove = -1;
          for (int k = 0; k < window_count; k++) {
            if (window_z_order[k] == win_idx) {
              z_idx_to_remove = k;
              break;
            }
          }
          if (z_idx_to_remove >= 0) {
            for (int k = z_idx_to_remove; k < window_count - 1; k++) {
              window_z_order[k] = window_z_order[k + 1];
            }
            window_z_order[window_count - 1] = -1;
            window_count--;
            i--; // Adjust loop index
          }

          // Reap lingering owner task if it hasn't exited already (only for separate apps, PID > 1)
          if (win->owner_pid > 1) {
            extern task_t *get_task_by_pid(int pid);
            extern void task_kill(int pid);
            task_t *owner = get_task_by_pid(win->owner_pid);
            if (owner && owner->state != TASK_ZOMBIE) {
              task_kill(win->owner_pid);
            }
          }

          if (g_mouse_captured_win == win) {
            g_mouse_captured_win = NULL;
          }

          win->id = 0;
          win->fading_mode = 0;
          win->is_animating = 0;
          win->anim_mode = 0;
          win->draw = 0;
          win->on_mouse = 0;
          win->on_key = 0;
          win->on_scroll = 0;
          win->on_copy = 0;
          win->on_cut = 0;
          win->on_paste = 0;
          win->on_close = 0;
          win->exists = 0;

          // If this was the active window, we need to find a new one
          if (active_window == win) {
            active_window = NULL;
            for (int k = window_count - 1; k >= 0; k--) {
              int cand_idx = window_z_order[k];
              if (cand_idx < 0 || cand_idx >= MAX_WINDOWS) continue;
              window_t *cand = &windows[cand_idx];
              if (cand->id != 0 && cand->fading_mode != 2 && !cand->is_minimized) {
                active_window = cand;
                break;
              }
            }
          }

          // Invalidate window area for cleanup
          compositor_invalidate_rect(win->x - 8, win->y - 8, win->width + 16, win->height + 16);
          taskbar_invalidate();
          extern void startmenu_invalidate_glass(void);
          extern void sysmenu_invalidate_glass(void);
          startmenu_invalidate_glass();
          sysmenu_invalidate_glass();

          ui_dirty = 1;
          continue; // Stop processing this window
          }
        } else {
          // Fade In Complete
          win->fading_mode = 0;
          win->opacity = 255;
          win->anim_opacity.active = 0;
        }
      }
    }

    // --- Scale Animation ---
    if (win->anim_scale.active) {
      float prev_scale = win->scale;
      anim_tick(&win->anim_scale, dt);
      win->scale = win->anim_scale.current_val;
      if (win->scale < 0.05f) win->scale = 0.05f;
      if (!win->anim_scale.active) {
        win->scale = 1.0f;
      }
      if (!win->is_animating) {
        float max_s = (prev_scale > win->scale) ? prev_scale : win->scale;
        if (max_s < 1.0f) max_s = 1.0f;
        int max_w = (int)(win->width * max_s) + 32;
        int max_h = (int)(win->height * max_s) + 32;
        int cx = win->x + win->width / 2;
        int cy = win->y + win->height / 2;
        compositor_invalidate_rect(cx - max_w / 2, cy - max_h / 2, max_w, max_h);
      }
    }

    // --- Momentum Physics ---
    if (!win->is_dragging && (win->vel_x != 0 || win->vel_y != 0)) {
      // Invalidate Old
      compositor_invalidate_window(win);

      // Integrate
      win->x += (int)win->vel_x;
      win->y += (int)win->vel_y;
      if (win->blur_enabled) {
        win->needs_redraw = 1;
      }

      // Friction (0.95 for smooth, long slides)
      win->vel_x *= 0.95f;
      win->vel_y *= 0.95f;

      // Threshold (stop when slow enough)
      if (win->vel_x > -0.3f && win->vel_x < 0.3f)
        win->vel_x = 0;
      if (win->vel_y > -0.3f && win->vel_y < 0.3f)
        win->vel_y = 0;

      // Wall Bounce
      extern int screen_width, screen_height;
      int max_x = screen_width - win->width;
      int max_y = screen_height - win->height;

      if (win->x < 0) {
        win->x = 0;
        win->vel_x *= -0.5f;
      }
      if (win->y < 0) {
        win->y = 0;
        win->vel_y *= -0.5f;
      }
      if (win->x > max_x) {
        win->x = max_x;
        win->vel_x *= -0.5f;
      }
      if (win->y > max_y) {
        win->y = max_y;
        win->vel_y *= -0.5f;
      }

      // Invalidate New
      compositor_invalidate_window(win);

      // Stop if settled
      if (win->vel_x == 0 && win->vel_y == 0) {
        // Momentum settled - no need to keep animating for this
      }
    }

    // --- Spatial Animation (Move/Resize) ---
    // Tick spatial properties if the window is marked as animating.
    // The completion block below will clear win->is_animating when all properties finish.
    if (win->is_animating) {
      // Capture OLD position before ticking
      int old_x = (int)win->anim_x.current_val;
      int old_y = (int)win->anim_y.current_val;
      int old_w = (int)win->anim_w.current_val;
      int old_h = (int)win->anim_h.current_val;

      if (win->anim_mode == 1 || win->anim_mode == 2) {
        winmgr_invalidate_genie_bounds(win);
      }

      // Tick individual property animations
      anim_tick(&win->anim_x, dt);
      anim_tick(&win->anim_y, dt);
      anim_tick(&win->anim_w, dt);
      anim_tick(&win->anim_h, dt);

      int new_x = (int)win->anim_x.current_val;
      int new_y = (int)win->anim_y.current_val;
      int new_w = (int)win->anim_w.current_val;
      int new_h = (int)win->anim_h.current_val;

      // Invalidate single atomic bounding box union of old and new frame bounds
      if (win->anim_mode == 1 || win->anim_mode == 2) {
        winmgr_invalidate_genie_bounds(win);
      } else {
        rect_t old_r = {old_x, old_y, old_w, old_h};
        rect_t new_r = {new_x, new_y, new_w, new_h};
        compositor_invalidate_union_rect(old_r, new_r, 8);
      }

      // Watchdog: If spatial animations take too long (e.g. 120 frames), force complete.
      // This prevents the "Big Black Box" warp mode from getting stuck forever.
      win->watchdog++;
      int force_complete = (win->watchdog > 120);

      // Snap to crisp resting state if visually settled (within 2.0px) and at least 8 frames elapsed
      float snap_dx = win->anim_x.current_val - win->anim_x.end_val;
      float snap_dy = win->anim_y.current_val - win->anim_y.end_val;
      float snap_dw = win->anim_w.current_val - win->anim_w.end_val;
      float snap_dh = win->anim_h.current_val - win->anim_h.end_val;
      float snap_ds = win->anim_scale.current_val - win->anim_scale.end_val;
      if (win->watchdog >= 8 &&
          (snap_dx < 0 ? -snap_dx : snap_dx) < 2.0f &&
          (snap_dy < 0 ? -snap_dy : snap_dy) < 2.0f &&
          (snap_dw < 0 ? -snap_dw : snap_dw) < 2.0f &&
          (snap_dh < 0 ? -snap_dh : snap_dh) < 2.0f &&
          (snap_ds < 0 ? -snap_ds : snap_ds) < 0.02f) {
        force_complete = 1;
      }

      if ((!win->anim_x.active && !win->anim_y.active && !win->anim_w.active &&
           !win->anim_h.active && !win->anim_scale.active) || force_complete) {
        
        if (win->watchdog > 120) {
          print_serial("WINMGR: Animation watchdog triggered! Forcing completion.\n");
        }

        win->is_animating = 0;
        win->watchdog = 0;
        // CRITICAL: Reset scale and anim_mode to prevent compositor
        // from using scaled blend or stale anim positions after animation ends.
        win->scale = 1.0f;
        win->anim_scale.active = 0;
        win->anim_scale.current_val = win->anim_scale.end_val;

        // If closing (fading_mode == 2): the spatial genie has finished.
        // Now destroy the window. The deferred destruction in the opacity
        // block was waiting for this.
        if (win->fading_mode == 2) {
          win->opacity = 0;
          // Trigger final destruction on next opacity tick iteration
          // by ensuring opacity animation is marked done
          win->anim_opacity.active = 0;
          win->anim_opacity.current_val = 0.0f;
          // The next frame's opacity tick will see fading_mode==2 +
          // !anim_opacity.active + !is_animating and run destruction.
          compositor_invalidate_rect(win->x - 8, win->y - 8, win->width + 16, win->height + 16);
          ui_dirty = 1;
        } else if (win->anim_mode == 2) {
          // Minimize (but not when closing/fading out)
          win->opacity = 255;
          win->is_minimized = 1;
          if (win->surface || win->committed_surface || win->staging_surface || win->retired_surface) {
            winmgr_free_window_surfaces(win);
          }
          taskbar_invalidate();
          extern void startmenu_invalidate_glass(void);
          extern void sysmenu_invalidate_glass(void);
          startmenu_invalidate_glass();
          sysmenu_invalidate_glass();
        } else {
          // Open/Restore
          win->opacity = 255;
          win->fading_mode = 0;
          win->anim_opacity.active = 0;
          win->is_minimized = 0;
          // Snap to final
          win->x = (int)win->anim_x.end_val;
          win->y = (int)win->anim_y.end_val;
          win->width = (int)win->anim_w.end_val;
          win->height = (int)win->anim_h.end_val;

          int end_w = (int)win->anim_w.end_val;
          int end_h = (int)win->anim_h.end_val;
          if (win->surface_w != end_w || win->surface_h != end_h || !win->surface) {
            if (!winmgr_resize_surface(win, end_w, end_h)) {
              print_serial("WINMGR: final anim resize FAILED, reverting to surface size\n");
              win->width = win->surface_w;
              win->height = win->surface_h;
            } else {
              win->width = end_w;
              win->height = end_h;
              win->needs_redraw = 1;
            }
          } else {
            win->width = end_w;
            win->height = end_h;
          }

          // Invalidate atomic union of last animated frame and final bounds
          rect_t prev_r = {old_x, old_y, old_w, old_h};
          rect_t fin_r = {win->x, win->y, win->width, win->height};
          compositor_invalidate_union_rect(prev_r, fin_r, 8);
          ui_dirty = 1;

        }
        win->anim_mode = 0; // Reset mode so compositor uses win->x/y not anim_x/y.current_val
      } else {
        // Ongoing...
      }
    }
    ui_dirty = 1;
  }

  // Tick Start Menu animation
  extern int startmenu_is_animating();
  if (startmenu_is_animating()) {
    extern void startmenu_tick_animation(float dt);
    startmenu_tick_animation(dt);
    ui_dirty = 1;
  }

  // Tick System Menu animation
  extern int sysmenu_is_animating(void);
  if (sysmenu_is_animating()) {
    extern void sysmenu_tick_animation(float dt);
    sysmenu_tick_animation(dt);
    ui_dirty = 1;
  }

  // Tick HUD Menu animation
  extern int hudmenu_is_animating(void);
  if (hudmenu_is_animating()) {
    extern void hudmenu_tick_animation(float dt);
    hudmenu_tick_animation(dt);
    ui_dirty = 1;
  }

  // Tick Action Center animation
  extern int action_center_is_animating(void);
  if (action_center_is_animating()) {
    extern void action_center_tick_animation(float dt);
    action_center_tick_animation(dt);
    ui_dirty = 1;
  }
}

// Draw animation proxy (solid window look) using current anim values
// Draw animation proxy (High Fidelity) using current anim values
void draw_anim_ghost(window_t *win, rect_t clip) {
  int ax = (int)win->anim_x.current_val;
  int ay = (int)win->anim_y.current_val;
  int aw = (int)win->anim_w.current_val;
  int ah = (int)win->anim_h.current_val;

  if (aw < 2)
    aw = 2;
  if (ah < 2)
    ah = 2;

  // Intersect ghost area with clip
  rect_t ghost_r = {ax, ay, aw, ah};
  rect_t overlap;
  extern int rect_intersect(rect_t a, rect_t b, rect_t * out);
  if (!rect_intersect(clip, ghost_r, &overlap))
    return;

  if (win->surface) {
    // print_serial("WINMGR: Ghost drawing scaled surface\n");
    vga_draw_scaled_bitmap(ax, ay, aw, ah, win->surface, win->surface_w,
                           win->surface_h, backbuffer, screen_width,
                           screen_height);
  } else {
    // Fallback if no surface (shouldn't happen with Phase 3 engine)
    uint32_t body_col = validate_color_32(win->bg_color);
    int total_title_h = (ah > 24) ? 22 : ah / 2;

    for (int j = overlap.y; j < overlap.y + overlap.h; j++) {
      uint32_t *dst = &backbuffer[j * screen_width + overlap.x];
      int relative_y = j - ay;
      uint32_t row_col = (relative_y < total_title_h)
                             ? validate_color_32(win->style.title_color)
                             : body_col;

      for (int i = 0; i < overlap.w; i++) {
        dst[i] = row_col;
      }
    }
  }
}

// Helper to start standard genie animation
void start_window_anim(window_t *win, int sx, int sy, int sw, int sh, int ex,
                       int ey, int ew, int eh, float duration, int type) {

  win->is_animating = 1;
  winmgr_init_mesh(win);

  // Setup X
  anim_start(&win->anim_x, (float)sx, (float)ex, duration, type);

  // Setup Y
  anim_start(&win->anim_y, (float)sy, (float)ey, duration, type);

  // Setup W
  anim_start(&win->anim_w, (float)sw, (float)ew, duration, type);

  // Setup H
  anim_start(&win->anim_h, (float)sh, (float)eh, duration, type);

  // Setup Scale
  if (sx == ex && sy == ey && sw == ew && sh == eh) {
    // Scale-only or no-op spatial anim
  } else {
    // If we are moving/resizing, usually we want scale to be 1.0
    // but if we are "popping in", we might want to drive scale too.
    // For now, let's just make sure scale is reset if not explicitly handled.
  }
}

// Helper to start spring genie animation
void start_window_spring(window_t *win, int sx, int sy, int sw, int sh, int ex,
                         int ey, int ew, int eh, float stiffness,
                         float damping) {

  win->is_animating = 1;
  winmgr_init_mesh(win);

  // Setup X
  anim_start_spring(&win->anim_x, (float)sx, (float)ex, stiffness, damping);

  // Setup Y
  anim_start_spring(&win->anim_y, (float)sy, (float)ey, stiffness, damping);

  // Setup W
  anim_start_spring(&win->anim_w, (float)sw, (float)ew, stiffness, damping);

  // Setup H
  anim_start_spring(&win->anim_h, (float)sh, (float)eh, stiffness, damping);
}

// Stray brace removed

// Check for pending surface updates and flush them
void winmgr_flush_updates() {
  for (int i = 0; i < window_count; i++) {
    int idx = window_z_order[i];
    if (idx < 0 || idx >= MAX_WINDOWS) continue;
    window_t *win = &windows[idx];
    if (win->id != 0 && win->fading_mode != 2 && (win->needs_redraw || win->sub_dirty_active)) {
      int was_partial = win->sub_dirty_active;
      winmgr_render_window(win);
      if (!was_partial) {
        compositor_invalidate_window(win);
      }
    }
  }
}
// Update Snap Preview Overlay via Compositor
void winmgr_draw_drag_overlay() {
  int active = 0;
  int ox = 0, oy = 0, ow = 0, oh = 0;

  extern int mouse_x, mouse_y;

  for (int i = 0; i < window_count; i++) {
    int idx = window_z_order[i];
    if (idx < 0 || idx >= MAX_WINDOWS) continue;
    window_t *win = &windows[idx];
    if (win->id != 0 && win->is_dragging) {
      // Check snap regions
      if (mouse_x <= 40) { // Left Snap
        active = 1;
        ox = 0;
        oy = 0;
        ow = screen_width / 2;
        oh = screen_height;                      // -30 for taskbar (approx)
      } else if (mouse_x >= screen_width - 50) { // Right Snap
        active = 1;
        ox = screen_width / 2;
        oy = 0;
        ow = screen_width / 2;
        oh = screen_height;
      } else if (mouse_y <= 30) { // Top Snap (Maximize)
        active = 1;
        ox = 0;
        oy = 0;
        ow = screen_width;
        oh = screen_height;
      }
      break;
    }
  }

  // Update compositor state
  compositor_set_overlay(ox, oy, ow, oh, active);
}

// Deprecated - Text is now rendered into surface
void winmgr_render_text_all() {
  // No-op
}

// Key/Mouse Handlers (Unchanged logic, just ensure 16bpp doesn't break logic)
// Logic uses coordinates, untouched by bpp.
void window_handle_key(int key, char c) {
  // ESC key closes Start Menu if open
  if (key == 0x01) {
    extern int startmenu_is_active();
    if (startmenu_is_active()) {
      extern void startmenu_show(int x, int y);
      startmenu_show(0, 0); // Toggle off
      return;
    }
  }

  // Check HUD Menu
  extern int hudmenu_is_active(void);
  if (hudmenu_is_active()) {
    extern int hudmenu_handle_key(int key, char ascii);
    if (hudmenu_handle_key(key, c)) return;
  }

  if (!active_window) {
    // Only print if not in lock screen phase (heuristic)
    // Actually, let's just ignore it for now to avoid spam
    // print_serial("WINMGR: No active window for key\n");
    return;
  }

  // Debug
  // char buf[32];
  // print_serial("WINMGR: Key -> Window ");
  // print_serial(active_window->title);
  // print_serial("\n");

  task_t *curr = get_current_task();
  if (active_window->owner_pid > 1 &&
      (!curr || curr->id != active_window->owner_pid)) {
    msg_t msg;
    msg.type = MSG_KEYBOARD;
    msg.d1 = key;
    msg.d2 = c;
    msg_send(active_window->owner_pid, &msg);
    return;
  }

  if (active_window->on_key) {
    if (crash_guard_begin(active_window, active_window->owner_pid, "on_key")) {
      crash_guard_end();
    } else {
      active_window->on_key(active_window, key, c);
      crash_guard_end();
    }
    return;
  }
  // Default buffer
  if (c == '\b') {
    if (active_window->cursor_pos > 0) {
      active_window->cursor_pos--;
      active_window->text_buffer[active_window->cursor_pos] = 0;
      ui_dirty = 3; // 3 = Active Window Only
    }
  } else if (c >= 32 || c == '\n') {
    if (active_window->cursor_pos < 255) {
      active_window->text_buffer[active_window->cursor_pos] = c;
      active_window->cursor_pos++;
      active_window->text_buffer[active_window->cursor_pos] = 0;
      ui_dirty = 3; // 3 = Active Window Only
    }
  }
}

#define RESIZE_BORDER 6
#define MIN_WIN_W 240
#define MIN_WIN_H 160

void winmgr_set_window_size_limits(window_t *win, int min_w, int min_h, int max_w, int max_h) {
  if (!win) return;
  win->min_w = min_w;
  win->min_h = min_h;
  win->max_w = max_w;
  win->max_h = max_h;
  if ((min_w > 0 && min_w == max_w && min_h > 0 && min_h == max_h) || (win->flags & WINDOW_FLAG_FIXED_SIZE) || (win->title && strcmp(win->title, "Calculator") == 0)) {
    win->flags |= WINDOW_FLAG_FIXED_SIZE;
    win->is_floating = 1;
  }
}

static void get_window_effective_limits(window_t *win, int *out_min_w, int *out_min_h, int *out_max_w, int *out_max_h) {
  extern int screen_width, screen_height;
  int min_w = win->min_w;
  int min_h = win->min_h;
  int max_w = win->max_w;
  int max_h = win->max_h;

  if (min_w <= 0 || min_h <= 0) {
    if (win->flags & WINDOW_FLAG_FIXED_SIZE) {
      min_w = win->width;
      min_h = win->height;
      max_w = win->width;
      max_h = win->height;
    } else if (win->app_type == 0) { // Terminal
      min_w = 420; min_h = 260;
    } else if (win->app_type == 1) { // Calculator
      min_w = 280; min_h = 400; max_w = 280; max_h = 400;
    } else if (win->app_type == 2) { // Editor
      min_w = 520; min_h = 360;
    } else if (win->app_type == 3 || win->app_type == 5) { // Computer / Explorer
      min_w = 520; min_h = 360;
    } else if (win->app_type == 4) { // Paint
      min_w = 520; min_h = 380;
    } else if (strstr(win->title, "Settings")) {
      min_w = 640; min_h = 440;
    } else if (strstr(win->title, "Browser")) {
      min_w = 560; min_h = 380;
    } else if (strstr(win->title, "MAIL")) {
      min_w = 640; min_h = 420;
    } else if (strstr(win->title, "Music")) {
      min_w = 600; min_h = 400;
    } else if (strstr(win->title, "Chat")) {
      min_w = 400; min_h = 320;
    } else if (strstr(win->title, "PurePoint")) {
      min_w = 680; min_h = 440;
    } else if (strstr(win->title, "PDF")) {
      min_w = 500; min_h = 380;
    } else if (strstr(win->title, "Video")) {
      min_w = 480; min_h = 340;
    } else if (strstr(win->title, "Phone")) {
      min_w = 520; min_h = 400;
    } else {
      min_w = (win->width * 6) / 10;
      if (min_w < 320) min_w = (win->width < 320) ? win->width : 320;
      min_h = (win->height * 6) / 10;
      if (min_h < 240) min_h = (win->height < 240) ? win->height : 240;
    }
  }

  if (max_w <= 0) max_w = screen_width;
  if (max_h <= 0) max_h = screen_height - 36;

  if (max_w < min_w) max_w = min_w;
  if (max_h < min_h) max_h = min_h;

  *out_min_w = min_w;
  *out_min_h = min_h;
  *out_max_w = max_w;
  *out_max_h = max_h;
}

int winmgr_get_resize_edge(window_t *win, int mx, int my) {
  if (!win || win->is_maximized || (win->flags & (WINDOW_FLAG_FIXED_SIZE | WINDOW_FLAG_WIDGET)))
    return 0;

  int edge = 0;
  if (mx < win->x + RESIZE_BORDER && mx >= win->x - 2)
    edge |= 1;
  if (mx >= win->x + win->width - RESIZE_BORDER && mx < win->x + win->width + 2)
    edge |= 2;
  if (my < win->y + RESIZE_BORDER && my >= win->y - 2)
    edge |= 4;
  if (my >= win->y + win->height - RESIZE_BORDER &&
      my < win->y + win->height + 2)
    edge |= 8;

  return edge;
}

void winmgr_damage_window_motion(window_t *win, int old_x, int old_y, int new_x, int new_y) {
  if (!win) return;
  int w = win->width;
  int h = win->height;

  // Margin for window border / shadow
  int margin = 4;
  int old_r_x = old_x - margin;
  int old_r_y = old_y - margin;
  int old_r_w = w + margin * 2;
  int old_r_h = h + margin * 2;

  int new_r_x = new_x - margin;
  int new_r_y = new_y - margin;
  int new_r_w = w + margin * 2;
  int new_r_h = h + margin * 2;

  // Check if old and new regions overlap or are within close range
  int overlap = !(old_r_x >= new_r_x + new_r_w || old_r_x + old_r_w <= new_r_x ||
                  old_r_y >= new_r_y + new_r_h || old_r_y + old_r_h <= new_r_y);

  if (overlap) {
    // Coalesce into 1 bounding rectangle
    int bx = old_r_x < new_r_x ? old_r_x : new_r_x;
    int by = old_r_y < new_r_y ? old_r_y : new_r_y;
    int br = (old_r_x + old_r_w) > (new_r_x + new_r_w) ? (old_r_x + old_r_w) : (new_r_x + new_r_w);
    int bb = (old_r_y + old_r_h) > (new_r_y + new_r_h) ? (old_r_y + old_r_h) : (new_r_y + new_r_h);
    compositor_invalidate_rect(bx, by, br - bx, bb - by);
  } else {
    // 2 disjoint rectangles
    compositor_invalidate_rect(old_r_x, old_r_y, old_r_w, old_r_h);
    compositor_invalidate_rect(new_r_x, new_r_y, new_r_w, new_r_h);
  }
}

int window_handle_mouse(window_t *win, int mx, int my, int buttons, int is_click) {
  // 0. Skip inactive or minimized windows
  if (win->id == 0 || win->is_minimized)
    return 0;

  // 1. Skip animating windows completely. Processing hover states and redrawing the 
  // UI surface while a window is flying across the screen causes severe framerate drops,
  // leading to vsync phase shifts and horizontal tearing.
  if (win->is_animating || win->fading_mode != 0 || win->anim_scale.active)
    return 0;

  // If dragging or resizing, we capture mouse even if outside
  int hit = (mx >= win->x && mx < win->x + win->width && my >= win->y &&
             my < win->y + win->height);

  if (win->is_dragging || win->is_resizing || win == g_mouse_captured_win)
    hit = 1; // Force hit if dragging/resizing or captured

  if (hit) {
    // If this is a desktop widget, bypass standard window chrome, dragging, focus, and tiling:
    if (win->flags & WINDOW_FLAG_WIDGET) {
      if (win->on_mouse) {
        win->on_mouse(win, mx - win->x, my - win->y, buttons);
      }
      return 1;
    }

    // Check if clicked close/min/max traffic light buttons on titlebar first
    int clicked_traffic_light = 0;
    if (is_click && (buttons & 1) && !win->is_dragging && my < win->y + 32) {
      int rx = mx - win->x;
      if (rx >= 12 && rx < 65) {
        clicked_traffic_light = 1;
      }
    }

    // Focus & Promote to Master slot in tiling mode (Only on Click)
    if (is_click && buttons != 0 && active_window != win && !win->is_dragging) {
      active_window = win;
      winmgr_bring_to_front(win);
      // bring_to_front moves the window struct in the array,
      // so update win to point to the new location
      win = active_window;
      if (g_mouse_captured_win) {
        g_mouse_captured_win = active_window;
      }

      // In Linux-style tiling mode, clicking any stack/mini window promotes it
      // to the Master slot on the left hand side, smoothly animating it into place.
      if (!clicked_traffic_light && winmgr_get_layout() != LAYOUT_FLOATING && !win->is_floating && !(win->flags & WINDOW_FLAG_WIDGET)) {
        winmgr_tile_recalculate(1);
        extern int ui_dirty;
        ui_dirty = 1;
        return 1;
      }
    }

    // Hover detection
    int old_hover = win->hover_btn;
    win->hover_btn = 0;
    if (my < win->y + 32) {
      int rx = mx - win->x;
      int btn_sz = 12;
      int btn_spacing = 8;
      int start_x = 12;

      // Close (Red) - Leftmost
      if (rx >= start_x && rx < start_x + btn_sz)
        win->hover_btn = 3;
      // Minimize (Yellow) - Middle
      else if (rx >= start_x + btn_sz + btn_spacing && rx < start_x + (btn_sz + btn_spacing) + btn_sz)
        win->hover_btn = 1;
      // Maximize (Green) - Rightmost
      else if (rx >= start_x + (btn_sz + btn_spacing)*2 && rx < start_x + (btn_sz + btn_spacing)*2 + btn_sz)
        win->hover_btn = 2;
    }
    if (win->hover_btn != old_hover) {
      if (!(win->flags & WINDOW_FLAG_NO_TITLEBAR)) {
        winmgr_render_titlebar(win);
        apply_corner_mask(win, 14);
        winmgr_invalidate_rect(win, 0, 0, win->width, 32);
        extern int ui_dirty;
        ui_dirty = 1;
      }
    }

    if (buttons & 1) {
      // 1. Check for Click on Min/Max/Close Buttons FIRST (Priority)
      if (is_click && !win->is_dragging && my < win->y + 32) {
        int rx = mx - win->x;
        int btn_sz = 12;
        int btn_spacing = 8;
        int start_x = 12;

        // Close (Red)
        if (rx >= start_x && rx < start_x + btn_sz) {
          if (!(win->flags & WINDOW_FLAG_NO_CLOSE)) {
            winmgr_close_window(win);
            ui_dirty = 1;
          }
          return 1;
        }
        // Maximize (Green) - Rightmost
        else if (rx >= start_x + (btn_sz + btn_spacing)*2 && rx < start_x + (btn_sz + btn_spacing)*2 + btn_sz) {
          if (win->flags & WINDOW_FLAG_FIXED_SIZE) {
            return 1; // Disabled for fixed-size utility windows
          }
          compositor_invalidate_window(win); // Invalidate old
          if (!win->is_maximized) {
            win->saved_x = win->x;
            win->saved_y = win->y;
            win->saved_w = win->width;
            win->saved_h = win->height;

            int target_w = screen_width;
            int target_h = screen_height - 36;
            int target_x = 0;
            int target_y = 0;

            if (winmgr_resize_surface(win, target_w, target_h)) {
              win->width = target_w;
              win->height = target_h;
              win->x = target_x;
              win->y = target_y;
              win->is_maximized = 1;
            } else {
              print_serial("WINMGR: maximize resize FAILED\n");
            }
          } else {
            if (winmgr_resize_surface(win, win->saved_w, win->saved_h)) {
              win->x = win->saved_x;
              win->y = win->saved_y;
              win->width = win->saved_w;
              win->height = win->saved_h;
              win->is_maximized = 0;
            } else {
              print_serial("WINMGR: restore resize FAILED\n");
            }
          }
          compositor_invalidate_window(win); // Invalidate new
          ui_dirty = 1;
          return 1;
        }
        // Minimize (Yellow) - Middle
        else if (rx >= start_x + btn_sz + btn_spacing && rx < start_x + (btn_sz + btn_spacing) + btn_sz) {
          compositor_invalidate_window(win); // Invalidate current

          // Don't set is_minimized = 1 yet! Wait for anim.

          // Configure Genie minimize animation
          win->anim_mode = 2; // Minimize

          // Target: Taskbar icon position (win->taskbar_x)
          int tx = (win->taskbar_x > 0) ? win->taskbar_x : 20;
          int ty = screen_height - 28;

          // Set pinch direction based on dock position
          win->pinch_top = (ty < win->y);

          // Fluid Genie minimize: smooth spring into dock
          float min_k = 220.0f;
          float min_d = 24.0f;
          win->is_animating = 1;
          winmgr_init_mesh(win);
          anim_start_spring(&win->anim_x, (float)win->x, (float)tx, min_k, min_d);
          anim_start_spring(&win->anim_y, (float)win->y, (float)ty, min_k, min_d);
          anim_start_spring(&win->anim_w, (float)win->width, 32.0f, min_k, min_d);
          anim_start_spring(&win->anim_h, (float)win->height, 32.0f, min_k, min_d);

          // Scale animation for minimize
          anim_start_spring(&win->anim_scale, win->scale, 0.01f, min_k, min_d);
          taskbar_invalidate();

          ui_dirty = 1;
          return 1;
        }
      }

      // 2. Check for resize (edge grab) - but not on title bar
      if (is_click && !win->is_dragging && !win->is_resizing && my >= win->y + 32 &&
          !(win->flags & (WINDOW_FLAG_FIXED_SIZE | WINDOW_FLAG_WIDGET))) {
        int edge = winmgr_get_resize_edge(win, mx, my);
        if (edge) {
          win->is_resizing = 1;
          win->resize_edge = edge;
          ui_dirty = 1;
          return 1;
        }
      }

      // 3. Handle active resize
      if (win->is_resizing) {
        int edge = win->resize_edge;
        int old_rx = win->x;
        int old_ry = win->y;
        int old_rw = win->width;
        int old_rh = win->height;

        int min_w, min_h, max_w, max_h;
        get_window_effective_limits(win, &min_w, &min_h, &max_w, &max_h);

        int right_edge = old_rx + old_rw;
        int bottom_edge = old_ry + old_rh;

        if (edge & 2) { // right
          int new_w = mx - win->x;
          if (new_w < min_w) new_w = min_w;
          if (new_w > max_w) new_w = max_w;
          win->width = new_w;
        }
        if (edge & 8) { // bottom
          int new_h = my - win->y;
          if (new_h < min_h) new_h = min_h;
          if (new_h > max_h) new_h = max_h;
          win->height = new_h;
        }
        if (edge & 1) { // left
          int new_w = right_edge - mx;
          if (new_w < min_w) new_w = min_w;
          if (new_w > max_w) new_w = max_w;
          win->x = right_edge - new_w;
          win->width = new_w;
        }
        if (edge & 4) { // top
          int new_h = bottom_edge - my;
          if (new_h < min_h) new_h = min_h;
          if (new_h > max_h) new_h = max_h;
          win->y = bottom_edge - new_h;
          win->height = new_h;
        }

        // Invalidate unified bounding box of old and new bounds (margin 4px)
        int min_rx = (old_rx < win->x ? old_rx : win->x) - 4;
        int min_ry = (old_ry < win->y ? old_ry : win->y) - 4;
        int max_rx = ((old_rx + old_rw) > (win->x + win->width) ? (old_rx + old_rw) : (win->x + win->width)) + 4;
        int max_ry = ((old_ry + old_rh) > (win->y + win->height) ? (old_ry + old_rh) : (win->y + win->height)) + 4;
        compositor_invalidate_rect(min_rx, min_ry, max_rx - min_rx, max_ry - min_ry);

        // Update prev for next frame
        win->prev_x = win->x;
        win->prev_y = win->y;

        // Resize surface to match new dimensions
        winmgr_resize_surface(win, win->width, win->height);

        win->needs_redraw = 1;
        ui_dirty = 1;
        return 1;
      }

      // 4. Handle Dragging
      if (win->is_dragging || (is_click && (my < win->y + 32) && !clicked_traffic_light)) {
        if (!win->is_dragging) {
          win->is_dragging = 1;
          win->gpu_drag_active = compositor_drag_begin(win);
          win->drag_offset_x = mx - win->x;
          win->drag_offset_y = my - win->y;
          win->prev_x = win->x;
          win->prev_y = win->y;
          // Invalidate start position
          if (!win->gpu_drag_active) {
            compositor_invalidate_window(win);
          }
        } else {
          // --- Un-maximize on drag ---
          if (win->is_maximized) {
            // Calculate relative position before shrinking
            float rel_x = (float)(mx - win->x) / (float)win->width;

            win->is_maximized = 0;
            win->is_snapped = 0;
            win->width = win->saved_w;
            win->height = win->saved_h;

            // Adjust drag offset so window stays under cursor correctly
            win->drag_offset_x = (int)(win->width * rel_x);
            win->drag_offset_y = 12; // Snap to title bar area

            win->x = mx - win->drag_offset_x;
            win->y = my - win->drag_offset_y;

            winmgr_resize_surface(win, win->width, win->height);
            compositor_invalidate_window(win);
          }

          int old_x = win->x;
          int old_y = win->y;

          // Calculate "raw" position based on mouse
          int raw_x = mx - win->drag_offset_x;
          int raw_y = my - win->drag_offset_y;

          // --- Magnetic Snapping (20px) ---
          int snap_dist = 20;

          // Left
          if (abs(raw_x) < snap_dist)
            raw_x = 0;

          // Top
          if (abs(raw_y) < snap_dist)
            raw_y = 0;

          // Right
          if (abs(raw_x + win->width - screen_width) < snap_dist) {
            raw_x = screen_width - win->width;
          }

          // Bottom (Taskbar area)
          int safe_bottom = screen_height - 28;
          if (abs(raw_y + win->height - safe_bottom) < snap_dist) {
            raw_y = safe_bottom - win->height;
          }

          int new_x = raw_x;
          int new_y = raw_y;

          // Hard Constraints (Keep visible)
          if (new_y < 0)
            new_y = 0;
          if (new_y > screen_height - 24)
            new_y = screen_height - 24;

          if (new_x < -win->width + 20)
            new_x = -win->width + 20;
          if (new_x > screen_width - 20)
            new_x = screen_width - 20;

          win->prev_x = old_x;
          win->prev_y = old_y;
          win->x = new_x;
          win->y = new_y;

          // Single cohesive damage transaction
          int handled = 0;
          if (win->gpu_drag_active) {
              handled = compositor_drag_move(win, old_x, old_y, new_x, new_y);
              if (!handled) {
                  win->gpu_drag_active = 0;
                  compositor_drag_end(win);
              }
          }
          if (!handled) {
              winmgr_damage_window_motion(win, old_x, old_y, new_x, new_y);
          }


          // Physics: Calculate Velocity (Delta per frame)
          win->vel_x = (float)win->x - (float)win->prev_x;
          win->vel_y = (float)win->y - (float)win->prev_y;

          if (win->blur_enabled) {
            win->needs_redraw = 1;
          }

          if (!handled) {
            ui_dirty = 1;
          }
        }
        return 1; // Handled
      }
    } else {
      if (win->is_dragging) {
        // Check for edge snap
        int allow_snap = !(win->flags & (WINDOW_FLAG_FIXED_SIZE | WINDOW_FLAG_WIDGET));
        if (mx <= 40 && allow_snap) {
          // LEFT SNAP
          print_serial("WIN: Left snap triggered\n");
          if (!win->is_snapped) {
            win->saved_x = win->x;
            win->saved_y = win->y;
            win->saved_w = win->width;
            win->saved_h = win->height;
          }
          win->is_snapped = 1;
          win->is_maximized = 0; // Explicitly clear maximized state
          win->anim_mode = 3;    // Snap
          win->vel_x = 0;        // Clear velocity for clean animation
          win->vel_y = 0;

          int snap_w = screen_width / 2;
          int snap_h = screen_height - 36;

          start_window_spring(win, win->x, win->y, win->width, win->height, 0,
                              0, snap_w, snap_h,
                              SPRING_STIFF_K, SPRING_STIFF_D);
          win->needs_redraw = 1;
          compositor_invalidate_window(win);
          ui_dirty = 1;
        } else if (mx >= screen_width - 50 && allow_snap) {
          // RIGHT SNAP
          print_serial("WIN: Right snap triggered\n");
          if (!win->is_snapped) {
            win->saved_x = win->x;
            win->saved_y = win->y;
            win->saved_w = win->width;
            win->saved_h = win->height;
          }
          win->is_snapped = 2;
          win->is_maximized = 0; // Explicitly clear maximized state
          win->anim_mode = 3;    // Snap
          win->vel_x = 0;        // Clear velocity
          win->vel_y = 0;

          int snap_w = screen_width / 2;
          int snap_h = screen_height - 36;

          start_window_spring(win, win->x, win->y, win->width, win->height,
                              screen_width - snap_w, 0, snap_w,
                              snap_h, SPRING_STIFF_K, SPRING_STIFF_D);
          win->needs_redraw = 1;
          compositor_invalidate_window(win);
          ui_dirty = 1;
        } else if (my <= 30 && allow_snap) {
          // TOP SNAP (MAXIMIZE)
          print_serial("WIN: Top snap (maximize) triggered\n");
          if (!win->is_snapped) {
            win->saved_x = win->x;
            win->saved_y = win->y;
            win->saved_w = win->width;
            win->saved_h = win->height;
          }
          win->is_snapped = 3;
          win->anim_mode = 3;    // Snap
          win->is_maximized = 1; // Treat as maximized
          win->vel_x = 0;        // Clear velocity
          win->vel_y = 0;

          int target_w = screen_width;
          int target_h = screen_height - 36;
          int target_x = 0;
          int target_y = 0;

          start_window_spring(win, win->x, win->y, win->width, win->height, target_x,
                              target_y, target_w, target_h, SPRING_STIFF_K,
                              SPRING_STIFF_D);
          win->needs_redraw = 1;
          compositor_invalidate_window(win);
          ui_dirty = 1;
        } else if (win->is_snapped) {
          // UNSNAP (Restore Size)
          win->is_maximized = 0;
          win->is_snapped = 0;
          win->anim_mode = 3; // Snap
          win->vel_x = 0;     // Clear velocity
          win->vel_y = 0;
          start_window_spring(win, win->x, win->y, win->width, win->height,
                              win->x, win->y, win->saved_w, win->saved_h,
                              SPRING_STIFF_K, SPRING_STIFF_D);
          ui_dirty = 1;
        }
      }
      if (win->is_dragging) {
        if (win->gpu_drag_active) {
            compositor_drag_end(win);
            win->gpu_drag_active = 0;
        }
        // Momentum will be handled by winmgr_tick_animations
        // via velocity check - don't set is_animating (that triggers ghost

        // rendering)
        if (win->blur_enabled) {
          win->needs_redraw = 1;
        }
      }
      win->is_dragging = 0;
      win->is_resizing = 0;
      win->resize_edge = 0;
    }

    // Titlebar Hitbox Guard:
    // If the mouse is anywhere inside the 32px titlebar, it belongs strictly to window chrome.
    // NEVER pass clicks, releases, or movement within the titlebar to the app!
    if (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && (my < win->y + 32)) {
      return 1;
    }

    // Pass to app
    task_t *curr = get_current_task();
    if (win->app_type == 99 && win->on_mouse) {
      win->on_mouse(win, mx - win->x, my - win->y, buttons);
    } else if (win->owner_pid > 1 && (!curr || curr->id != win->owner_pid)) {
      // Only post mouse messages to app thread on actual clicks/buttons or drag.
      // Pure mouse movement (buttons == 0) is paced to 32ms so trackpad motion never floods IPC message queues.
      static uint64_t s_last_app_hover_msg_ms = 0;
      extern uint64_t get_timer_ms_hires(void);
      uint64_t now_ms = get_timer_ms_hires();
      if (buttons != 0 || (now_ms - s_last_app_hover_msg_ms >= 32)) {
        if (buttons == 0) s_last_app_hover_msg_ms = now_ms;
        msg_t msg;
        msg.type = (buttons != 0) ? MSG_MOUSE_CLICK : MSG_MOUSE_MOVE;
        msg.d1 = mx - win->x;
        msg.d2 = my - win->y;
        msg.d3 = buttons;
        msg_send(win->owner_pid, &msg);
      }
    } else if (win->on_mouse) {
      // Pacing pure hover events (buttons == 0) for in-kernel apps to 16ms (60 FPS).
      // Clicks, releases, and drags (buttons != 0) are ALWAYS dispatched immediately with zero delay.
      static uint64_t s_last_in_kernel_hover_ms = 0;
      extern uint64_t get_timer_ms_hires(void);
      uint64_t now_ms = get_timer_ms_hires();
      if (buttons != 0 || (now_ms - s_last_in_kernel_hover_ms >= 16)) {
        if (buttons == 0) s_last_in_kernel_hover_ms = now_ms;
        if (crash_guard_begin(win, win->owner_pid, "on_mouse")) {
          crash_guard_end();
        } else {
          win->on_mouse(win, mx - win->x, my - win->y, buttons);
          crash_guard_end();
        }
      }
    }

    return 1;
  }

  return 0;
}

// Global handler to iterate windows
static int g_mouse_captured_chrome = 0;

int winmgr_handle_mouse_global(int mx, int my, int buttons) {
  static int prev_global_btn = 0;
  int is_click = (buttons & 1) && !(prev_global_btn & 1);
  int is_release = !(buttons & 1) && (prev_global_btn & 1);
  prev_global_btn = buttons;

  extern int file_drag_is_active(void);
  extern void file_drag_end(void);

  int is_drag = file_drag_is_active();
  int eff_btn = buttons;
  if (is_drag) {
      eff_btn |= 4; // drag-over routing
  }

  // Handle release of mouse capture
  if (is_release || !(buttons & 1)) {
    if (g_mouse_captured_win) {
      if (g_mouse_captured_win->id != 0 && g_mouse_captured_win->fading_mode != 2) {
        window_handle_mouse(g_mouse_captured_win, mx, my, eff_btn, 0);
      }
      g_mouse_captured_win = NULL;
    }
    g_mouse_captured_chrome = 0;
  }

  // If a window or chrome captured mouse down, route drag-moves exclusively
  if ((buttons & 1) && !is_click) {
    if (g_mouse_captured_win) {
      if (g_mouse_captured_win->id != 0 && g_mouse_captured_win->fading_mode != 2 &&
          !g_mouse_captured_win->is_minimized && !g_mouse_captured_win->ws_hidden) {
        int ret = window_handle_mouse(g_mouse_captured_win, mx, my, eff_btn, 0);
        if (ret && is_drag && is_release) file_drag_end();
        return ret;
      } else {
        g_mouse_captured_win = NULL;
      }
    } else if (g_mouse_captured_chrome) {
      // Chrome/desktop captured this drag, absorb to prevent bleeding into windows
      return 1;
    }
  }

  // -3.5 Check Shutdown Confirmation Modal (highest priority modal)
  extern int shutdown_confirm_click(int mx, int my);
  if (is_click) {
    if (shutdown_confirm_click(mx, my)) {
      extern int ui_dirty;
      ui_dirty = 1;
      g_mouse_captured_chrome = 1;
      return 1;
    }
  }

  // -3. Check Context Menu (highest priority global UI)
  extern int ctxmenu_click(int mx, int my);
  if (is_click) {
    if (ctxmenu_click(mx, my)) {
      extern int ui_dirty;
      ui_dirty = 1;
      g_mouse_captured_chrome = 1;
      return 1;
    }
  }

  // Mission Control: intercept clicks to select a window
  extern int search_active;
  if (search_active) {
    extern int desktop_handle_search_mouse(int mx, int my, int buttons);
    if (desktop_handle_search_mouse(mx, my, buttons))
      return 1;
  }

  extern int mission_control_active;
  if (mission_control_active) {
    static int mc_last_btn = 0;
    int mc_down = (buttons & 1) && !(mc_last_btn & 1);
    mc_last_btn = buttons;
    if (!mc_down)
      return 1; // Absorb all mouse events

    // Calculate grid layout (must match compositor rendering)
    int open_count = 0;
    int open_indices[32];
    for (int i = 0; i < window_count && open_count < 32; i++) {
        int idx = window_z_order[i];
        if (idx < 0 || idx >= MAX_WINDOWS) continue;
        window_t *win = &windows[idx];
        if (win->id != 0)
            open_indices[open_count++] = idx;
    }
    if (open_count == 0) {
      mission_control_active = 0;
      extern int ui_dirty;
      ui_dirty = 1;
      compositor_invalidate_rect(0, 0, screen_width, screen_height);
      return 1;
    }

    int cols = 2;
    if (open_count > 2)
      cols = 3;
    if (open_count > 6)
      cols = 4;
    int rows = (open_count + cols - 1) / cols;

    int pad = 24;
    int top_margin = 50;
    int thumb_w = (screen_width - pad * (cols + 1)) / cols;
    int thumb_h = (screen_height - top_margin - pad * (rows + 1) - 60) / rows;
    if (thumb_h > 300)
      thumb_h = 300;

    for (int i = 0; i < open_count; i++) {
      int col = i % cols;
      int row = i / cols;
      int tx = pad + col * (thumb_w + pad);
      int ty = top_margin + pad + row * (thumb_h + pad + 20);

      if (mx >= tx && mx < tx + thumb_w && my >= ty && my < ty + thumb_h + 20) {
        // Found the clicked window
        window_t *win = &windows[open_indices[i]];
        if (win->is_minimized) {
          win->is_minimized = 0;
        }
        winmgr_bring_to_front(win);
        mission_control_active = 0;
        extern int ui_dirty;
        ui_dirty = 1;
        compositor_invalidate_rect(0, 0, screen_width, screen_height);
        return 1;
      }
    }

    // Clicked outside any thumbnail - close Mission Control
    mission_control_active = 0;
    extern int ui_dirty;
    ui_dirty = 1;
    compositor_invalidate_rect(0, 0, screen_width, screen_height);
    return 1;
  }

  // -2. Check System Menu (highest priority if active)
  extern int sysmenu_handle_mouse(int mx, int my, int buttons);
  if (sysmenu_handle_mouse(mx, my, eff_btn)) {
    if (is_click) g_mouse_captured_chrome = 1;
    if (is_drag && is_release) file_drag_end();
    return 1;
  }

  // -1. Check Start Menu
  if (startmenu_handle_mouse(mx, my, eff_btn)) {
    if (is_click) g_mouse_captured_chrome = 1;
    if (is_drag && is_release) file_drag_end();
    return 1;
  }

  // -0.5 Action Center
  extern int action_center_handle_mouse(int mx, int my, int buttons);
  if (action_center_handle_mouse(mx, my, eff_btn)) {
    if (is_click) g_mouse_captured_chrome = 1;
    if (is_drag && is_release) file_drag_end();
    return 1;
  }

  // -0.25 HUD Menu
  extern int hudmenu_is_active(void);
  if (hudmenu_is_active()) {
    extern int hudmenu_handle_mouse(int mx, int my, int buttons);
    if (hudmenu_handle_mouse(mx, my, eff_btn)) {
      if (is_click) g_mouse_captured_chrome = 1;
      if (is_drag && is_release) file_drag_end();
      return 1;
    }
  }

  // -0.1 Check Notification Toast
  extern int notification_handle_mouse(int mx, int my, int buttons);
  if (notification_handle_mouse(mx, my, eff_btn)) {
    if (is_click) g_mouse_captured_chrome = 1;
    if (is_drag && is_release) file_drag_end();
    return 1;
  }

  // 0. Check Taskbar
  extern int taskbar_handle_mouse(int mx, int my, int buttons);
  if (taskbar_handle_mouse(mx, my, eff_btn)) {
    if (is_click) g_mouse_captured_chrome = 1;
    if (is_drag && is_release) file_drag_end();
    return 1;
  }

  // 1. Check for Captured Windows (Dragging or Resizing)
  for (int i = 0; i < window_count; i++) {
    int idx = window_z_order[i];
    if (idx < 0 || idx >= MAX_WINDOWS) continue;
    window_t *win = &windows[idx];
    if (win->id != 0 && win->fading_mode != 2 && !win->is_minimized && !win->ws_hidden &&
        (win->is_dragging || win->is_resizing)) {
      int ret = window_handle_mouse(win, mx, my, eff_btn, is_click);
      if (ret) {
        if (is_click && win->fading_mode != 2) g_mouse_captured_win = win;
        if (is_drag && is_release) file_drag_end();
        return ret;
      }
    }
  }

  // 2. Otherwise check top-most (last in array) first
  for (int i = window_count - 1; i >= 0; i--) {
    int idx = window_z_order[i];
    if (idx < 0 || idx >= MAX_WINDOWS) continue;
    window_t *win = &windows[idx];
    if (win->id != 0 && win->fading_mode != 2 && !win->is_minimized && !win->ws_hidden) {
      int ret = window_handle_mouse(win, mx, my, eff_btn, is_click);
      if (ret) {
        if (is_click && win->fading_mode != 2) g_mouse_captured_win = win;
        if (is_drag && is_release) {
          if (win->on_drop) {
            if (crash_guard_begin(win, win->owner_pid, "on_drop")) {
              crash_guard_end();
            } else {
              win->on_drop(win, g_file_drag.source_path, g_file_drag.filename, g_file_drag.is_dir, g_file_drag.is_cut);
              crash_guard_end();
            }
          }
          file_drag_end();
        }
        return 1;
      }
    }
  }
  if (is_click) {
    g_mouse_captured_chrome = 1; // Click was on desktop background
  }

  if (is_drag && is_release) {
    file_drag_end();
  }
  return 0;
}

#define SCROLL_WHEEL_DELTA 120

void winmgr_handle_scroll(int mx, int my, int scroll) {
  // Correct search order: Top-most (last in array) first
  for (int i = window_count - 1; i >= 0; i--) {
    int idx = window_z_order[i];
    if (idx < 0 || idx >= MAX_WINDOWS) continue;
    window_t *win = &windows[idx];
    if (win->id == 0 || win->ws_hidden || win->fading_mode == 2 || win->is_minimized)
      continue;
    if (mx >= win->x && mx < win->x + win->width && my >= win->y &&
        my < win->y + win->height) {

      int lines = (abs(scroll) * win->scroll_line_height) / SCROLL_WHEEL_DELTA;
      if (scroll < 0)
        lines = -lines;

      int new_pos = win->scroll_position + lines;
      if (new_pos < 0)
        new_pos = 0;
      if (new_pos > win->max_scroll)
        new_pos = win->max_scroll;

      int actual_delta = new_pos - win->scroll_position;
      if (actual_delta != 0) {
        win->scroll_position = new_pos;
        win->needs_redraw = 1;
      }

      // Natural scrolling: wheel DOWN (scroll < 0) -> content follows the
      // wheel DOWN, so scroll_dir is inverted from the wheel sign.
      int scroll_dir = (scroll > 0) ? -1 : 1;

      // Always send the scroll event so apps can implement their own scrolling
      task_t *curr = get_current_task();
      if (win->owner_pid > 1 && (!curr || curr->id != win->owner_pid)) {
        msg_t msg;
        msg.type = MSG_MOUSE_SCROLL;
        msg.d1 = mx - win->x;
        msg.d2 = my - win->y;
        msg.d3 = 0;
        msg.d4 = scroll_dir;
        msg_send(win->owner_pid, &msg);
      } else if (win->on_scroll) {
        if (crash_guard_begin(win, win->owner_pid, "on_scroll")) {
          crash_guard_end();
        } else {
          win->on_scroll(win, scroll_dir);
          crash_guard_end();
        }
      }

      return;
    }
  }
}

// Helper to safely close a window and clean up
void winmgr_close_window(window_t *win) {
  if (!win || win->id == 0 || (win->flags & WINDOW_FLAG_NO_CLOSE))
    return;

  // Check if already closing
  if (win->fading_mode == 2)
    return;

  if (win == g_mouse_captured_win) {
    g_mouse_captured_win = NULL;
  }

  // Start Fade Out
  win->fading_mode = 2;
  win->needs_redraw = 0;
  win->sub_dirty_active = 0;
  taskbar_invalidate();
  extern void startmenu_invalidate_glass(void);
  extern void sysmenu_invalidate_glass(void);
  startmenu_invalidate_glass();
  sysmenu_invalidate_glass();

  // Signal the owner process to exit if it's a separate app task (NOT the kernel/desktop, PID > 1)
  if (win->owner_pid > 1) {
    msg_t quit_msg;
    quit_msg.type = MSG_QUIT;
    quit_msg.d1 = win->id;
    msg_send(win->owner_pid, &quit_msg);
  }

  // Snappy modern close: smooth fade & zoom down (~140ms, 8-10 smooth frames)
  float close_k = 300.0f;
  float close_d = 32.0f;
  float opacity_k = 300.0f;
  float opacity_d = 32.0f;
  if (win->anim_opacity.active) {
    anim_retarget(&win->anim_opacity, 0.0f);
  } else {
    anim_start_spring(&win->anim_opacity, (float)win->opacity, 0.0f, opacity_k, opacity_d);
  }

  // IMMEDIATELY transfer focus if this was the active window
  if (win == active_window) {
    active_window = NULL;
    // Find next top-most valid window that isn't closing on this workspace
    extern int workspace_get_current(void);
    int cur_ws = workspace_get_current();
    for (int i = window_count - 1; i >= 0; i--) {
      int idx = window_z_order[i];
      if (idx < 0 || idx >= MAX_WINDOWS) continue;
      window_t *next_active = &windows[idx];
      if (next_active->id != 0 && next_active != win &&
          next_active->fading_mode != 2 && !next_active->is_minimized &&
          (next_active->workspace == cur_ws || next_active->is_sticky)) {
        winmgr_bring_to_front(next_active);
        break;
      }
    }
  }

  // Smoothly retile remaining windows if in tiling mode
  if (winmgr_get_layout() != LAYOUT_FLOATING && !win->is_floating && !(win->flags & WINDOW_FLAG_WIDGET)) {
    winmgr_tile_recalculate(1);
  }

  // Scaled zoom-fade (mode 3)
  win->anim_mode = 3;
  win->watchdog = 0; // CRITICAL: Reset watchdog so close animation doesn't abort on frame 1
  win->is_animating = 1;

  float target_scale = 0.35f;
  int target_w = (int)(win->width * target_scale);
  int target_h = (int)(win->height * target_scale);
  int target_x = win->x + (win->width - target_w) / 2;
  int target_y = win->y + (win->height - target_h) / 2;

  if (win->anim_x.active) {
    anim_retarget(&win->anim_x, (float)target_x);
    anim_retarget(&win->anim_y, (float)target_y);
    anim_retarget(&win->anim_w, (float)target_w);
    anim_retarget(&win->anim_h, (float)target_h);
    anim_retarget(&win->anim_scale, target_scale);
  } else {
    winmgr_init_mesh(win);
    anim_start_spring(&win->anim_scale, win->scale, target_scale, close_k, close_d);
    anim_start_spring(&win->anim_x, (float)win->x, (float)target_x, close_k, close_d);
    anim_start_spring(&win->anim_y, (float)win->y, (float)target_y, close_k, close_d);
    anim_start_spring(&win->anim_w, (float)win->width, (float)target_w, close_k, close_d);
    anim_start_spring(&win->anim_h, (float)win->height, (float)target_h, close_k, close_d);
  }

  // Kill any residual momentum so window doesn't fly off while fading
  win->vel_x = 0;
  win->vel_y = 0;
  win->is_animating = 1;

  // Don't kill ID yet - wait for animation to finish
}

void winmgr_close_active(void) {

  if (active_window) {
    winmgr_close_window(active_window);
    return;
  }

  // Fallback: search Z-order for top-most regular window
  extern int workspace_get_current(void);
  int cur_ws = workspace_get_current();
  for (int i = window_count - 1; i >= 0; i--) {
    int idx = window_z_order[i];
    if (idx < 0 || idx >= MAX_WINDOWS) continue;
    window_t *win = &windows[idx];
    if (win->id != 0 && win->fading_mode != 2 &&
        !win->is_minimized && win->workspace == cur_ws) {
      winmgr_close_window(win);
      return;
    }
  }
}

void winmgr_bring_to_front(window_t *win) {
  if (!win || (win->flags & WINDOW_FLAG_WIDGET))
    return;

  int z_idx = -1;
  int win_idx = (int)(win - windows);

  // Find where this window is in the Z-order
  for (int i = 0; i < window_count; i++) {
    if (window_z_order[i] == win_idx) {
      z_idx = i;
      break;
    }
  }

  if (z_idx < 0)
    return;

  // If already at front, just update active_window
  if (z_idx == window_count - 1) {
    active_window = win;
    return;
  }

  // Move this index to the end (top) of the Z-order array
  int temp_idx = window_z_order[z_idx];
  for (int i = z_idx; i < window_count - 1; i++) {
    window_z_order[i] = window_z_order[i + 1];
  }
  window_z_order[window_count - 1] = temp_idx;

  active_window = win;
  extern void startmenu_invalidate_glass(void);
  extern void sysmenu_invalidate_glass(void);
  startmenu_invalidate_glass();
  sysmenu_invalidate_glass();
}

void winmgr_cycle_window(void) {
  if (window_count <= 1)
    return;

  extern int workspace_get_current(void);
  int cur_ws = workspace_get_current();

  // Find the top-most window on this workspace
  int top_idx = -1;
  int z_pos = -1;
  for (int i = window_count - 1; i >= 0; i--) {
      int idx = window_z_order[i];
      if (idx < 0 || idx >= MAX_WINDOWS) continue;
      window_t *w = &windows[idx];
      if (w->id != 0 && (w->workspace == cur_ws || w->is_sticky)) {
          top_idx = idx;
          z_pos = i;
          break;
      }
  }

  if (z_pos <= 0) return; // Nothing to cycle

  // Move it to the bottom of the valid workspace windows
  // Shift other workspace windows up
  for (int i = z_pos; i > 0; i--) {
      window_z_order[i] = window_z_order[i - 1];
  }
  window_z_order[0] = top_idx;

  // Find the new top-most window on this workspace
  int new_top_idx = -1;
  for (int i = window_count - 1; i >= 0; i--) {
      int idx = window_z_order[i];
      if (idx < 0 || idx >= MAX_WINDOWS) continue;
      window_t *w = &windows[idx];
      if (w->id != 0 && (w->workspace == cur_ws || w->is_sticky)) {
          new_top_idx = idx;
          break;
      }
  }

  if (new_top_idx >= 0) {
      window_t *new_top = &windows[new_top_idx];
      if (new_top->id != 0 && !new_top->is_minimized &&
          !(new_top->flags & WINDOW_FLAG_WIDGET)) {
        active_window = new_top;
        new_top->is_minimized = 0;
        winmgr_bring_to_front(new_top);
      }
  }
}

void winmgr_handle_copy(void) {
  extern void print_serial(const char *);
  print_serial("KEYBOARD: Ctrl+C pressed.\n");
  if (active_window) {
    print_serial("WINMGR: Active window found.\n");
    if (active_window->on_copy) {
      print_serial("WINMGR: Dispatching to on_copy.\n");
      if (crash_guard_begin(active_window, active_window->owner_pid, "on_copy")) {
        crash_guard_end();
      } else {
        active_window->on_copy(active_window);
        crash_guard_end();
      }
    } else {
      print_serial("WINMGR: Active window has no on_copy handler.\n");
    }
  } else {
    print_serial("WINMGR: No active window for copy.\n");
  }
}

void winmgr_handle_cut(void) {
  extern void print_serial(const char *);
  print_serial("KEYBOARD: Ctrl+X pressed.\n");
  if (active_window) {
    if (active_window->on_cut) {
      print_serial("WINMGR: Dispatching to on_cut.\n");
      if (crash_guard_begin(active_window, active_window->owner_pid, "on_cut")) {
        crash_guard_end();
      } else {
        active_window->on_cut(active_window);
        crash_guard_end();
      }
    } else {
      print_serial("WINMGR: Active window has no on_cut handler.\n");
    }
  }
}

void winmgr_handle_paste(void) {
  extern void print_serial(const char *);
  print_serial("KEYBOARD: Ctrl+V pressed.\n");
  if (active_window) {
    if (active_window->on_paste) {
      print_serial("WINMGR: Dispatching to on_paste.\n");
      if (crash_guard_begin(active_window, active_window->owner_pid, "on_paste")) {
        crash_guard_end();
      } else {
        active_window->on_paste(active_window, clipboard_paste());
        crash_guard_end();
      }
    } else {
      print_serial("WINMGR: Active window has no on_paste handler.\n");
    }
  }
}

// ============================================================
// Linux-Style Dynamic Tiling & Window Management Engine
// ============================================================

wm_layout_t winmgr_get_layout(void) {
  return g_current_layout;
}

const char *winmgr_get_layout_name(void) {
  switch (g_current_layout) {
    case LAYOUT_FLOATING:     return "Floating";
    case LAYOUT_MASTER_STACK: return "Master & Stack";
    case LAYOUT_GRID:         return "Grid";
    case LAYOUT_TABBED:       return "Tabbed";
    case LAYOUT_MONOCLE:      return "Monocle";
    default:                  return "Unknown";
  }
}

const char *winmgr_get_layout_badge(void) {
  switch (g_current_layout) {
    case LAYOUT_FLOATING:     return "[FLT]";
    case LAYOUT_MASTER_STACK: return "[MST]";
    case LAYOUT_GRID:         return "[GRD]";
    case LAYOUT_TABBED:       return "[TAB]";
    case LAYOUT_MONOCLE:      return "[MNC]";
    default:                  return "[?]";
  }
}

void winmgr_set_layout(wm_layout_t layout) {
  if (layout < 0 || layout >= LAYOUT_COUNT)
    return;
  if (g_current_layout == layout)
    return;

  wm_layout_t old_layout = g_current_layout;
  g_current_layout = layout;

  print_serial("WINMGR: Layout changed to ");
  print_serial(winmgr_get_layout_name());
  print_serial("\n");

  if (old_layout == LAYOUT_FLOATING) {
    // Save floating geometry before entering tiling mode
    for (int i = 0; i < window_count; i++) {
      window_t *w = &windows[i];
      if (w->id != 0) {
        w->saved_x = w->x;
        w->saved_y = w->y;
        w->saved_w = w->width;
        w->saved_h = w->height;
      }
    }
  }

  if (layout == LAYOUT_FLOATING) {
    // Restore floating geometry with smooth spring animations
    for (int i = 0; i < window_count; i++) {
      window_t *w = &windows[i];
      if (w->id != 0 && !w->is_minimized && w->fading_mode != 2 &&
          !(w->flags & (WINDOW_FLAG_WIDGET | WINDOW_FLAG_FIXED_SIZE)) && !w->is_floating &&
          w->app_type != 1 && (w->title && strcmp(w->title, "Calculator") != 0)) {
        int rx = (w->saved_w > 100) ? w->saved_x : (screen_width - 640) / 2;
        int ry = (w->saved_h > 100) ? w->saved_y : (screen_height - 460) / 2;
        int rw = (w->saved_w > 100) ? w->saved_w : 640;
        int rh = (w->saved_h > 100) ? w->saved_h : 460;

        w->anim_mode = 3;
        w->vel_x = 0;
        w->vel_y = 0;
        start_window_spring(w, w->x, w->y, w->width, w->height, rx, ry, rw, rh,
                            SPRING_SNAPPY_K, SPRING_SNAPPY_D);
      }
    }
    extern int ui_dirty;
    ui_dirty = 1;
  } else {
    winmgr_tile_recalculate(1);
  }
}

void winmgr_cycle_layout(void) {
  wm_layout_t next = (g_current_layout + 1) % LAYOUT_COUNT;
  winmgr_set_layout(next);
}

void winmgr_toggle_floating(window_t *win) {
  if (!win || win->id == 0)
    return;

  if ((win->flags & WINDOW_FLAG_FIXED_SIZE) || win->app_type == 1 || (win->title && strcmp(win->title, "Calculator") == 0)) {
    win->is_floating = 1;
    return; // Calculator and fixed-size windows are permanently floating
  }

  win->is_floating = !win->is_floating;

  if (win->is_floating) {
    print_serial("WINMGR: Window set to FLOATING\n");
    int rx = (win->saved_w > 100) ? win->saved_x : (screen_width - 640) / 2;
    int ry = (win->saved_h > 100) ? win->saved_y : (screen_height - 460) / 2;
    int rw = (win->saved_w > 100) ? win->saved_w : 640;
    int rh = (win->saved_h > 100) ? win->saved_h : 460;

    win->anim_mode = 3;
    win->vel_x = 0;
    win->vel_y = 0;
    start_window_spring(win, win->x, win->y, win->width, win->height, rx, ry, rw, rh,
                        SPRING_SNAPPY_K, SPRING_SNAPPY_D);
  } else {
    print_serial("WINMGR: Window set to TILED\n");
    win->saved_x = win->x;
    win->saved_y = win->y;
    win->saved_w = win->width;
    win->saved_h = win->height;
  }

  if (g_current_layout != LAYOUT_FLOATING) {
    winmgr_tile_recalculate(1);
  }
}

void winmgr_promote_master(window_t *win) {
  if (!win || win->id == 0 || win->is_floating || (win->flags & WINDOW_FLAG_FIXED_SIZE) || win->app_type == 1 || (win->title && strcmp(win->title, "Calculator") == 0))
    return;

  winmgr_bring_to_front(win);
  if (g_current_layout != LAYOUT_FLOATING) {
    winmgr_tile_recalculate(1);
  }
}

void winmgr_adjust_master_ratio(float delta) {
  g_master_ratio += delta;
  if (g_master_ratio < 0.20f)
    g_master_ratio = 0.20f;
  if (g_master_ratio > 0.85f)
    g_master_ratio = 0.85f;

  if (g_current_layout == LAYOUT_MASTER_STACK) {
    winmgr_tile_recalculate(1);
  }
}

void winmgr_cycle_gaps(void) {
  if (g_outer_gap == 12) {
    g_outer_gap = 4;
    g_inner_gap = 4;
  } else if (g_outer_gap == 4) {
    g_outer_gap = 0;
    g_inner_gap = 0;
  } else {
    g_outer_gap = 12;
    g_inner_gap = 10;
  }

  if (g_current_layout != LAYOUT_FLOATING) {
    winmgr_tile_recalculate(1);
  }
}

int winmgr_get_gap_size(void) {
  return g_outer_gap;
}

void winmgr_tile_recalculate(int animate) {
  if (g_current_layout == LAYOUT_FLOATING)
    return;

  extern int workspace_get_current(void);
  int cur_ws = workspace_get_current();

  // 1. Gather all tileable windows on current workspace
  window_t *tiled[MAX_WINDOWS];
  int count = 0;

  // Topmost/active window is Master slot (index 0) if tileable
  if (active_window && active_window->id != 0 &&
      !active_window->is_minimized && active_window->fading_mode != 2 &&
      (active_window->workspace == cur_ws || active_window->is_sticky) &&
      !(active_window->flags & (WINDOW_FLAG_WIDGET | WINDOW_FLAG_FIXED_SIZE)) &&
      !active_window->is_floating &&
      active_window->app_type != 1 &&
      (active_window->title && strcmp(active_window->title, "Calculator") != 0)) {
    tiled[count++] = active_window;
  }

  // Add remaining visible workspace windows in Z-order
  for (int i = window_count - 1; i >= 0; i--) {
    int idx = window_z_order[i];
    if (idx < 0 || idx >= MAX_WINDOWS) continue;
    window_t *w = &windows[idx];
    if (w == active_window) continue;
    if (w->id == 0 || w->is_minimized || w->fading_mode == 2)
      continue;
    if (w->workspace != cur_ws && !w->is_sticky)
      continue;
    if (w->flags & (WINDOW_FLAG_WIDGET | WINDOW_FLAG_FIXED_SIZE))
      continue;
    if (w->is_floating)
      continue;
    if (w->app_type == 1 || (w->title && strcmp(w->title, "Calculator") == 0))
      continue;

    tiled[count++] = w;
  }

  if (count == 0)
    return;

  // 2. Usable Work Area (respects bottom dock clearance 125px)
  int shellbar_w = 0;
  int dock_reserved = 125; // dock is 90px + 25px offset + padding
  int top_margin = 8;

  int work_x = shellbar_w + g_outer_gap;
  int work_y = top_margin + g_outer_gap;
  int work_w = screen_width - shellbar_w - (2 * g_outer_gap);
  int work_h = screen_height - dock_reserved - top_margin - (2 * g_outer_gap);

  if (work_w < 150 || work_h < 150) {
    work_w = screen_width;
    work_h = screen_height;
    work_x = 0;
    work_y = 0;
  }

  // 3. Compute target rectangles for each window
  rect_t targets[MAX_WINDOWS];

  if (g_current_layout == LAYOUT_MONOCLE || g_current_layout == LAYOUT_TABBED) {
    int single_w = (int)(work_w * 0.88f);
    int single_x = work_x + (work_w - single_w) / 2;
    for (int i = 0; i < count; i++) {
      targets[i] = (rect_t){single_x, work_y, single_w, work_h};
    }
  } else if (g_current_layout == LAYOUT_MASTER_STACK) {
    if (count == 1) {
      int single_w = (int)(work_w * 0.88f);
      int single_x = work_x + (work_w - single_w) / 2;
      targets[0] = (rect_t){single_x, work_y, single_w, work_h};
    } else if (count == 2) {
      int mw = (int)((work_w - g_inner_gap) * 0.55f);
      int sw = work_w - g_inner_gap - mw;
      targets[0] = (rect_t){work_x, work_y, mw, work_h};
      targets[1] = (rect_t){work_x + mw + g_inner_gap, work_y, sw, work_h};
    } else if (count == 3) {
      int mw = (int)((work_w - g_inner_gap) * 0.55f);
      int sw = work_w - g_inner_gap - mw;
      int sh = (work_h - g_inner_gap) / 2;
      targets[0] = (rect_t){work_x, work_y, mw, work_h};
      targets[1] = (rect_t){work_x + mw + g_inner_gap, work_y, sw, sh};
      targets[2] = (rect_t){work_x + mw + g_inner_gap, work_y + sh + g_inner_gap, sw, work_h - sh - g_inner_gap};
    } else {
      // 4+ Windows: Adaptive Multi-Column Stack (prevents vertical ribbon squishing)
      int n_stack = count - 1;
      int stack_cols = (n_stack > 3) ? 2 : 1;

      int mw = (stack_cols == 2) ? (int)(work_w * 0.42f) : (int)((work_w - g_inner_gap) * 0.48f);
      int rem_w = work_w - mw - (stack_cols * g_inner_gap);
      int col_w = rem_w / stack_cols;
      targets[0] = (rect_t){work_x, work_y, mw, work_h};

      int win_idx = 1;
      for (int c = 0; c < stack_cols; c++) {
        int col_x = work_x + mw + g_inner_gap + c * (col_w + g_inner_gap);
        int wins_in_col = (n_stack / stack_cols) + (c < (n_stack % stack_cols) ? 1 : 0);
        int col_gaps = (wins_in_col > 1) ? (wins_in_col - 1) * g_inner_gap : 0;
        int col_avail_h = work_h - col_gaps;
        int win_h = col_avail_h / wins_in_col;
        int rem_h = col_avail_h % wins_in_col;

        int curr_y = work_y;
        for (int r = 0; r < wins_in_col; r++) {
          int h = win_h + (r < rem_h ? 1 : 0);
          targets[win_idx++] = (rect_t){col_x, curr_y, col_w, h};
          curr_y += h + g_inner_gap;
        }
      }
    }
  } else if (g_current_layout == LAYOUT_GRID) {
    if (count == 1) {
      int single_w = (int)(work_w * 0.88f);
      int single_x = work_x + (work_w - single_w) / 2;
      targets[0] = (rect_t){single_x, work_y, single_w, work_h};
    } else {
      int cols = 1;
      while (cols * cols < count)
        cols++;
      int rows = (count + cols - 1) / cols;

      int cell_w = (work_w - (cols - 1) * g_inner_gap) / cols;
      int cell_h = (work_h - (rows - 1) * g_inner_gap) / rows;

      for (int i = 0; i < count; i++) {
        int r = i / cols;
        int c = i % cols;
        int cx = work_x + c * (cell_w + g_inner_gap);
        int cy = work_y + r * (cell_h + g_inner_gap);
        int cw = cell_w;
        if (r == rows - 1 && (count % cols) != 0 && c == (count % cols) - 1) {
          cw = work_x + work_w - cx;
        }
        targets[i] = (rect_t){cx, cy, cw, cell_h};
      }
    }
  }

  // 4. Smooth Spring Animations (critically-damped, no chaotic bouncing)
  extern int disable_animations;
  for (int i = 0; i < count; i++) {
    window_t *w = tiled[i];
    rect_t t = targets[i];

    int need_retile = (w->x != t.x || w->y != t.y || w->width != t.w || w->height != t.h);
    if (w->is_animating && ((int)w->anim_x.end_val != t.x || (int)w->anim_y.end_val != t.y ||
                            (int)w->anim_w.end_val != t.w || (int)w->anim_h.end_val != t.h)) {
      need_retile = 1;
    }

    if (need_retile) {
      int cur_sx = w->is_animating ? (int)w->anim_x.current_val : w->x;
      int cur_sy = w->is_animating ? (int)w->anim_y.current_val : w->y;
      int cur_sw = w->is_animating ? (int)w->anim_w.current_val : w->width;
      int cur_sh = w->is_animating ? (int)w->anim_h.current_val : w->height;
      rect_t old_r = {cur_sx, cur_sy, cur_sw, cur_sh};
      if (cur_sw < 32) {
        cur_sx -= 16;
        cur_sw = 32;
      }
      if (cur_sh < 32) {
        cur_sy -= 16;
        cur_sh = 32;
      }

      // Update logical and surface dimensions immediately to match target tile.
      // Only reallocate/clear the backing surface when dimensions actually change
      // so an in-flight opening/restoring window isn't wiped mid-animation.
      w->width = t.w;
      w->height = t.h;
      if (!w->surface || w->surface_w != t.w || w->surface_h != t.h) {
        winmgr_resize_surface(w, t.w, t.h);
      }

      if (animate && !disable_animations) {
        int was_opening_scale = (w->is_animating && w->anim_scale.active);
        w->is_snapped = 0;
        w->is_maximized = 0;
        w->anim_mode = 3; // Smooth scaled blend spring
        w->vel_x = 0;
        w->vel_y = 0;
        start_window_spring(w, cur_sx, cur_sy, cur_sw, cur_sh,
                            t.x, t.y, t.w, t.h,
                            550.0f, 52.0f);
        if (!was_opening_scale && w->anim_scale.current_val < 0.99f) {
          w->anim_scale.current_val = 1.0f;
          w->anim_scale.end_val = 1.0f;
          w->anim_scale.active = 0;
        }
      } else {
        w->x = t.x;
        w->y = t.y;
      }
      w->needs_redraw = 1;
      compositor_invalidate_union_rect(old_r, t, 8);
    }
  }

  extern int ui_dirty;
  ui_dirty = 1;
}

void winmgr_focus_next_tile(int direction) {
  if (g_current_layout == LAYOUT_FLOATING) {
    winmgr_cycle_window();
    return;
  }

  extern int workspace_get_current(void);
  int cur_ws = workspace_get_current();

  window_t *tiled[MAX_WINDOWS];
  int count = 0;
  int curr_idx = -1;

  for (int i = 0; i < window_count; i++) {
    int idx = window_z_order[i];
    if (idx < 0 || idx >= MAX_WINDOWS) continue;
    window_t *w = &windows[idx];
    if (w->id == 0 || w->is_minimized || w->fading_mode == 2 ||
        w->is_floating || (w->flags & (WINDOW_FLAG_WIDGET | WINDOW_FLAG_FIXED_SIZE)) ||
        w->app_type == 1 || (w->title && strcmp(w->title, "Calculator") == 0))
      continue;
    if (w->workspace != cur_ws && !w->is_sticky)
      continue;

    if (w == active_window) {
      curr_idx = count;
    }
    tiled[count++] = w;
  }

  if (count <= 1)
    return;

  int next_idx;
  if (curr_idx < 0) {
    next_idx = 0;
  } else {
    next_idx = (curr_idx + direction + count) % count;
  }

  winmgr_bring_to_front(tiled[next_idx]);
  if (g_current_layout == LAYOUT_TABBED || g_current_layout == LAYOUT_MONOCLE) {
    winmgr_tile_recalculate(1);
  }
}

void winmgr_swap_tile(int direction) {
  if (g_current_layout == LAYOUT_FLOATING || !active_window)
    return;

  extern int workspace_get_current(void);
  int cur_ws = workspace_get_current();

  int z_active = -1;
  for (int i = 0; i < window_count; i++) {
    int idx = window_z_order[i];
    if (idx < 0 || idx >= MAX_WINDOWS) continue;
    if (&windows[idx] == active_window) {
      z_active = i;
      break;
    }
  }

  if (z_active < 0)
    return;

  int target_z = -1;
  if (direction > 0) {
    for (int i = z_active + 1; i < window_count; i++) {
      int idx = window_z_order[i];
      if (idx < 0 || idx >= MAX_WINDOWS) continue;
      window_t *w = &windows[idx];
      if (w->id != 0 && !w->is_minimized && !w->is_floating &&
          !(w->flags & (WINDOW_FLAG_WIDGET | WINDOW_FLAG_FIXED_SIZE)) &&
          w->app_type != 1 && (w->title && strcmp(w->title, "Calculator") != 0) &&
          (w->workspace == cur_ws || w->is_sticky)) {
        target_z = i;
        break;
      }
    }
  } else {
    for (int i = z_active - 1; i >= 0; i--) {
      int idx = window_z_order[i];
      if (idx < 0 || idx >= MAX_WINDOWS) continue;
      window_t *w = &windows[idx];
      if (w->id != 0 && !w->is_minimized && !w->is_floating &&
          !(w->flags & (WINDOW_FLAG_WIDGET | WINDOW_FLAG_FIXED_SIZE)) &&
          w->app_type != 1 && (w->title && strcmp(w->title, "Calculator") != 0) &&
          (w->workspace == cur_ws || w->is_sticky)) {
        target_z = i;
        break;
      }
    }
  }

  if (target_z >= 0) {
    int temp = window_z_order[z_active];
    window_z_order[z_active] = window_z_order[target_z];
    window_z_order[target_z] = temp;
    winmgr_tile_recalculate(1);
  }
}
