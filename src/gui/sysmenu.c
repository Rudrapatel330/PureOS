#include "sysmenu.h"
#include "font.h"
#include "../drivers/vga.h"
#include "../kernel/anim.h"
#include "../kernel/screen.h"
#include "../kernel/string.h"

#define PANEL_W 400
#define PANEL_H 480
#define PAD 16
#define CORNER_R 14

// Colors - Ubuntu/GNOME dark style
#define SM_BG       0xFF2D2D2D
#define SM_BG2      0xFF3D3D3D
#define SM_ACTIVE   0xFF3584E4  // GNOME blue
#define SM_INACTIVE 0xFF4A4A4A
#define SM_TEXT      0xFFFFFFFF
#define SM_DIM       0xFFA0A0A0
#define SM_SLIDER_BG 0xFF4A4A4A
#define SM_SLIDER_FG 0xFFFFFFFF
#define SM_DIVIDER   0xFF404040

// Toggle item dimensions
#define TOGGLE_W   ((PANEL_W - PAD * 3) / 2)
#define TOGGLE_H   52
#define TOGGLE_GAP 10

// Slider dimensions
#define SLIDER_H    36
#define SLIDER_KNOB 16
#define SLIDER_BAR_H 4

// Top button row
#define BTN_SIZE    34
#define BTN_GAP     10

// State
static int sysmenu_active = 0;
static int sysmenu_closing = 0;
static int sysmenu_settle_frames = 0;
static animation_t anim_y;
static animation_t anim_alpha;
static int panel_x = 0;
static uint32_t *sysmenu_glass = 0;
static uint32_t *sysmenu_composed = 0;
static int glass_cache_valid = 0;
static int surface_dirty = 1;
static int sysmenu_internal_invalidation = 0;
static uint32_t sysmenu_last_bg_hash = 0;
static uint32_t sysmenu_calc_bg_hash(void);

// Toggle states (visual only)
static int wifi_on = 1;
static int bt_on = 0;
static int power_balanced = 1;
static int nightlight_on = 0;
static int darkstyle_on = 1;
static int keyboard_on = 1;
static int airplane_on = 0;

// Slider values (0-100)
static int volume_val = 60;
static int brightness_val = 50;

// Slider dragging
static int dragging_volume = 0;
static int dragging_brightness = 0;

extern int screen_width, screen_height;
extern void *kmalloc(uint32_t size);
extern void compositor_invalidate_rect(int x, int y, int w, int h);
extern void print_serial(const char *);

static void sysmenu_render_all(void);

void sysmenu_init(void) {
  if (!sysmenu_glass) {
    sysmenu_glass = (uint32_t *)kmalloc(PANEL_W * PANEL_H * 4);
  }
  if (!sysmenu_composed) {
    sysmenu_composed = (uint32_t *)kmalloc(PANEL_W * PANEL_H * 4);
  }
}

// ====== OPEN / CLOSE ======
void sysmenu_toggle(void) {
  extern int ui_dirty;

  if (!sysmenu_glass) {
    sysmenu_glass = (uint32_t *)kmalloc(PANEL_W * PANEL_H * 4);
  }
  if (!sysmenu_composed) {
    sysmenu_composed = (uint32_t *)kmalloc(PANEL_W * PANEL_H * 4);
  }
  if (!sysmenu_glass || !sysmenu_composed) {
    print_serial("[SYSMENU] Failed to allocate buffers\n");
    return;
  }

  if (!sysmenu_active && !sysmenu_closing) {
    // Open — buttery smooth slide-down + fade-in animation (180ms ease-out cubic)
    print_serial("[SYSMENU] Opening\n");
    sysmenu_active = 1;
    sysmenu_closing = 0;
    panel_x = screen_width - PANEL_W - 12;
    surface_dirty = 1;
    glass_cache_valid = 0;
    anim_y.current_val = 8.0f;
    anim_alpha.current_val = 0.0f;
    anim_start(&anim_y, 8.0f, 28.0f, 0.18f, EASE_OUT_CUBIC);
    anim_start(&anim_alpha, 0.0f, 255.0f, 0.18f, EASE_OUT_CUBIC);
    sysmenu_internal_invalidation = 1;
    compositor_invalidate_rect(panel_x - 2, 8 - 2, PANEL_W + 4, PANEL_H + 20 + 4);
    sysmenu_internal_invalidation = 0;
  } else if (sysmenu_closing) {
    // Seamless reverse to open if interrupted while closing
    sysmenu_closing = 0;
    sysmenu_active = 1;
    anim_start(&anim_y, anim_y.current_val, 28.0f, 0.15f, EASE_OUT_CUBIC);
    anim_start(&anim_alpha, anim_alpha.current_val, 255.0f, 0.15f, EASE_OUT_CUBIC);
    sysmenu_internal_invalidation = 1;
    compositor_invalidate_rect(panel_x - 2, 8 - 2, PANEL_W + 4, PANEL_H + 20 + 4);
    sysmenu_internal_invalidation = 0;
  } else {
    // Close — snappy slide-up + fade-out animation (140ms ease-in quad)
    print_serial("[SYSMENU] Closing\n");
    sysmenu_closing = 1;
    anim_start(&anim_y, anim_y.current_val, 8.0f, 0.14f, EASE_IN_QUAD);
    anim_start(&anim_alpha, anim_alpha.current_val, 0.0f, 0.14f, EASE_IN_QUAD);
    sysmenu_internal_invalidation = 1;
    compositor_invalidate_rect(panel_x - 2, 8 - 2, PANEL_W + 4, PANEL_H + 20 + 4);
    sysmenu_internal_invalidation = 0;
  }

  ui_dirty = 1;
}

int sysmenu_is_active(void) { return sysmenu_active || sysmenu_closing; }
int sysmenu_is_animating(void) { return anim_y.active || anim_alpha.active || (sysmenu_settle_frames > 0); }

void sysmenu_get_rect(int *x, int *y, int *w, int *h) {
  if (x) *x = panel_x;
  if (y) *y = (int)anim_y.current_val;
  if (w) *w = PANEL_W;
  if (h) *h = PANEL_H;
}

void sysmenu_invalidate_rect(void) {
  if (!sysmenu_is_active()) return;
  int cy = (int)anim_y.current_val;
  compositor_invalidate_rect(panel_x, cy, PANEL_W, PANEL_H);
}

void sysmenu_tick_animation(float dt) {
  if (anim_y.active || anim_alpha.active) {
    int old_y = (int)anim_y.current_val;
    if (anim_y.active) anim_tick(&anim_y, dt);
    if (anim_alpha.active) anim_tick(&anim_alpha, dt);
    int new_y = (int)anim_y.current_val;
    int min_y = (old_y < new_y) ? old_y : new_y;
    int max_y = (old_y > new_y) ? old_y : new_y;
    sysmenu_internal_invalidation = 1;
    compositor_invalidate_rect(panel_x - 2, min_y - 2,
                               PANEL_W + 4, (max_y - min_y) + PANEL_H + 4);
    sysmenu_internal_invalidation = 0;
    extern int ui_dirty;
    ui_dirty = 1;

    if (!anim_y.active && !anim_alpha.active) {
      if (sysmenu_closing) {
        sysmenu_active = 0;
        sysmenu_closing = 0;
        glass_cache_valid = 0;
        sysmenu_internal_invalidation = 1;
        compositor_invalidate_rect(panel_x - 2, min_y - 2,
                                   PANEL_W + 4, (max_y - min_y) + PANEL_H + 4);
        sysmenu_internal_invalidation = 0;
      }
      sysmenu_settle_frames = 4;
    }
  }
  if (sysmenu_settle_frames > 0) {
    sysmenu_settle_frames--;
    int cy = (int)anim_y.current_val;
    sysmenu_internal_invalidation = 1;
    compositor_invalidate_rect(panel_x - 2, cy - 2, PANEL_W + 4, PANEL_H + 4);
    sysmenu_internal_invalidation = 0;
    extern int ui_dirty;
    ui_dirty = 1;
  }
}

// ====== DRAWING HELPERS ======
static void draw_rounded_rect_sm(int x, int y, int w, int h, int r,
                                  uint32_t col, uint32_t *buf) {
  uint8_t a = (col >> 24) & 0xFF;
  if (a == 0) a = 255;
  uint8_t tr = (col >> 16) & 0xFF;
  uint8_t tg = (col >> 8) & 0xFF;
  uint8_t tb = col & 0xFF;
  
  if (a == 255) {
    extern void gfx_fill_rect(uint32_t *buf, uint32_t col, int w, int h, int pitch);
    int my0 = (y + r > 0) ? (y + r) : 0;
    int my1 = (y + h - r < PANEL_H) ? (y + h - r) : PANEL_H;
    int mx0 = (x > 0) ? x : 0;
    int mx1 = (x + w < PANEL_W) ? (x + w) : PANEL_W;
    if (my1 > my0 && mx1 > mx0) {
      gfx_fill_rect(&buf[my0 * PANEL_W + mx0], col, mx1 - mx0, my1 - my0, PANEL_W);
    }
  }

  for (int py = y; py < y + h; py++) {
    if (py < 0 || py >= PANEL_H) continue;
    int in_middle_y = (py >= y + r && py < y + h - r);
    for (int px = x; px < x + w; px++) {
      if (px < 0 || px >= PANEL_W) continue;
      
      if (in_middle_y && px >= x + r && px < x + w - r) {
        if (a == 255) {
          px = (x > 0 ? x : 0) + (w - 2*r) - 1; // skip ahead
          continue;
        } else {
          // Normal blending for middle
        }
      }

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
          buf[py * PANEL_W + px] = col;
        } else {
          uint32_t bg = buf[py * PANEL_W + px];
          uint8_t br = (bg >> 16) & 0xFF;
          uint8_t bg_g = (bg >> 8) & 0xFF;
          uint8_t bb = bg & 0xFF;
          uint32_t nr = (tr * a + br * (255 - a)) >> 8;
          uint32_t ng = (tg * a + bg_g * (255 - a)) >> 8;
          uint32_t nb = (tb * a + bb * (255 - a)) >> 8;
          buf[py * PANEL_W + px] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
        }
      }
    }
  }
}

static void draw_circle_sm(int cx, int cy, int r, uint32_t col,
                            uint32_t *buf) {
  uint8_t a = (col >> 24) & 0xFF;
  if (a == 0) a = 255;
  uint8_t tr = (col >> 16) & 0xFF;
  uint8_t tg = (col >> 8) & 0xFF;
  uint8_t tb = col & 0xFF;

  for (int py = cy - r; py <= cy + r; py++) {
    if (py < 0 || py >= PANEL_H) continue;
    for (int px = cx - r; px <= cx + r; px++) {
      if (px < 0 || px >= PANEL_W) continue;
      int dx = px - cx, dy = py - cy;
      if (dx * dx + dy * dy <= r * r) {
        if (a == 255) {
          buf[py * PANEL_W + px] = col;
        } else {
          uint32_t bg = buf[py * PANEL_W + px];
          uint8_t br = (bg >> 16) & 0xFF;
          uint8_t bg_g = (bg >> 8) & 0xFF;
          uint8_t bb = bg & 0xFF;
          uint32_t nr = (tr * a + br * (255 - a)) >> 8;
          uint32_t ng = (tg * a + bg_g * (255 - a)) >> 8;
          uint32_t nb = (tb * a + bb * (255 - a)) >> 8;
          buf[py * PANEL_W + px] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
        }
      }
    }
  }
}

static void draw_rounded_rect_sm_outline(int x, int y, int w, int h, int r,
                                         uint32_t color, uint32_t *buf) {
  if (!buf) return;
  uint8_t tr = (color >> 16) & 0xFF;
  uint8_t tg = (color >> 8) & 0xFF;
  uint8_t tb = color & 0xFF;
  uint8_t a = (color >> 24) & 0xFF;
  if (a == 0) a = 64;

  for (int j = 0; j < h; j++) {
    int py = y + j;
    if (py < 0 || py >= PANEL_H) continue;
    for (int i = 0; i < w; i++) {
      int px = x + i;
      if (px < 0 || px >= PANEL_W) continue;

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
        uint32_t bg = buf[py * PANEL_W + px];
        uint8_t br = (bg >> 16) & 0xFF;
        uint8_t bg_g = (bg >> 8) & 0xFF;
        uint8_t bb = bg & 0xFF;
        uint32_t nr = (tr * a + br * (255 - a)) >> 8;
        uint32_t ng = (tg * a + bg_g * (255 - a)) >> 8;
        uint32_t nb = (tb * a + bb * (255 - a)) >> 8;
        buf[py * PANEL_W + px] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
      }
    }
  }
}

static void mask_corners_sm(uint32_t *buf, int w, int h, int r) {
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

// ====== RENDER ALL CONTROLS DIRECTLY ONTO COMPOSED BUFFER ======
static void sysmenu_render_controls(uint32_t *buf) {
  int cy = PAD; // Current Y cursor

  // === ROW 1: Battery + Action Buttons ===
  // Battery pill
  draw_rounded_rect_sm(PAD, cy, 90, BTN_SIZE, 10, SM_BG2, buf);
  // Battery icon frame
  vga_draw_rect_surface(PAD + 8, cy + 11, 15, 12, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 9, cy + 12, 13, 10, SM_BG2, buf, PANEL_W, PANEL_H);
  // Terminal tip
  vga_draw_rect_surface(PAD + 23, cy + 14, 3, 6, SM_TEXT, buf, PANEL_W, PANEL_H);
  // Green battery fill
  vga_draw_rect_surface(PAD + 11, cy + 14, 9, 6, 0xFF4ADE80, buf, PANEL_W, PANEL_H);
  font_draw_string_surface(PAD + 30, cy + 9, "98 %", SM_TEXT, buf, PANEL_W, PANEL_H, 14);

  // Right-side action buttons: Screenshot, Settings, Lock, Power
  int btn_x = PANEL_W - PAD - (BTN_SIZE * 4 + BTN_GAP * 3);

  // 1. Screenshot button (Camera)
  draw_rounded_rect_sm(btn_x, cy, BTN_SIZE, BTN_SIZE, 10, SM_BG2, buf);
  vga_draw_rect_surface(btn_x + 9, cy + 13, 16, 11, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(btn_x + 13, cy + 10, 8, 3, SM_TEXT, buf, PANEL_W, PANEL_H);
  draw_circle_sm(btn_x + 17, cy + 18, 3, SM_BG2, buf);
  draw_circle_sm(btn_x + 17, cy + 18, 1, SM_TEXT, buf);
  btn_x += BTN_SIZE + BTN_GAP;

  // 2. Settings button (Gear)
  draw_rounded_rect_sm(btn_x, cy, BTN_SIZE, BTN_SIZE, 10, SM_BG2, buf);
  draw_circle_sm(btn_x + 17, cy + 17, 7, SM_TEXT, buf);
  draw_circle_sm(btn_x + 17, cy + 17, 3, SM_BG2, buf);
  vga_draw_rect_surface(btn_x + 16, cy + 8, 2, 3, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(btn_x + 16, cy + 23, 2, 3, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(btn_x + 8, cy + 16, 3, 2, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(btn_x + 23, cy + 16, 3, 2, SM_TEXT, buf, PANEL_W, PANEL_H);
  btn_x += BTN_SIZE + BTN_GAP;

  // 3. Lock button (Padlock)
  draw_rounded_rect_sm(btn_x, cy, BTN_SIZE, BTN_SIZE, 10, SM_BG2, buf);
  vga_draw_rect_surface(btn_x + 13, cy + 9, 8, 7, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(btn_x + 15, cy + 11, 4, 5, SM_BG2, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(btn_x + 11, cy + 15, 12, 10, SM_TEXT, buf, PANEL_W, PANEL_H);
  draw_circle_sm(btn_x + 17, cy + 19, 1, SM_BG2, buf);
  vga_draw_rect_surface(btn_x + 16, cy + 19, 2, 4, SM_BG2, buf, PANEL_W, PANEL_H);
  btn_x += BTN_SIZE + BTN_GAP;

  // 4. Power button
  draw_rounded_rect_sm(btn_x, cy, BTN_SIZE, BTN_SIZE, 10, SM_BG2, buf);
  draw_circle_sm(btn_x + 17, cy + 18, 7, SM_TEXT, buf);
  draw_circle_sm(btn_x + 17, cy + 18, 5, SM_BG2, buf);
  vga_draw_rect_surface(btn_x + 15, cy + 10, 4, 5, SM_BG2, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(btn_x + 16, cy + 10, 2, 7, SM_TEXT, buf, PANEL_W, PANEL_H);

  cy += BTN_SIZE + 18;

  // === VOLUME SLIDER ===
  // Speaker icon
  vga_draw_rect_surface(PAD + 4, cy + 13, 5, 8, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 9, cy + 11, 2, 12, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 11, cy + 9, 2, 16, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 16, cy + 12, 2, 10, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 20, cy + 9, 2, 16, SM_TEXT, buf, PANEL_W, PANEL_H);
  // Volume bar
  int sl_x = PAD + 32;
  int sl_w = PANEL_W - PAD * 2 - 32;
  draw_rounded_rect_sm(sl_x, cy + 14, sl_w, 6, 3, 0xFF444444, buf);
  // Filled portion
  int vol_fill = (volume_val * sl_w) / 100;
  if (vol_fill > 0)
    draw_rounded_rect_sm(sl_x, cy + 14, vol_fill, 6, 3, 0xFF3584E4, buf);
  // Knob
  int knob_x = sl_x + vol_fill - 8;
  if (knob_x < sl_x - 3) knob_x = sl_x - 3;
  if (knob_x > sl_x + sl_w - 13) knob_x = sl_x + sl_w - 13;
  draw_circle_sm(knob_x + 8, cy + 17, 8, 0xFFFFFFFF, buf);
  draw_circle_sm(knob_x + 8, cy + 17, 7, 0xFFF0F0F0, buf);

  cy += SLIDER_H + 8;

  // === BRIGHTNESS SLIDER ===
  // Sun icon
  draw_circle_sm(PAD + 12, cy + 17, 4, SM_TEXT, buf);
  vga_draw_rect_surface(PAD + 11, cy + 9, 2, 3, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 11, cy + 22, 2, 3, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 4, cy + 16, 3, 2, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 17, cy + 16, 3, 2, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 6, cy + 11, 2, 2, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 16, cy + 11, 2, 2, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 6, cy + 21, 2, 2, SM_TEXT, buf, PANEL_W, PANEL_H);
  vga_draw_rect_surface(PAD + 16, cy + 21, 2, 2, SM_TEXT, buf, PANEL_W, PANEL_H);
  // Brightness bar
  draw_rounded_rect_sm(sl_x, cy + 14, sl_w, 6, 3, 0xFF444444, buf);
  int brt_fill = (brightness_val * sl_w) / 100;
  if (brt_fill > 0)
    draw_rounded_rect_sm(sl_x, cy + 14, brt_fill, 6, 3, 0xFFF59E0B, buf);
  int bknob_x = sl_x + brt_fill - 8;
  if (bknob_x < sl_x - 3) bknob_x = sl_x - 3;
  if (bknob_x > sl_x + sl_w - 13) bknob_x = sl_x + sl_w - 13;
  draw_circle_sm(bknob_x + 8, cy + 17, 8, 0xFFFFFFFF, buf);
  draw_circle_sm(bknob_x + 8, cy + 17, 7, 0xFFF0F0F0, buf);

  cy += SLIDER_H + 14;

  // === TOGGLE GRID ===
  // Row 1: Wi-Fi | Bluetooth
  {
    uint32_t wc = wifi_on ? SM_ACTIVE : 0xD0383838;
    draw_rounded_rect_sm(PAD, cy, TOGGLE_W, TOGGLE_H, 12, wc, buf);
    uint32_t icon_col = wifi_on ? 0xFFFFFFFF : SM_DIM;
    draw_circle_sm(PAD + 22, cy + 32, 12, icon_col, buf);
    draw_circle_sm(PAD + 22, cy + 32, 9, wc, buf);
    draw_circle_sm(PAD + 22, cy + 32, 7, icon_col, buf);
    draw_circle_sm(PAD + 22, cy + 32, 5, wc, buf);
    draw_circle_sm(PAD + 22, cy + 32, 3, icon_col, buf);
    vga_draw_rect_surface(PAD + 9, cy + 33, 26, 12, wc, buf, PANEL_W, PANEL_H);

    font_draw_string_surface(PAD + 40, cy + 9, "Wi-Fi", SM_TEXT, buf, PANEL_W, PANEL_H, 14);
    font_draw_string_surface(PAD + 40, cy + 27, wifi_on ? "Connected" : "Off",
                            wifi_on ? 0xFFD0E8FF : SM_DIM, buf, PANEL_W, PANEL_H, 12);
    font_draw_string_surface(PAD + TOGGLE_W - 18, cy + 18, ">",
                            wifi_on ? 0xFFD0E8FF : SM_DIM, buf, PANEL_W, PANEL_H, 14);
  }

  {
    int tx = PAD * 2 + TOGGLE_W;
    uint32_t bc = bt_on ? SM_ACTIVE : 0xD0383838;
    draw_rounded_rect_sm(tx, cy, TOGGLE_W, TOGGLE_H, 12, bc, buf);
    uint32_t icon_col = bt_on ? 0xFFFFFFFF : SM_DIM;
    vga_draw_rect_surface(tx + 20, cy + 14, 2, 24, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(tx + 22, cy + 16, 3, 2, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(tx + 24, cy + 18, 2, 3, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(tx + 22, cy + 22, 3, 2, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(tx + 24, cy + 26, 2, 3, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(tx + 22, cy + 30, 3, 2, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(tx + 16, cy + 20, 4, 2, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(tx + 16, cy + 28, 4, 2, icon_col, buf, PANEL_W, PANEL_H);

    font_draw_string_surface(tx + 40, cy + 9, "Bluetooth", SM_TEXT, buf, PANEL_W, PANEL_H, 14);
    font_draw_string_surface(tx + 40, cy + 27, bt_on ? "On" : "Off",
                            bt_on ? 0xFFD0E8FF : SM_DIM, buf, PANEL_W, PANEL_H, 12);
    font_draw_string_surface(tx + TOGGLE_W - 18, cy + 18, ">",
                            bt_on ? 0xFFD0E8FF : SM_DIM, buf, PANEL_W, PANEL_H, 14);
  }

  cy += TOGGLE_H + TOGGLE_GAP;

  // Row 2: Power Mode | Night Light
  {
    uint32_t pc = power_balanced ? SM_ACTIVE : 0xD0383838;
    draw_rounded_rect_sm(PAD, cy, TOGGLE_W, TOGGLE_H, 12, pc, buf);
    uint32_t icon_col = power_balanced ? 0xFFFFFFFF : SM_DIM;
    draw_circle_sm(PAD + 22, cy + 26, 10, icon_col, buf);
    draw_circle_sm(PAD + 22, cy + 26, 7, pc, buf);
    vga_draw_rect_surface(PAD + 10, cy + 28, 24, 10, pc, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(PAD + 20, cy + 20, 4, 7, icon_col, buf, PANEL_W, PANEL_H);

    font_draw_string_surface(PAD + 40, cy + 9, "Power Mode", SM_TEXT, buf, PANEL_W, PANEL_H, 14);
    font_draw_string_surface(PAD + 40, cy + 27, "Balanced",
                            power_balanced ? 0xFFD0E8FF : SM_DIM, buf, PANEL_W, PANEL_H, 12);
    font_draw_string_surface(PAD + TOGGLE_W - 18, cy + 18, ">",
                            power_balanced ? 0xFFD0E8FF : SM_DIM, buf, PANEL_W, PANEL_H, 14);
  }

  {
    int tx = PAD * 2 + TOGGLE_W;
    uint32_t nc = nightlight_on ? SM_ACTIVE : 0xD0383838;
    draw_rounded_rect_sm(tx, cy, TOGGLE_W, TOGGLE_H, 12, nc, buf);
    draw_circle_sm(tx + 22, cy + 26, 9, nightlight_on ? 0xFFFBBF24 : SM_DIM, buf);
    draw_circle_sm(tx + 26, cy + 23, 7, nc, buf);

    font_draw_string_surface(tx + 40, cy + 9, "Night Light", SM_TEXT, buf, PANEL_W, PANEL_H, 14);
    font_draw_string_surface(tx + 40, cy + 27, nightlight_on ? "On" : "Off",
                            nightlight_on ? 0xFFD0E8FF : SM_DIM, buf, PANEL_W, PANEL_H, 12);
  }

  cy += TOGGLE_H + TOGGLE_GAP;

  // Row 3: Dark Style | Keyboard
  {
    uint32_t dc = darkstyle_on ? SM_ACTIVE : 0xD0383838;
    draw_rounded_rect_sm(PAD, cy, TOGGLE_W, TOGGLE_H, 12, dc, buf);
    draw_circle_sm(PAD + 22, cy + 26, 9, SM_TEXT, buf);
    vga_draw_rect_surface(PAD + 22, cy + 17, 10, 19, dc, buf, PANEL_W, PANEL_H);
    draw_circle_sm(PAD + 22, cy + 26, 8, dc, buf);
    draw_rounded_rect_sm_outline(PAD + 13, cy + 17, 18, 18, 9, SM_TEXT, buf);

    font_draw_string_surface(PAD + 40, cy + 9, "Dark Style", SM_TEXT, buf, PANEL_W, PANEL_H, 14);
    font_draw_string_surface(PAD + 40, cy + 27, darkstyle_on ? "On" : "Off",
                            darkstyle_on ? 0xFFD0E8FF : SM_DIM, buf, PANEL_W, PANEL_H, 12);
  }

  {
    int tx = PAD * 2 + TOGGLE_W;
    uint32_t kc = keyboard_on ? SM_ACTIVE : 0xD0383838;
    draw_rounded_rect_sm(tx, cy, TOGGLE_W, TOGGLE_H, 12, kc, buf);
    uint32_t icon_col = keyboard_on ? 0xFFFFFFFF : SM_DIM;
    vga_draw_rect_surface(tx + 11, cy + 17, 22, 16, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(tx + 13, cy + 19, 18, 12, kc, buf, PANEL_W, PANEL_H);
    for (int kr = 0; kr < 2; kr++) {
      for (int kc2 = 0; kc2 < 4; kc2++) {
        vga_draw_rect_surface(tx + 15 + kc2 * 4, cy + 21 + kr * 3, 2, 2, icon_col, buf, PANEL_W, PANEL_H);
      }
    }
    vga_draw_rect_surface(tx + 16, cy + 27, 12, 2, icon_col, buf, PANEL_W, PANEL_H);

    font_draw_string_surface(tx + 40, cy + 13, "Keyboard", SM_TEXT, buf, PANEL_W, PANEL_H, 14);
    font_draw_string_surface(tx + TOGGLE_W - 18, cy + 18, ">",
                            keyboard_on ? 0xFFD0E8FF : SM_DIM, buf, PANEL_W, PANEL_H, 14);
  }

  cy += TOGGLE_H + TOGGLE_GAP;

  // Row 4: Airplane Mode
  {
    uint32_t ac = airplane_on ? SM_ACTIVE : 0xD0383838;
    draw_rounded_rect_sm(PAD, cy, TOGGLE_W, TOGGLE_H, 12, ac, buf);
    uint32_t icon_col = airplane_on ? 0xFFFFFFFF : SM_DIM;
    vga_draw_rect_surface(PAD + 21, cy + 14, 3, 24, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(PAD + 22, cy + 12, 1, 2, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(PAD + 11, cy + 22, 23, 3, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(PAD + 12, cy + 25, 3, 2, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(PAD + 30, cy + 25, 3, 2, icon_col, buf, PANEL_W, PANEL_H);
    vga_draw_rect_surface(PAD + 16, cy + 34, 13, 2, icon_col, buf, PANEL_W, PANEL_H);

    font_draw_string_surface(PAD + 40, cy + 18, "Airplane Mode", SM_TEXT, buf, PANEL_W, PANEL_H, 14);
  }
}

// ====== FULL COMPOSITE ======
static void sysmenu_render_all(void) {
  if (!sysmenu_glass || !sysmenu_composed) return;

  // 1. Base blurred glass background
  memcpy(sysmenu_composed, sysmenu_glass, PANEL_W * PANEL_H * 4);

  // 2. Draw 1px subtle frosted border outline (Lockscreen style)
  draw_rounded_rect_sm_outline(0, 0, PANEL_W, PANEL_H, CORNER_R, 0x40FFFFFF, sysmenu_composed);

  // 3. Render all controls, sliders, toggles, text, and icons directly onto composed buffer
  sysmenu_render_controls(sysmenu_composed);

  // 4. Clean transparent outer corners
  mask_corners_sm(sysmenu_composed, PANEL_W, PANEL_H, CORNER_R);

  surface_dirty = 0;
}

// ====== REBUILD GLASS (ON OPEN ONLY) ======
static void sysmenu_rebuild_glass(uint32_t *screen_buf) {
  if (!sysmenu_glass || !screen_buf)
    return;

  // Always sample background at the resting position y=28
  for (int y = 0; y < PANEL_H; y++) {
    int sy = 28 + y;
    if (sy < 0 || sy >= screen_height) {
      memset(&sysmenu_glass[y * PANEL_W], 0, PANEL_W * 4);
      continue;
    }
    if (panel_x >= 0 && panel_x + PANEL_W <= screen_width) {
      memcpy(&sysmenu_glass[y * PANEL_W], &screen_buf[sy * screen_width + panel_x], PANEL_W * 4);
    } else {
      for (int x = 0; x < PANEL_W; x++) {
        int sx = panel_x + x;
        if (sx >= 0 && sx < screen_width) {
          sysmenu_glass[y * PANEL_W + x] = screen_buf[sy * screen_width + sx];
        } else {
          sysmenu_glass[y * PANEL_W + x] = 0xFF2D2D2D;
        }
      }
    }
  }

  extern void compositor_picom_liquid_glass(
      uint32_t *target_buffer, int screen_w, int screen_h, int bx, int by,
      int bw, int bh, int passes, uint32_t tint_color, int r_corner);

  // 2 passes Dual Kawase blur with frosted glass tint matching lock screen
  compositor_picom_liquid_glass(sysmenu_glass, PANEL_W, PANEL_H, 0, 0,
                                PANEL_W, PANEL_H, 2, 0x44000000, 0);

  mask_corners_sm(sysmenu_glass, PANEL_W, PANEL_H, CORNER_R);
  glass_cache_valid = 1;
  sysmenu_last_bg_hash = sysmenu_calc_bg_hash();

  sysmenu_render_all();
}

static uint32_t sysmenu_calc_bg_hash(void) {
  extern window_t windows[];
  extern int window_count;
  extern int window_z_order[];
  extern int g_baked_wallpaper_valid;
  extern int workspace_get_current(void);

  uint32_t hash = 2166136261u;
  int cur_ws = workspace_get_current();

  hash = (hash ^ (uint32_t)cur_ws) * 16777619u;
  hash = (hash ^ (uint32_t)g_baked_wallpaper_valid) * 16777619u;
  hash = (hash ^ (uint32_t)window_count) * 16777619u;

  rect_t panel_r = {panel_x, 28, PANEL_W, PANEL_H};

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
    if (rect_intersect(panel_r, win_r, &inter)) {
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

void sysmenu_invalidate_glass_if_intersect(int x, int y, int w, int h) {
  if (sysmenu_internal_invalidation) return;
  if (!sysmenu_active && !sysmenu_closing) return;

  rect_t r = {x, y, w, h};
  rect_t panel_r = {panel_x, 28, PANEL_W, PANEL_H};
  rect_t inter;
  if (rect_intersect(r, panel_r, &inter)) {
    sysmenu_invalidate_glass();
  }
}

void sysmenu_invalidate_glass(void) {
  if (!sysmenu_is_active())
    return;
  glass_cache_valid = 0;
  surface_dirty = 1;
  int cy = (int)anim_y.current_val;
  int min_y = (cy < 28) ? cy : 28;
  int max_y = (cy > 28) ? cy : 28;

  sysmenu_internal_invalidation = 1;
  compositor_invalidate_rect(panel_x - 2, min_y - 2, PANEL_W + 4, (max_y - min_y) + PANEL_H + 4);
  sysmenu_internal_invalidation = 0;

  extern int ui_dirty;
  ui_dirty = 1;
}

// ====== DRAW TO FRAMEBUFFER ======
void sysmenu_draw(uint32_t *buffer, rect_t clip) {
  if (!sysmenu_is_active())
    return;

  int cur_alpha = (int)anim_alpha.current_val;
  if (cur_alpha <= 0 && sysmenu_closing)
    return;
  if (cur_alpha < 0) cur_alpha = 0;
  if (cur_alpha > 255) cur_alpha = 255;

  int cy = (int)anim_y.current_val;
  rect_t sys_r = {panel_x, cy, PANEL_W, PANEL_H};
  rect_t overlap;
  if (!rect_intersect(clip, sys_r, &overlap))
    return;

  if (glass_cache_valid) {
    uint32_t cur_hash = sysmenu_calc_bg_hash();
    if (cur_hash != sysmenu_last_bg_hash) {
      glass_cache_valid = 0;
      surface_dirty = 1;
    }
  }

  if (sysmenu_glass && !glass_cache_valid) {
    int full_covered = (clip.x <= panel_x && clip.y <= 28 &&
                        clip.x + clip.w >= panel_x + PANEL_W &&
                        clip.y + clip.h >= 28 + PANEL_H);
    if (full_covered) {
      sysmenu_rebuild_glass(buffer);
    } else {
      sysmenu_internal_invalidation = 1;
      compositor_invalidate_rect(panel_x - 2, 28 - 2, PANEL_W + 4, PANEL_H + 4);
      sysmenu_internal_invalidation = 0;
      extern int ui_dirty;
      ui_dirty = 1;
    }
  }

  if (surface_dirty) {
    sysmenu_render_all();
  }

  if (!sysmenu_composed) {
    draw_rounded_rect_sm(panel_x, cy, PANEL_W, PANEL_H, CORNER_R, 0xE0282828, buffer);
    return;
  }

  extern void gfx_blend_rect(uint32_t *dst, const uint32_t *src, uint8_t global_alpha,
                             int w, int h, int dst_pitch, int src_pitch);

  int surf_off_x = overlap.x - sys_r.x;
  int surf_off_y = overlap.y - sys_r.y;
  uint32_t *src_start = &sysmenu_composed[surf_off_y * PANEL_W + surf_off_x];
  uint32_t *dst_start = &buffer[overlap.y * screen_width + overlap.x];
  gfx_blend_rect(dst_start, src_start, (uint8_t)cur_alpha, overlap.w, overlap.h, screen_width, PANEL_W);
}

// ====== MOUSE HANDLING ======
int sysmenu_handle_mouse(int mx, int my, int buttons) {
  static int sm_last_btn = 0;
  int down_edge = (buttons & 1) && !(sm_last_btn & 1);
  sm_last_btn = buttons;

  if (!sysmenu_is_active() || sysmenu_closing)
    return 0;

  int cy = (int)anim_y.current_val;
  int in_panel = (mx >= panel_x && mx < panel_x + PANEL_W &&
                  my >= cy && my < cy + PANEL_H);

  // Handle slider dragging (even if cursor leaves panel)
  if (dragging_volume || dragging_brightness) {
    if (buttons & 1) {
      int sl_x_abs = panel_x + PAD + 32;
      int sl_w = PANEL_W - PAD * 2 - 32;
      int val = ((mx - sl_x_abs) * 100) / sl_w;
      if (val < 0) val = 0;
      if (val > 100) val = 100;
      if (dragging_volume)  volume_val = val;
      if (dragging_brightness) brightness_val = val;
      surface_dirty = 1;
      sysmenu_render_all();
      sysmenu_internal_invalidation = 1;
      compositor_invalidate_rect(panel_x, cy, PANEL_W, PANEL_H);
      sysmenu_internal_invalidation = 0;
      extern int ui_dirty;
      ui_dirty = 1;
      return 1;
    } else {
      dragging_volume = 0;
      dragging_brightness = 0;
      return 1;
    }
  }

  if (!in_panel) {
    if (down_edge) {
      sysmenu_toggle(); // Close on click outside
      return 1;
    }
    return 0;
  }

  if (!down_edge) {
    return 1; // Absorb mouse inside panel without click
  }

  // Local coordinates
  int lx = mx - panel_x;
  int ly = my - cy;

  // === Check sliders ===
  int vol_y = PAD + BTN_SIZE + 18;
  int brt_y = vol_y + SLIDER_H + 8;
  int sl_x = PAD + 32;
  int sl_w = PANEL_W - PAD * 2 - 32;

  // Volume slider
  if (ly >= vol_y && ly < vol_y + SLIDER_H && lx >= sl_x && lx < sl_x + sl_w) {
    dragging_volume = 1;
    volume_val = ((lx - sl_x) * 100) / sl_w;
    if (volume_val < 0) volume_val = 0;
    if (volume_val > 100) volume_val = 100;
    surface_dirty = 1;
    sysmenu_render_all();
    sysmenu_internal_invalidation = 1;
    compositor_invalidate_rect(panel_x, cy, PANEL_W, PANEL_H);
    sysmenu_internal_invalidation = 0;
    extern int ui_dirty;
    ui_dirty = 1;
    return 1;
  }

  // Brightness slider
  if (ly >= brt_y && ly < brt_y + SLIDER_H && lx >= sl_x && lx < sl_x + sl_w) {
    dragging_brightness = 1;
    brightness_val = ((lx - sl_x) * 100) / sl_w;
    if (brightness_val < 0) brightness_val = 0;
    if (brightness_val > 100) brightness_val = 100;
    surface_dirty = 1;
    sysmenu_render_all();
    sysmenu_internal_invalidation = 1;
    compositor_invalidate_rect(panel_x, cy, PANEL_W, PANEL_H);
    sysmenu_internal_invalidation = 0;
    extern int ui_dirty;
    ui_dirty = 1;
    return 1;
  }

  // === Check toggle grid ===
  int toggle_y_start = brt_y + SLIDER_H + 14;

  // Row 1: Wi-Fi | Bluetooth
  if (ly >= toggle_y_start && ly < toggle_y_start + TOGGLE_H) {
    if (lx >= PAD && lx < PAD + TOGGLE_W) {
      wifi_on = !wifi_on;
    } else if (lx >= PAD * 2 + TOGGLE_W && lx < PAD * 2 + TOGGLE_W * 2) {
      bt_on = !bt_on;
    }
    surface_dirty = 1;
    sysmenu_render_all();
    sysmenu_internal_invalidation = 1;
    compositor_invalidate_rect(panel_x, cy, PANEL_W, PANEL_H);
    sysmenu_internal_invalidation = 0;
    extern int ui_dirty;
    ui_dirty = 1;
    return 1;
  }

  toggle_y_start += TOGGLE_H + TOGGLE_GAP;

  // Row 2: Power Mode | Night Light
  if (ly >= toggle_y_start && ly < toggle_y_start + TOGGLE_H) {
    if (lx >= PAD && lx < PAD + TOGGLE_W) {
      power_balanced = !power_balanced;
    } else if (lx >= PAD * 2 + TOGGLE_W && lx < PAD * 2 + TOGGLE_W * 2) {
      nightlight_on = !nightlight_on;
    }
    surface_dirty = 1;
    sysmenu_render_all();
    sysmenu_internal_invalidation = 1;
    compositor_invalidate_rect(panel_x, cy, PANEL_W, PANEL_H);
    sysmenu_internal_invalidation = 0;
    extern int ui_dirty;
    ui_dirty = 1;
    return 1;
  }

  toggle_y_start += TOGGLE_H + TOGGLE_GAP;

  // Row 3: Dark Style | Keyboard
  if (ly >= toggle_y_start && ly < toggle_y_start + TOGGLE_H) {
    if (lx >= PAD && lx < PAD + TOGGLE_W) {
      darkstyle_on = !darkstyle_on;
    } else if (lx >= PAD * 2 + TOGGLE_W && lx < PAD * 2 + TOGGLE_W * 2) {
      keyboard_on = !keyboard_on;
    }
    surface_dirty = 1;
    sysmenu_render_all();
    sysmenu_internal_invalidation = 1;
    compositor_invalidate_rect(panel_x, cy, PANEL_W, PANEL_H);
    sysmenu_internal_invalidation = 0;
    extern int ui_dirty;
    ui_dirty = 1;
    return 1;
  }

  toggle_y_start += TOGGLE_H + TOGGLE_GAP;

  // Row 4: Airplane Mode
  if (ly >= toggle_y_start && ly < toggle_y_start + TOGGLE_H) {
    if (lx >= PAD && lx < PAD + TOGGLE_W) {
      airplane_on = !airplane_on;
    }
    surface_dirty = 1;
    sysmenu_render_all();
    sysmenu_internal_invalidation = 1;
    compositor_invalidate_rect(panel_x, cy, PANEL_W, PANEL_H);
    sysmenu_internal_invalidation = 0;
    extern int ui_dirty;
    ui_dirty = 1;
    return 1;
  }

  // === Check top action buttons ===
  int top_btn_x = PANEL_W - PAD - (BTN_SIZE * 4 + BTN_GAP * 3);
  if (ly >= PAD && ly < PAD + BTN_SIZE) {
    // Screenshot button (1st from left)
    if (lx >= top_btn_x && lx < top_btn_x + BTN_SIZE) {
      extern void capture_screenshot(void);
      sysmenu_toggle();
      capture_screenshot();
      return 1;
    }
    // Settings button (2nd from left)
    if (lx >= top_btn_x + BTN_SIZE + BTN_GAP &&
        lx < top_btn_x + BTN_SIZE * 2 + BTN_GAP) {
      extern void settings_init(void);
      sysmenu_toggle();
      settings_init();
      return 1;
    }
    // Lock button (3rd from left)
    if (lx >= top_btn_x + (BTN_SIZE + BTN_GAP) * 2 &&
        lx < top_btn_x + BTN_SIZE * 3 + BTN_GAP * 2) {
      extern void lockscreen_show(void);
      sysmenu_toggle();
      lockscreen_show();
      return 1;
    }
    // Power button (4th from left)
    if (lx >= top_btn_x + (BTN_SIZE + BTN_GAP) * 3 &&
        lx < top_btn_x + BTN_SIZE * 4 + BTN_GAP * 3) {
      sysmenu_toggle();
      return 1;
    }
  }

  return 1; // Absorb all clicks within panel
}
