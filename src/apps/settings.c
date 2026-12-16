#include "settings.h"
#include "../drivers/wifi.h"
#include "../kernel/config.h"
#include "../kernel/string.h"
#include "../kernel/theme.h"
#include "../kernel/window.h"
#include "../kernel/ui_layout.h"
#include "../kernel/image.h"
#include "../fs/fs.h"
#include "../drivers/bluetooth/bt_core.h"
#include "../gui/explorer_icons.h"
#include "settings_icons_data.h"

extern void compositor_invalidate_rect(int x, int y, int w, int h);
extern int screen_width, screen_height;
extern window_t windows[];
extern int window_count;
extern void desktop_invalidate(void);
extern void desktop_draw(void);
#include <stddef.h>

static int get_sidebar_width(void) {
    int fs = ui_get_font_scale();
    // Benchmark: icon (24) + gap (12) + text width + margins
    return 36 + ui_measure_text_width("Personalization", fs) + 60;
}
static int get_cx(void) {
    return get_sidebar_width() + 30;
}
extern void *kmalloc(size_t size);
extern void kfree(void *ptr);
extern void print_serial(const char *s);
extern void k_itoa(int n, char *s);



#define PB 0
#define PWALL 1
#define PT 2
#define PC 3
#define PD 4
#define PW 5
#define PF 6
#define PCONN 7
#define NP 8
#define PA 98
#define PE 99

// Colors
#define C0 0xFF202020
#define C1 0xFF2D2D2D
#define C2 0xFF383838
#define CW 0xFFFFFFFF
#define CG 0xFF999999
#define CD 0xFF666666
#define CA 0xFF0078D4
#define CS 0xFF3D3D3D

typedef struct {
  int page, hover;
  char pw[32];
  int pwc, wp, th, di, filter, icon_int, bg_int;
  int dragging_icon, dragging_bg;
  int show_clock, show_calendar;
  int pinned[32];
  int num_pinned;
  int scroll_y, tz;
  int mx, my;
  int auto_hide_taskbar;
  int show_sysmon;
  int sel_res;
  int font_size, font_style;
  int picker_open;
  int dropdown_open; // 0 = none, 1 = Color Mode, 2 = Icon Filter
  animation_t anim_toggles[64];
  animation_t flash_toggles[64];
  animation_t page_anim;
  animation_t tab_anim_y;
  animation_t carousel_anim;
  int last_hover_tab;
  int last_hover_picker;
  int last_hover_dropdown;
  int last_hover_card;
  int conn_subpage; // 0 = Connections Overview, 1 = Bluetooth Dedicated View
  int wifi_enabled;
  int bt_scan_anim_phase;
  uint32_t subpage_open_tick;
  uint32_t scan_click_tick;
  int wp_order[4];
  int carousel_shift;
  int apply_feedback_ticks;
  int wifi_pwd_open;
  char wifi_pwd_ssid[33];
  char wifi_pwd_buf[65];
  int wifi_pwd_len;
} sstate_t;

extern uint32_t get_timer_ticks(void);

static window_t *settings_win = NULL;

int settings_is_animating(void) {
  if (!settings_win || settings_win->id == 0) return 0;
  sstate_t *s = (sstate_t *)settings_win->user_data;
  if (!s) return 0;
  if (s->page_anim.active || s->tab_anim_y.active || s->carousel_anim.active) return 1;
  for (int i = 0; i < 64; i++) {
    if (s->anim_toggles[i].active || s->flash_toggles[i].active) return 1;
  }
  if (s->page == PCONN && bt_is_scanning()) return 1;
  return 0;
}

/* --- Color and Liquid Glass Blur Helpers (Lockscreen Inspired) --- */

static inline uint32_t settings_blend_color(uint32_t src, uint32_t dst, uint8_t alpha) {
  if (alpha >= 255) return src;
  if (alpha <= 0) return dst;
  uint32_t inv_a = 255 - alpha;
  uint32_t r = (((src >> 16) & 0xFF) * alpha + ((dst >> 16) & 0xFF) * inv_a + 128) >> 8;
  uint32_t g = (((src >> 8) & 0xFF) * alpha + ((dst >> 8) & 0xFF) * inv_a + 128) >> 8;
  uint32_t b = ((src & 0xFF) * alpha + (dst & 0xFF) * inv_a + 128) >> 8;
  return 0xFF000000 | (r << 16) | (g << 8) | b;
}

static void settings_draw_rounded_rect_outline(window_t *win, int x, int y, int w, int h, int r, uint32_t color) {
  if (!win || !win->surface || w <= 0 || h <= 0) return;
  uint8_t tr = (color >> 16) & 0xFF;
  uint8_t tg = (color >> 8) & 0xFF;
  uint8_t tb = color & 0xFF;
  uint8_t alpha = (color >> 24) & 0xFF;
  if (alpha == 0) alpha = 255;

  int r_outer2 = r * r;
  int r_inner2 = (r > 1) ? (r - 1) * (r - 1) : 0;
  int sw = win->surface_w;
  int sh = win->surface_h;

  for (int j = 0; j < h; j++) {
    int py = y + j;
    if (py < 32 || py >= sh) continue;
    uint32_t *row = &win->surface[py * sw];

    for (int i = 0; i < w; i++) {
      int px = x + i;
      if (px < 0 || px >= sw) continue;

      int is_edge = 0;
      if (i < r && j < r) { // TL
        int dx = r - 1 - i, dy = r - 1 - j;
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (i >= w - r && j < r) { // TR
        int dx = i - (w - r), dy = r - 1 - j;
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (i < r && j >= h - r) { // BL
        int dx = r - 1 - i, dy = j - (h - r);
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (i >= w - r && j >= h - r) { // BR
        int dx = i - (w - r), dy = j - (h - r);
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else {
        if (i == 0 || i == w - 1 || j == 0 || j == h - 1) is_edge = 1;
      }

      if (is_edge) {
        uint32_t bg = row[px];
        uint8_t br = (bg >> 16) & 0xFF;
        uint8_t bgg = (bg >> 8) & 0xFF;
        uint8_t bb = bg & 0xFF;

        uint32_t nr = (tr * alpha + br * (255 - alpha)) >> 8;
        uint32_t ng = (tg * alpha + bgg * (255 - alpha)) >> 8;
        uint32_t nb = (tb * alpha + bb * (255 - alpha)) >> 8;
        row[px] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
      }
    }
  }
}

static void settings_draw_liquid_glass_card(window_t *win, sstate_t *s, int rx, int ry, int rw, int rh, uint32_t bg_col, uint32_t hov_col, uint32_t border_col, int radius) {
  if (!win || !win->surface || rw <= 0 || rh <= 0) return;
  if (rx >= win->width || rx + rw <= 0 || ry >= win->height || ry + rh <= 32) return;

  int is_hover = (s && s->mx >= rx && s->mx < rx + rw && s->my >= ry && s->my < ry + rh);
  uint32_t fill_col = (hov_col != bg_col && is_hover) ? hov_col : bg_col;

  uint32_t card_pixel = 0xFF000000 | (fill_col & 0x00FFFFFF);

  int r2 = radius * radius;
  int sw = win->surface_w;
  int sh = win->surface_h;

  for (int j = 0; j < rh; j++) {
    int py = ry + j;
    if (py < 32 || py >= sh) continue;
    uint32_t *row = &win->surface[py * sw];

    for (int i = 0; i < rw; i++) {
      int px = rx + i;
      if (px < 0 || px >= sw) continue;

      int inside = 1;
      if (i < radius && j < radius) {
        int dx = radius - 1 - i, dy = radius - 1 - j;
        if (dx * dx + dy * dy > r2) inside = 0;
      } else if (i >= rw - radius && j < radius) {
        int dx = i - (rw - radius), dy = radius - 1 - j;
        if (dx * dx + dy * dy > r2) inside = 0;
      } else if (i < radius && j >= rh - radius) {
        int dx = radius - 1 - i, dy = j - (rh - radius);
        if (dx * dx + dy * dy > r2) inside = 0;
      } else if (i >= rw - radius && j >= rh - radius) {
        int dx = i - (rw - radius), dy = j - (rh - radius);
        if (dx * dx + dy * dy > r2) inside = 0;
      }

      if (inside) {
        row[px] = card_pixel;
      }
    }
  }

  uint32_t outline_col;
  if (hov_col != bg_col && is_hover) {
    outline_col = 0xFF3B82F6;
  } else {
    outline_col = border_col ? (0xFF000000 | border_col) : 0xFF2A2A2A;
  }
  settings_draw_rounded_rect_outline(win, rx, ry, rw, rh, radius, outline_col);
}

static void settings_draw_grouped_row(window_t *win, sstate_t *s, int rx, int ry, int rw, int rh,
                                      int round_top, int round_bottom,
                                      uint32_t bg_col, uint32_t hov_col, uint32_t border_col, int radius) {
  if (!win || !win->surface || rw <= 0 || rh <= 0) return;
  if (rx >= win->width || rx + rw <= 0 || ry >= win->height || ry + rh <= 32) return;

  int is_hover = (s && s->mx >= rx && s->mx < rx + rw && s->my >= ry && s->my < ry + rh);
  uint32_t fill_col = (hov_col != bg_col && is_hover) ? hov_col : bg_col;
  uint32_t card_pixel = 0xFF000000 | (fill_col & 0x00FFFFFF);

  int r2 = radius * radius;
  int sw = win->surface_w;
  int sh = win->surface_h;

  for (int j = 0; j < rh; j++) {
    int py = ry + j;
    if (py < 32 || py >= sh) continue;
    uint32_t *row = &win->surface[py * sw];

    for (int i = 0; i < rw; i++) {
      int px = rx + i;
      if (px < 0 || px >= sw) continue;

      int inside = 1;
      if (round_top && i < radius && j < radius) { // TL
        int dx = radius - 1 - i, dy = radius - 1 - j;
        if (dx * dx + dy * dy > r2) inside = 0;
      } else if (round_top && i >= rw - radius && j < radius) { // TR
        int dx = i - (rw - radius), dy = radius - 1 - j;
        if (dx * dx + dy * dy > r2) inside = 0;
      } else if (round_bottom && i < radius && j >= rh - radius) { // BL
        int dx = radius - 1 - i, dy = j - (rh - radius);
        if (dx * dx + dy * dy > r2) inside = 0;
      } else if (round_bottom && i >= rw - radius && j >= rh - radius) { // BR
        int dx = i - (rw - radius), dy = j - (rh - radius);
        if (dx * dx + dy * dy > r2) inside = 0;
      }

      if (inside) {
        row[px] = card_pixel;
      }
    }
  }

  // Draw border outline around outer edges
  uint32_t outline_col = border_col ? (0xFF000000 | border_col) : 0xFF484D5C;
  int r_outer2 = radius * radius;
  int r_inner2 = (radius > 1) ? (radius - 1) * (radius - 1) : 0;

  for (int j = 0; j < rh; j++) {
    int py = ry + j;
    if (py < 32 || py >= sh) continue;
    uint32_t *row = &win->surface[py * sw];

    for (int i = 0; i < rw; i++) {
      int px = rx + i;
      if (px < 0 || px >= sw) continue;

      int is_edge = 0;
      if (round_top && i < radius && j < radius) {
        int dx = radius - 1 - i, dy = radius - 1 - j;
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (round_top && i >= rw - radius && j < radius) {
        int dx = i - (rw - radius), dy = radius - 1 - j;
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (round_bottom && i < radius && j >= rh - radius) {
        int dx = radius - 1 - i, dy = j - (rh - radius);
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (round_bottom && i >= rw - radius && j >= rh - radius) {
        int dx = i - (rw - radius), dy = j - (rh - radius);
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else {
        if (i == 0 || i == rw - 1) is_edge = 1;
        if (j == 0 || j == rh - 1) is_edge = 1;
      }

      if (is_edge) {
        row[px] = outline_col;
      }
    }
  }
}

static void settings_render_window_background(window_t *win, const theme_t *theme) {
  if (!win || !win->surface) return;

  int sw = win->surface_w;
  int sh = win->surface_h;
  int sb_w = get_sidebar_width();

  if (sw <= 0 || sh <= 32) return;

  int is_light = (theme && theme->bg == 0xFFF5F5F5);

  uint32_t sidebar_color = is_light ? 0xFFE2E4EC : 0xFF000000;
  uint32_t content_color = is_light ? 0xFFFFFFFF : 0xFF0F101E;
  uint32_t sep_color = is_light ? 0xFFCCCCCC : 0xFF000000;

  for (int y = 32; y < sh; y++) {
    uint32_t *row = &win->surface[y * sw];

    int end_sb = (sb_w < sw) ? sb_w : sw;
    for (int x = 0; x < end_sb; x++) {
      row[x] = sidebar_color;
    }
    if (sb_w > 0 && sb_w < sw) {
      row[sb_w - 1] = sep_color;
    }
    for (int x = end_sb; x < sw; x++) {
      row[x] = content_color;
    }
  }
}

#define DRAW_HOVER(win, s, rx, ry, rw, rh, bg_col, hov_col) \
  do { \
    if ((s)->mx >= (rx) && (s)->mx < (rx) + (rw) && (s)->my >= (ry) && (s)->my < (ry) + (rh)) \
      winmgr_fill_rect((win), (rx), (ry), (rw), (rh), (hov_col)); \
    else \
      winmgr_fill_rect((win), (rx), (ry), (rw), (rh), (bg_col)); \
  } while(0)

#define DRAW_ROUNDED_CARD(win, s, rx, ry, rw, rh, bg_col, hov_col, border_col) \
  settings_draw_liquid_glass_card((win), (s), (rx), (ry), (rw), (rh), (bg_col), (hov_col), (border_col), 12)

#define DRAW_ROUNDED_HOVER(win, s, rx, ry, rw, rh, bg_col, hov_col, r) \
  settings_draw_liquid_glass_card((win), (s), (rx), (ry), (rw), (rh), (bg_col), (hov_col), 0, (r))

uint32_t *wp_thumbs[4] = {0};
#define TH_W 480
#define TH_H 300

void load_wp_thumbs(int incremental) {
  static int loading = 0;
  if (loading) return;
  loading = 1;

  static int thumbs_dir_checked = 0;
  if (!thumbs_dir_checked) {
    fs_mkdir("/THUMBS");
    thumbs_dir_checked = 1;
  }

  for (int i = 0; i < 4; i++) {
    if (wp_thumbs[i]) continue;

    char cache_path[32];
    char idx[4];
    k_itoa(i + 1, idx);
    
    // 1. TRY PRE-GENERATED THUMB (from build script, in root)
    strcpy(cache_path, "/W");
    strcat(cache_path, idx);
    strcat(cache_path, "THUMB.RAW");

    file_entry_t *cf = fs_find(cache_path);
    if (!cf && cache_path[0] == '/') {
        cf = fs_find(cache_path + 1);
    }
    if (!cf) {
        // 2. TRY SYSTEM CACHE (in /THUMBS/)
        strcpy(cache_path, "/THUMBS/WALL");
        strcat(cache_path, idx);
        strcat(cache_path, ".RAW");
        cf = fs_find(cache_path);
        if (!cf && cache_path[0] == '/') {
            cf = fs_find(cache_path + 1);
        }
    }

    if (cf && cf->size == TH_W * TH_H * 4) {
      uint32_t *cached = (uint32_t *)kmalloc(TH_W * TH_H * 4);
      if (cached) {
        if (fs_read(cache_path, (uint8_t *)cached) > 0) {
          wp_thumbs[i] = cached;
          print_serial("SETTINGS: Instant Load from CACHE: ");
          print_serial(cache_path);
          print_serial("\n");
          if (incremental) { loading = 0; return; }
          continue;
        }
        kfree(cached);
      }
    }

    // Cache miss... (unchanged)
    char path[32];
    strcpy(path, "/WALL");
    strcat(path, idx);
    strcat(path, ".JPG");

    file_entry_t *f = fs_find(path);
    if (!f) {
      strcpy(path, "/wall");
      strcat(path, idx);
      strcat(path, ".jpg");
      f = fs_find(path);
    }
    
    if (f) {
      uint8_t *raw = (uint8_t *)kmalloc(f->size + 16);
      if (raw) {
        int rs = fs_read(path, raw);
        if (rs > 0) {
          int iw, ih, in;
          unsigned char *pixels = stbi_load_from_memory(raw, rs, &iw, &ih, &in, 4);
          if (pixels) {
            uint32_t *cached = (uint32_t *)kmalloc(TH_W * TH_H * 4);
            if (cached) {
              uint32_t *p32 = (uint32_t *)pixels;
              for (int py = 0; py < TH_H; py++) {
                for (int px = 0; px < TH_W; px++) {
                  int gx = (px * iw << 8) / TH_W;
                  int gy = (py * ih << 8) / TH_H;
                  int sx = gx >> 8;
                  int sy = gy >> 8;
                  int fx = gx & 0xFF;
                  int fy = gy & 0xFF;
                  if (sx >= iw - 1) sx = iw - 2;
                  if (sy >= ih - 1) sy = ih - 2;
                  uint32_t c00 = p32[sy * iw + sx];
                  uint32_t c10 = p32[sy * iw + sx + 1];
                  uint32_t c01 = p32[(sy + 1) * iw + sx];
                  uint32_t c11 = p32[(sy + 1) * iw + sx + 1];
                  int w00 = (256 - fx) * (256 - fy), w10 = fx * (256 - fy), w01 = (256 - fx) * fy, w11 = fx * fy;
                  uint8_t r = ((c00 & 0xFF) * w00 + (c10 & 0xFF) * w10 + (c01 & 0xFF) * w01 + (c11 & 0xFF) * w11) >> 16;
                  uint8_t g = (((c00 >> 8) & 0xFF) * w00 + ((c10 >> 8) & 0xFF) * w10 + ((c01 >> 8) & 0xFF) * w01 + ((c11 >> 8) & 0xFF) * w11) >> 16;
                  uint8_t b = (((c00 >> 16) & 0xFF) * w00 + ((c10 >> 16) & 0xFF) * w10 + ((c01 >> 16) & 0xFF) * w01 + ((c11 >> 16) & 0xFF) * w11) >> 16;
                  uint8_t a = (((c00 >> 24) & 0xFF) * w00 + ((c10 >> 24) & 0xFF) * w10 + ((c01 >> 24) & 0xFF) * w01 + ((c11 >> 24) & 0xFF) * w11) >> 16;
                  cached[py * TH_W + px] = (a << 24) | (r << 16) | (g << 8) | b;
                }
              }
              wp_thumbs[i] = cached;
              fs_write(cache_path, (uint8_t *)cached, TH_W * TH_H * 4);
            }
            stbi_image_free(pixels);
          }
        }
        kfree(raw);
      }
    }
    if (incremental) { loading = 0; return; }
  }
  loading = 0;
}




extern void winmgr_draw_char_scaled(window_t *win, int x, int y, char c, uint32_t color, int scale);
extern int ttf_get_default_font(void);
extern void ttf_draw_text_size_style(void *win_ptr, int font_slot, float font_size, int x, int y, const char *text, uint32_t color, int bold);
extern int ttf_text_width_size_style(int font_slot, float font_size, const char *text, int bold);

static void draw_text_spaced(window_t *win, int x, int y, const char *text, uint32_t color, int scale, int spacing) {
    if (!win || !text) return;
    int fs = ui_get_font_scale();
    // Dynamic proportional scaling with system font scale:
    // Normal (fs=16) -> 1.0x, Large (fs=20) -> 1.25x, XL (fs=24) -> 1.5x
    int effective_scale = (scale * fs + 8) / 16;
    if (effective_scale < 10) effective_scale = 10;

    int default_font = ttf_get_default_font();
    if (default_font >= 0) {
        // Headings (scale >= 18) or global bold are drawn with crisp bold weight
        int is_bold = (scale >= 18 || global_config.font_style == 1);
        ttf_draw_text_size_style((void*)win, default_font, (float)effective_scale, x, y, text, color, is_bold);
        return;
    }

    // Fallback if TTF not loaded
    int cur_x = x;
    extern int font_get_width_16(unsigned char c);
    while (*text) {
        unsigned char c = (unsigned char)*text++;
        if (c == ' ') {
            int space_w = (effective_scale >= 10) ? ((7 * effective_scale + 8) / 16) : ((effective_scale * 3) / 4);
            if (space_w < 4) space_w = 4;
            cur_x += space_w;
            continue;
        }
        winmgr_draw_char_scaled(win, cur_x, y, c, color, effective_scale);
        int cw = (effective_scale >= 10) ? ((font_get_width_16(c) * effective_scale + 8) / 16) : effective_scale;
        if (cw < 1) cw = 1;
        cur_x += cw + 1;
    }
}

static inline uint32_t toggle_blend_pixel(uint32_t dst, uint32_t src, uint8_t a) {
  if (a == 0) return dst;
  if (a == 255) return src | 0xFF000000;
  uint32_t sr = (src >> 16) & 0xFF, sg = (src >> 8) & 0xFF, sb = src & 0xFF;
  uint32_t dr = (dst >> 16) & 0xFF, dg = (dst >> 8) & 0xFF, db = dst & 0xFF;
  uint32_t r = dr + (((sr - dr) * a) >> 8);
  uint32_t g = dg + (((sg - dg) * a) >> 8);
  uint32_t b = db + (((sb - db) * a) >> 8);
  return 0xFF000000 | (r << 16) | (g << 8) | b;
}

static inline int toggle_fast_isqrt(int n) {
  if (n <= 0) return 0;
  int x = n;
  int y = (x + 1) / 2;
  while (y < x) {
    x = y;
    y = (x + n / x) / 2;
  }
  return x;
}

static void draw_animated_toggle(window_t *win, int x, int y, int state, animation_t *anim, animation_t *flash) {
    if (!anim->active && anim->current_val != (float)state) {
        if (anim->duration == 0.0f && anim->current_val == 0.0f && anim->start_val == 0.0f) {
            anim_init_val(anim, (float)state);
            anim->duration = 1.0f; // mark initialized
            if (flash) anim_init_val(flash, 0.0f);
        } else {
            anim_start_spring(anim, anim->current_val, (float)state, 400.0f, 30.0f);
            if (flash) anim_start_spring(flash, 1.0f, 0.0f, 150.0f, 15.0f);
        }
    }
    
    anim_tick(anim, 0.016f);
    if (anim->active) {
        win->needs_redraw = 1;
        compositor_invalidate_rect(win->x, win->y, win->width, win->height);
    }
    
    if (flash) {
        anim_tick(flash, 0.016f);
        if (flash->active) {
            win->needs_redraw = 1;
            compositor_invalidate_rect(win->x, win->y, win->width, win->height);
        }
    }

    float p = anim->current_val;
    if (p < 0.0f) p = 0.0f;
    if (p > 1.0f) p = 1.0f;
    
    uint32_t bg_off = 0xFF252832;
    uint32_t bg_on = 0xFF3B82F6;
    
    int r = ((bg_off >> 16) & 0xFF) + (int)((((bg_on >> 16) & 0xFF) - ((bg_off >> 16) & 0xFF)) * p);
    int g = ((bg_off >> 8) & 0xFF) + (int)((((bg_on >> 8) & 0xFF) - ((bg_off >> 8) & 0xFF)) * p);
    int b = (bg_off & 0xFF) + (int)(((bg_on & 0xFF) - (bg_off & 0xFF)) * p);
    
    float flash_val = flash ? flash->current_val : 0.0f;
    if (flash_val > 0.0f) {
        r = (int)(r + (255 - r) * flash_val * 0.4f);
        g = (int)(g + (255 - g) * flash_val * 0.4f);
        b = (int)(b + (255 - b) * flash_val * 0.4f);
        if (r > 255) r = 255;
        if (g > 255) g = 255;
        if (b > 255) b = 255;
    }
    uint32_t current_bg = 0xFF000000 | (r << 16) | (g << 8) | b;

    // Distinct slate border for untoggled state so it is clearly visible against dark cards
    uint32_t bd_off = 0xFF6E768A;
    uint32_t bd_on = 0xFF3B82F6;
    int bdr = ((bd_off >> 16) & 0xFF) + (int)((((bd_on >> 16) & 0xFF) - ((bd_off >> 16) & 0xFF)) * p);
    int bdg = ((bd_off >> 8) & 0xFF) + (int)((((bd_on >> 8) & 0xFF) - ((bd_off >> 8) & 0xFF)) * p);
    int bdb = (bd_off & 0xFF) + (int)(((bd_on & 0xFF) - (bd_off & 0xFF)) * p);
    uint32_t current_bd = 0xFF000000 | (bdr << 16) | (bdg << 8) | bdb;

    if (!win || !win->surface) return;

    int tw = 52, th = 28;
    int r_fp = 14 * 256;
    int cx1_fp = (x + 14) * 256;
    int cx2_fp = (x + tw - 14) * 256;
    int cy_fp = (y + 14) * 256;
    int border_w_fp = (int)(1.5f * 256);

    // Knob: diameter 20 (radius 10), travel from x+4 to x+28
    int kcx_fp = (int)((x + 14.0f + 24.0f * p) * 256.0f);
    int kcy_fp = (y + 14) * 256;
    int kr_fp = 10 * 256;

    int sw = win->surface_w;
    int sh = win->surface_h;

    for (int j = 0; j < th; j++) {
        int py = y + j;
        if (py < 32 || py >= sh) continue;
        int py_fp = py * 256 + 128;
        int dy_fp = py_fp - cy_fp;
        int kdy_fp = py_fp - kcy_fp;
        uint32_t *row = &win->surface[py * sw];

        for (int i = 0; i < tw; i++) {
            int px = x + i;
            if (px < 0 || px >= sw) continue;
            int px_fp = px * 256 + 128;

            int clamped_x = px_fp < cx1_fp ? cx1_fp : (px_fp > cx2_fp ? cx2_fp : px_fp);
            int dx_fp = px_fp - clamped_x;
            int d_fp = toggle_fast_isqrt(dx_fp * dx_fp + dy_fp * dy_fp);

            int diff_outer = r_fp - d_fp;
            if (diff_outer <= -128) continue;
            int alpha_outer = diff_outer >= 128 ? 255 : (diff_outer + 128);

            int inner_edge = r_fp - border_w_fp;
            int diff_inner = inner_edge - d_fp;
            int border_alpha;
            if (diff_inner <= -128) {
                border_alpha = 255;
            } else if (diff_inner >= 128) {
                border_alpha = 0;
            } else {
                border_alpha = 128 - diff_inner;
            }

            uint32_t track_col = toggle_blend_pixel(current_bg, current_bd, (uint8_t)border_alpha);

            int kdx_fp = px_fp - kcx_fp;
            int kd_fp = toggle_fast_isqrt(kdx_fp * kdx_fp + kdy_fp * kdy_fp);
            int k_diff = kr_fp - kd_fp;

            uint32_t final_col;
            if (k_diff >= 128) {
                final_col = 0xFFFFFFFF;
            } else if (k_diff > -128) {
                int k_alpha = k_diff + 128;
                final_col = toggle_blend_pixel(track_col, 0xFFFFFFFF, (uint8_t)k_alpha);
            } else {
                final_col = track_col;
            }

            row[px] = toggle_blend_pixel(row[px], final_col, (uint8_t)alpha_outer);
        }
    }
    winmgr_invalidate_rect(win, x, y, tw, th);
}

static void apply_config(sstate_t *s);

static int measure_text_spaced(const char *text, int scale, int spacing) {
  if (!text) return 0;
  int fs = ui_get_font_scale();
  int effective_scale = (scale * fs + 8) / 16;
  if (effective_scale < 10) effective_scale = 10;

  int default_font = ttf_get_default_font();
  if (default_font >= 0) {
    int is_bold = (scale >= 18 || global_config.font_style == 1);
    return ttf_text_width_size_style(default_font, (float)effective_scale, text, is_bold);
  }

  int cur_x = 0;
  extern int font_get_width_16(unsigned char c);
  while (*text) {
    unsigned char c = (unsigned char)*text++;
    if (c == ' ') {
      int space_w = (effective_scale >= 10) ? ((7 * effective_scale + 8) / 16) : ((effective_scale * 3) / 4);
      if (space_w < 4) space_w = 4;
      cur_x += space_w;
      continue;
    }
    int cw = (effective_scale >= 10) ? ((font_get_width_16(c) * effective_scale + 8) / 16) : effective_scale;
    if (cw < 1) cw = 1;
    cur_x += cw + 1;
  }
  return cur_x;
}

static void draw_text_bold(window_t *win, int x, int y, const char *text, uint32_t color, int scale, int spacing) {
  if (!win || !text) return;
  int fs = ui_get_font_scale();
  int effective_scale = (scale * fs + 8) / 16;
  if (effective_scale < 10) effective_scale = 10;

  int default_font = ttf_get_default_font();
  if (default_font >= 0) {
    ttf_draw_text_size_style((void*)win, default_font, (float)effective_scale, x, y, text, color, 1);
    return;
  }
  draw_text_spaced(win, x, y, text, color, scale, spacing);
  draw_text_spaced(win, x + 1, y, text, color, scale, spacing);
}

static void draw_thumb_rounded(window_t *win, int x, int y, int w, int h, int r, int index) {
  if (w <= 0 || h <= 0) return;
  if (!win || !win->surface) return;
  int sb_w = get_sidebar_width();
  int sw = (win->surface_w > 0) ? win->surface_w : win->width;
  int sh = (win->surface_h > 0) ? win->surface_h : win->height;

  if (x + w <= sb_w || x >= sw || y + h <= 32 || y >= sh) return;

  int wp_idx = (index >= 0 && index < 4) ? index : 0;
  uint32_t *data = wp_thumbs[wp_idx];
  uint32_t *target = win->surface;
  int r2 = r * r;

  for (int py = 0; py < h; py++) {
    int dy = y + py;
    if (dy < 32 || dy >= sh) continue;

    int gy = (py * TH_H << 8) / h;
    int sy = gy >> 8;
    int fy = gy & 0xFF;
    if (sy >= TH_H - 1) sy = TH_H - 2;

    uint32_t *row = &target[dy * sw];

    for (int px = 0; px < w; px++) {
      int dx = x + px;
      if (dx < sb_w || dx >= sw) continue;

      // Rounded corner check
      int inside = 1;
      if (px < r && py < r) {
        int cx = r - 1 - px, cy = r - 1 - py;
        if (cx * cx + cy * cy > r2) inside = 0;
      } else if (px >= w - r && py < r) {
        int cx = px - (w - r), cy = r - 1 - py;
        if (cx * cx + cy * cy > r2) inside = 0;
      } else if (px < r && py >= h - r) {
        int cx = r - 1 - px, cy = py - (h - r);
        if (cx * cx + cy * cy > r2) inside = 0;
      } else if (px >= w - r && py >= h - r) {
        int cx = px - (w - r), cy = py - (h - r);
        if (cx * cx + cy * cy > r2) inside = 0;
      }

      if (!inside) continue;

      if (!data) {
        row[dx] = 0xFF141726;
        continue;
      }

      int gx = (px * TH_W << 8) / w;
      int sx = gx >> 8;
      int fx = gx & 0xFF;
      if (sx >= TH_W - 1) sx = TH_W - 2;

      uint32_t c00 = data[sy * TH_W + sx];
      uint32_t c10 = data[sy * TH_W + sx + 1];
      uint32_t c01 = data[(sy + 1) * TH_W + sx];
      uint32_t c11 = data[(sy + 1) * TH_W + sx + 1];

      int w00 = (256 - fx) * (256 - fy);
      int w10 = fx * (256 - fy);
      int w01 = (256 - fx) * fy;
      int w11 = fx * fy;

      uint32_t cr = (((c00 >> 16) & 0xFF) * w00 + ((c10 >> 16) & 0xFF) * w10 + ((c01 >> 16) & 0xFF) * w01 + ((c11 >> 16) & 0xFF) * w11) >> 16;
      uint32_t cg = (((c00 >> 8) & 0xFF) * w00 + ((c10 >> 8) & 0xFF) * w10 + ((c01 >> 8) & 0xFF) * w01 + ((c11 >> 8) & 0xFF) * w11) >> 16;
      uint32_t cb = ((c00 & 0xFF) * w00 + (c10 & 0xFF) * w10 + (c01 & 0xFF) * w01 + (c11 & 0xFF) * w11) >> 16;

      row[dx] = 0xFF000000 | (cr << 16) | (cg << 8) | cb;
    }
  }

  // Draw subtle outline around the card
  int r_outer2 = r * r;
  int r_inner2 = (r > 1) ? (r - 1) * (r - 1) : 0;
  uint32_t outline_col = 0x303E4868;
  uint8_t tr = (outline_col >> 16) & 0xFF;
  uint8_t tg = (outline_col >> 8) & 0xFF;
  uint8_t tb = outline_col & 0xFF;
  uint8_t alpha = (outline_col >> 24) & 0xFF;

  for (int j = 0; j < h; j++) {
    int py = y + j;
    if (py < 32 || py >= sh) continue;
    uint32_t *row = &target[py * sw];

    for (int i = 0; i < w; i++) {
      int px = x + i;
      if (px < sb_w || px >= sw) continue;

      int is_edge = 0;
      if (i < r && j < r) {
        int cx = r - 1 - i, dy = r - 1 - j;
        int d2 = cx * cx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (i >= w - r && j < r) {
        int cx = i - (w - r), dy = r - 1 - j;
        int d2 = cx * cx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (i < r && j >= h - r) {
        int cx = r - 1 - i, dy = j - (h - r);
        int d2 = cx * cx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (i >= w - r && j >= h - r) {
        int cx = i - (w - r), dy = j - (h - r);
        int d2 = cx * cx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else {
        if (i == 0 || i == w - 1 || j == 0 || j == h - 1) is_edge = 1;
      }

      if (is_edge) {
        uint32_t bg = row[px];
        uint8_t br = (bg >> 16) & 0xFF;
        uint8_t bgg = (bg >> 8) & 0xFF;
        uint8_t bb = bg & 0xFF;

        uint32_t nr = (tr * alpha + br * (255 - alpha)) >> 8;
        uint32_t ng = (tg * alpha + bgg * (255 - alpha)) >> 8;
        uint32_t nb = (tb * alpha + bb * (255 - alpha)) >> 8;
        row[px] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
      }
    }
  }
}

static void draw_crystal_button(window_t *win, int x, int y, int w, int h, int r, uint32_t col, uint32_t border_col) {
  if (!win || !win->surface || w <= 0 || h <= 0) return;
  int sw = win->surface_w;
  int sh = win->surface_h;
  int r2 = r * r;

  uint8_t cr = (col >> 16) & 0xFF;
  uint8_t cg = (col >> 8) & 0xFF;
  uint8_t cb = col & 0xFF;

  for (int j = 0; j < h; j++) {
    int py = y + j;
    if (py < 32 || py >= sh) continue;
    uint32_t *row = &win->surface[py * sw];

    for (int i = 0; i < w; i++) {
      int px = x + i;
      if (px < 0 || px >= sw) continue;

      int inside = 1;
      if (i < r && j < r) {
        int dx = r - 1 - i, dy = r - 1 - j;
        if (dx * dx + dy * dy > r2) inside = 0;
      } else if (i >= w - r && j < r) {
        int dx = i - (w - r), dy = r - 1 - j;
        if (dx * dx + dy * dy > r2) inside = 0;
      } else if (i < r && j >= h - r) {
        int dx = r - 1 - i, dy = j - (h - r);
        if (dx * dx + dy * dy > r2) inside = 0;
      } else if (i >= w - r && j >= h - r) {
        int dx = i - (w - r), dy = j - (h - r);
        if (dx * dx + dy * dy > r2) inside = 0;
      }

      if (inside) {
        row[px] = 0xFF000000 | (cr << 16) | (cg << 8) | cb;
      }
    }
  }

  if (border_col) {
    settings_draw_rounded_rect_outline(win, x, y, w, h, r, border_col);
  }
}

static void draw_bt_signal_bars(window_t *win, int x, int y, int bars) {
  for (int b = 0; b < 4; b++) {
    int bh = 4 + b * 3;
    int bx = x + b * 4;
    int by = y + (13 - bh);
    uint32_t col = (b < bars) ? 0xFF10B981 : 0xFF374151;
    winmgr_fill_rect(win, bx, by, 3, bh, col);
  }
}

static void draw_device_icon_box(window_t *win, int x, int y, bt_device_type_t type) {
  winmgr_fill_rect(win, x, y, 36, 36, 0xFF242436);
  settings_draw_rounded_rect_outline(win, x, y, 36, 36, 8, 0xFF3D3D55);
  const char *tag = "BT";
  if (type == BT_DEV_PHONE) tag = "PH";
  else if (type == BT_DEV_AUDIO) tag = "AU";
  else if (type == BT_DEV_COMPUTER) tag = "PC";
  else if (type == BT_DEV_PERIPHERAL) tag = "MS";
  else if (type == BT_DEV_WATCH) tag = "WT";
  winmgr_draw_text(win, x + 9, y + 11, tag, 0xFF60A5FA);
}

static void get_cascade_wallpaper_layout(window_t *win, int cx, int cy,
                                         int *s0_x, int *s0_y, int *s0_w, int *s0_h, int *s0_r,
                                         int *s1_x, int *s1_y, int *s1_w, int *s1_h, int *s1_r,
                                         int *s2_x, int *s2_y, int *s2_w, int *s2_h, int *s2_r,
                                         int *s3_x, int *s3_y, int *s3_w, int *s3_h, int *s3_r,
                                         int *btn_x, int *btn_y, int *btn_w, int *btn_h) {
  int win_w = (win->surface_w > 0) ? win->surface_w : win->width;
  int win_h = (win->surface_h > 0) ? win->surface_h : win->height;

  int avail_w = win_w - cx - 50;
  if (avail_w < 400) avail_w = 400;

  // Title at cy + 18, then push stack down with comfortable headspace
  int title_scale = (avail_w > 900) ? 36 : 28;
  int base_y = cy + 18 + title_scale + 40;

  int avail_h = win_h - base_y - 20;
  if (avail_h < 260) avail_h = 260;

  // Scale s0_w so that 3 cascading cards span across ~92% of content area
  int w0 = (avail_w * 48) / 100;
  if (w0 < 320) w0 = 320;
  if (w0 > 750) w0 = 750;

  // 16:10 aspect ratio for wallpapers
  int h0 = (w0 * 10) / 16;

  // Vertical constraint: ensure cards and Apply button comfortably fit within avail_h
  int max_h0 = (avail_h - 110) * 100 / 140;
  if (max_h0 > 0 && h0 > max_h0) {
    h0 = max_h0;
    w0 = (h0 * 16) / 10;
    if (w0 < 300) w0 = 300;
    if (h0 < 185) h0 = 185;
  }

  int w1 = (w0 * 88) / 100;
  int h1 = (h0 * 88) / 100;

  int w2 = (w1 * 88) / 100;
  int h2 = (h1 * 88) / 100;

  int w3 = (w2 * 88) / 100;
  int h3 = (h2 * 88) / 100;

  int step_x0 = (w0 * 63) / 100;
  int step_x1 = (w1 * 63) / 100;
  int step_x2 = (w2 * 63) / 100;

  int step_y0 = (h0 * 18) / 100;
  int step_y1 = (h1 * 18) / 100;
  int step_y2 = (h2 * 18) / 100;

  int x0 = cx + 40;
  int y0 = base_y;

  int x1 = x0 + step_x0;
  int y1 = y0 + step_y0;

  int x2 = x1 + step_x1;
  int y2 = y1 + step_y1;

  int x3 = x2 + step_x2;
  int y3 = y2 + step_y2;

  int r = (h0 * 7) / 100;
  if (r < 14) r = 14;
  if (r > 24) r = 24;

  *s0_x = x0; *s0_y = y0; *s0_w = w0; *s0_h = h0; *s0_r = r;
  *s1_x = x1; *s1_y = y1; *s1_w = w1; *s1_h = h1; *s1_r = r;
  *s2_x = x2; *s2_y = y2; *s2_w = w2; *s2_h = h2; *s2_r = r;
  *s3_x = x3; *s3_y = y3; *s3_w = w3; *s3_h = h3; *s3_r = r;

  // Clean, crystal clear Apply button aligned at bottom center of content area
  int bw = (w0 * 36) / 100;
  if (bw < 160) bw = 160;
  if (bw > 220) bw = 220;

  int bh = (bw * 32) / 100;
  if (bh < 48) bh = 48;
  if (bh > 56) bh = 56;

  int content_center_x = cx + (win_w - cx) / 2;
  *btn_x = content_center_x - bw / 2;

  int max_card_bottom = y2 + h2;
  if (y1 + h1 > max_card_bottom) max_card_bottom = y1 + h1;
  if (y0 + h0 > max_card_bottom) max_card_bottom = y0 + h0;

  int target_btn_y = win_h - bh - 45;
  if (target_btn_y < max_card_bottom + 25) target_btn_y = max_card_bottom + 25;

  *btn_y = target_btn_y;
  *btn_w = bw;
  *btn_h = bh;
}

static void settings_draw(void *w) {
  int fs = ui_get_font_scale();
  window_t *win = (window_t *)w;
  sstate_t *s = (sstate_t *)win->user_data;

  const theme_t *theme = theme_get();
 
  // 1. Sleek Acrylic Window Background (Wallpaper sampled + theme blended + frosted sidebar)
  settings_render_window_background(win, theme);

  const char *tabs[] = {
      "Personalization",
      "wallpaper",
      "Taskbar",
      "Accounts",
      "System",
      "widget",
      "Fonts & Style",
      "Connections"
  };
  int item_h = fs + 24;
  int spacing = 10;
  int icon_sz = 24;
  int icon_x = 28;
  int gap = 12;
  int text_x = icon_x + icon_sz + gap;

  // Initialize and tick smooth sliding sidebar indicator pill
  if (s->tab_anim_y.current_val <= 0.0f) {
    float start_ty = (float)(45 + s->page * (item_h + spacing));
    anim_init_val(&s->tab_anim_y, start_ty);
  }
  anim_tick(&s->tab_anim_y, 0.016f);

  // Draw the smooth sliding selection pill under the active tab
  int pill_y = (int)s->tab_anim_y.current_val;
  if (pill_y < 45) pill_y = 45;
  settings_draw_liquid_glass_card(win, s, 15, pill_y, get_sidebar_width() - 30, item_h, 0xFF141728, 0xFF1C2036, 0x80252C46, 8);

  for (int i = 0; i < NP; i++) {
    int ty = 45 + i * (item_h + spacing);
    int is_tab_hover = (s->mx >= 15 && s->mx < get_sidebar_width() - 15 && s->my >= ty && s->my < ty + item_h);
    if (is_tab_hover && s->page != i) {
      settings_draw_liquid_glass_card(win, s, 15, ty, get_sidebar_width() - 30, item_h, 0xFF0D0F1A, 0xFF141728, 0xFF1C2034, 8);
    }

    // Perfectly align icon and text along the same center horizontal line of the row: (ty + item_h / 2)
    int icon_y = ty + (item_h - icon_sz) / 2;
    int text_y = ty + (item_h - fs) / 2;

    if (i >= 0 && i < 8 && settings_sidebar_icons[i]) {
      draw_bitmap_argb(win, icon_x, icon_y, icon_sz, icon_sz, settings_sidebar_icons[i]);
    }

    uint32_t text_col = (s->page == i) ? 0xFFFFFFFF : (is_tab_hover ? 0xFFDDDDDD : 0xFF999999);
    winmgr_draw_text(win, text_x, text_y, tabs[i], text_col);
  }

  // 2. CONTENT AREA (CARDS)
  anim_tick(&s->page_anim, 0.016f);
  if (s->page_anim.active || s->tab_anim_y.active) {
      win->needs_redraw = 1;
      compositor_invalidate_rect(win->x, win->y, win->width, win->height);
      extern int ui_dirty;
      ui_dirty = 1;
  }
  int cx = get_cx();
  int cy = 50 - s->scroll_y + (int)s->page_anim.current_val; // Apply scroll and animation offset
  int card_w = win->width - cx - 20;

  if (s->page == PA) { // Home
    winmgr_draw_text(win, cx, cy, "General Settings", theme->fg);
    cy += 30;

    // Aesthetic Settings Card
    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, (fs * 2 + 10), theme->input_bg, 0xFF353545, theme->border);
    winmgr_draw_text(win, cx + 15, cy + (fs * 0.5), "System Appearance", theme->fg);
    winmgr_draw_text(win, cx + card_w - 60, cy + (fs * 0.5), "Light >", theme->accent);

    cy += 60;
    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, (fs * 2 + 10), theme->input_bg, 0xFF353545, theme->border);
    winmgr_draw_text(win, cx + 15, cy + (fs * 0.5), "Wallpapers", theme->fg);
  } else if (s->page == PWALL) { // Wallpaper section
    load_wp_thumbs(1); // Background load thumbnails

    int s0_x, s0_y, s0_w, s0_h, s0_r;
    int s1_x, s1_y, s1_w, s1_h, s1_r;
    int s2_x, s2_y, s2_w, s2_h, s2_r;
    int s3_x, s3_y, s3_w, s3_h, s3_r;
    int btn_x, btn_y, btn_w, btn_h;

    get_cascade_wallpaper_layout(win, cx, cy,
                                 &s0_x, &s0_y, &s0_w, &s0_h, &s0_r,
                                 &s1_x, &s1_y, &s1_w, &s1_h, &s1_r,
                                 &s2_x, &s2_y, &s2_w, &s2_h, &s2_r,
                                 &s3_x, &s3_y, &s3_w, &s3_h, &s3_r,
                                 &btn_x, &btn_y, &btn_w, &btn_h);

    int title_scale = (win->width - cx > 900) ? 36 : 28;
    draw_text_bold(win, s0_x, cy + 18, "Wallpaper", 0xFFFFFFFF, title_scale, 2);

    // Tick the carousel animation
    anim_tick(&s->carousel_anim, 0.016f);
    if (s->carousel_anim.active) {
      win->needs_redraw = 1;
      compositor_invalidate_rect(win->x, win->y, win->width, win->height);
      extern int ui_dirty;
      ui_dirty = 1;
    }

    // When animation completes, commit rotation
    if (!s->carousel_anim.active && s->carousel_shift > 0) {
      int shift = s->carousel_shift;
      for (int sft = 0; sft < shift; sft++) {
        int first = s->wp_order[0];
        for (int k = 0; k < 3; k++) {
          s->wp_order[k] = s->wp_order[k + 1];
        }
        s->wp_order[3] = first;
      }
      s->carousel_shift = 0;
      s->carousel_anim.current_val = 0.0f;
    }

    float t = s->carousel_anim.active ? s->carousel_anim.current_val : 0.0f;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;

    int c0_x, c0_y, c0_w, c0_h, c0_r = s0_r;
    int c1_x, c1_y, c1_w, c1_h, c1_r = s1_r;
    int c2_x, c2_y, c2_w, c2_h, c2_r = s2_r;
    int c3_x, c3_y, c3_w, c3_h, c3_r = s3_r;

    if (s->carousel_shift == 1) {
      // Old Card 0 slides LEFT offscreen
      c0_x = s0_x - (int)((s0_w + 120) * t);
      c0_y = s0_y;
      c0_w = s0_w;
      c0_h = s0_h;
      c0_r = s0_r;

      // Old Card 1 slides UP and LEFT into Slot 0
      c1_x = s1_x + (int)((s0_x - s1_x) * t);
      c1_y = s1_y + (int)((s0_y - s1_y) * t);
      c1_w = s1_w + (int)((s0_w - s1_w) * t);
      c1_h = s1_h + (int)((s0_h - s1_h) * t);
      c1_r = s1_r + (int)((s0_r - s1_r) * t);

      // Old Card 2 slides into Slot 1
      c2_x = s2_x + (int)((s1_x - s2_x) * t);
      c2_y = s2_y + (int)((s1_y - s2_y) * t);
      c2_w = s2_w + (int)((s1_w - s2_w) * t);
      c2_h = s2_h + (int)((s1_h - s2_h) * t);
      c2_r = s2_r + (int)((s1_r - s2_r) * t);

      // Old Card 3 slides into Slot 2
      c3_x = s3_x + (int)((s2_x - s3_x) * t);
      c3_y = s3_y + (int)((s2_y - s3_y) * t);
      c3_w = s3_w + (int)((s2_w - s3_w) * t);
      c3_h = s3_h + (int)((s2_h - s3_h) * t);
      c3_r = s3_r + (int)((s2_r - s3_r) * t);
    } else if (s->carousel_shift == 2) {
      c0_x = s0_x - (int)((s0_w + 120) * (1.0f + t));
      c0_y = s0_y; c0_w = s0_w; c0_h = s0_h; c0_r = s0_r;

      c1_x = s1_x - (int)((s1_x - (s0_x - s0_w - 120)) * t);
      c1_y = s1_y; c1_w = s1_w; c1_h = s1_h; c1_r = s1_r;

      c2_x = s2_x + (int)((s0_x - s2_x) * t);
      c2_y = s2_y + (int)((s0_y - s2_y) * t);
      c2_w = s2_w + (int)((s0_w - s2_w) * t);
      c2_h = s2_h + (int)((s0_h - s2_h) * t);
      c2_r = s2_r + (int)((s0_r - s2_r) * t);

      c3_x = s3_x + (int)((s1_x - s3_x) * t);
      c3_y = s3_y + (int)((s1_y - s3_y) * t);
      c3_w = s3_w + (int)((s1_w - s3_w) * t);
      c3_h = s3_h + (int)((s1_h - s3_h) * t);
      c3_r = s3_r + (int)((s1_r - s3_r) * t);
    } else {
      c0_x = s0_x; c0_y = s0_y; c0_w = s0_w; c0_h = s0_h; c0_r = s0_r;
      c1_x = s1_x; c1_y = s1_y; c1_w = s1_w; c1_h = s1_h; c1_r = s1_r;
      c2_x = s2_x; c2_y = s2_y; c2_w = s2_w; c2_h = s2_h; c2_r = s2_r;
      c3_x = s3_x; c3_y = s3_y; c3_w = s3_w; c3_h = s3_h; c3_r = s3_r;
    }

    // Draw cards from back to front:
    // Slot 3 (4th image):
    draw_thumb_rounded(win, c3_x, c3_y, c3_w, c3_h, c3_r, s->wp_order[3]);
    // Slot 2 (3rd image):
    draw_thumb_rounded(win, c2_x, c2_y, c2_w, c2_h, c2_r, s->wp_order[2]);

    if (s->carousel_shift == 1) {
      draw_thumb_rounded(win, c0_x, c0_y, c0_w, c0_h, c0_r, s->wp_order[0]);
      draw_thumb_rounded(win, c1_x, c1_y, c1_w, c1_h, c1_r, s->wp_order[1]);
    } else if (s->carousel_shift == 2) {
      draw_thumb_rounded(win, c0_x, c0_y, c0_w, c0_h, c0_r, s->wp_order[0]);
      draw_thumb_rounded(win, c1_x, c1_y, c1_w, c1_h, c1_r, s->wp_order[1]);
      draw_thumb_rounded(win, c2_x, c2_y, c2_w, c2_h, c2_r, s->wp_order[2]);
    } else {
      draw_thumb_rounded(win, c1_x, c1_y, c1_w, c1_h, c1_r, s->wp_order[1]);
      draw_thumb_rounded(win, c0_x, c0_y, c0_w, c0_h, c0_r, s->wp_order[0]);
    }

    // Apply Button
    int btn_r = 14;
    int is_btn_hover = (s->mx >= btn_x && s->mx < btn_x + btn_w && s->my >= btn_y && s->my < btn_y + btn_h);
    uint32_t btn_col = 0xFF13298E;
    if (s->apply_feedback_ticks > 0) {
      btn_col = 0xFF1A38B5;
      s->apply_feedback_ticks--;
      win->needs_redraw = 1;
    } else if (is_btn_hover) {
      btn_col = 0xFF1A38B5;
    }

    uint32_t border_col = is_btn_hover ? 0x7080A5FA : 0x404060DF;
    draw_crystal_button(win, btn_x, btn_y, btn_w, btn_h, btn_r, btn_col, border_col);

    const char *btn_text = (s->apply_feedback_ticks > 0) ? "Applied!" : "Apply";
    int text_scale = (btn_h * 36) / 100;
    if (text_scale < 16) text_scale = 16;
    int tw = measure_text_spaced(btn_text, text_scale, 1);
    int tx = btn_x + (btn_w - tw) / 2;
    int ty = btn_y + (btn_h - text_scale) / 2 + 1;
    draw_text_bold(win, tx, ty, btn_text, 0xFFFFFFFF, text_scale, 1);
  } else if (s->page == PT) { // Taskbar
    int row_h = 48;
    int gap = 2;
    int total_list_h = 18 * (row_h + gap);
    int auto_hide_h = 70;
    int total_content_h = 50 + 60 + auto_hide_h + 30 + 55 + total_list_h + 80;
    int visible_h = win->height - 40;
    int cur_max = (total_content_h > visible_h) ? (total_content_h - visible_h) : 0;
    if (s->scroll_y > cur_max) s->scroll_y = cur_max;

    draw_text_spaced(win, cx, cy, "Taskbar Behavior", 0xFFFFFFFF, 28, 3);
    cy += 60;

    int is_dark = !(theme && theme->bg == 0xFFF5F5F5);
    uint32_t card_bg = is_dark ? 0xFF1C1C1C : 0xFFF0F2F6;
    uint32_t card_hover = is_dark ? 0xFF242630 : 0xFFE4E7ED;
    uint32_t card_border = is_dark ? 0xFF2A2A2A : 0xFFD5D9E0;

    // First Card: Auto-hide (Same dark card color as other sections)
    settings_draw_grouped_row(win, s, cx, cy, card_w, auto_hide_h, 1, 1, card_bg, card_hover, card_border, 12);
    draw_text_spaced(win, cx + 24, cy + 16, "Auto-hide Taskbar", 0xFFFFFFFF, 17, 1);
    draw_text_spaced(win, cx + 24, cy + 42, "Automatically hide the taskbar when not in use", is_dark ? 0xFF9CA3AF : 0xFF6B7280, 13, 1);
    
    draw_animated_toggle(win, cx + card_w - 75, cy + (auto_hide_h - 28) / 2, s->auto_hide_taskbar, &s->anim_toggles[0], &s->flash_toggles[0]);

    cy += auto_hide_h + 30;
    
    // Section Header: Pinned Apps
    draw_text_spaced(win, cx, cy, "Pinned Apps", 0xFFFFFFFF, 18, 2);
    draw_text_spaced(win, cx, cy + 24, "Select which apps appear on the dock", is_dark ? 0xFF9CA3AF : 0xFF6B7280, 13, 1);
    cy += 55;

    // Second Section: Pinned Apps Cards (First card rounded top, last card rounded bottom, subtle 2px gap)
    const char *app_names[] = {"Terminal", "Calculator", "Editor",   "Computer",
                               "Paint",    "Files",      "Task Mgr", "Browser",
                               "Video",    "Settings",   "PDF Reader", "Camera",
                               "Photos",   "Mail",       "Recorder", "Chat", 
                               "Phone",    "Music"};
    int list_y = cy;
    for (int i = 0; i < 18; i++) {
      int round_top = (i == 0);
      int round_bottom = (i == 17);

      // Only round top-left/top-right on the first card, and bottom-left/bottom-right on the last card
      settings_draw_grouped_row(win, s, cx, list_y, card_w, row_h, round_top, round_bottom, card_bg, card_hover, card_border, 12);

      // App Name
      int text_y = list_y + (row_h - 15) / 2;
      draw_text_spaced(win, cx + 24, text_y, app_names[i], 0xFFFFFFFF, 15, 1);

      // Toggle switch
      int is_pinned = 0;
      for (int j = 0; j < s->num_pinned; j++) {
        if (s->pinned[j] == i) is_pinned = 1;
      }

      int toggle_y = list_y + (row_h - 28) / 2;
      draw_animated_toggle(win, cx + card_w - 75, toggle_y, is_pinned, &s->anim_toggles[20 + i], &s->flash_toggles[20 + i]);
      
      list_y += row_h + gap;
    }

  } else if (s->page == PC) { // Accounts
    draw_text_spaced(win, cx, cy, "Account Settings", 0xFFFFFFFF, 32, 4);
    cy += 80;

    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, (fs * 4 + 30), 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
    // Large circle with R
    settings_draw_liquid_glass_card(win, s, cx + 20, cy + 10, 60, 60, 0xFF3B82F6, 0xFF3B82F6, 0x8060A5FA, 30);
    draw_text_spaced(win, cx + 43, cy + 40, "R", 0xFFFFFFFF, 24, 2);
    
    draw_text_spaced(win, cx + 100, cy + 30, "Rudra Patel", 0xFFFFFFFF, 18, 1);
    draw_text_spaced(win, cx + 100, cy + 65, "Administrator", 0xFF888888, 14, 1);

    cy += 200;
    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, (fs * 10 + 60), 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
    draw_text_spaced(win, cx + 20, cy + 20, "Lock Password", 0xFFFFFFFF, 18, 1);

    // Password textbox
    settings_draw_liquid_glass_card(win, s, cx + 20, cy + 60, card_w - 120, (fs + 24), 0xFF121212, 0xFF181818, 0xFF333333, 8);
    // Draw masked dots for safety
    char disp[32];
    for (int i = 0; i < s->pwc; i++) disp[i] = '*';
    disp[s->pwc] = 0;
    winmgr_draw_text_mono(win, cx + 30, cy + 74, disp, 0xFFFFFFFF);

    // Blinking cursor
    extern uint32_t get_timer_ticks(void);
    if ((get_timer_ticks() / 20) % 2 == 0) {
      int cur_x = cx + 30 + winmgr_measure_text_mono(disp);
      winmgr_fill_rect(win, cur_x, cy + 70, 2, 20, 0xFFFFFFFF);
    }

    // Save button
    DRAW_ROUNDED_HOVER(win, s, cx + card_w - 85, cy + 60, 65, (fs + 24), 0xFF3B82F6, 0xFF5B9BF5, 8);
    draw_text_spaced(win, cx + card_w - 70, cy + 74, "Save", 0xFFFFFFFF, 8, 1);

  } else if (s->page == PE) { // About
    draw_text_spaced(win, cx + (card_w - 100) / 2, cy + 10, "PureOS", 0xFFFFFFFF, 32, 4);
    draw_text_spaced(win, cx + (card_w - 120) / 2, cy + 60, "Version 2.0", 0xFF888888, 14, 1);

    cy += 100;
    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, (fs * 6 + 40), theme->input_bg, theme->input_bg, theme->border);
    draw_text_spaced(win, cx + 15, cy + 15, "Processor: x86 CPU @ 2.4GHz", 0xFFFFFFFF, 12, 1);
    draw_text_spaced(win, cx + 15, cy + 15 + fs + 12, "Memory: 512 MB DDR3", 0xFFFFFFFF, 12, 1);
    draw_text_spaced(win, cx + 15, cy + 15 + (fs + 12)*2, "Graphics: VBE Adapter", 0xFFFFFFFF, 12, 1);
  } else if (s->page == PB) { // Personalization
    draw_text_spaced(win, cx, cy, "Personalization", 0xFFFFFFFF, 32, 4);
    cy += 80;

    // First Card: Color Mode
    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, (fs * 6 + 40), 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
    draw_text_spaced(win, cx + 20, cy + 20, "Color Mode", 0xFFFFFFFF, 18, 1);
    draw_text_spaced(win, cx + 20, cy + 20 + fs + 20, "Choose your default system theme", 0xFF888888, 14, 1);
    
    // Dropdown button (Color Mode)
    int drp_y = cy + 20;
    int drp_h = 35;
    settings_draw_liquid_glass_card(win, s, cx + card_w - 180, drp_y, 160, drp_h, 0xFF121212, 0xFF1A1A1A, 0xFF333333, 8);
    draw_text_spaced(win, cx + card_w - 170, drp_y + (drp_h - 14)/2 + 2, s->th == 0 ? "Dark Mode" : "Light Mode", 0xFFFFFFFF, 14, 1);
    draw_text_spaced(win, cx + card_w - 40, drp_y + (drp_h - 14)/2 + 2, "v", 0xFFFFFFFF, 14, 1);
    
    cy += (fs * 6 + 40) + 40; // Next card

    // Second Card: Desktop Icons & Icon Filter
    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, (fs * 14 + 100), 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
    
    // Row 1: Desktop Icons
    draw_text_spaced(win, cx + 20, cy + 20, "Desktop Icons", 0xFFFFFFFF, 18, 1);
    draw_text_spaced(win, cx + 20, cy + 20 + fs + 20, "Show or hide icons on the desktop", 0xFF888888, 14, 1);
    
    // Toggle Switch
    draw_animated_toggle(win, cx + card_w - 75, cy + 32, s->di, &s->anim_toggles[11], &s->flash_toggles[11]);
    
    // Row 2: Icon Filter
    draw_text_spaced(win, cx + 20, cy + 120, "Icon Filter", 0xFFFFFFFF, 18, 1);
    draw_text_spaced(win, cx + 20, cy + 160, "Apply a color tint to desktop icons", 0xFF888888, 14, 1);
    
    // Dropdown button (Icon Filter)
    const char *fn[] = {"None", "Red", "Green", "Yellow"};
    int if_y = cy + 105;
    int if_h = 35;
    settings_draw_liquid_glass_card(win, s, cx + card_w - 180, if_y, 160, if_h, 0xFF121212, 0xFF1A1A1A, 0xFF333333, 8);
    draw_text_spaced(win, cx + card_w - 170, if_y + (if_h - 14)/2 + 2, fn[s->filter], 0xFFFFFFFF, 14, 1);
    draw_text_spaced(win, cx + card_w - 40, if_y + (if_h - 14)/2 + 2, "v", 0xFFFFFFFF, 14, 1);

  } else if (s->page == PD) { // System
    draw_text_spaced(win, cx, cy, "System", 0xFFFFFFFF, 32, 4);
    cy += 80;

    // Card 1: Display Resolution
    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, 100, 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
    draw_text_spaced(win, cx + 25, cy + 25, "Display Resolution", 0xFFFFFFFF, 20, 1);
    char cur_res[32];
    k_itoa(screen_width, cur_res);
    strcat(cur_res, "x");
    char hs[8];
    k_itoa(screen_height, hs);
    strcat(cur_res, hs);
    char res_info[64] = "Current: ";
    strcat(res_info, cur_res);
    draw_text_spaced(win, cx + 25, cy + 60, res_info, 0xFF888888, 14, 1);

    // Dropdown button (Resolution)
    const char *res_names[] = {"800x600", "1024x768", "1280x720", "1280x800", "1440x900", "1600x900", "1920x1000", "1920x1040", "1920x1080"};
    int dr_y = cy + 32;
    int dr_h = 35;
    settings_draw_liquid_glass_card(win, s, cx + card_w - 200, dr_y, 180, dr_h, 0xFF121212, 0xFF1A1A1A, 0xFF333333, 8);
    draw_text_spaced(win, cx + card_w - 190, dr_y + (dr_h - 14)/2 + 2, res_names[s->sel_res], 0xFFFFFFFF, 14, 1);
    draw_text_spaced(win, cx + card_w - 40, dr_y + (dr_h - 14)/2 + 2, "v", 0xFFFFFFFF, 14, 1);

    cy += 140;

    // Card 2: About PureOS
    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, 150, 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
    draw_text_spaced(win, cx + 25, cy + 25, "About PureOS", 0xFFFFFFFF, 20, 1);
    draw_text_spaced(win, cx + 25, cy + 60, "Version 2.0 Web Replica", 0xFF888888, 14, 1);
    draw_text_spaced(win, cx + 25, cy + 85, "Processor: x86 CPU @ 2.4GHz", 0xFF888888, 14, 1);
    draw_text_spaced(win, cx + 25, cy + 110, "Memory: 512 MB DDR3", 0xFF888888, 14, 1);

  } else if (s->page == PW) { // Widgets
    draw_text_spaced(win, cx, cy, "Desktop Widgets", 0xFFFFFFFF, 32, 4);
    cy += 80;

    // Single large card for all widgets
    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, 180, 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
    
    // Digital Clock row
    draw_text_spaced(win, cx + 25, cy + 30, "Digital Clock", 0xFFFFFFFF, 18, 1);
    draw_animated_toggle(win, cx + card_w - 75, cy + 25, s->show_clock, &s->anim_toggles[12], &s->flash_toggles[12]);

    // Month Calendar row
    draw_text_spaced(win, cx + 25, cy + 80, "Month Calendar", 0xFFFFFFFF, 18, 1);
    draw_animated_toggle(win, cx + card_w - 75, cy + 75, s->show_calendar, &s->anim_toggles[13], &s->flash_toggles[13]);

    // System Monitor row
    draw_text_spaced(win, cx + 25, cy + 130, "System Monitor", 0xFFFFFFFF, 18, 1);
    draw_animated_toggle(win, cx + card_w - 75, cy + 125, s->show_sysmon, &s->anim_toggles[14], &s->flash_toggles[14]);

    // Legacy widgets code removed for clean UI
  } else if (s->page == PF) { // Fonts & Style
    draw_text_spaced(win, cx, cy, "Fonts & Style", 0xFFFFFFFF, 32, 4);
    cy += 80;

    // Card 1: Font Size
    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, 160, 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
    draw_text_spaced(win, cx + 25, cy + 25, "Font Size", 0xFFFFFFFF, 20, 1);
    draw_text_spaced(win, cx + 25, cy + 60, "Adjust the system-wide text size", 0xFF888888, 14, 1);

    // Large Dropdown for font size
    const char *sz_names[] = {"Normal (16px)", "Large (20px)", "Extra Large (24px)"};
    int fdr_y = cy + 95;
    int fdr_h = 45;
    settings_draw_liquid_glass_card(win, s, cx + 25, fdr_y, card_w - 50, fdr_h, 0xFF121212, 0xFF1A1A1A, 0xFF333333, 8);
    draw_text_spaced(win, cx + 40, fdr_y + (fdr_h - 14)/2 + 2, sz_names[s->font_size], 0xFFFFFFFF, 14, 1);
    draw_text_spaced(win, cx + card_w - 60, fdr_y + (fdr_h - 14)/2 + 2, "v", 0xFFFFFFFF, 14, 1);

    cy += 180;

    // Card 2: Font Style / Weight
    DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, 160, 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
    draw_text_spaced(win, cx + 25, cy + 25, "Font Style / Weight", 0xFFFFFFFF, 20, 1);
    draw_text_spaced(win, cx + 25, cy + 60, "Choose between Regular and Bold system text", 0xFF888888, 14, 1);

    const char *st_names[] = {"Regular", "Bold"};
    int fst_y = cy + 95;
    int fst_h = 45;
    settings_draw_liquid_glass_card(win, s, cx + 25, fst_y, card_w - 50, fst_h, 0xFF121212, 0xFF1A1A1A, 0xFF333333, 8);
    draw_text_spaced(win, cx + 40, fst_y + (fst_h - 14)/2 + 2, st_names[s->font_style ? 1 : 0], 0xFFFFFFFF, 14, 1);
    draw_text_spaced(win, cx + card_w - 60, fst_y + (fst_h - 14)/2 + 2, "v", 0xFFFFFFFF, 14, 1);
  } else if (s->page == PCONN) { // Connections & Bluetooth Subsystem
    if (s->conn_subpage == 0) {
      // === 1. CONNECTIONS OVERVIEW ===
      draw_text_spaced(win, cx, cy, "Connections", 0xFFFFFFFF, 32, 4);
      draw_text_spaced(win, cx, cy + 38, "Manage Wi-Fi, Bluetooth devices, and networks", 0xFF888888, 14, 1);
      cy += 80;

      // Card 1: Wi-Fi Section Card
      int wifi_card_h = 100;
      DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, wifi_card_h, 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
      // Wi-Fi Icon Badge
      settings_draw_liquid_glass_card(win, s, cx + 18, cy + 18, 48, 48, 0xFF0284C7, 0xFF0284C7, 0xFF38BDF8, 10);
      winmgr_draw_text(win, cx + 27, cy + 34, "WiFi", 0xFFFFFFFF);
      // Wi-Fi Details
      draw_text_spaced(win, cx + 80, cy + 20, "Wi-Fi", 0xFFFFFFFF, 20, 1);
      const wifi_pci_info_t *winfo = wifi_get_pci_info();
      if (winfo && winfo->fw_alive) {
        wifi_poll();
      }
      if (winfo && winfo->detected) {
        char wline1[96];
        strncpy(wline1, winfo->label, sizeof(wline1) - 1);
        wline1[sizeof(wline1) - 1] = '\0';
        if (winfo->bar0_mapped && winfo->rf_name[0]) {
          strcat(wline1, "  |  ");
          strcat(wline1, winfo->rf_name);
          strcat(wline1, winfo->rf_killed ? "  |  RF: OFF" : "  |  RF: ON");
        }
        draw_text_spaced(win, cx + 80, cy + 48, wline1, 0xFF38BDF8, 13, 1);

        char wline2[128];
        if (winfo->fw_alive) {
          if (winfo->mac_valid) {
            snprintf(wline2, sizeof(wline2),
                     "ALIVE INT=0x%x | MAC=%02x:%02x:%02x:%02x:%02x:%02x | RX=%u%s",
                     winfo->csr_int_status,
                     winfo->mac_addr[0], winfo->mac_addr[1], winfo->mac_addr[2],
                     winfo->mac_addr[3], winfo->mac_addr[4], winfo->mac_addr[5],
                     winfo->rx_pkt_cnt,
                     winfo->nvm_ok ? " | NVM=OK" : "");
          } else {
            snprintf(wline2, sizeof(wline2),
                     "Firmware loaded in SRAM (ALIVE) | INT=0x%x | RX=%u%s",
                     winfo->csr_int_status, winfo->rx_pkt_cnt,
                     winfo->nvm_ok ? " | NVM=OK" : "");
          }
        } else if (winfo->fw_found) {
          snprintf(wline2, sizeof(wline2),
                   "FW %uKB (%u/%u) | %s | INT=0x%x GP=0x%x",
                   winfo->fw_size / 1024U, winfo->fw_lmac_cnt,
                   winfo->fw_umac_cnt,
                   winfo->fw_stage[0] ? winfo->fw_stage : "INIT",
                   winfo->csr_int_status, winfo->csr_gp_cntrl_after);
        } else if (winfo->fw_filename[0]) {
          snprintf(wline2, sizeof(wline2), "Needs %s (%s)",
                   winfo->fw_filename,
                   winfo->fw_stage[0] ? winfo->fw_stage : "PROBE");
        } else {
          strncpy(wline2, "BAR0 read-only probe OK", sizeof(wline2) - 1);
          wline2[sizeof(wline2) - 1] = '\0';
        }
        draw_text_spaced(win, cx + 80, cy + 70, wline2, 0xFF888899, 11, 1);
      } else if (s->wifi_enabled) {
        draw_text_spaced(win, cx + 80, cy + 48, "Virtual / Simulated Wi-Fi", 0xFF10B981, 13, 1);
        draw_text_spaced(win, cx + 80, cy + 70, "No PCIe 0x0280 Wi-Fi hardware detected", 0xFF888899, 11, 1);
      } else {
        draw_text_spaced(win, cx + 80, cy + 48, "Disconnected  -  Wi-Fi is turned off", 0xFF888888, 13, 1);
        draw_text_spaced(win, cx + 80, cy + 70, "No PCIe 0x0280 Wi-Fi hardware detected", 0xFF666677, 11, 1);
      }
      // Wi-Fi Scan Button (when firmware is ALIVE)
      if (winfo && winfo->fw_alive) {
        int sb_x = cx + card_w - 175;
        int sb_y = cy + 30;
        int sb_w = 82;
        int sb_h = 28;
        int sb_hov = (s->mx >= sb_x && s->mx < sb_x + sb_w && s->my >= sb_y && s->my < sb_y + sb_h);
        uint32_t sb_bg = winfo->scan_running ? 0xFF1D4ED8 : (sb_hov ? 0xFF2563EB : 0xFF1E293B);
        settings_draw_liquid_glass_card(win, s, sb_x, sb_y, sb_w, sb_h, sb_bg, sb_bg, 0xFF38BDF8, 8);
        winmgr_draw_text(win, sb_x + 14, sb_y + 7, winfo->scan_running ? "Scanning" : "Scan", 0xFFFFFFFF);
      }
      // Wi-Fi Animated Toggle
      draw_animated_toggle(win, cx + card_w - 75, cy + 34, s->wifi_enabled, &s->anim_toggles[20], &s->flash_toggles[20]);

      cy += wifi_card_h + 20;

      // Card 2: Bluetooth Section Card
      int bt_card_h = 110;
      int is_bt_hover = (s->mx >= cx && s->mx < cx + card_w && s->my >= cy && s->my < cy + bt_card_h);
      uint32_t bt_bg = is_bt_hover ? 0xFF222230 : 0xFF1C1C1C;
      uint32_t bt_border = is_bt_hover ? 0xFF3B82F6 : 0xFF2A2A2A;
      settings_draw_liquid_glass_card(win, s, cx, cy, card_w, bt_card_h, bt_bg, bt_bg, bt_border, 12);

      // Bluetooth Icon Badge
      settings_draw_liquid_glass_card(win, s, cx + 18, cy + 22, 48, 48, 0xFF2563EB, 0xFF2563EB, 0xFF60A5FA, 10);
      winmgr_draw_text(win, cx + 33, cy + 38, "BT", 0xFFFFFFFF);

      // Bluetooth Texts
      draw_text_spaced(win, cx + 80, cy + 22, "Bluetooth", 0xFFFFFFFF, 20, 1);
      if (bt_is_enabled()) {
        draw_text_spaced(win, cx + 80, cy + 50, "On  -  Discoverable as 'PureOS-PC'", 0xFF60A5FA, 13, 1);
        char bt_msg[96] = "BTstack 2.0 Engine  |  ";
        char num_buf[16];
        k_itoa(bt_get_device_count(), num_buf);
        strcat(bt_msg, num_buf);
        strcat(bt_msg, " devices nearby  -  Click to open scanner");
        draw_text_spaced(win, cx + 80, cy + 74, bt_msg, 0xFF888899, 11, 1);
      } else {
        draw_text_spaced(win, cx + 80, cy + 50, "Off  -  Turn on to connect Bluetooth devices", 0xFF888888, 13, 1);
        draw_text_spaced(win, cx + 80, cy + 74, "Click to open Bluetooth settings and scan", 0xFF666677, 11, 1);
      }

      // Bluetooth Toggle on the card
      draw_animated_toggle(win, cx + card_w - 135, cy + 40, bt_is_enabled(), &s->anim_toggles[21], &s->flash_toggles[21]);

      // Open chevron button
      settings_draw_liquid_glass_card(win, s, cx + card_w - 65, cy + 36, 46, 36, 0xFF252535, 0xFF3B82F6, 0xFF3D3D52, 8);
      winmgr_draw_text(win, cx + card_w - 48, cy + 45, ">", 0xFFFFFFFF);

      cy += bt_card_h + 20;

      // Card 3: Network Adapters & VirtIO Summary Card
      DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, 80, 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
      draw_text_spaced(win, cx + 25, cy + 20, "Network Adapters & VirtIO", 0xFFFFFFFF, 18, 1);
      draw_text_spaced(win, cx + 25, cy + 48, "VirtIO Net / PCNet-PCI active  |  IPv4 DHCP configured", 0xFF888888, 12, 1);
      winmgr_draw_text(win, cx + card_w - 110, cy + 30, "Active", 0xFF10B981);
      cy += 98;

      if (winfo && winfo->fw_alive &&
          (winfo->scan_clicks > 0 || winfo->scan_running || winfo->scan_done ||
           winfo->ap_count > 0)) {
        wifi_ap_info_t aps[16];
        int n_aps = wifi_get_scan_results(aps, 16);
        int show_fw_err = (winfo->conn_state < 0 ||
                           (winfo->csr_int_status & (1U << 25)) != 0U ||
                           winfo->umac_err_id != 0U ||
                           winfo->lmac_err_id != 0U);
        int list_h = 48 + (n_aps > 0 ? n_aps * 24 : 24) + (show_fw_err && n_aps > 0 ? 24 : 0);
        DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, list_h, 0xFF161B26, 0xFF161B26, 0xFF2B3548);
        char hdr_buf[64];
        snprintf(hdr_buf, sizeof(hdr_buf), "Nearby Wi-Fi Networks (%d found)%s",
                 winfo->ap_count, winfo->scan_running ? "  -  Scanning..." : "");
        draw_text_spaced(win, cx + 25, cy + 16, hdr_buf, 0xFF38BDF8, 14, 1);
        if (n_aps == 0) {
          char sdiag[128];
          snprintf(sdiag, sizeof(sdiag),
                   "Scan clicks=%d err=%d status=0x%x pre=0x%x int=0x%x rx=%u ue=0x%x pc=0x%x d1=0x%x le=0x%x",
                   winfo->scan_clicks, winfo->scan_err, winfo->scan_status,
                   winfo->pre_init_mask, winfo->csr_int_status, winfo->rx_pkt_cnt,
                   winfo->umac_err_id, winfo->umac_err_pc, winfo->umac_err_data1,
                   winfo->lmac_err_id);
          draw_text_spaced(win, cx + 25, cy + 42, sdiag, 0xFF94A3B8, 12, 1);
        } else {
          for (int i = 0; i < n_aps; i++) {
            char row[140];
            char st[64];
            st[0] = '\0';
            uint32_t col = 0xFFE2E8F0;
            if (winfo->conn_state != 0 && strcmp(winfo->conn_ssid, aps[i].ssid) == 0) {
              if (winfo->conn_state == 4) {
                snprintf(st, sizeof(st), "  [Connected]");
                col = 0xFF4ADE80;
              } else if (winfo->conn_state > 0) {
                snprintf(st, sizeof(st), "  [Connecting: %s...]", winfo->conn_diag[0] ? winfo->conn_diag : "WAIT");
                col = 0xFFFACC15;
              } else {
                snprintf(st, sizeof(st), "  [Failed: %s (%d)]", winfo->conn_diag[0] ? winfo->conn_diag : "ERR", winfo->conn_err);
                col = 0xFFF87171;
              }
            }
            snprintf(row, sizeof(row), "%s  |  Ch %u  |  %s  |  %d dBm%s",
                     aps[i].ssid[0] ? aps[i].ssid : "<Hidden>",
                     (unsigned int)aps[i].channel,
                     aps[i].is_wpa2 ? "WPA2" : "Open", (int)aps[i].rssi, st);
            draw_text_spaced(win, cx + 25, cy + 42 + i * 24, row, col, 12, 1);
          }
          if (show_fw_err) {
            char ed[180];
            snprintf(ed, sizeof(ed),
                     "FW ERR: ue=0x%x pc=0x%x d1=0x%x le=0x%x lpc=0x%x ld1=0x%x ld2=0x%x",
                     winfo->umac_err_id, winfo->umac_err_pc,
                     winfo->umac_err_data1, winfo->lmac_err_id,
                     winfo->lmac_err_pc, winfo->lmac_err_data1,
                     winfo->lmac_err_data2);
            draw_text_spaced(win, cx + 25, cy + 42 + n_aps * 24, ed, 0xFFF87171, 12, 1);
            char ed2[180];
            snprintf(ed2, sizeof(ed2),
                     "LMAC2: i1=0x%x d2=0x%x d3=0x%x init=0x%x",
                     winfo->lmac_err_ilink1, winfo->lmac_err_data3,
                     winfo->lmac_err_data4, (unsigned int)winfo->pre_init_mask);
            draw_text_spaced(win, cx + 25, cy + 42 + (n_aps + 1) * 24, ed2, 0xFFFCA5A5, 12, 1);
            char ed3[180];
            snprintf(ed3, sizeof(ed3),
                     "DBG: cm=0x%x tx=0x%x tx2=0x%x ud2=0x%x ud3=0x%x",
                     winfo->dbg_cmd_mask, winfo->dbg_tx_info,
                     winfo->dbg_tx_info2, winfo->dbg_umac_d2,
                     winfo->dbg_umac_d3);
            draw_text_spaced(win, cx + 25, cy + 42 + (n_aps + 2) * 24, ed3, 0xFFFDE68A, 12, 1);
          }
        }
      }
      if (s->wifi_pwd_open) {
        int mw = 400, mh = 190;
        int mx = cx + (card_w - mw) / 2;
        int my = 180;
        winmgr_fill_rect(win, mx, my, mw, mh, 0xFF141923);
        DRAW_ROUNDED_CARD(win, s, mx, my, mw, mh, 0xFF141923, 0xFF141923, 0xFF3B82F6);
        char mtitle[64];
        snprintf(mtitle, sizeof(mtitle), "Connect to %s", s->wifi_pwd_ssid);
        draw_text_spaced(win, mx + 20, my + 18, mtitle, 0xFFFFFFFF, 16, 1);
        draw_text_spaced(win, mx + 20, my + 46, "Enter Wi-Fi Password (WPA2-PSK):", 0xFF94A3B8, 12, 1);
        DRAW_ROUNDED_CARD(win, s, mx + 20, my + 72, mw - 40, 40, 0xFF0B0F17, 0xFF0B0F17, 0xFF475569);
        char masked[66];
        int ml = s->wifi_pwd_len < 63 ? s->wifi_pwd_len : 63;
        for (int k = 0; k < ml; k++) masked[k] = '*';
        masked[ml] = '_';
        masked[ml + 1] = '\0';
        draw_text_spaced(win, mx + 32, my + 84, masked, 0xFFE2E8F0, 14, 1);
        settings_draw_liquid_glass_card(win, s, mx + 20, my + 132, 165, 36, 0xFF27272A, 0xFF3F3F46, 0xFF52525B, 8);
        winmgr_draw_text(win, mx + 72, my + 142, "Cancel", 0xFFE2E8F0);
        settings_draw_liquid_glass_card(win, s, mx + 215, my + 132, 165, 36, 0xFF2563EB, 0xFF3B82F6, 0xFF60A5FA, 8);
        winmgr_draw_text(win, mx + 266, my + 142, "Connect", 0xFFFFFFFF);
      }
    } else {
      // === 2. DEDICATED BLUETOOTH SECTION SUBPAGE ===
      // Back Button "< Connections"
      int is_back_hover = (s->mx >= cx && s->mx < cx + 140 && s->my >= cy && s->my < cy + 36);
      uint32_t back_bg = is_back_hover ? 0xFF3B82F6 : 0xFF222230;
      settings_draw_liquid_glass_card(win, s, cx, cy, 140, 36, back_bg, back_bg, 0xFF3D3D52, 8);
      winmgr_draw_text(win, cx + 18, cy + 10, "< Connections", 0xFFFFFFFF);
      cy += 50;

      // Header
      draw_text_spaced(win, cx, cy, "Bluetooth", 0xFFFFFFFF, 32, 4);
      draw_text_spaced(win, cx, cy + 38, "Pair and manage your Bluetooth accessories and devices", 0xFF888888, 14, 1);
      cy += 75;

      // Master Bluetooth Control Card
      int m_card_h = 85;
      DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, m_card_h, 0xFF1C1C1C, 0xFF1C1C1C, 0xFF2A2A2A);
      draw_text_spaced(win, cx + 25, cy + 20, "Bluetooth Radio", 0xFFFFFFFF, 20, 1);
      if (bt_is_enabled()) {
        draw_text_spaced(win, cx + 25, cy + 50, "Discoverable as 'PureOS-PC'  |  BTstack Dual-Mode BR/EDR & LE", 0xFF60A5FA, 12, 1);
      } else {
        draw_text_spaced(win, cx + 25, cy + 50, "Bluetooth is turned off. Turn on to discover nearby devices.", 0xFF888888, 12, 1);
      }
      draw_animated_toggle(win, cx + card_w - 75, cy + 28, bt_is_enabled(), &s->anim_toggles[22], &s->flash_toggles[22]);
      cy += m_card_h + 20;

      if (!bt_is_enabled()) {
        // Bluetooth is Off Empty State Card
        DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, 120, 0xFF181822, 0xFF181822, 0xFF282835);
        draw_text_spaced(win, cx + 25, cy + 35, "Bluetooth is Turned Off", 0xFFDDDDDD, 18, 1);
        draw_text_spaced(win, cx + 25, cy + 68, "Turn on Bluetooth using the switch above to search for nearby headphones,", 0xFF888888, 12, 1);
        draw_text_spaced(win, cx + 25, cy + 86, "smartphones, mice, keyboards, and other accessories.", 0xFF888888, 12, 1);
      } else {
        // Scanner Control Bar Card
        int scan_bar_h = 60;
        DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, scan_bar_h, 0xFF181824, 0xFF181824, 0xFF2E2E42);

        // Status indicator on the left
        if (bt_is_scanning()) {
          s->bt_scan_anim_phase++;
          int dots = (s->bt_scan_anim_phase / 8) % 4;
          char scan_msg[64] = "Scanning for nearby devices";
          for (int d = 0; d < dots; d++) strcat(scan_msg, ".");
          winmgr_fill_rect(win, cx + 20, cy + 26, 8, 8, 0xFF38BDF8);
          draw_text_spaced(win, cx + 36, cy + 22, scan_msg, 0xFF38BDF8, 14, 1);
        } else {
          winmgr_fill_rect(win, cx + 20, cy + 26, 8, 8, 0xFF10B981);
          draw_text_spaced(win, cx + 36, cy + 22, "Ready  |  Discoverable by nearby devices", 0xFFCCCCCC, 13, 1);
        }

        // "Scan for Devices" Button on the right
        int btn_w = 160;
        int btn_h = 38;
        int btn_x = cx + card_w - btn_w - 15;
        int btn_y = cy + 11;
        int is_btn_hover = (s->mx >= btn_x && s->mx < btn_x + btn_w && s->my >= btn_y && s->my < btn_y + btn_h);
        uint32_t btn_bg = bt_is_scanning() ? 0xFF1E3A8A : (is_btn_hover ? 0xFF3B82F6 : 0xFF2563EB);
        settings_draw_liquid_glass_card(win, s, btn_x, btn_y, btn_w, btn_h, btn_bg, btn_bg, 0xFF60A5FA, 8);
        const char *btn_text = bt_is_scanning() ? "Stop Scanning" : "Scan for Devices";
        winmgr_draw_text(win, btn_x + 18, btn_y + 11, btn_text, 0xFFFFFFFF);

        cy += scan_bar_h + 25;

        // Section Header: Available Devices
        int count = bt_get_device_count();
        draw_text_spaced(win, cx, cy, "Available Devices", 0xFFFFFFFF, 20, 1);
        char dev_badge[16];
        k_itoa(count, dev_badge);
        char count_str[32] = "(";
        strcat(count_str, dev_badge);
        strcat(count_str, " found)");
        draw_text_spaced(win, cx + 180, cy + 3, count_str, 0xFF888899, 13, 1);
        cy += 35;

        if (count == 0) {
          DRAW_ROUNDED_CARD(win, s, cx, cy, card_w, 80, 0xFF181820, 0xFF181820, 0xFF2A2A38);
          draw_text_spaced(win, cx + 25, cy + 24, "No devices found nearby", 0xFFFFFFFF, 15, 1);
          draw_text_spaced(win, cx + 25, cy + 46, "Make sure your accessory is turned on and in pairing mode, then click 'Scan for Devices'.", 0xFF888888, 12, 1);
          cy += 90;
        } else {
          for (int i = 0; i < count; i++) {
            bt_device_t *d = bt_get_device(i);
            if (!d) continue;

            int dev_card_h = 68;
            int is_card_hover = (s->mx >= cx && s->mx < cx + card_w && s->my >= cy && s->my < cy + dev_card_h);
            uint32_t c_bg = is_card_hover ? 0xFF22222E : 0xFF181822;
            uint32_t c_border = is_card_hover ? 0xFF3B82F6 : 0xFF2A2A38;
            settings_draw_liquid_glass_card(win, s, cx, cy, card_w, dev_card_h, c_bg, c_bg, c_border, 10);

            // Left Icon Box
            draw_device_icon_box(win, cx + 16, cy + 16, d->type);

            // Device Name
            draw_text_spaced(win, cx + 64, cy + 15, d->name, 0xFFFFFFFF, 16, 1);

            // Subtitle: MAC address + Type + RSSI
            char dev_detail[64];
            strcpy(dev_detail, d->addr_str);
            strcat(dev_detail, "  |  ");
            strcat(dev_detail, bt_get_device_type_name(d->type));
            strcat(dev_detail, "  |  ");
            char rssi_num[16];
            k_itoa(d->rssi, rssi_num);
            strcat(dev_detail, rssi_num);
            strcat(dev_detail, " dBm");
            draw_text_spaced(win, cx + 64, cy + 40, dev_detail, 0xFF888899, 11, 1);

            // Signal strength bars
            draw_bt_signal_bars(win, cx + card_w - 225, cy + 28, d->signal_bars);

            // Action Button on Right
            int act_btn_w = 90;
            int act_btn_h = 34;
            int act_btn_x = cx + card_w - act_btn_w - 18;
            int act_btn_y = cy + 17;
            int is_act_hover = (s->mx >= act_btn_x && s->mx < act_btn_x + act_btn_w && s->my >= act_btn_y && s->my < act_btn_y + act_btn_h);

            if (d->status == BT_STATUS_CONNECTED) {
              winmgr_draw_text(win, cx + card_w - 200, cy + 26, "Connected", 0xFF10B981);
              uint32_t dis_col = is_act_hover ? 0xFFEF4444 : 0xFF333342;
              settings_draw_liquid_glass_card(win, s, act_btn_x, act_btn_y, act_btn_w, act_btn_h, dis_col, dis_col, 0xFF4B5563, 6);
              winmgr_draw_text(win, act_btn_x + 10, act_btn_y + 9, "Disconnect", 0xFFFFFFFF);
            } else if (d->status == BT_STATUS_PAIRED) {
              winmgr_draw_text(win, cx + card_w - 185, cy + 26, "Paired", 0xFF60A5FA);
              uint32_t conn_col = is_act_hover ? 0xFF3B82F6 : 0xFF2563EB;
              settings_draw_liquid_glass_card(win, s, act_btn_x, act_btn_y, act_btn_w, act_btn_h, conn_col, conn_col, 0xFF60A5FA, 6);
              winmgr_draw_text(win, act_btn_x + 18, act_btn_y + 9, "Connect", 0xFFFFFFFF);
            } else if (d->status == BT_STATUS_PAIRING) {
              winmgr_draw_text(win, act_btn_x - 10, act_btn_y + 9, "Pairing...", 0xFFF59E0B);
            } else {
              uint32_t pair_col = is_act_hover ? 0xFF3B82F6 : 0xFF2563EB;
              settings_draw_liquid_glass_card(win, s, act_btn_x, act_btn_y, act_btn_w, act_btn_h, pair_col, pair_col, 0xFF60A5FA, 6);
              winmgr_draw_text(win, act_btn_x + 28, act_btn_y + 9, "Pair", 0xFFFFFFFF);
            }

            cy += dev_card_h + 12;
          }
        }
      }
    }
  }

  // Scrollbar indicator for scrollable pages (PT or PCONN subpage 1)
  if (s->page == PT || (s->page == PCONN && s->conn_subpage == 1)) {
    int total_content_h = 0;
    if (s->page == PT) {
      int row_h = 48;
      int gap = 2;
      int total_list_h = 18 * (row_h + gap);
      int auto_hide_h = 70;
      total_content_h = 50 + 60 + auto_hide_h + 30 + 55 + total_list_h + 80;
    } else {
      total_content_h = 350 + bt_get_device_count() * 80;
    }
    int visible_h = win->height - 40;
    if (total_content_h > visible_h) {
      int track_x = win->width - 7;
      int track_y = 45;
      int track_h = win->height - 55;
      int thumb_h = (visible_h * track_h) / total_content_h;
      if (thumb_h < 35) thumb_h = 35;
      int max_thumb_y = track_h - thumb_h;
      int max_sc = total_content_h - visible_h;
      int thumb_y = track_y + (s->scroll_y * max_thumb_y) / max_sc;
      if (thumb_y < track_y) thumb_y = track_y;
      if (thumb_y + thumb_h > track_y + track_h) thumb_y = track_y + track_h - thumb_h;

      winmgr_fill_rect(win, track_x, thumb_y, 4, thumb_h, 0x608888AA);
    }
  }

  // --- DROPDOWN OVERLAYS ---
  if (s->dropdown_open) {
    int cx = get_cx();
    int cy = 50 - s->scroll_y + 80; // Content start
    int card_w = win->width - cx - 20;

    if (s->dropdown_open == 1) { // Color Mode
        int d_x = cx + card_w - 180;
        int d_y = cy + 20 + 35 + 2; 
        int item_h = 45;
        settings_draw_liquid_glass_card(win, s, d_x, d_y, 160, item_h * 2 + 4, 0xFF141414, 0xFF141414, 0xFF444444, 10);
        
        DRAW_HOVER(win, s, d_x + 2, d_y + 2, 156, item_h, 0xFF141414, 0xFF3B82F6);
        draw_text_spaced(win, d_x + 10, d_y + 2 + (item_h - 14)/2 + 2, "Dark Mode", 0xFFFFFFFF, 14, 1);
        DRAW_HOVER(win, s, d_x + 2, d_y + 2 + item_h, 156, item_h, 0xFF141414, 0xFF3B82F6);
        draw_text_spaced(win, d_x + 10, d_y + 2 + item_h + (item_h - 14)/2 + 2, "Light Mode", 0xFFFFFFFF, 14, 1);
        
    } else if (s->dropdown_open == 2) { // Icon Filter
        int d_x = cx + card_w - 180;
        int d_y = cy + (fs * 6 + 40) + 40 + 105 + 35 + 2; 
        int item_h = 45;
        settings_draw_liquid_glass_card(win, s, d_x, d_y, 160, item_h * 4 + 4, 0xFF141414, 0xFF141414, 0xFF444444, 10);
        const char *fn[] = {"None", "Red", "Green", "Yellow"};
        for (int i=0; i<4; i++) {
            DRAW_HOVER(win, s, d_x + 2, d_y + 2 + i * item_h, 156, item_h, 0xFF141414, 0xFF3B82F6);
            draw_text_spaced(win, d_x + 10, d_y + 2 + i * item_h + (item_h - 14)/2 + 2, fn[i], 0xFFFFFFFF, 14, 1);
        }
    } else if (s->dropdown_open == 3) { // System Resolution
        int d_x = cx + card_w - 200;
        int d_y = cy + 32 + 35 + 2; 
        int item_h = 45;
        settings_draw_liquid_glass_card(win, s, d_x, d_y, 180, item_h * 9 + 4, 0xFF141414, 0xFF141414, 0xFF444444, 10);
        const char *res_names[] = {"800x600", "1024x768", "1280x720", "1280x800", "1440x900", "1600x900", "1920x1000", "1920x1040", "1920x1080"};
        for (int i=0; i<9; i++) {
            DRAW_HOVER(win, s, d_x + 2, d_y + 2 + i * item_h, 176, item_h, 0xFF141414, 0xFF3B82F6);
            draw_text_spaced(win, d_x + 10, d_y + 2 + i * item_h + (item_h - 14)/2 + 2, res_names[i], 0xFFFFFFFF, 14, 1);
        }
    } else if (s->dropdown_open == 4) { // Font Size
        int d_x = cx + 25;
        int d_y = cy + 95 + 45 + 2; 
        int item_h = 45;
        settings_draw_liquid_glass_card(win, s, d_x, d_y, card_w - 50, item_h * 3 + 4, 0xFF141414, 0xFF141414, 0xFF444444, 10);
        const char *sz_names[] = {"Normal (16px)", "Large (20px)", "Extra Large (24px)"};
        for (int i=0; i<3; i++) {
            DRAW_HOVER(win, s, d_x + 2, d_y + 2 + i * item_h, card_w - 54, item_h, 0xFF141414, 0xFF3B82F6);
            draw_text_spaced(win, d_x + 10, d_y + 2 + i * item_h + (item_h - 14)/2 + 2, sz_names[i], 0xFFFFFFFF, 14, 1);
        }
    } else if (s->dropdown_open == 5) { // Font Style / Weight
        int d_x = cx + 25;
        int d_y = cy + 180 + 95 + 45 + 2; 
        int item_h = 45;
        settings_draw_liquid_glass_card(win, s, d_x, d_y, card_w - 50, item_h * 2 + 4, 0xFF141414, 0xFF141414, 0xFF444444, 10);
        const char *st_names[] = {"Regular", "Bold"};
        for (int i=0; i<2; i++) {
            DRAW_HOVER(win, s, d_x + 2, d_y + 2 + i * item_h, card_w - 54, item_h, 0xFF141414, 0xFF3B82F6);
            draw_text_spaced(win, d_x + 10, d_y + 2 + i * item_h + (item_h - 14)/2 + 2, st_names[i], 0xFFFFFFFF, 14, 1);
        }
    }
  }
}

static void apply_config(sstate_t *s) {
  int res_w[] = {800, 1024, 1280, 1280, 1440, 1600, 1920, 1920, 1920};
  int res_h[] = {600, 768, 720, 800, 900, 900, 1000, 1040, 1080};
  extern int screen_width, screen_height;
  if (screen_width != res_w[s->sel_res] || screen_height != res_h[s->sel_res]) {
      extern void screen_set_resolution(int width, int height);
      screen_set_resolution(res_w[s->sel_res], res_h[s->sel_res]);
  }

  strcpy(global_config.lock_password, s->pw);
  global_config.wallpaper_index = s->wp; // Save index
  global_config.wallpaper_type = 3;      // Force JPG/PNG
  global_config.theme_mode = s->th;
  global_config.show_desktop_icons = s->di;
  global_config.icon_filter = s->filter;
  global_config.icon_filter_intensity = s->icon_int;
  global_config.icon_bg_filter_intensity = s->bg_int;
  global_config.show_clock_widget = s->show_clock;
  global_config.show_calendar_widget = s->show_calendar;
  global_config.show_sysmon_widget = s->show_sysmon;
  global_config.timezone_offset_m = s->tz;
  global_config.auto_hide_taskbar = s->auto_hide_taskbar;
  global_config.font_size = s->font_size;
  global_config.font_style = s->font_style;

  extern void winmgr_toggle_sysmon(int);
  winmgr_toggle_sysmon(s->show_sysmon);
 
  theme_set_mode(s->th);

  global_config.num_pinned = s->num_pinned;
  for (int i = 0; i < s->num_pinned; i++) {
    global_config.pinned[i] = s->pinned[i];
  }

  config_save();
  for (int i = 0; i < window_count; i++) {
    if (windows[i].id != 0) {
      windows[i].needs_redraw = 1;
    }
  }
  print_serial("SETTINGS: Calling desktop_invalidate...\n");
  desktop_invalidate();
  desktop_draw(); // Re-decode wallpaper into desktop_buffer NOW (live update)
  extern void compositor_invalidate_wallpaper_cache(void);
  compositor_invalidate_wallpaper_cache();
  compositor_invalidate_rect(0, 0, screen_width, screen_height);
  print_serial("SETTINGS: Configuration applied (theme updated).\n");
}

static void settings_on_mouse(void *w, int mx, int my, int buttons) {
  int fs = ui_get_font_scale();
  window_t *win = (window_t *)w;
  sstate_t *s = (sstate_t *)win->user_data;
  if (!s) return;

  int rx = mx;
  int ry = my;
  static int lb = 0;
  int click = (buttons & 1) && !(lb & 1);
  lb = buttons;

  s->mx = rx;
  s->my = ry;

  // Track hover state discretely so moving the mouse does not cause edge flickering
  int cur_hover_tab = -1;
  if (rx >= 15 && rx < get_sidebar_width() - 15 && ry >= 45) {
    int item_h = fs + 24;
    int spacing = 10;
    int idx = (ry - 45) / (item_h + spacing);
    int rem = (ry - 45) % (item_h + spacing);
    if (idx >= 0 && idx < NP && rem < item_h) {
      cur_hover_tab = idx;
    }
  }

  int cur_hover_dropdown = -1;
  if (s->dropdown_open) {
    int dcx = get_cx();
    int dcy = 50 + 80;
    int dcw = win->width - dcx - 20;
    int ry_scroll = ry + s->scroll_y;
    int item_h = 45;
    if (s->dropdown_open == 1) {
      int d_x = dcx + dcw - 180;
      int d_y = dcy + 20 + 35 + 2;
      if (rx >= d_x + 2 && rx <= d_x + 158 && ry_scroll >= d_y + 2 && ry_scroll < d_y + 2 + item_h * 2) {
        cur_hover_dropdown = (ry_scroll - (d_y + 2)) / item_h;
      }
    } else if (s->dropdown_open == 2) {
      int d_x = dcx + dcw - 180;
      int d_y = dcy + (fs * 6 + 40) + 40 + 105 + 35 + 2;
      if (rx >= d_x + 2 && rx <= d_x + 158 && ry_scroll >= d_y + 2 && ry_scroll < d_y + 2 + item_h * 4) {
        cur_hover_dropdown = (ry_scroll - (d_y + 2)) / item_h;
      }
    } else if (s->dropdown_open == 3) {
      int d_x = dcx + dcw - 200;
      int d_y = dcy + 32 + 35 + 2;
      if (rx >= d_x + 2 && rx <= d_x + 178 && ry_scroll >= d_y + 2 && ry_scroll < d_y + 2 + item_h * 9) {
        cur_hover_dropdown = (ry_scroll - (d_y + 2)) / item_h;
      }
    } else if (s->dropdown_open == 4) {
      int d_x = dcx + 25;
      int d_y = dcy + 95 + 45 + 2;
      if (rx >= d_x + 2 && rx <= d_x + dcw - 52 && ry_scroll >= d_y + 2 && ry_scroll < d_y + 2 + item_h * 3) {
        cur_hover_dropdown = (ry_scroll - (d_y + 2)) / item_h;
      }
    }
  }

  int cur_hover_card = -1;
  if (!s->dropdown_open) {
    if (s->page == PA) {
      int ccx = get_cx();
      int ccw = win->width - ccx - 20;
      int ry_sc = ry + s->scroll_y - (int)s->page_anim.current_val;
      int ccy = 50 + 30;
      if (rx >= ccx && rx <= ccx + ccw && ry_sc >= ccy && ry_sc <= ccy + (fs * 2 + 10)) {
        cur_hover_card = 1;
      } else if (rx >= ccx && rx <= ccx + ccw && ry_sc >= ccy + 60 && ry_sc <= ccy + 60 + (fs * 2 + 10)) {
        cur_hover_card = 2;
      }
    } else if (s->page == PWALL) {
      int ccx = get_cx();
      int ccy = 50 - s->scroll_y + (int)s->page_anim.current_val;
      int s0_x, s0_y, s0_w, s0_h, s0_r;
      int s1_x, s1_y, s1_w, s1_h, s1_r;
      int s2_x, s2_y, s2_w, s2_h, s2_r;
      int s3_x, s3_y, s3_w, s3_h, s3_r;
      int btn_x, btn_y, btn_w, btn_h;
      get_cascade_wallpaper_layout(win, ccx, ccy,
                                   &s0_x, &s0_y, &s0_w, &s0_h, &s0_r,
                                   &s1_x, &s1_y, &s1_w, &s1_h, &s1_r,
                                   &s2_x, &s2_y, &s2_w, &s2_h, &s2_r,
                                   &s3_x, &s3_y, &s3_w, &s3_h, &s3_r,
                                   &btn_x, &btn_y, &btn_w, &btn_h);
      if (rx >= btn_x && rx < btn_x + btn_w && ry >= btn_y && ry < btn_y + btn_h) {
        cur_hover_card = 10;
      } else if (rx >= s1_x && rx < s1_x + s1_w && ry >= s1_y && ry < s1_y + s1_h) {
        cur_hover_card = 11;
      } else if (rx >= s2_x && rx < s2_x + s2_w && ry >= s2_y && ry < s2_y + s2_h) {
        cur_hover_card = 12;
      }
    } else if (s->page == PC) {
      int ccx = get_cx();
      int ccw = win->width - ccx - 20;
      int ry_sc = ry + s->scroll_y - (int)s->page_anim.current_val;
      int ccy = 50 + 80 + 200;
      if (rx >= ccx + ccw - 85 && rx <= ccx + ccw - 20 && ry_sc >= ccy + 60 && ry_sc <= ccy + 60 + (fs + 24)) {
        cur_hover_card = 3;
      }
    } else if (s->page == PT) {
      int ccx = get_cx();
      int ccw = win->width - ccx - 20;
      int ry_sc = ry + s->scroll_y - (int)s->page_anim.current_val;
      int ccy = 50 + 60;
      int auto_hide_h = 70;
      if (rx >= ccx && rx <= ccx + ccw && ry_sc >= ccy && ry_sc <= ccy + auto_hide_h) {
        cur_hover_card = 100;
      } else {
        int list_y = ccy + auto_hide_h + 30 + 55;
        int row_h = 50;
        if (rx >= ccx && rx <= ccx + ccw && ry_sc >= list_y && ry_sc < list_y + 18 * row_h) {
          int hov_row = (ry_sc - list_y) / row_h;
          cur_hover_card = 101 + hov_row;
        }
      }
    }
  }

  int hover_changed = 0;
  if (cur_hover_tab != s->last_hover_tab) {
    s->last_hover_tab = cur_hover_tab;
    hover_changed = 1;
  }
  if (cur_hover_dropdown != s->last_hover_dropdown) {
    s->last_hover_dropdown = cur_hover_dropdown;
    hover_changed = 1;
  }
  if (cur_hover_card != s->last_hover_card) {
    s->last_hover_card = cur_hover_card;
    hover_changed = 1;
  }

  if (hover_changed) {
    winmgr_invalidate_rect(win, get_sidebar_width(), 32, win->width - get_sidebar_width(), win->height - 32);
  }

  // 1. Sidebar handling (Premium Dark Sidebar)
  if (click && rx < get_sidebar_width() && ry >= 32) {
    int item_h = fs + 24;
    int spacing = 10;
    int nh = (ry - 45) / (item_h + spacing);
    if (ry < 45) nh = 0;
    if (nh >= 0 && nh < NP) {
      if (s->page != nh) {
        s->page = nh;
        s->scroll_y = 0;
        s->conn_subpage = 0;
        s->picker_open = 0;
        s->dropdown_open = 0;
        if (s->page == PWALL && s->wp_order[0] != s->wp) {
          for (int i = 0; i < 4; i++) {
            s->wp_order[i] = (s->wp + i) % 4;
          }
          s->carousel_shift = 0;
          s->carousel_anim.active = 0;
          s->carousel_anim.current_val = 0.0f;
        }
        float target_tab_y = (float)(45 + nh * (item_h + spacing));
        if (s->tab_anim_y.current_val <= 0.0f) {
          s->tab_anim_y.current_val = target_tab_y;
        }
        anim_start_spring(&s->tab_anim_y, s->tab_anim_y.current_val, target_tab_y, 400.0f, 32.0f);
        anim_init_val(&s->page_anim, 32.0f);
        anim_start_spring(&s->page_anim, 32.0f, 0.0f, 320.0f, 30.0f);
        win->needs_redraw = 1;
        WIN_DIRTY(win);
        extern int ui_dirty;
        ui_dirty = 1;
      }
      return;
    }
  }

  // Handle dragging release
  if (!(buttons & 1)) {
    s->dragging_icon = 0;
    s->dragging_bg = 0;
  }

  // DROPDOWN LOGIC (High priority overlay after picker)
  if (s->dropdown_open) {
      if (click) {
          int cw = win->width - get_cx() - 20;
          int cy = 50 + 80; // Content start
          int ry_scroll = ry + s->scroll_y;
          if (s->dropdown_open == 1) { // Color Mode
              int d_x = get_cx() + cw - 180;
              int d_y = cy + 20 + 35 + 2;
              int item_h = 45;
              if (rx >= d_x && rx <= d_x + 160 && ry_scroll >= d_y && ry_scroll <= d_y + item_h * 2 + 4) {
                  int opt = (ry_scroll - d_y - 2) / item_h;
                  if (opt >= 0 && opt < 2) s->th = (opt == 0 ? 0 : 1);
                  apply_config(s);
              }
              s->dropdown_open = 0;
              win->needs_redraw = 1;
              WIN_DIRTY(win);
              return;
          } else if (s->dropdown_open == 2) { // Icon Filter
              int d_x = get_cx() + cw - 180;
              int d_y = cy + (fs * 6 + 40) + 40 + 105 + 35 + 2; 
              int item_h = 45;
              if (rx >= d_x && rx <= d_x + 160 && ry_scroll >= d_y && ry_scroll <= d_y + item_h * 4 + 4) {
                  int opt = (ry_scroll - d_y - 2) / item_h;
                  if (opt >= 0 && opt < 4) s->filter = opt;
                  apply_config(s);
              }
              s->dropdown_open = 0;
              win->needs_redraw = 1;
              WIN_DIRTY(win);
              return;
          } else if (s->dropdown_open == 3) { // System Resolution
              int d_x = get_cx() + cw - 200;
              int d_y = cy + 32 + 35 + 2;
              int item_h = 45;
              if (rx >= d_x && rx <= d_x + 180 && ry_scroll >= d_y && ry_scroll <= d_y + item_h * 9 + 4) {
                  int opt = (ry_scroll - d_y - 2) / item_h;
                  if (opt >= 0 && opt < 9) {
                      s->sel_res = opt;
                      apply_config(s);
                  }
              }
              s->dropdown_open = 0;
              win->needs_redraw = 1;
              WIN_DIRTY(win);
              return;
          } else if (s->dropdown_open == 4) { // Font Size
              int d_x = get_cx() + 25;
              int d_y = cy + 95 + 45 + 2;
              int item_h = 45;
              if (rx >= d_x && rx <= d_x + cw - 50 && ry_scroll >= d_y && ry_scroll <= d_y + item_h * 3 + 4) {
                  int opt = (ry_scroll - d_y - 2) / item_h;
                  if (opt >= 0 && opt < 3) {
                      s->font_size = opt;
                      global_config.font_size = opt;
                      apply_config(s);
                  }
              }
              s->dropdown_open = 0;
              win->needs_redraw = 1;
              WIN_DIRTY(win);
              return;
          } else if (s->dropdown_open == 5) { // Font Style / Weight
              int d_x = get_cx() + 25;
              int d_y = cy + 180 + 95 + 45 + 2;
              int item_h = 45;
              if (rx >= d_x && rx <= d_x + cw - 50 && ry_scroll >= d_y && ry_scroll <= d_y + item_h * 2 + 4) {
                  int opt = (ry_scroll - d_y - 2) / item_h;
                  if (opt >= 0 && opt < 2) {
                      s->font_style = opt;
                      global_config.font_style = opt;
                      apply_config(s);
                  }
              }
              s->dropdown_open = 0;
              win->needs_redraw = 1;
              WIN_DIRTY(win);
              return;
          }
      }
      if (!click) return;
  }


  int cw = win->width - get_cx() - 20;

  // Personalization Sliders (Needs rx/ry before scroll compensation)
  if (s->page == PB) {
    if (s->dragging_icon) {
      int val = (rx - get_cx()) * 255 / cw;
      if (val < 0) val = 0;
      if (val > 255) val = 255;
      s->icon_int = val; win->needs_redraw = 1; WIN_DIRTY(win);
    } else if (s->dragging_bg) {
      int val = (rx - get_cx()) * 255 / cw;
      if (val < 0) val = 0;
      if (val > 255) val = 255;
      s->bg_int = val; win->needs_redraw = 1; WIN_DIRTY(win);
    }
  }

  if (!click && !s->dragging_icon && !s->dragging_bg) return;

  // 2. Content area compensation (Scroll)
  int content_cx = get_cx();
  int ry_scroll = ry + s->scroll_y - (int)s->page_anim.current_val;

  // Home Page (PA)
  if (s->page == PA) {
    int cy = 50 + 30; // Card 1 offset
    if (click && rx >= content_cx && rx <= content_cx + cw && ry_scroll >= cy && ry_scroll <= cy + (fs * 2 + 10)) {
      s->th = !s->th; apply_config(s); win->needs_redraw = 1;
    }
    cy += 60; // Card 2 offset
    if (click && rx >= content_cx && rx <= content_cx + cw && ry_scroll >= cy && ry_scroll <= cy + (fs * 2 + 10)) {
      s->page = PWALL; s->scroll_y = 0;
      if (s->wp_order[0] != s->wp) {
        for (int i = 0; i < 4; i++) {
          s->wp_order[i] = (s->wp + i) % 4;
        }
        s->carousel_shift = 0;
        s->carousel_anim.active = 0;
        s->carousel_anim.current_val = 0.0f;
      }
      int item_h = fs + 24;
      int spacing = 10;
      float target_tab_y = (float)(45 + PWALL * (item_h + spacing));
      if (s->tab_anim_y.current_val <= 0.0f) {
        s->tab_anim_y.current_val = target_tab_y;
      }
      anim_start_spring(&s->tab_anim_y, s->tab_anim_y.current_val, target_tab_y, 400.0f, 32.0f);
      anim_init_val(&s->page_anim, 32.0f);
      anim_start_spring(&s->page_anim, 32.0f, 0.0f, 320.0f, 30.0f);
      win->needs_redraw = 1;
      WIN_DIRTY(win);
      extern int ui_dirty;
      ui_dirty = 1;
    }
  }

  // Wallpaper Page (PWALL)
  if (s->page == PWALL) {
    int cx = get_cx();
    int cy = 50 - s->scroll_y + (int)s->page_anim.current_val;

    int s0_x, s0_y, s0_w, s0_h, s0_r;
    int s1_x, s1_y, s1_w, s1_h, s1_r;
    int s2_x, s2_y, s2_w, s2_h, s2_r;
    int s3_x, s3_y, s3_w, s3_h, s3_r;
    int btn_x, btn_y, btn_w, btn_h;

    get_cascade_wallpaper_layout(win, cx, cy,
                                 &s0_x, &s0_y, &s0_w, &s0_h, &s0_r,
                                 &s1_x, &s1_y, &s1_w, &s1_h, &s1_r,
                                 &s2_x, &s2_y, &s2_w, &s2_h, &s2_r,
                                 &s3_x, &s3_y, &s3_w, &s3_h, &s3_r,
                                 &btn_x, &btn_y, &btn_w, &btn_h);

    if (click) {
      // 1. Click on Apply button -> applies current focused wallpaper (Slot 0)
      if (rx >= btn_x && rx <= btn_x + btn_w && ry >= btn_y && ry <= btn_y + btn_h) {
        s->wp = s->wp_order[0];
        apply_config(s);
        s->apply_feedback_ticks = 40;
        win->needs_redraw = 1;
        compositor_invalidate_rect(win->x, win->y, win->width, win->height);
        extern int ui_dirty;
        ui_dirty = 1;
        return;
      }

      // Check clicks on cards
      int in_s0 = (rx >= s0_x && rx <= s0_x + s0_w && ry >= s0_y && ry <= s0_y + s0_h);
      int in_s1 = (rx >= s1_x && rx <= s1_x + s1_w && ry >= s1_y && ry <= s1_y + s1_h);
      int in_s2 = (rx >= s2_x && rx <= s2_x + s2_w && ry >= s2_y && ry <= s2_y + s2_h);

      if (!s->carousel_anim.active) {
        // 2. Click on 2nd wallpaper (Slot 1) -> slides up to Slot 0, Slot 0 slides left, Slot 2 -> Slot 1, Slot 3 -> Slot 2
        if (in_s1 && !in_s0) {
          s->carousel_shift = 1;
          anim_init_val(&s->carousel_anim, 0.0f);
          anim_start_spring(&s->carousel_anim, 0.0f, 1.0f, 320.0f, 26.0f);
          win->needs_redraw = 1;
          compositor_invalidate_rect(win->x, win->y, win->width, win->height);
          extern int ui_dirty;
          ui_dirty = 1;
          return;
        }

        // 3. Click on 3rd wallpaper (Slot 2) -> shifts by 2
        if (in_s2 && !in_s1 && !in_s0) {
          s->carousel_shift = 2;
          anim_init_val(&s->carousel_anim, 0.0f);
          anim_start_spring(&s->carousel_anim, 0.0f, 1.0f, 320.0f, 26.0f);
          win->needs_redraw = 1;
          compositor_invalidate_rect(win->x, win->y, win->width, win->height);
          extern int ui_dirty;
          ui_dirty = 1;
          return;
        }
      }
    }
  }

  // Personalization Page (PB)
  if (s->page == PB) {
    int cy = 50 + 80;
    // First Card: Color Mode
    if (click && rx >= content_cx + cw - 180 && rx <= content_cx + cw - 20 && ry_scroll >= cy + 20 && ry_scroll <= cy + 55) {
      s->dropdown_open = 1; win->needs_redraw = 1; WIN_DIRTY(win);
    }
    cy += (fs * 6 + 40) + 40;
    // Second Card: Desktop Icons
    if (click && rx >= content_cx + cw - 75 && rx <= content_cx + cw - 20 && ry_scroll >= cy + 32 && ry_scroll <= cy + 62) {
      s->di = !s->di; apply_config(s); win->needs_redraw = 1;
    }
    // Second Card: Icon Filter
    if (click && rx >= content_cx + cw - 180 && rx <= content_cx + cw - 20 && ry_scroll >= cy + 105 && ry_scroll <= cy + 140) {
      s->dropdown_open = 2; win->needs_redraw = 1; WIN_DIRTY(win);
    }
  }

  // System settings (PD)
  if (s->page == PD) {
    int cy = 50 + 80;
    if (click && rx >= content_cx + cw - 200 && rx <= content_cx + cw - 20 && ry_scroll >= cy + 32 && ry_scroll <= cy + 67) {
      s->dropdown_open = 3; win->needs_redraw = 1; WIN_DIRTY(win);
    }
  }

  // Widgets settings (PW)
  if (s->page == PW) {
    int cy = 50 + 80;
    if (click && rx >= content_cx + cw - 75 && rx <= content_cx + cw - 20) {
       if (ry_scroll >= cy + 25 && ry_scroll <= cy + 55) { s->show_clock = !s->show_clock; apply_config(s); win->needs_redraw = 1; }
       if (ry_scroll >= cy + 75 && ry_scroll <= cy + 105) { s->show_calendar = !s->show_calendar; apply_config(s); win->needs_redraw = 1; }
       if (ry_scroll >= cy + 125 && ry_scroll <= cy + 155) { s->show_sysmon = !s->show_sysmon; apply_config(s); win->needs_redraw = 1; }
    }
  }

  // Fonts & Style settings (PF)
  if (s->page == PF) {
    int cy = 50 + 80;
    if (click && rx >= content_cx + 25 && rx <= content_cx + cw - 25 && ry_scroll >= cy + 95 && ry_scroll <= cy + 140) {
      s->dropdown_open = 4; win->needs_redraw = 1; WIN_DIRTY(win);
    }
    int cy2 = cy + 180;
    if (click && rx >= content_cx + 25 && rx <= content_cx + cw - 25 && ry_scroll >= cy2 + 95 && ry_scroll <= cy2 + 140) {
      s->dropdown_open = 5; win->needs_redraw = 1; WIN_DIRTY(win);
    }
  }

  // Taskbar settings (PT)
  if (s->page == PT) {
    int cy = 50 + 60;
    int auto_hide_h = 70;
    if (click && rx >= content_cx && rx <= content_cx + cw && ry_scroll >= cy && ry_scroll <= cy + auto_hide_h) {
      s->auto_hide_taskbar = !s->auto_hide_taskbar; apply_config(s); win->needs_redraw = 1;
    }
    cy += auto_hide_h + 30; // Move past Auto-hide card and gap
    int list_y = cy + 55;
    int row_h = 48;
    int gap = 2;
    for (int i = 0; i < 18; i++) {
      if (click && rx >= content_cx && rx <= content_cx + cw && ry_scroll >= list_y && ry_scroll < list_y + row_h) {
        int is_pinned = 0, pin_idx = -1;
        for (int j = 0; j < s->num_pinned; j++) {
          if (s->pinned[j] == i) { is_pinned = 1; pin_idx = j; break; }
        }
        if (is_pinned) {
          for (int j = pin_idx; j < s->num_pinned - 1; j++) s->pinned[j] = s->pinned[j + 1];
          s->num_pinned--;
        } else if (s->num_pinned < 32) {
          s->pinned[s->num_pinned++] = i;
        }
        apply_config(s); win->needs_redraw = 1;
      }
      list_y += row_h + gap;
    }
  }

  // Account settings (PC)
  if (s->page == PC) {
    int cy = 50 + 80;
    cy += 200; // Match settings_draw's jump to password card
    if (click && rx >= content_cx + cw - 85 && rx <= content_cx + cw - 20 && ry_scroll >= cy + 60 && ry_scroll <= cy + 100) {
      apply_config(s); win->needs_redraw = 1;
    }
  }

  // Connections & Bluetooth settings (PCONN)
  if (s->page == PCONN) {
    if (s->conn_subpage == 0) {
      if (s->wifi_pwd_open && click) {
        int mw = 400;
        int mx = content_cx + (cw - mw) / 2;
        int my = 180;
        if (rx >= mx + 20 && rx <= mx + 185 && ry >= my + 132 && ry <= my + 168) {
          s->wifi_pwd_open = 0;
          win->needs_redraw = 1;
          WIN_DIRTY(win);
          return;
        }
        if (rx >= mx + 215 && rx <= mx + 380 && ry >= my + 132 && ry <= my + 168) {
          if (s->wifi_pwd_len > 0) {
            wifi_connect(s->wifi_pwd_ssid, s->wifi_pwd_buf);
            s->wifi_pwd_open = 0;
            win->needs_redraw = 1;
            WIN_DIRTY(win);
          }
          return;
        }
        return;
      }
      // 1. Wi-Fi Card Toggle
      int cy = 50 + 80;
      int wifi_card_h = 100;
      if (click && rx >= content_cx + cw - 175 && rx <= content_cx + cw - 93 &&
          ry_scroll >= cy + 28 && ry_scroll <= cy + 58) {
        const wifi_pci_info_t *winfo = wifi_get_pci_info();
        if (winfo && winfo->fw_alive) {
          wifi_start_scan();
          win->needs_redraw = 1;
          WIN_DIRTY(win);
          return;
        }
      }
      if (click && rx >= content_cx + cw - 75 && rx <= content_cx + cw - 20 &&
          ry_scroll >= cy + 25 && ry_scroll <= cy + 55) {
        s->wifi_enabled = !s->wifi_enabled;
        win->needs_redraw = 1;
        WIN_DIRTY(win);
        return;
      }

      cy += wifi_card_h + 20;

      // 2. Bluetooth Card Toggle
      int bt_card_h = 110;
      if (click && rx >= content_cx + cw - 135 && rx <= content_cx + cw - 80 &&
          ry_scroll >= cy + 30 && ry_scroll <= cy + 60) {
        bt_set_enabled(!bt_is_enabled());
        win->needs_redraw = 1;
        WIN_DIRTY(win);
        return;
      }

      // Clicking anywhere on Bluetooth Card navigates to the Dedicated Bluetooth Subpage!
      if (click && rx >= content_cx && rx <= content_cx + cw &&
          ry_scroll >= cy && ry_scroll <= cy + bt_card_h) {
        s->conn_subpage = 1;
        s->scroll_y = 0;
        s->subpage_open_tick = get_timer_ticks();
        anim_init_val(&s->page_anim, 25.0f);
        anim_start_spring(&s->page_anim, 25.0f, 0.0f, 320.0f, 30.0f);
        win->needs_redraw = 1;
        WIN_DIRTY(win);
        return;
      }

      cy += bt_card_h + 20 + 98;
      if (click && rx >= content_cx && rx <= content_cx + cw &&
          ry_scroll >= cy + 36) {
        const wifi_pci_info_t *winfo = wifi_get_pci_info();
        if (winfo && winfo->fw_alive && winfo->ap_count > 0) {
          wifi_ap_info_t aps[16];
          int n_aps = wifi_get_scan_results(aps, 16);
          int idx = (ry_scroll - (cy + 36)) / 24;
          if (idx >= 0 && idx < n_aps && aps[idx].ssid[0]) {
            if (aps[idx].is_wpa2) {
              s->wifi_pwd_open = 1;
              strncpy(s->wifi_pwd_ssid, aps[idx].ssid, 32);
              s->wifi_pwd_ssid[32] = '\0';
              s->wifi_pwd_buf[0] = '\0';
              s->wifi_pwd_len = 0;
            } else {
              wifi_connect(aps[idx].ssid, "");
            }
            win->needs_redraw = 1;
            WIN_DIRTY(win);
            return;
          }
        }
      }
    } else if (s->conn_subpage == 1) {
      // Prevent click fallthrough immediately after opening subpage (grace period: ~120ms)
      if (click && (get_timer_ticks() - s->subpage_open_tick < 30)) {
        return;
      }

      // --- DEDICATED BLUETOOTH VIEW ---
      int cy = 50;

      // Back Button "< Connections"
      if (click && rx >= content_cx && rx <= content_cx + 140 &&
          ry_scroll >= cy && ry_scroll <= cy + 36) {
        s->conn_subpage = 0;
        s->scroll_y = 0;
        s->subpage_open_tick = get_timer_ticks();
        anim_init_val(&s->page_anim, 25.0f);
        anim_start_spring(&s->page_anim, 25.0f, 0.0f, 320.0f, 30.0f);
        win->needs_redraw = 1;
        WIN_DIRTY(win);
        return;
      }

      cy += 50 + 75; // past header

      // Master Bluetooth Toggle
      if (click && rx >= content_cx + cw - 75 && rx <= content_cx + cw - 20 &&
          ry_scroll >= cy + 20 && ry_scroll <= cy + 50) {
        bt_set_enabled(!bt_is_enabled());
        win->needs_redraw = 1;
        WIN_DIRTY(win);
        return;
      }

      cy += 85 + 20;

      if (bt_is_enabled()) {
        // "Scan for Devices" Button
        int btn_w = 160, btn_h = 38;
        int btn_x = content_cx + cw - btn_w - 15;
        int btn_y = cy + 11;
        if (click && rx >= btn_x && rx <= btn_x + btn_w &&
            ry_scroll >= btn_y && ry_scroll <= btn_y + btn_h) {
          uint32_t now_ticks = get_timer_ticks();
          if (!bt_is_scanning()) {
            bt_start_scan();
            s->scan_click_tick = now_ticks;
          } else {
            // Only stop if user explicitly clicks and at least 1.5 seconds elapsed (prevents accidental double-click toggle)
            if (now_ticks - s->scan_click_tick > 375) {
              bt_stop_scan();
              s->scan_click_tick = now_ticks;
            }
          }
          win->needs_redraw = 1;
          WIN_DIRTY(win);
          return;
        }

        cy += 60 + 25 + 35; // past scanner bar and subheader

        // Device Action Buttons (Pair / Connect / Disconnect)
        int count = bt_get_device_count();
        for (int i = 0; i < count; i++) {
          bt_device_t *d = bt_get_device(i);
          if (!d) continue;

          int dev_card_h = 68;
          int act_btn_w = 90, act_btn_h = 34;
          int act_btn_x = content_cx + cw - act_btn_w - 18;
          int act_btn_y = cy + 17;

          if (click && rx >= act_btn_x && rx <= act_btn_x + act_btn_w &&
              ry_scroll >= act_btn_y && ry_scroll <= act_btn_y + act_btn_h) {
            if (d->status == BT_STATUS_CONNECTED) {
              bt_disconnect_device(i);
            } else if (d->status == BT_STATUS_PAIRED) {
              bt_connect_device(i);
            } else if (d->status == BT_STATUS_DISCOVERED) {
              bt_pair_device(i);
            }
            win->needs_redraw = 1;
            WIN_DIRTY(win);
            return;
          }

          cy += dev_card_h + 12;
        }
      }
    }
  }

  // Logic for PD, PW, PF is now handled in the modern sections above
}

static void settings_on_scroll(void *w, int direction) {
  window_t *win = (window_t *)w;
  sstate_t *s = (sstate_t *)win->user_data;
  if (!s) return;

  // Calculate actual max scroll based on content in current page
  int max_scroll = 0;
  int fs = ui_get_font_scale();
  if (s->page == PCONN && s->conn_subpage == 1) {
    int dev_count = bt_get_device_count();
    // Header (50+75) + Master Card (105) + Scanner (85) + Devices header (35) + devices (count * 80)
    int total_content_h = 350 + dev_count * 80;
    int visible_h = win->height - 40;
    if (total_content_h > visible_h) {
      max_scroll = total_content_h - visible_h;
    } else {
      max_scroll = 0;
    }
  } else if (s->page == PT) {
    int row_h = 48;
    int gap = 2;
    int total_list_h = 18 * (row_h + gap);
    int auto_hide_h = 70;
    int total_content_h = 50 + 60 + auto_hide_h + 30 + 55 + total_list_h + 80;
    int visible_h = win->height - 40;
    if (total_content_h > visible_h) {
      max_scroll = total_content_h - visible_h;
    } else {
      max_scroll = 0;
    }
  } else {
    max_scroll = 0; // Other pages fit completely within the window
  }

  // Wheel UP (direction > 0) -> scroll viewport UP -> decrease scroll_y
  s->scroll_y -= direction * 40;

  if (s->scroll_y < 0) s->scroll_y = 0;
  if (s->scroll_y > max_scroll) s->scroll_y = max_scroll;

  win->needs_redraw = 1;
  WIN_DIRTY(win);
}

static void settings_on_key(void *w, int key, char ascii) {
  window_t *win = (window_t *)w;
  sstate_t *s = (sstate_t *)win->user_data;
  if (!s || !win) return;

  if (s->page == PCONN && s->wifi_pwd_open) {
    if (key == 0x01) { /* Esc */
      s->wifi_pwd_open = 0;
    } else if (key == 0x1C || ascii == '\n' || ascii == '\r') { /* Enter */
      if (s->wifi_pwd_len > 0) {
        wifi_connect(s->wifi_pwd_ssid, s->wifi_pwd_buf);
        s->wifi_pwd_open = 0;
      }
    } else if (key == 0x0E || ascii == '\b') { /* Backspace */
      if (s->wifi_pwd_len > 0) {
        s->wifi_pwd_len--;
        s->wifi_pwd_buf[s->wifi_pwd_len] = '\0';
      }
    } else if (ascii >= 32 && ascii <= 126 && s->wifi_pwd_len < 63) {
      s->wifi_pwd_buf[s->wifi_pwd_len++] = ascii;
      s->wifi_pwd_buf[s->wifi_pwd_len] = '\0';
    }
    win->needs_redraw = 1;
    WIN_DIRTY(win);
    return;
  }

  // Wallpaper Section Keyboard Navigation (PWALL)
  if (s->page == PWALL) {
    if (key == 0x4D || ascii == 'd' || ascii == 'D') { // Right Arrow -> next wallpaper slide
      if (!s->carousel_anim.active) {
        s->carousel_shift = 1;
        anim_init_val(&s->carousel_anim, 0.0f);
        anim_start_spring(&s->carousel_anim, 0.0f, 1.0f, 320.0f, 26.0f);
        win->needs_redraw = 1;
        compositor_invalidate_rect(win->x, win->y, win->width, win->height);
        extern int ui_dirty; ui_dirty = 1;
      }
      return;
    }
    if (key == 0x4B || ascii == 'a' || ascii == 'A') { // Left Arrow
      if (!s->carousel_anim.active) {
        s->carousel_shift = 3;
        anim_init_val(&s->carousel_anim, 0.0f);
        anim_start_spring(&s->carousel_anim, 0.0f, 1.0f, 320.0f, 26.0f);
        win->needs_redraw = 1;
        compositor_invalidate_rect(win->x, win->y, win->width, win->height);
        extern int ui_dirty; ui_dirty = 1;
      }
      return;
    }
    if (key == 0x1C || ascii == '\n' || ascii == '\r' || ascii == ' ') { // Enter or Space -> Apply Wallpaper
      s->wp = s->wp_order[0];
      apply_config(s);
      s->apply_feedback_ticks = 40;
      win->needs_redraw = 1;
      compositor_invalidate_rect(win->x, win->y, win->width, win->height);
      extern int ui_dirty; ui_dirty = 1;
      return;
    }
  }

  // 3. Account Settings Password Input
  if (s->page == PC) {
    if (ascii == '\b') {
      if (s->pwc > 0) {
        s->pw[--s->pwc] = 0;
        win->needs_redraw = 1;
        compositor_invalidate_rect(win->x, win->y, win->width, win->height);
        extern int ui_dirty; ui_dirty = 1;
      }
    } else if (ascii >= ' ' && ascii <= '~' && s->pwc < 31) {
      s->pw[s->pwc++] = ascii;
      s->pw[s->pwc] = 0;
      win->needs_redraw = 1;
      compositor_invalidate_rect(win->x, win->y, win->width, win->height);
      extern int ui_dirty; ui_dirty = 1;
    }
  }
}

static void settings_on_close(void *w) {
  window_t *win = (window_t *)w;
  if (win == settings_win) {
    settings_win = NULL;
  }
  if (win->user_data) {
    kfree(win->user_data);
    win->user_data = 0;
  }
}

void settings_init() {
  window_t *win = winmgr_create_window(-1, -1, 800, 600, "Settings");
  if (!win)
    return;
  settings_win = win;
  
  // No longer blocking load here. It happens in settings_draw incrementally.

  sstate_t *st = (sstate_t *)kmalloc(sizeof(sstate_t));
  st->page = PA;
  st->hover = -1;
  st->scroll_y = 0;
  strcpy(st->pw, global_config.lock_password);
  st->pwc = strlen(st->pw);
  st->wp = global_config.wallpaper_index;
  for (int i = 0; i < 4; i++) {
    st->wp_order[i] = (st->wp + i) % 4;
  }
  st->carousel_shift = 0;
  st->apply_feedback_ticks = 0;
  st->th = global_config.theme_mode;
  st->di = global_config.show_desktop_icons;
  st->filter = global_config.icon_filter;
  st->icon_int = global_config.icon_filter_intensity;
  st->show_clock = global_config.show_clock_widget;
  st->show_calendar = global_config.show_calendar_widget;
  st->tz = global_config.timezone_offset_m;
  st->bg_int = global_config.icon_bg_filter_intensity;
  st->auto_hide_taskbar = global_config.auto_hide_taskbar;
  st->show_sysmon = global_config.show_sysmon_widget;
  st->dragging_icon = 0;
  st->dragging_bg = 0;
  st->picker_open = 0;
  st->conn_subpage = 0;
  st->wifi_pwd_open = 0;
  st->wifi_pwd_len = 0;
  st->wifi_pwd_ssid[0] = '\0';
  st->wifi_pwd_buf[0] = '\0';
  st->wifi_enabled = 1;
  st->bt_scan_anim_phase = 0;
  st->subpage_open_tick = 0;
  st->scan_click_tick = 0;
  bt_init();
  st->num_pinned = global_config.num_pinned;
  for (int i = 0; i < global_config.num_pinned; i++) {
    st->pinned[i] = global_config.pinned[i];
  }

  for (int i = 0; i < 64; i++) {
      anim_init(&st->anim_toggles[i]);
      anim_init_val(&st->flash_toggles[i], 0.0f);
  }
  anim_init(&st->page_anim);
  anim_init_val(&st->page_anim, 32.0f);
  anim_start_spring(&st->page_anim, 32.0f, 0.0f, 320.0f, 30.0f);

  int fs = ui_get_font_scale();
  int item_h = fs + 24;
  int spacing = 10;
  anim_init(&st->tab_anim_y);
  anim_init_val(&st->tab_anim_y, (float)(45 + st->page * (item_h + spacing)));

  anim_init(&st->carousel_anim);
  anim_init_val(&st->carousel_anim, 0.0f);

  st->last_hover_tab = -1;
  st->last_hover_picker = -1;
  st->last_hover_dropdown = -1;
  st->last_hover_card = -1;

  // Initialize selected resolution to current
  st->sel_res = 1; // Default 1024x768
  int res_w[] = {800, 1024, 1280, 1280, 1440, 1600, 1920, 1920, 1920};
  int res_h[] = {600, 768, 720, 800, 900, 900, 1000, 1040, 1080};
  for (int i = 0; i < 9; i++) {
    if (screen_width == res_w[i] && screen_height == res_h[i]) {
      st->sel_res = i;
      break;
    }
  }

  st->font_size = global_config.font_size;
  st->font_style = global_config.font_style;

  win->user_data = st;

  win->draw = settings_draw;
  win->on_mouse = settings_on_mouse;
  win->on_key = settings_on_key;
  win->on_scroll = settings_on_scroll;
  win->on_close = settings_on_close;
  win->app_type = 9;

  win->bg_color = 0xFF0F101E;
  win->flags = 0;
  win->blur_enabled = 0;
  win->blur_strength = 0;
  win->style = (window_style_t){0xFF000000, 0, 0xFF1F2238, 0xFF000000, 0xFF000000};
  winmgr_set_window_size_limits(win, 640, 440, 0, 0);
}
