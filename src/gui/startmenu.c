#include "startmenu.h"
#include "font.h"
#include "../drivers/video/vga.h"
#include "../kernel/wm/anim.h"
#include "../kernel/wm/window.h"
#include "../fs/fs.h"
#include "../kernel/wm/image.h"
#include "../kernel/mm/heap.h"
#include "../kernel/wm/screen.h"
#include "../kernel/string.h"

// --- CARD GEOMETRY (PART OF THE DESKTOP, NOT A DESKTOP) ---
#define CARD_W 760
#define CARD_H 530
#define CORNER_R 16
#define PAD_X 32
#define GRID_COLS 7
#define CELL_H 108
#define ICON_SIZE 48
#define SEARCH_H 38

// --- COLORS (LUXURY FROSTED GLASS PALETTE) ---
#define COL_CARD_TINT 0x44000000
#define COL_SEARCH_BG 0x25FFFFFF
#define COL_BORDER    0x40FFFFFF
#define COL_TEXT      0xFFFFFFFF
#define COL_DIM       0xFFA0A0B0
#define COL_ACCENT    0xFF00A3FF
#define COL_DIVIDER   0x20FFFFFF

static int menu_active = 0;
static int menu_closing = 0;
static int sm_settle_frames = 0;
static animation_t anim_y;
static animation_t anim_alpha;
static int card_x = 0;
static int card_y = 0;

static uint32_t *startmenu_glass = 0;
static uint32_t *startmenu_composed = 0;
static int glass_cache_valid = 0;
static int surface_dirty = 1;
static int hovered_item = -1;
static int sm_internal_invalidation = 0;
static uint32_t sm_last_bg_hash = 0;
static uint32_t startmenu_calc_bg_hash(void);

extern int start_menu_open;

typedef struct {
  const char *label;
  uint32_t icon_col;
  const char *icon_path;
  uint32_t *icon_data;
  void (*launch)();
} menu_item_t;

extern void terminal_init();
extern void editor_init();
extern void calculator_init();
extern void paint_init();
extern void explorer_init();
extern void settings_init();
extern void taskmgr_init();
extern void browser_init();
extern void videoplayer_init(const char *path);
extern void lockscreen_show();
extern void pdfreader_init();
extern void photos_init();
extern void mail_app_init();
extern void chat_init();
extern void phone_init();
extern void recorder_init();
extern void pong_init();
extern void song_app_init();

static void launch_term() { terminal_init(); }
static void launch_editor() { editor_init(); }
static void launch_calc() { calculator_init(); }
static void launch_paint() { paint_init(); }
static void launch_files() { explorer_init(); }
static void launch_settings() { settings_init(); }
static void launch_taskmgr() { taskmgr_init(); }
static void launch_browser() { browser_init(); }
static void launch_video() { videoplayer_init(0); }
static void launch_lock() { lockscreen_show(); }
static void launch_pdfreader() { pdfreader_init(); }
static void launch_photos() { photos_init(); }
static void launch_mail() { mail_app_init(); }
static void launch_chat() { chat_init(); }
static void launch_phone() { phone_init(); }
static void launch_recorder() { recorder_init(); }
static void launch_pong() { pong_init(); }
static void launch_music() { song_app_init(); }
extern void purepoint_init();
static void launch_purepoint() { purepoint_init(); }

static menu_item_t pinned_items[] = {
    {"Terminal", 0xFF38B764, "/TERMINAL.PNG", 0, launch_term},
    {"Editor", 0xFF5B8BF5, "/NOTES.PNG", 0, launch_editor},
    {"Calculator", 0xFF00ADEF, "/CALCULAT.PNG", 0, launch_calc},
    {"Paint", 0xFFFF6B6B, "/PAINT.PNG", 0, launch_paint},
    {"Explorer", 0xFFFFC107, "/FILEEXPL.PNG", 0, launch_files},
    {"Settings", 0xFF607D8B, "/SETTINGS.PNG", 0, launch_settings},
    {"Browser", 0xFF4FC3F7, "/BROWSER.PNG", 0, launch_browser},
    {"Video", 0xFFE040FB, "/VIDEO.PNG", 0, launch_video},
    {"Task Mgr", 0xFF66BB6A, 0, 0, launch_taskmgr},
    {"Lock", 0xFFE53935, 0, 0, launch_lock},
    {"PDF Reader", 0xFFCC3333, "/PDFREADE.PNG", 0, launch_pdfreader},
    {"PurePoint", 0xFFD24726, "/NOTES.PNG", 0, launch_purepoint},
    {"Photos", 0xFFE91E63, "/PHOTOS.PNG", 0, launch_photos},
    {"Mail", 0xFF00AADD, "/MAIL.PNG", 0, launch_mail},
    {"Chat", 0xFF25D366, "/CHAT.PNG", 0, launch_chat},
    {"Phone", 0xFF0078D4, "/MOBILE.PNG", 0, launch_phone},
    {"Recorder", 0xFFFF4400, "/RECORD.PNG", 0, launch_recorder},
    {"Pong", 0xFF9C27B0, "/PONG.PNG", 0, launch_pong},
    {"Music", 0xFF1DB954, "/MUSIC.PNG", 0, launch_music}};
#define PINNED_COUNT (sizeof(pinned_items) / sizeof(pinned_items[0]))

extern void compositor_invalidate_rect(int x, int y, int w, int h);
extern int screen_width, screen_height;

static void startmenu_calc_pos(void) {
  card_x = (screen_width - CARD_W) / 2;
  // Centered nicely in the desktop area above dock
  card_y = (screen_height - 110 - CARD_H) / 2 + 15;
  if (card_y < 28) card_y = 28;
}

int startmenu_get_x() { startmenu_calc_pos(); return card_x; }
int startmenu_get_y() {
  if (anim_y.active || menu_active || menu_closing)
    return (int)anim_y.current_val;
  startmenu_calc_pos();
  return card_y;
}
int startmenu_get_w() { return CARD_W; }
int startmenu_get_h() { return CARD_H; }

int startmenu_is_active(void) { return menu_active || menu_closing; }
int startmenu_is_animating(void) { return anim_y.active || anim_alpha.active || (sm_settle_frames > 0); }

void startmenu_tick_animation(float dt) {
  startmenu_calc_pos();
  if (anim_y.active || anim_alpha.active) {
    int old_y = (int)anim_y.current_val;
    if (anim_y.active) anim_tick(&anim_y, dt);
    if (anim_alpha.active) anim_tick(&anim_alpha, dt);
    int new_y = (int)anim_y.current_val;
    int min_y = (old_y < new_y) ? old_y : new_y;
    int max_y = (old_y > new_y) ? old_y : new_y;
    sm_internal_invalidation = 1;
    compositor_invalidate_rect(card_x - 2, min_y - 2,
                               CARD_W + 4, (max_y - min_y) + CARD_H + 4);
    sm_internal_invalidation = 0;
    extern int ui_dirty;
    ui_dirty = 1;

    if (!anim_y.active && !anim_alpha.active) {
      if (menu_closing) {
        menu_active = 0;
        menu_closing = 0;
        start_menu_open = 0;
        glass_cache_valid = 0;
        sm_internal_invalidation = 1;
        compositor_invalidate_rect(card_x - 2, min_y - 2,
                                   CARD_W + 4, (max_y - min_y) + CARD_H + 4);
        sm_internal_invalidation = 0;
      }
      sm_settle_frames = 4;
    }
  }
  if (sm_settle_frames > 0) {
    sm_settle_frames--;
    int cy = (int)anim_y.current_val;
    sm_internal_invalidation = 1;
    compositor_invalidate_rect(card_x - 2, cy - 2, CARD_W + 4, CARD_H + 4);
    sm_internal_invalidation = 0;
    extern int ui_dirty;
    ui_dirty = 1;
  }
}

// --- DRAWING HELPERS ---
static void draw_rounded_rect_card(int x, int y, int w, int h, int r,
                                   uint32_t col, uint32_t *buf) {
  uint8_t a = (col >> 24) & 0xFF;
  if (a == 0) a = 255;
  uint8_t tr = (col >> 16) & 0xFF;
  uint8_t tg = (col >> 8) & 0xFF;
  uint8_t tb = col & 0xFF;

  for (int py = y; py < y + h; py++) {
    if (py < 0 || py >= CARD_H) continue;
    for (int px = x; px < x + w; px++) {
      if (px < 0 || px >= CARD_W) continue;
      int draw = 1;
      if (px < x + r && py < y + r) {
        int dx = (x + r) - px - 1, dy = (y + r) - py - 1;
        if (dx * dx + dy * dy >= r * r) draw = 0;
      } else if (px >= x + w - r && py < y + r) {
        int dx = px - (x + w - r), dy = (y + r) - py - 1;
        if (dx * dx + dy * dy >= r * r) draw = 0;
      } else if (px < x + r && py >= y + h - r) {
        int dx = (x + r) - px - 1, dy = py - (y + h - r);
        if (dx * dx + dy * dy >= r * r) draw = 0;
      } else if (px >= x + w - r && py >= y + h - r) {
        int dx = px - (x + w - r), dy = py - (y + h - r);
        if (dx * dx + dy * dy >= r * r) draw = 0;
      }
      if (draw) {
        if (a == 255) {
          buf[py * CARD_W + px] = col;
        } else {
          uint32_t bg = buf[py * CARD_W + px];
          uint8_t br = (bg >> 16) & 0xFF;
          uint8_t bg_g = (bg >> 8) & 0xFF;
          uint8_t bb = bg & 0xFF;
          uint32_t nr = (tr * a + br * (255 - a)) >> 8;
          uint32_t ng = (tg * a + bg_g * (255 - a)) >> 8;
          uint32_t nb = (tb * a + bb * (255 - a)) >> 8;
          buf[py * CARD_W + px] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
        }
      }
    }
  }
}

static void draw_rounded_rect_card_outline(int x, int y, int w, int h, int r,
                                           uint32_t col, uint32_t *buf) {
  uint8_t tr = (col >> 16) & 0xFF;
  uint8_t tg = (col >> 8) & 0xFF;
  uint8_t tb = col & 0xFF;

  for (int j = 0; j < h; j++) {
    int py = y + j;
    if (py < 0 || py >= CARD_H) continue;
    for (int i = 0; i < w; i++) {
      int px = x + i;
      if (px < 0 || px >= CARD_W) continue;

      int is_edge = 0;
      if (i == 0 || i == w - 1 || j == 0 || j == h - 1) is_edge = 1;
      if (i < r && j < r) {
        int dx = r - i - 1, dy = r - j - 1;
        int d2 = dx * dx + dy * dy;
        is_edge = (d2 >= (r - 2) * (r - 2) && d2 <= r * r);
      } else if (i >= w - r && j < r) {
        int dx = i - (w - r), dy = r - j - 1;
        int d2 = dx * dx + dy * dy;
        is_edge = (d2 >= (r - 2) * (r - 2) && d2 <= r * r);
      } else if (i < r && j >= h - r) {
        int dx = r - i - 1, dy = j - (h - r);
        int d2 = dx * dx + dy * dy;
        is_edge = (d2 >= (r - 2) * (r - 2) && d2 <= r * r);
      } else if (i >= w - r && j >= h - r) {
        int dx = i - (w - r), dy = j - (h - r);
        int d2 = dx * dx + dy * dy;
        is_edge = (d2 >= (r - 2) * (r - 2) && d2 <= r * r);
      }

      if (is_edge) {
        uint32_t bg = buf[py * CARD_W + px];
        uint8_t a = 64;
        uint8_t br = (bg >> 16) & 0xFF, bg_g = (bg >> 8) & 0xFF, bb = bg & 0xFF;
        uint32_t nr = (tr * a + br * (255 - a)) >> 8;
        uint32_t ng = (tg * a + bg_g * (255 - a)) >> 8;
        uint32_t nb = (tb * a + bb * (255 - a)) >> 8;
        buf[py * CARD_W + px] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
      }
    }
  }
}

static void draw_circle_card(int cx, int cy, int r, uint32_t col, uint32_t *buf) {
  for (int py = cy - r; py <= cy + r; py++) {
    if (py < 0 || py >= CARD_H) continue;
    int dy = py - cy;
    for (int px = cx - r; px <= cx + r; px++) {
      if (px < 0 || px >= CARD_W) continue;
      int dx = px - cx;
      if (dx * dx + dy * dy <= r * r) {
        buf[py * CARD_W + px] = col;
      }
    }
  }
}

static void mask_corners_card(uint32_t *buf, int w, int h, int r) {
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      int in_corner = 0;
      if (x < r && y < r) {
        int dx = r - x - 1, dy = r - y - 1;
        if (dx * dx + dy * dy >= r * r) in_corner = 1;
      } else if (x >= w - r && y < r) {
        int dx = x - (w - r), dy = r - y - 1;
        if (dx * dx + dy * dy >= r * r) in_corner = 1;
      } else if (x < r && y >= h - r) {
        int dx = r - x - 1, dy = y - (h - r);
        if (dx * dx + dy * dy >= r * r) in_corner = 1;
      } else if (x >= w - r && y >= h - r) {
        int dx = x - (w - r), dy = y - (h - r);
        if (dx * dx + dy * dy >= r * r) in_corner = 1;
      }
      if (in_corner) {
        buf[y * w + x] = 0x00000000;
      }
    }
  }
}

static void draw_app_icon(int x, int y, int idx, uint32_t *buffer) {
  menu_item_t *item = &pinned_items[idx];

  // Try loading icon once if not yet loaded
  if (item->icon_path && !item->icon_data) {
    file_entry_t *f = fs_find(item->icon_path);
    if (f) {
      uint8_t *raw = (uint8_t *)kmalloc(f->size + 16);
      if (raw) {
        int rs = fs_read(item->icon_path, raw);
        if (rs > 0) {
          int iw, ih, in;
          unsigned char *pixels = stbi_load_from_memory(raw, rs, &iw, &ih, &in, 4);
          if (pixels) {
            uint32_t *resized = (uint32_t *)kmalloc(ICON_SIZE * ICON_SIZE * 4);
            if (resized) {
              uint32_t *p32 = (uint32_t *)pixels;
              for (int py = 0; py < ICON_SIZE; py++) {
                int sy0 = (py * ih) / ICON_SIZE;
                int sy1 = ((py + 1) * ih) / ICON_SIZE;
                if (sy1 <= sy0) sy1 = sy0 + 1;
                for (int px = 0; px < ICON_SIZE; px++) {
                  int sx0 = (px * iw) / ICON_SIZE;
                  int sx1 = ((px + 1) * iw) / ICON_SIZE;
                  if (sx1 <= sx0) sx1 = sx0 + 1;
                  uint32_t r_sum = 0, g_sum = 0, b_sum = 0, a_sum = 0, cnt = 0;
                  for (int sy = sy0; sy < sy1; sy++) {
                    for (int sx = sx0; sx < sx1; sx++) {
                      uint32_t p = p32[sy * iw + sx];
                      uint8_t a = (p >> 24) & 0xFF;
                      if (a == 0) continue;
                      r_sum += p & 0xFF;
                      g_sum += (p >> 8) & 0xFF;
                      b_sum += (p >> 16) & 0xFF;
                      a_sum += a;
                      cnt++;
                    }
                  }
                  if (cnt) {
                    resized[py * ICON_SIZE + px] = (a_sum / cnt << 24) |
                                                   (r_sum / cnt << 16) |
                                                   (g_sum / cnt << 8) |
                                                   (b_sum / cnt);
                  } else {
                    resized[py * ICON_SIZE + px] = 0;
                  }
                }
              }
              item->icon_data = resized;
            }
            stbi_image_free(pixels);
          }
        }
        kfree(raw);
      }
    }
    if (!item->icon_data) item->icon_path = 0;
  }

  if (item->icon_data) {
    for (int py = 0; py < ICON_SIZE; py++) {
      if (y + py < 0 || y + py >= CARD_H) continue;
      for (int px = 0; px < ICON_SIZE; px++) {
        if (x + px < 0 || x + px >= CARD_W) continue;
        uint32_t p = item->icon_data[py * ICON_SIZE + px];
        uint8_t a = (p >> 24) & 0xFF;
        if (a == 0) continue;
        if (a == 255) {
          buffer[(y + py) * CARD_W + (x + px)] = p;
        } else {
          uint32_t bg = buffer[(y + py) * CARD_W + (x + px)];
          uint8_t br = (bg >> 16) & 0xFF, bg_g = (bg >> 8) & 0xFF, bb = bg & 0xFF;
          uint8_t pr = (p >> 16) & 0xFF, pg = (p >> 8) & 0xFF, pb = p & 0xFF;
          uint32_t nr = (pr * a + br * (255 - a)) >> 8;
          uint32_t ng = (pg * a + bg_g * (255 - a)) >> 8;
          uint32_t nb = (pb * a + bb * (255 - a)) >> 8;
          buffer[(y + py) * CARD_W + (x + px)] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
        }
      }
    }
  } else {
    // Fallback icon
    uint32_t col = item->icon_col;
    int r = 10;
    for (int py = 0; py < ICON_SIZE; py++) {
      if (y + py < 0 || y + py >= CARD_H) continue;
      for (int px = 0; px < ICON_SIZE; px++) {
        if (x + px < 0 || x + px >= CARD_W) continue;
        int draw = 1;
        if (px < r && py < r) {
          int dx = r - px - 1, dy = r - py - 1;
          if (dx * dx + dy * dy >= r * r) draw = 0;
        } else if (px >= ICON_SIZE - r && py < r) {
          int dx = px - (ICON_SIZE - r), dy = r - py - 1;
          if (dx * dx + dy * dy >= r * r) draw = 0;
        } else if (px < r && py >= ICON_SIZE - r) {
          int dx = r - px - 1, dy = py - (ICON_SIZE - r);
          if (dx * dx + dy * dy >= r * r) draw = 0;
        } else if (px >= ICON_SIZE - r && py >= ICON_SIZE - r) {
          int dx = px - (ICON_SIZE - r), dy = py - (ICON_SIZE - r);
          if (dx * dx + dy * dy >= r * r) draw = 0;
        }
        if (draw) buffer[(y + py) * CARD_W + (x + px)] = col;
      }
    }
    int cx = x + ICON_SIZE / 2;
    int cy = y + ICON_SIZE / 2;
    const char *name = item->label;
    if (strcmp(name, "Terminal") == 0)
      font_draw_string_surface(cx - 8, cy - 6, ">_", 0xFFFFFFFF, buffer, CARD_W, CARD_H, 14);
    else if (strcmp(name, "Task Mgr") == 0)
      font_draw_string_surface(cx - 12, cy - 6, "CPU", 0xFFFFFFFF, buffer, CARD_W, CARD_H, 14);
    else if (strcmp(name, "Lock") == 0)
      font_draw_string_surface(cx - 8, cy - 6, "LK", 0xFFFFFFFF, buffer, CARD_W, CARD_H, 14);
  }
}

// --- RENDER ALL CONTROLS TO COMPOSED SURFACE ---
static void startmenu_render_all(void) {
  if (!startmenu_glass || !startmenu_composed) return;

  // 1. Copy fresh blurred glass
  memcpy(startmenu_composed, startmenu_glass, CARD_W * CARD_H * 4);

  // 2. Subtle glass border outline
  draw_rounded_rect_card_outline(0, 0, CARD_W, CARD_H, CORNER_R, COL_BORDER, startmenu_composed);

  // 3. Search Bar
  int sw = 420;
  int sh = SEARCH_H;
  int sx = (CARD_W - sw) / 2;
  int sy = 20;
  draw_rounded_rect_card(sx, sy, sw, sh, 10, COL_SEARCH_BG, startmenu_composed);
  draw_rounded_rect_card_outline(sx, sy, sw, sh, 10, 0x30FFFFFF, startmenu_composed);
  font_draw_string_surface(sx + 16, sy + 11, "Search apps...", 0xFFAAAAAA, startmenu_composed, CARD_W, CARD_H, 14);

  // 4. App Grid (6 cols x 3 rows)
  int cell_w = (CARD_W - PAD_X * 2) / GRID_COLS;
  int grid_y = sy + sh + 18;

  for (int i = 0; i < (int)PINNED_COUNT; i++) {
    int col = i % GRID_COLS;
    int row = i / GRID_COLS;
    int cx = PAD_X + col * cell_w;
    int c_y = grid_y + row * CELL_H;
    if (c_y + CELL_H > CARD_H - 50) continue;

    // Subtle hover glow (no visible box/outline)
    if (i == hovered_item) {
      draw_rounded_rect_card(cx + 4, c_y - 2, cell_w - 8, CELL_H - 6, 10, 0x10FFFFFF, startmenu_composed);
    }

    // Centered Icon
    int ix = cx + (cell_w - ICON_SIZE) / 2;
    int iy = c_y + 6;
    draw_app_icon(ix, iy, i, startmenu_composed);

    // Centered Label with Crisp Proportional Typography
    const char *lbl = pinned_items[i].label;
    int str_w = font_get_string_width(lbl, 14);
    int lbl_x = cx + (cell_w - str_w) / 2;
    font_draw_string_surface(lbl_x, iy + ICON_SIZE + 6, lbl, COL_TEXT, startmenu_composed, CARD_W, CARD_H, 14);
  }

  // 5. Footer (Divider line, user name, and Shut Down)
  int footer_y = CARD_H - 46;
  for (int x = PAD_X; x < CARD_W - PAD_X; x++) {
    uint32_t bg = startmenu_composed[footer_y * CARD_W + x];
    uint8_t a = 32;
    uint8_t br = (bg >> 16) & 0xFF, bg_g = (bg >> 8) & 0xFF, bb = bg & 0xFF;
    uint32_t nr = (255 * a + br * (255 - a)) >> 8;
    uint32_t ng = (255 * a + bg_g * (255 - a)) >> 8;
    uint32_t nb = (255 * a + bb * (255 - a)) >> 8;
    startmenu_composed[footer_y * CARD_W + x] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
  }

  // Avatar circle + "Rudra Patel"
  draw_circle_card(PAD_X + 14, footer_y + 22, 10, 0xFF3584E4, startmenu_composed);
  font_draw_string_surface(PAD_X + 9, footer_y + 14, "R", 0xFFFFFFFF, startmenu_composed, CARD_W, CARD_H, 14);
  font_draw_string_surface(PAD_X + 32, footer_y + 14, "Rudra Patel", COL_TEXT, startmenu_composed, CARD_W, CARD_H, 14);

  // "Shut Down" button on right
  int sdw = font_get_string_width("Shut Down", 14);
  font_draw_string_surface(CARD_W - PAD_X - sdw, footer_y + 14, "Shut Down", COL_ACCENT, startmenu_composed, CARD_W, CARD_H, 14);

  // 6. Clean transparent outer corners
  mask_corners_card(startmenu_composed, CARD_W, CARD_H, CORNER_R);
  surface_dirty = 0;
}

// --- REBUILD GLASS (ON OPEN ONLY) ---
static void startmenu_rebuild_glass(uint32_t *screen_buf) {
  if (!startmenu_glass || !screen_buf) return;
  startmenu_calc_pos();

  for (int y = 0; y < CARD_H; y++) {
    int sy = card_y + y;
    if (sy < 0 || sy >= screen_height) {
      memset(&startmenu_glass[y * CARD_W], 0, CARD_W * 4);
      continue;
    }
    if (card_x >= 0 && card_x + CARD_W <= screen_width) {
      memcpy(&startmenu_glass[y * CARD_W], &screen_buf[sy * screen_width + card_x], CARD_W * 4);
    } else {
      for (int x = 0; x < CARD_W; x++) {
        int sx = card_x + x;
        if (sx >= 0 && sx < screen_width)
          startmenu_glass[y * CARD_W + x] = screen_buf[sy * screen_width + sx];
        else
          startmenu_glass[y * CARD_W + x] = 0xFF2D2D2D;
      }
    }
  }

  extern void compositor_picom_liquid_glass(
      uint32_t *target_buffer, int screen_w, int screen_h, int bx, int by,
      int bw, int bh, int passes, uint32_t tint_color, int r_corner);

  // 2 passes Dual Kawase blur with frosted glass tint matching lock screen
  compositor_picom_liquid_glass(startmenu_glass, CARD_W, CARD_H, 0, 0,
                                CARD_W, CARD_H, 2, COL_CARD_TINT, 0);

  mask_corners_card(startmenu_glass, CARD_W, CARD_H, CORNER_R);
  glass_cache_valid = 1;
  sm_last_bg_hash = startmenu_calc_bg_hash();

  startmenu_render_all();
}

static uint32_t startmenu_calc_bg_hash(void) {
  extern window_t windows[];
  extern int window_count;
  extern int window_z_order[];
  extern int g_baked_wallpaper_valid;
  extern int workspace_get_current(void);

  startmenu_calc_pos();
  uint32_t hash = 2166136261u;
  int cur_ws = workspace_get_current();

  hash = (hash ^ (uint32_t)cur_ws) * 16777619u;
  hash = (hash ^ (uint32_t)g_baked_wallpaper_valid) * 16777619u;
  hash = (hash ^ (uint32_t)window_count) * 16777619u;

  rect_t menu_r = {card_x, card_y, CARD_W, CARD_H};

  for (int i = 0; i < window_count; i++) {
    int idx = window_z_order[i];
    if (idx < 0 || idx >= 32) continue;
    window_t *w = &windows[idx];
    if (w->id == 0 || w->is_minimized || w->ws_hidden || (w->workspace != cur_ws && !w->is_sticky)) {
      hash = (hash ^ ((uint32_t)idx << 16)) * 16777619u;
      continue;
    }
    rect_t win_r = {w->x, w->y, w->width, w->height};
    rect_t inter;
    if (rect_intersect(menu_r, win_r, &inter)) {
      hash = (hash ^ (uint32_t)w->id) * 16777619u;
      hash = (hash ^ (uint32_t)w->x) * 16777619u;
      hash = (hash ^ (uint32_t)w->y) * 16777619u;
      hash = (hash ^ (uint32_t)w->width) * 16777619u;
      hash = (hash ^ (uint32_t)w->height) * 16777619u;
      hash = (hash ^ (uint32_t)w->opacity) * 16777619u;
      hash = (hash ^ (uint32_t)w->fading_mode) * 16777619u;
      hash = (hash ^ (uint32_t)i) * 16777619u;
    }
  }
  return hash;
}

void startmenu_invalidate_glass_if_intersect(int x, int y, int w, int h) {
  if (sm_internal_invalidation) return;
  if (!menu_active && !menu_closing) return;

  startmenu_calc_pos();
  rect_t r = {x, y, w, h};
  rect_t menu_r = {card_x, card_y, CARD_W, CARD_H};
  rect_t inter;
  if (rect_intersect(r, menu_r, &inter)) {
    startmenu_invalidate_glass();
  }
}

void startmenu_invalidate_glass(void) {
  if (!startmenu_is_active()) return;
  startmenu_calc_pos();
  glass_cache_valid = 0;
  surface_dirty = 1;
  int cy = (int)anim_y.current_val;
  int min_y = (cy < card_y) ? cy : card_y;
  int max_y = (cy > card_y) ? cy : card_y;

  sm_internal_invalidation = 1;
  compositor_invalidate_rect(card_x - 2, min_y - 2, CARD_W + 4, (max_y - min_y) + CARD_H + 4);
  sm_internal_invalidation = 0;

  extern int ui_dirty;
  ui_dirty = 1;
}

// --- DRAW TO FRAMEBUFFER ---
void startmenu_draw(uint32_t *buffer, rect_t clip) {
  if (!startmenu_is_active()) return;
  startmenu_calc_pos();

  int cur_alpha = (int)anim_alpha.current_val;
  if (cur_alpha <= 0 && menu_closing) return;
  if (cur_alpha < 0) cur_alpha = 0;
  if (cur_alpha > 255) cur_alpha = 255;

  int cy = (int)anim_y.current_val;
  rect_t card_r = {card_x, cy, CARD_W, CARD_H};
  rect_t overlap;
  if (!rect_intersect(clip, card_r, &overlap)) return;

  if (glass_cache_valid) {
    uint32_t cur_hash = startmenu_calc_bg_hash();
    if (cur_hash != sm_last_bg_hash) {
      glass_cache_valid = 0;
      surface_dirty = 1;
    }
  }

  if (!glass_cache_valid) {
    int full_covered = (clip.x <= card_x && clip.y <= card_y &&
                        clip.x + clip.w >= card_x + CARD_W &&
                        clip.y + clip.h >= card_y + CARD_H);
    if (full_covered) {
      startmenu_rebuild_glass(buffer);
    } else {
      sm_internal_invalidation = 1;
      compositor_invalidate_rect(card_x - 2, card_y - 2, CARD_W + 4, CARD_H + 4);
      sm_internal_invalidation = 0;
      extern int ui_dirty;
      ui_dirty = 1;
    }
  }

  if (surface_dirty) {
    startmenu_render_all();
  }

  if (!startmenu_composed) return;

  extern void gfx_blend_rect(uint32_t *dst, const uint32_t *src, uint8_t global_alpha,
                             int w, int h, int dst_pitch, int src_pitch);

  int surf_off_x = overlap.x - card_r.x;
  int surf_off_y = overlap.y - card_r.y;
  uint32_t *src_start = &startmenu_composed[surf_off_y * CARD_W + surf_off_x];
  uint32_t *dst_start = &buffer[overlap.y * screen_width + overlap.x];
  gfx_blend_rect(dst_start, src_start, (uint8_t)cur_alpha, overlap.w, overlap.h, screen_width, CARD_W);
}

// --- OPEN / CLOSE ---
void startmenu_show(int x, int y) {
  (void)x; (void)y;
  extern int ui_dirty;
  startmenu_calc_pos();

  if (!startmenu_glass) {
    startmenu_glass = (uint32_t *)kmalloc(CARD_W * CARD_H * 4);
  }
  if (!startmenu_composed) {
    startmenu_composed = (uint32_t *)kmalloc(CARD_W * CARD_H * 4);
  }

  if (!menu_active && !menu_closing) {
    // Open — buttery smooth slide-up + fade-in animation (180ms ease-out cubic)
    menu_active = 1;
    menu_closing = 0;
    start_menu_open = 1;
    glass_cache_valid = 0;
    surface_dirty = 1;
    hovered_item = -1;
    anim_y.current_val = (float)(card_y + 30);
    anim_alpha.current_val = 0.0f;
    anim_start(&anim_y, (float)(card_y + 30), (float)card_y, 0.18f, EASE_OUT_CUBIC);
    anim_start(&anim_alpha, 0.0f, 255.0f, 0.18f, EASE_OUT_CUBIC);
    sm_internal_invalidation = 1;
    compositor_invalidate_rect(card_x - 2, card_y - 2, CARD_W + 4, CARD_H + 30 + 4);
    sm_internal_invalidation = 0;
  } else if (menu_closing) {
    // Seamless reverse to open if interrupted while closing
    menu_closing = 0;
    menu_active = 1;
    start_menu_open = 1;
    anim_start(&anim_y, anim_y.current_val, (float)card_y, 0.15f, EASE_OUT_CUBIC);
    anim_start(&anim_alpha, anim_alpha.current_val, 255.0f, 0.15f, EASE_OUT_CUBIC);
    sm_internal_invalidation = 1;
    compositor_invalidate_rect(card_x - 2, card_y - 2, CARD_W + 4, CARD_H + 30 + 4);
    sm_internal_invalidation = 0;
  } else {
    // Close — snappy slide-down + fade-out animation (140ms ease-in quad)
    menu_closing = 1;
    hovered_item = -1;
    anim_start(&anim_y, anim_y.current_val, (float)(card_y + 30), 0.14f, EASE_IN_QUAD);
    anim_start(&anim_alpha, anim_alpha.current_val, 0.0f, 0.14f, EASE_IN_QUAD);
    sm_internal_invalidation = 1;
    compositor_invalidate_rect(card_x - 2, card_y - 2, CARD_W + 4, CARD_H + 30 + 4);
    sm_internal_invalidation = 0;
  }

  ui_dirty = 1;
}

// --- MOUSE HANDLING ---
int startmenu_handle_mouse(int mx, int my, int buttons) {
  static int sm_last_btn = 0;
  int down_edge = (buttons & 1) && !(sm_last_btn & 1);
  sm_last_btn = buttons;

  if (!startmenu_is_active() || menu_closing) return 0;
  startmenu_calc_pos();

  int cy = (int)anim_y.current_val;
  int in_card = (mx >= card_x && mx < card_x + CARD_W &&
                 my >= cy && my < cy + CARD_H);

  if (!in_card) {
    if (down_edge) {
      startmenu_show(0, 0); // Click outside triggers smooth close animation
      return 1;
    }
    return 0; // Let dock or other UI receive hover/clicks
  }

  int lx = mx - card_x;
  int ly = my - cy;

  // Check Shut Down button
  int footer_y = CARD_H - 46;
  int sdw = font_get_string_width("Shut Down", 14);
  if (ly >= footer_y && lx >= CARD_W - PAD_X - sdw - 10 && lx <= CARD_W - PAD_X + 10) {
    if (down_edge) {
      startmenu_show(0, 0);
      extern void taskbar_shutdown(void);
      taskbar_shutdown();
      return 1;
    }
  }

  // Check app grid hover/click
  int cell_w = (CARD_W - PAD_X * 2) / GRID_COLS;
  int grid_y = 20 + SEARCH_H + 18;
  int new_hover = -1;

  for (int i = 0; i < (int)PINNED_COUNT; i++) {
    int col = i % GRID_COLS;
    int row = i / GRID_COLS;
    int cx = PAD_X + col * cell_w;
    int c_y = grid_y + row * CELL_H;
    if (lx >= cx && lx < cx + cell_w && ly >= c_y && ly < c_y + CELL_H) {
      new_hover = i;
      break;
    }
  }

  if (new_hover != hovered_item) {
    hovered_item = new_hover;
    surface_dirty = 1;
    sm_internal_invalidation = 1;
    compositor_invalidate_rect(card_x - 2, cy - 2, CARD_W + 4, CARD_H + 4);
    sm_internal_invalidation = 0;
    extern int ui_dirty;
    ui_dirty = 1;
  }

  if (down_edge && hovered_item >= 0) {
    if (pinned_items[hovered_item].launch) {
      void (*fn)() = pinned_items[hovered_item].launch;
      startmenu_show(0, 0);
      fn();
    }
    return 1;
  }

  return 1; // Absorb mouse inside card
}
