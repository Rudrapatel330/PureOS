#include "hudmenu.h"
#include "shellbar_color.h"
#include "../kernel/wm/compositor.h"
#include "../kernel/wm/window.h"
#include "../kernel/wm/anim.h"
#include "../kernel/wm/theme.h"
#include "../kernel/config.h"
#include "../kernel/mm/heap.h"
#include "../kernel/wm/screen.h"
#include "../kernel/string.h"
#include "../fs/fs.h"
#include "../gui/font.h"

#include "../kernel/wm/image.h"

#define HUD_LIST_W    720
#define HUD_LIST_H    620
#define HUD_MIN_W     720
#define HUD_MIN_H     140
#define HUD_WP_W      1280
#define HUD_WP_H      460
#define HUD_CORNER_R  28

static int hud_active = 0;
static int hud_mode = HUD_MODE_LIST;
static animation_t hud_anim_y;
static animation_t hud_anim_w;
static animation_t hud_anim_h;
static animation_t hud_anim_pill;
static animation_t hud_item_anim[8];
static animation_t hud_card_elev[4];
static int hud_anim_initialized = 0;

static int hud_sel_item = 0;
static int hud_sel_wp = 0;
static int hud_hover_item = -1;
static int hud_hover_wp = -1;
static int hud_hover_close = 0;

static char hud_search[32] = {0};
static int hud_search_len = 0;

extern int screen_width;
extern int screen_height;
extern os_config_t global_config;
extern void desktop_invalidate(void);
extern void desktop_draw(void);
extern void lockscreen_show(void);
extern void compositor_prebake_wallpaper(void);
extern uint32_t *wp_thumbs[4];
extern void load_wp_thumbs(int incremental);
extern uint32_t *desktop_buffer;
extern int fat_read_file(const char *path, uint8_t *buffer);
extern int fs_read(const char *filename, uint8_t *buffer);

typedef struct {
  const char *title;
  const char *subtitle;
  int icon_id;
} hud_item_t;

static const hud_item_t hud_items[] = {
  {"Scheme", "Change the current colour scheme", 0},
  {"Wallpaper", "Change the current wallpaper", 1},
  {"Variant", "Change the current scheme variant", 2},
  {"Transparency", "Change shell transparency", 3},
  {"Light", "Change the scheme to light mode", 4},
  {"Dark", "Change the scheme to dark mode", 5},
  {"Lock", "Lock the current session", 6},
  {"Sleep", "Suspend then hibernate", 7},
};
#define NUM_HUD_ITEMS 8

typedef struct {
  const char *name;
  int wp_idx;
} hud_wp_info_t;

static const hud_wp_info_t hud_wallpapers[] = {
  {"room", 0},
  {"showdown", 1},
  {"violet", 2},
  {"city-horizon", 3},
};
#define NUM_HUD_WP 4

#define TH_W 480
#define TH_H 300
static uint32_t *hud_wp_thumbs[4] = {0};

static void hud_load_thumbs(int incremental) {
  // Fast path: reuse RAM-cached thumbs immediately with 0 disk I/O
  int all_loaded = 1;
  for (int i = 0; i < 4; i++) {
    if (!hud_wp_thumbs[i] && wp_thumbs[i]) {
      hud_wp_thumbs[i] = wp_thumbs[i];
    }
    if (!hud_wp_thumbs[i]) all_loaded = 0;
  }
  if (all_loaded) return;

  load_wp_thumbs(incremental);
  for (int i = 0; i < 4; i++) {
    if (!hud_wp_thumbs[i] && wp_thumbs[i]) {
      hud_wp_thumbs[i] = wp_thumbs[i];
    }
    if (hud_wp_thumbs[i]) continue;

    char name[16] = "W1THUMB.RAW";
    name[1] = '1' + i;
    char rooted[18] = "/W1THUMB.RAW";
    rooted[2] = '1' + i;

    uint32_t *cached = (uint32_t *)kmalloc(TH_W * TH_H * 4);
    if (cached) {
      int read_bytes = fat_read_file(name, (uint8_t *)cached);
      if (read_bytes <= 0) {
        read_bytes = fat_read_file(rooted, (uint8_t *)cached);
      }
      if (read_bytes <= 0) {
        read_bytes = fs_read(name, (uint8_t *)cached);
      }
      if (read_bytes <= 0) {
        read_bytes = fs_read(rooted, (uint8_t *)cached);
      }

      if (read_bytes > 0) {
        hud_wp_thumbs[i] = cached;
        wp_thumbs[i] = cached;
        if (incremental) return;
        continue;
      }

      // Check if current desktop is this wallpaper, grab 480x300 downsample
      if (desktop_buffer && global_config.wallpaper_index == i && screen_width > 0 && screen_height > 0) {
        for (int py = 0; py < TH_H; py++) {
          int sy = (py * screen_height) / TH_H;
          for (int px = 0; px < TH_W; px++) {
            int sx = (px * screen_width) / TH_W;
            cached[py * TH_W + px] = desktop_buffer[sy * screen_width + sx];
          }
        }
        hud_wp_thumbs[i] = cached;
        wp_thumbs[i] = cached;
        if (incremental) return;
        continue;
      }

      kfree(cached);
    }

    if (incremental) return;
  }
}

static inline uint32_t hud_blend_col(uint32_t src, uint32_t dst, uint8_t alpha) {
  if (alpha >= 255) return src;
  if (alpha <= 0) return dst;
  uint32_t inv = 255 - alpha;
  uint32_t r = (((src >> 16) & 0xFF) * alpha + ((dst >> 16) & 0xFF) * inv + 128) >> 8;
  uint32_t g = (((src >> 8) & 0xFF) * alpha + ((dst >> 8) & 0xFF) * inv + 128) >> 8;
  uint32_t b = ((src & 0xFF) * alpha + (dst & 0xFF) * inv + 128) >> 8;
  return 0xFF000000 | (r << 16) | (g << 8) | b;
}

static void hud_draw_rounded_box(uint32_t *buf, int rx, int ry, int rw, int rh, int r,
                                 uint32_t fill_col, uint32_t border_col, rect_t clip) {
  if (rw <= 0 || rh <= 0 || !buf) return;
  int r2 = r * r;
  int r_inner = (r > 1) ? (r - 1) : 0;
  int r_inner2 = r_inner * r_inner;
  uint8_t border_a = (border_col >> 24) & 0xFF;
  if (border_a == 0 && (border_col & 0x00FFFFFF) != 0) border_a = 255;
  uint8_t fill_a = (fill_col >> 24) & 0xFF;
  if (fill_a == 0 && (fill_col & 0x00FFFFFF) != 0) fill_a = 255;
  if (border_a == 0 && fill_a == 0) return;

  int x0 = rx < clip.x ? clip.x : rx;
  int y0 = ry < clip.y ? clip.y : ry;
  int x1 = (rx + rw) > (clip.x + clip.w) ? (clip.x + clip.w) : (rx + rw);
  int y1 = (ry + rh) > (clip.y + clip.h) ? (clip.y + clip.h) : (ry + rh);

  // Fast path for opaque solid fill
  if (fill_a == 255 && border_a == 0) {
    extern void gfx_fill_rect(uint32_t *buf, uint32_t col, int w, int h, int pitch);
    int my0 = (ry + r > y0) ? (ry + r) : y0;
    int my1 = (ry + rh - r < y1) ? (ry + rh - r) : y1;
    if (my1 > my0) {
       gfx_fill_rect(&buf[my0 * screen_width + x0], fill_col, x1 - x0, my1 - my0, screen_width);
    }
  }

  for (int y = y0; y < y1; y++) {
    int j = y - ry;
    uint32_t *row = &buf[y * screen_width];
    
    // If in the solid middle block, and we fast-filled it, skip inner pixels
    int in_middle_y = (j >= r && j < rh - r);

    for (int x = x0; x < x1; x++) {
      int i = x - rx;
      
      // Fast solid middle scanline optimization
      if (in_middle_y && i >= r && i < rw - r) {
        if (fill_a == 255 && border_a == 0) {
            // Already filled by gfx_fill_rect!
            x = (x0 > rx + r ? x0 : rx + r) + (rw - 2*r) - 1; // Skip ahead
            continue;
        } else if (fill_a == 255) {
            row[x] = fill_col;
            continue;
        }
      }

      int inside = 1;
      int is_edge = 0;

      if (i < r && j < r) {
        int dx = r - 1 - i, dy = r - 1 - j;
        int d2 = dx * dx + dy * dy;
        if (d2 > r2) inside = 0;
        else if (d2 >= r_inner2) is_edge = 1;
      } else if (i >= rw - r && j < r) {
        int dx = i - (rw - r), dy = r - 1 - j;
        int d2 = dx * dx + dy * dy;
        if (d2 > r2) inside = 0;
        else if (d2 >= r_inner2) is_edge = 1;
      } else if (i < r && j >= rh - r) {
        int dx = r - 1 - i, dy = j - (rh - r);
        int d2 = dx * dx + dy * dy;
        if (d2 > r2) inside = 0;
        else if (d2 >= r_inner2) is_edge = 1;
      } else if (i >= rw - r && j >= rh - r) {
        int dx = i - (rw - r), dy = j - (rh - r);
        int d2 = dx * dx + dy * dy;
        if (d2 > r2) inside = 0;
        else if (d2 >= r_inner2) is_edge = 1;
      } else {
        if (i == 0 || i == rw - 1 || j == 0 || j == rh - 1) is_edge = 1;
      }

      if (!inside) continue;

      if (is_edge) {
        if (border_a > 0) {
          row[x] = (border_a == 255) ? border_col : hud_blend_col(border_col, row[x], border_a);
        } else if (fill_a > 0) {
          row[x] = (fill_a == 255) ? fill_col : hud_blend_col(fill_col, row[x], fill_a);
        }
      } else {
        if (fill_a > 0) {
          row[x] = (fill_a == 255) ? fill_col : hud_blend_col(fill_col, row[x], fill_a);
        }
      }
    }
  }
}

static void hud_draw_thumb_scaled(uint32_t *target, int x, int y, int w, int h, int wp_idx, rect_t clip) {
  if (wp_idx < 0 || wp_idx >= 4 || w <= 0 || h <= 0 || !target) return;

  uint32_t *src = wp_thumbs[wp_idx] ? wp_thumbs[wp_idx] : hud_wp_thumbs[wp_idx];
  int r = 14;
  int r2 = r * r;

  if (!src) {
    if (desktop_buffer && global_config.wallpaper_index == wp_idx && screen_width > 0 && screen_height > 0) {
      for (int j = 0; j < h; j++) {
        int cy = y + j;
        if (cy < clip.y || cy >= clip.y + clip.h) continue;
        int sy = (j * screen_height) / h;
        if (sy >= screen_height) sy = screen_height - 1;
        uint32_t *src_row = &desktop_buffer[sy * screen_width];
        uint32_t *dst_row = &target[cy * screen_width];

        for (int i = 0; i < w; i++) {
          int cx = x + i;
          if (cx < clip.x || cx >= clip.x + clip.w) continue;
          if (i < r && j < r) {
            int dx = r - 1 - i, dy = r - 1 - j;
            if (dx * dx + dy * dy > r2) continue;
          } else if (i >= w - r && j < r) {
            int dx = i - (w - r), dy = r - 1 - j;
            if (dx * dx + dy * dy > r2) continue;
          } else if (i < r && j >= h - r) {
            int dx = r - 1 - i, dy = j - (h - r);
            if (dx * dx + dy * dy > r2) continue;
          } else if (i >= w - r && j >= h - r) {
            int dx = i - (w - r), dy = j - (h - r);
            if (dx * dx + dy * dy > r2) continue;
          }
          int sx = (i * screen_width) / w;
          if (sx >= screen_width) sx = screen_width - 1;
          dst_row[cx] = src_row[sx];
        }
      }
      return;
    }

    uint32_t c_top = (wp_idx == 0) ? 0xFF141E33 :
                     (wp_idx == 1) ? 0xFF2D1628 :
                     (wp_idx == 2) ? 0xFFE2DDD2 : 0xFF3B1854;
    uint32_t c_bot = (wp_idx == 0) ? 0xFF1E293B :
                     (wp_idx == 1) ? 0xFF3D1E32 :
                     (wp_idx == 2) ? 0xFFC7BCAB : 0xFF1B1130;
    uint8_t r0 = (c_top >> 16) & 0xFF, g0 = (c_top >> 8) & 0xFF, b0 = c_top & 0xFF;
    uint8_t r1 = (c_bot >> 16) & 0xFF, g1 = (c_bot >> 8) & 0xFF, b1 = c_bot & 0xFF;

    for (int j = 0; j < h; j++) {
      int cy = y + j;
      if (cy < clip.y || cy >= clip.y + clip.h) continue;
      uint32_t cr = r0 + ((r1 - r0) * j) / h;
      uint32_t cg = g0 + ((g1 - g0) * j) / h;
      uint32_t cb = b0 + ((b1 - b0) * j) / h;
      uint32_t col = 0xFF000000 | (cr << 16) | (cg << 8) | cb;
      uint32_t *dst_row = &target[cy * screen_width];

      for (int i = 0; i < w; i++) {
        int cx = x + i;
        if (cx < clip.x || cx >= clip.x + clip.w) continue;
        if (i < r && j < r) {
          int dx = r - 1 - i, dy = r - 1 - j;
          if (dx * dx + dy * dy > r2) continue;
        } else if (i >= w - r && j < r) {
          int dx = i - (w - r), dy = r - 1 - j;
          if (dx * dx + dy * dy > r2) continue;
        } else if (i < r && j >= h - r) {
          int dx = r - 1 - i, dy = j - (h - r);
          if (dx * dx + dy * dy > r2) continue;
        } else if (i >= w - r && j >= h - r) {
          int dx = i - (w - r), dy = j - (h - r);
          if (dx * dx + dy * dy > r2) continue;
        }
        dst_row[cx] = col;
      }
    }
    return;
  }

  for (int j = 0; j < h; j++) {
    int cy = y + j;
    if (cy < clip.y || cy >= clip.y + clip.h) continue;
    int sy = (j * TH_H) / h;
    if (sy >= TH_H) sy = TH_H - 1;
    uint32_t *src_row = &src[sy * TH_W];
    uint32_t *dst_row = &target[cy * screen_width];

    for (int i = 0; i < w; i++) {
      int cx = x + i;
      if (cx < clip.x || cx >= clip.x + clip.w) continue;

      if (i < r && j < r) {
        int dx = r - 1 - i, dy = r - 1 - j;
        if (dx * dx + dy * dy > r2) continue;
      } else if (i >= w - r && j < r) {
        int dx = i - (w - r), dy = r - 1 - j;
        if (dx * dx + dy * dy > r2) continue;
      } else if (i < r && j >= h - r) {
        int dx = r - 1 - i, dy = j - (h - r);
        if (dx * dx + dy * dy > r2) continue;
      } else if (i >= w - r && j >= h - r) {
        int dx = i - (w - r), dy = j - (h - r);
        if (dx * dx + dy * dy > r2) continue;
      }

      int sx = (i * TH_W) / w;
      if (sx >= TH_W) sx = TH_W - 1;
      dst_row[cx] = src_row[sx];
    }
  }
}

/* Crisp Vector Icon Drawing */
static void hud_draw_icon(uint32_t *buf, int x, int y, int icon_id, uint32_t col, float scale, int bold, rect_t clip) {
  #define P(dx, dy) do { \
    int _px = (x) + (int)((dx) * scale); \
    int _py = (y) + (int)((dy) * scale); \
    int b = bold ? 1 : 0; \
    for (int _sy = 0; _sy <= b; _sy++) { \
      for (int _sx = 0; _sx <= b; _sx++) { \
        int px = _px + _sx, py = _py + _sy; \
        if (px >= clip.x && px < clip.x + clip.w && py >= clip.y && py < clip.y + clip.h) \
          buf[py * screen_width + px] = col; \
      } \
    } \
  } while(0)

  #define LINE_H(dx0, dx1, dy) do { \
    int _px0 = (x) + (int)((dx0) * scale); \
    int _px1 = (x) + (int)((dx1) * scale); \
    int _py = (y) + (int)((dy) * scale); \
    int b = bold ? 1 : 0; \
    for (int _px = _px0; _px <= _px1 + b; _px++) { \
      for (int _sy = 0; _sy <= b; _sy++) { \
        int px = _px, py = _py + _sy; \
        if (px >= clip.x && px < clip.x + clip.w && py >= clip.y && py < clip.y + clip.h) \
          buf[py * screen_width + px] = col; \
      } \
    } \
  } while(0)

  #define LINE_V(dx, dy0, dy1) do { \
    int _px = (x) + (int)((dx) * scale); \
    int _py0 = (y) + (int)((dy0) * scale); \
    int _py1 = (y) + (int)((dy1) * scale); \
    int b = bold ? 1 : 0; \
    for (int _py = _py0; _py <= _py1 + b; _py++) { \
      for (int _sx = 0; _sx <= b; _sx++) { \
        int px = _px + _sx, py = _py; \
        if (px >= clip.x && px < clip.x + clip.w && py >= clip.y && py < clip.y + clip.h) \
          buf[py * screen_width + px] = col; \
      } \
    } \
  } while(0)

  switch (icon_id) {
    case 0: { // Scheme (Palette)
      LINE_H(5, 17, 2); LINE_H(3, 19, 3);
      LINE_H(2, 20, 4); LINE_H(1, 21, 5);
      LINE_H(1, 21, 15);
      LINE_H(2, 20, 16); LINE_H(3, 19, 17);
      LINE_H(5, 17, 18);
      for (int dy = 6; dy <= 14; dy++) {
        P(0, dy); P(22, dy);
      }
      // Paint dots
      P(5, 7); P(6, 7); P(5, 8); P(6, 8); // Dot 1
      P(11, 5); P(12, 5); P(11, 6); P(12, 6); // Dot 2
      P(17, 7); P(18, 7); P(17, 8); P(18, 8); // Dot 3
      P(15, 13); P(16, 13); P(15, 14); P(16, 14); // Dot 4
      break;
    }
    case 1: { // Wallpaper (Image frame with mountains)
      LINE_H(2, 20, 3); LINE_H(2, 20, 19);
      LINE_V(2, 3, 19); LINE_V(20, 3, 19);
      // Peaks
      P(5, 16); P(6, 15); P(7, 14); P(8, 13); P(9, 14); P(10, 15); P(11, 16);
      P(11, 16); P(12, 14); P(13, 12); P(14, 10); P(15, 11); P(16, 13); P(17, 15); P(18, 16);
      // Sun
      P(6, 7); P(7, 7); P(6, 8); P(7, 8);
      break;
    }
    case 2: { // Variant (Paint Bucket)
      LINE_H(6, 16, 4);
      LINE_V(5, 5, 14); LINE_V(17, 5, 14);
      LINE_H(7, 15, 15);
      LINE_H(4, 18, 8); // Band
      // Droplet
      P(11, 18); P(11, 19); P(10, 20); P(11, 20); P(12, 20); P(11, 21);
      break;
    }
    case 3: { // Transparency (Droplet)
      P(11, 2);
      P(10, 4); P(12, 4);
      P(9, 6); P(13, 6);
      P(8, 8); P(14, 8);
      P(7, 10); P(15, 10);
      P(6, 12); P(16, 12);
      P(5, 14); P(17, 14);
      P(6, 16); P(16, 16);
      LINE_H(8, 14, 18);
      // Shading on right half
      for (int dy = 10; dy <= 16; dy++) {
        for (int dx = 11; dx <= 11 + (16 - dy); dx++) P(dx, dy);
      }
      break;
    }
    case 4: { // Light (Sun with rays)
      // Center ring
      LINE_H(8, 14, 6); LINE_H(8, 14, 16);
      LINE_V(6, 8, 14); LINE_V(16, 8, 14);
      // Rays
      LINE_V(11, 1, 3); LINE_V(11, 19, 21);
      LINE_H(1, 3, 11); LINE_H(19, 21, 11);
      P(4, 4); P(5, 5); P(17, 17); P(18, 18);
      P(18, 4); P(17, 5); P(4, 18); P(5, 17);
      break;
    }
    case 5: { // Dark (Crescent Moon)
      LINE_H(8, 14, 3);
      LINE_H(5, 9, 4); LINE_H(4, 7, 5);
      LINE_V(3, 6, 15);
      LINE_H(4, 7, 16); LINE_H(5, 9, 17);
      LINE_H(8, 14, 18);
      // Inner curve
      for (int dy = 5; dy <= 16; dy++) {
        int rx = 10 + (dy > 11 ? (16 - dy) : (dy - 5)) / 2;
        P(rx, dy);
      }
      break;
    }
    case 6: { // Lock (Padlock)
      // Shackle
      LINE_H(8, 14, 3);
      LINE_V(7, 4, 9); LINE_V(15, 4, 9);
      // Body
      LINE_H(5, 17, 9); LINE_H(5, 17, 19);
      LINE_V(5, 9, 19); LINE_V(17, 9, 19);
      // Keyhole
      P(11, 12); P(11, 13);
      P(10, 15); P(11, 15); P(12, 15);
      break;
    }
    case 7: { // Sleep (Moon + Z)
      LINE_H(6, 11, 4);
      LINE_V(4, 6, 14);
      LINE_H(6, 11, 16);
      // 'Z'
      LINE_H(13, 17, 6);
      P(16, 7); P(15, 8); P(14, 9);
      LINE_H(13, 17, 10);
      break;
    }
    default: break;
  }
  #undef P
  #undef LINE_H
  #undef LINE_V
}

void hudmenu_init(void) {
  anim_init(&hud_anim_y);
  anim_init(&hud_anim_w);
  anim_init(&hud_anim_h);
  anim_init(&hud_anim_pill);
  for (int i = 0; i < NUM_HUD_ITEMS; i++) {
    anim_init(&hud_item_anim[i]);
    hud_item_anim[i].current_val = 0.0f;
  }
  for (int i = 0; i < NUM_HUD_WP; i++) {
    anim_init(&hud_card_elev[i]);
    hud_card_elev[i].current_val = (i == global_config.wallpaper_index) ? 1.0f : 0.0f;
  }
  hud_anim_initialized = 1;
  hud_load_thumbs(0);
}

int hudmenu_get_w(void) {
  if (!hud_anim_initialized) return HUD_LIST_W;
  int w = (int)hud_anim_w.current_val;
  if (w < HUD_MIN_W) w = HUD_MIN_W;
  return w;
}

int hudmenu_get_h(void) {
  if (!hud_anim_initialized) return HUD_LIST_H;
  int h = (int)hud_anim_h.current_val;
  if (h < 100) h = 100;
  return h;
}

int hudmenu_get_x(void) {
  int w = hudmenu_get_w();
  return (screen_width - w) / 2;
}

int hudmenu_get_y(void) {
  if (!hud_anim_initialized) return screen_height;
  return (int)hud_anim_y.current_val;
}

static int hud_prev_render_x = 0;
static int hud_prev_render_y = 0;
static int hud_prev_render_w = 0;
static int hud_prev_render_h = 0;
static int hud_has_prev_render = 0;

void hudmenu_invalidate(void) {
  int cur_x = hudmenu_get_x();
  int cur_y = hudmenu_get_y();
  int cur_w = hudmenu_get_w();
  int cur_h = hudmenu_get_h();

  int min_x = cur_x - 16;
  int min_y = cur_y - 16;
  int max_x = cur_x + cur_w + 16;
  int max_y = cur_y + cur_h + 16;

  if (hud_has_prev_render) {
    if (hud_prev_render_x - 16 < min_x) min_x = hud_prev_render_x - 16;
    if (hud_prev_render_y - 16 < min_y) min_y = hud_prev_render_y - 16;
    if (hud_prev_render_x + hud_prev_render_w + 16 > max_x)
      max_x = hud_prev_render_x + hud_prev_render_w + 16;
    if (hud_prev_render_y + hud_prev_render_h + 16 > max_y)
      max_y = hud_prev_render_y + hud_prev_render_h + 16;
  }

  if (min_x < 0) min_x = 0;
  if (min_y < 0) min_y = 0;
  if (max_x > screen_width) max_x = screen_width;
  if (max_y > screen_height) max_y = screen_height;

  compositor_invalidate_rect(min_x, min_y, max_x - min_x, max_y - min_y);
  extern int ui_dirty;
  ui_dirty = 1;
}

void hudmenu_show(int mode) {
  if (!hud_anim_initialized) hudmenu_init();
  hud_active = 1;
  hud_mode = mode;
  hud_search[0] = 0;
  hud_search_len = 0;
  hud_sel_item = 0;
  hud_sel_wp = global_config.wallpaper_index;
  if (hud_sel_wp < 0 || hud_sel_wp >= 4) hud_sel_wp = 0;

  for (int i = 0; i < NUM_HUD_WP; i++) {
    anim_start_spring(&hud_card_elev[i], hud_card_elev[i].current_val, (i == hud_sel_wp ? 1.0f : 0.0f), 550.0f, 34.0f);
  }
  for (int i = 0; i < NUM_HUD_ITEMS; i++) {
    anim_start_spring(&hud_item_anim[i], hud_item_anim[i].current_val, (i == hud_sel_item ? 1.0f : 0.0f), 550.0f, 32.0f);
  }

  int max_w = (screen_width > 1140) ? HUD_WP_W : (screen_width - 40);
  int target_w = (mode == HUD_MODE_WALLPAPER) ? max_w : HUD_LIST_W;
  int target_h = (mode == HUD_MODE_WALLPAPER) ? HUD_WP_H : HUD_LIST_H;
  int target_y = screen_height - target_h - 18;

  anim_start_spring(&hud_anim_y, (float)screen_height, (float)target_y, 480.0f, 30.0f);
  anim_start_spring(&hud_anim_w, (float)target_w, (float)target_w, 400.0f, 28.0f);
  anim_start_spring(&hud_anim_h, (float)target_h, (float)target_h, 400.0f, 28.0f);
  anim_start_spring(&hud_anim_pill, 0.0f, 0.0f, 400.0f, 30.0f);

  hud_load_thumbs(1); // Non-blocking load

  hudmenu_invalidate();
}

static int hud_config_dirty = 0;

void hudmenu_hide(void) {
  if (!hud_active) return;
  if (hud_config_dirty) {
    config_save();
    hud_config_dirty = 0;
  }
  hud_active = 0;
  anim_start_spring(&hud_anim_y, hud_anim_y.current_val, (float)screen_height, 520.0f, 32.0f);
  hudmenu_invalidate();
}

void hudmenu_toggle(void) {
  if (hud_active) {
    hudmenu_hide();
  } else {
    hudmenu_show(HUD_MODE_LIST);
  }
}

int hudmenu_is_active(void) {
  return hud_active || hud_anim_y.active;
}

// Returns 1 only while the HUD is logically open (not during close animation).
// Used by the taskbar to start sliding back immediately when the user closes the HUD.
int hudmenu_is_open(void) {
  return hud_active;
}

int hudmenu_is_animating(void) {
  if (!hud_anim_initialized) return 0;
  if (hud_anim_y.active || hud_anim_w.active || hud_anim_h.active || hud_anim_pill.active) return 1;
  for (int i = 0; i < NUM_HUD_WP; i++) {
    if (hud_card_elev[i].active) return 1;
  }
  for (int i = 0; i < NUM_HUD_ITEMS; i++) {
    if (hud_item_anim[i].active) return 1;
  }
  return 0;
}

void hudmenu_tick_animation(float dt) {
  if (!hud_anim_initialized) return;
  int was_anim = hudmenu_is_animating() || hud_active;
  anim_tick(&hud_anim_y, dt);
  anim_tick(&hud_anim_w, dt);
  anim_tick(&hud_anim_h, dt);
  anim_tick(&hud_anim_pill, dt);
  for (int i = 0; i < NUM_HUD_WP; i++) {
    anim_tick(&hud_card_elev[i], dt);
  }
  for (int i = 0; i < NUM_HUD_ITEMS; i++) {
    anim_tick(&hud_item_anim[i], dt);
  }
  int is_anim = hudmenu_is_animating() || hud_active;

  if (was_anim || is_anim) {
    hudmenu_invalidate();
  }

  if (was_anim && !is_anim && !hud_active) {
    if (hud_has_prev_render) {
      compositor_invalidate_rect(hud_prev_render_x - 16, hud_prev_render_y - 16,
                                 hud_prev_render_w + 32, hud_prev_render_h + 32);
      hud_has_prev_render = 0;
      extern int ui_dirty;
      ui_dirty = 1;
    }
  }
}

static void hud_execute_item(int idx) {
  switch (idx) {
    case 0: { // Scheme (Toggle Theme)
      int next_th = !global_config.theme_mode;
      theme_set_mode(next_th);
      global_config.theme_mode = next_th;
      config_save();
      desktop_invalidate();
      compositor_invalidate_rect(0, 0, screen_width, screen_height);
      hudmenu_hide();
      break;
    }
    case 1: { // Wallpaper (Transition to Carousel View)
      hud_mode = HUD_MODE_WALLPAPER;
      strcpy(hud_search, "wallpaper");
      hud_search_len = 9;
      hud_sel_wp = global_config.wallpaper_index;
      if (hud_sel_wp < 0 || hud_sel_wp >= 4) hud_sel_wp = 0;
      for (int i = 0; i < NUM_HUD_WP; i++) {
        anim_start_spring(&hud_card_elev[i], hud_card_elev[i].current_val, (i == hud_sel_wp ? 1.0f : 0.0f), 550.0f, 34.0f);
      }
      int max_w = (screen_width > 1140) ? HUD_WP_W : (screen_width - 40);
      int target_y = screen_height - HUD_WP_H - 18;
      anim_start_spring(&hud_anim_w, hud_anim_w.current_val, (float)max_w, 420.0f, 28.0f);
      anim_start_spring(&hud_anim_h, hud_anim_h.current_val, (float)HUD_WP_H, 420.0f, 28.0f);
      anim_start_spring(&hud_anim_y, hud_anim_y.current_val, (float)target_y, 420.0f, 28.0f);
      hud_load_thumbs(1); // Non-blocking load
      hudmenu_invalidate();
      break;
    }
    case 2: { // Variant (Cycle icon tint)
      global_config.icon_filter = (global_config.icon_filter + 1) % 4;
      config_save();
      desktop_invalidate();
      compositor_invalidate_rect(0, 0, screen_width, screen_height);
      hudmenu_hide();
      break;
    }
    case 3: { // Transparency
      // Cycle dock/shell transparency mode
      desktop_invalidate();
      compositor_invalidate_rect(0, 0, screen_width, screen_height);
      hudmenu_hide();
      break;
    }
    case 4: { // Light Mode
      theme_set_mode(1);
      global_config.theme_mode = 1;
      config_save();
      desktop_invalidate();
      compositor_invalidate_rect(0, 0, screen_width, screen_height);
      hudmenu_hide();
      break;
    }
    case 5: { // Dark Mode
      theme_set_mode(0);
      global_config.theme_mode = 0;
      config_save();
      desktop_invalidate();
      compositor_invalidate_rect(0, 0, screen_width, screen_height);
      hudmenu_hide();
      break;
    }
    case 6: { // Lock
      hudmenu_hide();
      lockscreen_show();
      break;
    }
    case 7: { // Sleep
      hudmenu_hide();
      lockscreen_show();
      break;
    }
    default: break;
  }
}

static void hud_apply_wallpaper(int wp_idx) {
  if (wp_idx < 0 || wp_idx >= 4) return;
  hud_sel_wp = wp_idx;
  for (int i = 0; i < NUM_HUD_WP; i++) {
    anim_start_spring(&hud_card_elev[i], hud_card_elev[i].current_val, (i == wp_idx ? 1.0f : 0.0f), 550.0f, 34.0f);
  }
  global_config.wallpaper_index = wp_idx;
  global_config.wallpaper_type = 3;
  hud_config_dirty = 1;

  // Instantly apply wallpaper and update shellbar color (Zero freeze!)
  desktop_invalidate();
  desktop_draw();
  compositor_prebake_wallpaper();
  compositor_invalidate_rect(0, 0, screen_width, screen_height);
  hudmenu_invalidate();
  extern int ui_dirty;
  ui_dirty = 1;
}

int hudmenu_handle_key(int key, char ascii) {
  if (!hud_active) return 0;

  if (key == 0x01) { // Escape
    hudmenu_hide();
    return 1;
  }

  if (hud_mode == HUD_MODE_LIST) {
    if (key == 0x48) { // Up
      hud_sel_item = (hud_sel_item + NUM_HUD_ITEMS - 1) % NUM_HUD_ITEMS;
      anim_start_spring(&hud_anim_pill, hud_anim_pill.current_val, (float)hud_sel_item, 500.0f, 32.0f);
      for (int k = 0; k < NUM_HUD_ITEMS; k++) {
        anim_start_spring(&hud_item_anim[k], hud_item_anim[k].current_val, (k == hud_sel_item ? 1.0f : 0.0f), 500.0f, 32.0f);
      }
      hudmenu_invalidate();
      return 1;
    }
    if (key == 0x50) { // Down
      hud_sel_item = (hud_sel_item + 1) % NUM_HUD_ITEMS;
      anim_start_spring(&hud_anim_pill, hud_anim_pill.current_val, (float)hud_sel_item, 500.0f, 32.0f);
      for (int k = 0; k < NUM_HUD_ITEMS; k++) {
        anim_start_spring(&hud_item_anim[k], hud_item_anim[k].current_val, (k == hud_sel_item ? 1.0f : 0.0f), 500.0f, 32.0f);
      }
      hudmenu_invalidate();
      return 1;
    }
    if (key == 0x1C || ascii == '\n' || ascii == '\r') { // Enter
      hud_execute_item(hud_sel_item);
      return 1;
    }
    if (key == 0x0E) { // Backspace
      if (hud_search_len > 0) {
        hud_search[--hud_search_len] = 0;
        hudmenu_invalidate();
      }
      return 1;
    }
    if (ascii >= 32 && ascii <= 126 && hud_search_len < 20) {
      hud_search[hud_search_len++] = ascii;
      hud_search[hud_search_len] = 0;
      // Auto match item
      for (int i = 0; i < NUM_HUD_ITEMS; i++) {
        const char *t = hud_items[i].title;
        int m = 1;
        for (int k = 0; k < hud_search_len; k++) {
          char c1 = hud_search[k];
          char c2 = t[k];
          if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
          if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
          if (c1 != c2) { m = 0; break; }
        }
        if (m) {
          hud_sel_item = i;
          anim_start_spring(&hud_anim_pill, hud_anim_pill.current_val, (float)hud_sel_item, 500.0f, 32.0f);
          for (int k = 0; k < NUM_HUD_ITEMS; k++) {
            anim_start_spring(&hud_item_anim[k], hud_item_anim[k].current_val, (k == hud_sel_item ? 1.0f : 0.0f), 500.0f, 32.0f);
          }
          break;
        }
      }
      hudmenu_invalidate();
      return 1;
    }
  } else if (hud_mode == HUD_MODE_WALLPAPER) {
    if (key == 0x4B || ascii == 'a' || ascii == 'A') { // Left
      hud_sel_wp = (hud_sel_wp + NUM_HUD_WP - 1) % NUM_HUD_WP;
      for (int i = 0; i < NUM_HUD_WP; i++) {
        anim_start_spring(&hud_card_elev[i], hud_card_elev[i].current_val, (i == hud_sel_wp ? 1.0f : 0.0f), 550.0f, 34.0f);
      }
      hudmenu_invalidate();
      return 1;
    }
    if (key == 0x4D || ascii == 'd' || ascii == 'D') { // Right
      hud_sel_wp = (hud_sel_wp + 1) % NUM_HUD_WP;
      for (int i = 0; i < NUM_HUD_WP; i++) {
        anim_start_spring(&hud_card_elev[i], hud_card_elev[i].current_val, (i == hud_sel_wp ? 1.0f : 0.0f), 550.0f, 34.0f);
      }
      hudmenu_invalidate();
      return 1;
    }
    if (key == 0x1C || ascii == '\n' || ascii == '\r') { // Enter -> Apply selected wallpaper
      hud_apply_wallpaper(hud_sel_wp);
      return 1;
    }
    if (key == 0x0E) { // Backspace -> return to command list
      hud_mode = HUD_MODE_LIST;
      hud_search[0] = 0;
      hud_search_len = 0;
      int target_y = screen_height - HUD_LIST_H - 18;
      anim_start_spring(&hud_anim_w, hud_anim_w.current_val, (float)HUD_LIST_W, 420.0f, 28.0f);
      anim_start_spring(&hud_anim_h, hud_anim_h.current_val, (float)HUD_LIST_H, 420.0f, 28.0f);
      anim_start_spring(&hud_anim_y, hud_anim_y.current_val, (float)target_y, 420.0f, 28.0f);
      hudmenu_invalidate();
      return 1;
    }
  }

  return 1;
}

int hudmenu_handle_mouse(int mx, int my, int buttons) {
  if (!hud_active) return 0;

  int px = hudmenu_get_x();
  int py = hudmenu_get_y();
  int pw = hudmenu_get_w();
  int ph = hudmenu_get_h();

  static int last_b = 0;
  int click = (buttons & 1) && !(last_b & 1);
  last_b = buttons;

  // Click outside -> close
  if (click && (mx < px || mx >= px + pw || my < py || my >= py + ph)) {
    hudmenu_hide();
    return 1;
  }

  if (mx < px || mx >= px + pw || my < py || my >= py + ph) {
    return 0;
  }

  // Close button (x)
  int close_x = px + pw - 46;
  int close_y = py + ph - 42;
  if (mx >= close_x && mx <= close_x + 36 && my >= close_y && my <= close_y + 36) {
    hud_hover_close = 1;
    if (click) {
      hudmenu_hide();
      return 1;
    }
  } else {
    hud_hover_close = 0;
  }

  if (hud_mode == HUD_MODE_LIST) {
    int start_y = py + 18;
    int item_h = 58;
    for (int i = 0; i < NUM_HUD_ITEMS; i++) {
      int iy = start_y + i * item_h;
      if (mx >= px + 16 && mx < px + pw - 16 && my >= iy && my < iy + item_h) {
        if (hud_sel_item != i) {
          hud_sel_item = i;
          anim_start_spring(&hud_anim_pill, hud_anim_pill.current_val, (float)i, 500.0f, 32.0f);
          for (int k = 0; k < NUM_HUD_ITEMS; k++) {
            anim_start_spring(&hud_item_anim[k], hud_item_anim[k].current_val, (k == hud_sel_item ? 1.0f : 0.0f), 500.0f, 32.0f);
          }
          hudmenu_invalidate();
        }
        if (click) {
          hud_execute_item(i);
        }
        return 1;
      }
    }
  } else if (hud_mode == HUD_MODE_WALLPAPER) {
    int card_w = 232;
    int card_h = 146;
    int gap = 26;
    int total_w = NUM_HUD_WP * card_w + (NUM_HUD_WP - 1) * gap;
    int start_x = px + (pw - total_w) / 2;
    int base_y = py + 52;

    for (int i = 0; i < NUM_HUD_WP; i++) {
      int cx = start_x + i * (card_w + gap);
      // Hit-test region includes the popped-up area
      if (mx >= cx - 12 && mx < cx + card_w + 12 && my >= base_y - 30 && my < base_y + card_h + 30) {
        if (hud_sel_wp != i) {
          hud_sel_wp = i;
          for (int k = 0; k < NUM_HUD_WP; k++) {
            anim_start_spring(&hud_card_elev[k], hud_card_elev[k].current_val, (k == hud_sel_wp ? 1.0f : 0.0f), 550.0f, 34.0f);
          }
          hudmenu_invalidate();
        }
        if (click) {
          hud_apply_wallpaper(i);
        }
        return 1;
      }
    }
  }

  return 1; // Absorb click inside panel
}

void hudmenu_draw(uint32_t *buffer, rect_t clip) {
  if (!buffer) return;

  if (!hud_active && !hud_anim_y.active) {
    if (hud_has_prev_render) {
      compositor_invalidate_rect(hud_prev_render_x - 16, hud_prev_render_y - 16,
                                 hud_prev_render_w + 32, hud_prev_render_h + 32);
      hud_has_prev_render = 0;
      extern int ui_dirty;
      ui_dirty = 1;
    }
    return;
  }

  // Background incremental loading while in wallpaper view
  if (hud_mode == HUD_MODE_WALLPAPER) {
    hud_load_thumbs(1);
  }

  int px = hudmenu_get_x();
  int py = hudmenu_get_y();
  int pw = hudmenu_get_w();
  int ph = hudmenu_get_h();

  // If completely offscreen, skip
  if (py >= screen_height || px + pw <= 0 || px >= screen_width || py + ph <= 0) return;

  const theme_t *th = theme_get();
  int is_light = (th && th->bg == 0xFFF5F5F5);

  // Solid background colors matching the screenshot (no transparency)
  uint32_t bg_panel = is_light ? g_shellbar_color : 0xFF1A1A22;
  uint32_t border_col = is_light ? 0x30000000 : 0x35FFFFFF;
  // Bolder, black/white text requested
  uint32_t text_title = is_light ? 0xFF000000 : 0xFFFFFFFF;
  uint32_t text_sub = is_light ? 0xFF333333 : 0xFFAAAAAA;
  uint32_t pill_bg = is_light ? 0x22000000 : 0x30FFFFFF;

  // 1. Draw smooth outer panel with crisp border
  hud_draw_rounded_box(buffer, px, py, pw, ph, HUD_CORNER_R, bg_panel, border_col, clip);

  if (hud_mode == HUD_MODE_LIST) {
    int start_y = py + 22;
    int item_h = 66;

    // Smooth sliding selection pill
    int pill_idx = (int)hud_anim_pill.current_val;
    float pill_frac = hud_anim_pill.current_val - (float)pill_idx;
    int pill_y = start_y + pill_idx * item_h + (int)(pill_frac * (float)item_h);

    hud_draw_rounded_box(buffer, px + 16, pill_y, pw - 32, item_h, 16, pill_bg, 0x00000000, clip);

    for (int i = 0; i < NUM_HUD_ITEMS; i++) {
      int iy = start_y + i * item_h;
      uint32_t ic_col = (hud_sel_item == i) ? (is_light ? 0xFF000000 : 0xFFFFFFFF) : text_title;
      
      float item_anim = hud_item_anim[i].current_val;
      int x_offset = (int)(item_anim * 8.0f);
      int draw_x = px + x_offset;
      
      // Draw icon larger and bolder
      hud_draw_icon(buffer, draw_x + 36, iy + 16, hud_items[i].icon_id, ic_col, 1.3f, 1, clip);
      
      // Draw title bold (by drawing twice offset by 1px)
      font_draw_string_surface_clip(draw_x + 90, iy + 12, hud_items[i].title, text_title,
                                    buffer, screen_width, screen_height, 22,
                                    clip.x, clip.y, clip.w, clip.h);
      font_draw_string_surface_clip(draw_x + 91, iy + 12, hud_items[i].title, text_title,
                                    buffer, screen_width, screen_height, 22,
                                    clip.x, clip.y, clip.w, clip.h);
                                    
      font_draw_string_surface_clip(draw_x + 90, iy + 40, hud_items[i].subtitle, text_sub,
                                    buffer, screen_width, screen_height, 13,
                                    clip.x, clip.y, clip.w, clip.h);
    }
  } else if (hud_mode == HUD_MODE_WALLPAPER) {
    int card_w = 260;
    int card_h = 164;
    int gap = 32;
    int total_w = NUM_HUD_WP * card_w + (NUM_HUD_WP - 1) * gap;
    int start_x = px + (pw - total_w) / 2;
    int base_y = py + 68;

    // Two passes: Draw unselected cards first, then popped-up selected card on top!
    for (int pass = 0; pass < 2; pass++) {
      for (int i = 0; i < NUM_HUD_WP; i++) {
        int is_sel = (hud_sel_wp == i);
        if (pass == 0 && is_sel) continue;
        if (pass == 1 && !is_sel) continue;

        float elev = hud_card_elev[i].current_val;
        if (elev < 0.0f) elev = 0.0f;
        if (elev > 1.0f) elev = 1.0f;

        int cx = start_x + i * (card_w + gap);
        int cur_w = card_w + (int)(elev * 24.0f);
        int cur_h = card_h + (int)(elev * 16.0f);
        int cur_x = cx - (int)(elev * 12.0f);
        int cur_y = base_y - (int)(elev * 32.0f);
        int cur_r = 16 + (int)(elev * 2.0f);

        // 1. Draw rounded wallpaper preview thumbnail
        hud_draw_thumb_scaled(buffer, cur_x, cur_y, cur_w, cur_h, i, clip);

        // 2. Borders & Focus Rings matching reference aesthetic
        if (elev > 0.05f) {
          // Elevated popped-up card border
          if (is_light) {
            hud_draw_rounded_box(buffer, cur_x - 3, cur_y - 2, cur_w + 6, cur_h + 6, cur_r + 2, 0x00000000, 0x18000000, clip);
            hud_draw_rounded_box(buffer, cur_x - 1, cur_y - 1, cur_w + 2, cur_h + 2, cur_r + 1, 0x00000000, 0x45000000, clip);
            hud_draw_rounded_box(buffer, cur_x, cur_y, cur_w, cur_h, cur_r, 0x00000000, 0x20000000, clip);
          } else {
            uint32_t glow = 0x803B82F6;
            hud_draw_rounded_box(buffer, cur_x - 3, cur_y - 3, cur_w + 6, cur_h + 6, cur_r + 2, 0x00000000, glow, clip);
            hud_draw_rounded_box(buffer, cur_x - 1, cur_y - 1, cur_w + 2, cur_h + 2, cur_r + 1, 0x00000000, 0xD0FFFFFF, clip);
          }
        } else {
          // Unselected card subtle border
          hud_draw_rounded_box(buffer, cur_x, cur_y, cur_w, cur_h, cur_r, 0x00000000, is_light ? 0x20000000 : 0x25FFFFFF, clip);
        }

        // 3. Title text centered below each card
        const char *tname = hud_wallpapers[i].name;
        int tw = font_get_string_width(tname, 14);
        int tx = cx + card_w / 2 - tw / 2;
        int ty = base_y + card_h + 16;

        uint32_t tcol;
        if (is_sel) {
          tcol = is_light ? 0xFF141416 : 0xFFFFFFFF;
        } else {
          tcol = is_light ? 0xFF65656E : 0xFF90909A;
        }
        font_draw_string_surface_clip(tx, ty, tname, tcol,
                                      buffer, screen_width, screen_height, 14,
                                      clip.x, clip.y, clip.w, clip.h);
      }
    }
  }

  // 3. Bottom Search Bar Line
  int sbar_y = py + ph - 42;

  // Search magnifying glass icon
  int sc_x = px + 32, sc_y = sbar_y + 8;
  for (int dy = 0; dy <= 10; dy++) {
    for (int dx = 0; dx <= 10; dx++) {
      int dist2 = (dx - 5) * (dx - 5) + (dy - 5) * (dy - 5);
      if (dist2 >= 14 && dist2 <= 25) {
        int gx = sc_x + dx, gy = sc_y + dy;
        if (gx >= clip.x && gx < clip.x + clip.w && gy >= clip.y && gy < clip.y + clip.h)
          buffer[gy * screen_width + gx] = text_sub;
      }
    }
  }
  for (int k = 9; k <= 14; k++) {
    int gx = sc_x + k, gy = sc_y + k;
    if (gx >= clip.x && gx < clip.x + clip.w && gy >= clip.y && gy < clip.y + clip.h)
      buffer[gy * screen_width + gx] = text_sub;
  }

  // Search input query
  char qbuf[48] = ">";
  if (hud_mode == HUD_MODE_WALLPAPER) {
    strcpy(qbuf, ">wallpaper");
  } else if (hud_search_len > 0) {
    strcpy(qbuf, ">");
    strcat(qbuf, hud_search);
  }
  font_draw_string_surface_clip(px + 54, sbar_y + 6, qbuf, text_title,
                                buffer, screen_width, screen_height, 14,
                                clip.x, clip.y, clip.w, clip.h);

  // Blinking vertical text cursor right after query like in reference video
  extern volatile uint32_t tick;
  int cursor_on = ((tick / 35) % 2) == 0;
  if (cursor_on) {
    int qw = font_get_string_width(qbuf, 14);
    int cur_x = px + 54 + qw + 2;
    int cur_y = sbar_y + 7;
    for (int dy = 0; dy < 13; dy++) {
      int gy = cur_y + dy;
      if (gy >= clip.y && gy < clip.y + clip.h && cur_x >= clip.x && cur_x < clip.x + clip.w)
        buffer[gy * screen_width + cur_x] = text_title;
    }
  }

  // Close 'x' button
  int cl_x = px + pw - 42, cl_y = sbar_y + 8;
  uint32_t cl_col = hud_hover_close ? 0xFFE04040 : text_sub;
  for (int k = 0; k < 12; k++) {
    int gx1 = cl_x + k, gy1 = cl_y + k;
    int gx2 = cl_x + 11 - k, gy2 = cl_y + k;
    if (gx1 >= clip.x && gx1 < clip.x + clip.w && gy1 >= clip.y && gy1 < clip.y + clip.h)
      buffer[gy1 * screen_width + gx1] = cl_col;
    if (gx2 >= clip.x && gx2 < clip.x + clip.w && gy2 >= clip.y && gy2 < clip.y + clip.h)
      buffer[gy2 * screen_width + gx2] = cl_col;
  }

  // Update last rendered bounding box for clean dirty-rect union invalidation
  hud_prev_render_x = px;
  hud_prev_render_y = py;
  hud_prev_render_w = pw;
  hud_prev_render_h = ph;
  hud_has_prev_render = 1;
}
