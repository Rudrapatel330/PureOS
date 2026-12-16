#include "../../kernel/wm/ui_layout.h"
#include "../../kernel/mm/heap.h"
#include "../../kernel/string.h"
#include "../../kernel/wm/theme.h"
#include "../../kernel/wm/window.h"
#include "../../kernel/wm/gfx_2d.h"

extern uint32_t *backbuffer;
extern int screen_width, screen_height;
extern const uint8_t font8x8_basic[256][8];
extern void print_serial(const char *s);

typedef struct {
  window_t *win;
  char display[32];
  char history[64];
  int accumulator;
  char op;
  int new_entry;
  int font_scale;
  int is_error;
  int prev_buttons;
  animation_t btn_anim[19];
  animation_t bg_flash_anims[19];
  animation_t error_shake_anim;
} calc_app_t;

static inline calc_app_t *get_calc(void *w) {
  return (calc_app_t *)((window_t *)w)->user_data;
}

#define MAX_DIGITS 9

static void calc_process_input(calc_app_t *calc, char c) {
  if (calc->is_error && c != 0) {
    calc->is_error = 0;
    strcpy(calc->display, "0");
    calc->history[0] = 0;
    calc->new_entry = 1;
  }

  if (c >= '0' && c <= '9') {
    int len = strlen(calc->display);
    if (calc->new_entry) {
      calc->display[0] = c;
      calc->display[1] = 0;
      calc->new_entry = 0;
    } else {
      if (len < MAX_DIGITS) {
        calc->display[len] = c;
        calc->display[len + 1] = 0;
      }
    }
  } else if (c == '.') {
    if (calc->new_entry) {
      strcpy(calc->display, "0.");
      calc->new_entry = 0;
    } else {
      int has_dot = 0;
      for (int i = 0; calc->display[i]; i++) {
        if (calc->display[i] == '.') has_dot = 1;
      }
      if (!has_dot) {
        int len = strlen(calc->display);
        if (len < MAX_DIGITS - 1) {
          calc->display[len] = '.';
          calc->display[len + 1] = 0;
        }
      }
    }
  } else if (c == '\b') { // Backspace
    if (calc->op != 0 && calc->new_entry) {
      calc->op = 0;
      calc->history[0] = 0;
    } else {
      int len = strlen(calc->display);
      if (len > 1) {
        calc->display[len - 1] = 0;
      } else if (len == 1) {
        strcpy(calc->display, "0");
        calc->new_entry = 1;
      }
    }
  } else if (c == '+' || c == '-' || c == '*' || c == '/') {
    if (calc->op != 0 && !calc->new_entry) {
      calc_process_input(calc, '=');
    }
    calc->accumulator = atoi(calc->display);
    calc->op = c;
    calc->new_entry = 1;

    char acc_str[32];
    k_itoa(calc->accumulator, acc_str);
    strcpy(calc->history, acc_str);
    if (c == '*') strcat(calc->history, " * ");
    else if (c == '/') strcat(calc->history, " / ");
    else if (c == '+') strcat(calc->history, " + ");
    else if (c == '-') strcat(calc->history, " - ");
  } else if (c == '=' || c == '\n' || c == '\r') {
    if (calc->op != 0) {
      char acc_str[32];
      k_itoa(calc->accumulator, acc_str);
      strcpy(calc->history, acc_str);
      if (calc->op == '*') strcat(calc->history, " * ");
      else if (calc->op == '/') strcat(calc->history, " / ");
      else if (calc->op == '+') strcat(calc->history, " + ");
      else if (calc->op == '-') strcat(calc->history, " - ");
      strcat(calc->history, calc->display);
    }
    int val = atoi(calc->display);
    int result = val;
    if (calc->op == '+')
      result = calc->accumulator + val;
    if (calc->op == '-')
      result = calc->accumulator - val;
    if (calc->op == '*')
      result = calc->accumulator * val;
    if (calc->op == '/') {
      if (val != 0) {
        result = calc->accumulator / val;
      } else {
        calc->is_error = 1;
        anim_start_spring(&calc->error_shake_anim, 20.0f, 0.0f, 150.0f, 8.0f);
        strcpy(calc->display, "Error");
        strcpy(calc->history, "Cannot divide by 0");
        calc->new_entry = 1;
        calc->op = 0;
        return;
      }
    }

    k_itoa(result, calc->display);
    calc->new_entry = 1;
    calc->op = 0;
  } else if (c == 'C' || c == 'A') { // Clear
    strcpy(calc->display, "0");
    calc->history[0] = 0;
    calc->accumulator = 0;
    calc->op = 0;
    calc->new_entry = 1;
  } else if (c == 'n') { // Negation +/-
    int val = atoi(calc->display);
    k_itoa(-val, calc->display);
  } else if (c == '%') { // Percentage
    int val = atoi(calc->display);
    k_itoa(val / 100, calc->display);
  }
}

static inline uint32_t calc_blend_press(uint32_t col, float flash, int is_gold) {
  if (flash <= 0.0f) return col;
  if (flash > 1.0f) flash = 1.0f;
  uint32_t r = (col >> 16) & 0xFF;
  uint32_t g = (col >> 8) & 0xFF;
  uint32_t b = col & 0xFF;
  if (is_gold) {
    // Subtle matte press: gentle warm depression, zero shiny white flash
    r = (uint32_t)(r * (1.0f - flash * 0.12f));
    g = (uint32_t)(g * (1.0f - flash * 0.12f));
    b = (uint32_t)(b * (1.0f - flash * 0.12f));
  } else {
    // Subtle matte dark tile press: soft lift, no glare
    r = r + (uint32_t)((255 - r) * flash * 0.15f);
    g = g + (uint32_t)((255 - g) * flash * 0.15f);
    b = b + (uint32_t)((255 - b) * flash * 0.15f);
  }
  return 0xFF000000 | (r << 16) | (g << 8) | b;
}

static void calc_draw_bold_char(window_t *win, int x, int y, char c, uint32_t color, int scale) {
  uint8_t uc = (uint8_t)c;
  for (int py = 0; py < 8; py++) {
    uint8_t row = font8x8_basic[uc][py];
    for (int px = 0; px < 8; px++) {
      if (row & (1 << (7 - px))) {
        winmgr_fill_rect(win, x + px * scale, y + py * scale, scale, scale, color);
        winmgr_fill_rect(win, x + px * scale + 1, y + py * scale, scale, scale, color);
      }
    }
  }
}

static void calc_draw_expr(window_t *win, int x, int y, const char *str, uint32_t color) {
  if (!win || !str) return;
  int cur_x = x;
  int scale = 2;
  while (*str) {
    char ch = *str++;
    if (ch == ' ') {
      cur_x += 6;
    } else if (ch == '*') {
      int cx = cur_x + 6, cy = y + 8;
      gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 4, cy - 4, cx + 4, cy + 4, color);
      gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 4, cy + 4, cx + 4, cy - 4, color);
      cur_x += 14;
    } else if (ch == '/') {
      int cx = cur_x + 6, cy = y + 8;
      winmgr_fill_rect(win, cx - 5, cy, 10, 1, color);
      winmgr_fill_rect(win, cx - 1, cy - 4, 2, 2, color);
      winmgr_fill_rect(win, cx - 1, cy + 3, 2, 2, color);
      cur_x += 14;
    } else {
      for (int py = 0; py < 8; py++) {
        uint8_t row = font8x8_basic[(unsigned char)ch][py];
        for (int px = 0; px < 8; px++) {
          if (row & (1 << (7 - px))) {
            winmgr_fill_rect(win, cur_x + px * scale, y + py * scale, scale, scale, color);
          }
        }
      }
      cur_x += 8 * scale + 1;
    }
  }
}

static int calc_measure_expr(const char *str) {
  if (!str) return 0;
  int w = 0;
  while (*str) {
    char ch = *str++;
    if (ch == ' ') w += 6;
    else if (ch == '*' || ch == '/') w += 14;
    else w += 17;
  }
  return w;
}

static void calc_draw_btn_glyph(window_t *win, int cx, int cy, int idx, uint32_t color) {
  if (idx == 0) { // C
    calc_draw_bold_char(win, cx - 8, cy - 8, 'C', color, 2);
  } else if (idx == 1) { // %
    calc_draw_bold_char(win, cx - 8, cy - 8, '%', color, 2);
  } else if (idx == 2) { // ⌫ Backspace tag icon
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 11, cy, cx - 4, cy - 8, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 10, cy, cx - 3, cy - 8, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 11, cy, cx - 4, cy + 8, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 10, cy, cx - 3, cy + 8, color);

    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 4, cy - 8, cx + 11, cy - 8, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 4, cy - 7, cx + 11, cy - 7, color);

    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 4, cy + 8, cx + 11, cy + 8, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 4, cy + 7, cx + 11, cy + 7, color);

    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx + 11, cy - 8, cx + 11, cy + 8, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx + 10, cy - 8, cx + 10, cy + 8, color);

    // Inner 'X'
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 1, cy - 4, cx + 6, cy + 3, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx + 0, cy - 4, cx + 7, cy + 3, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 1, cy + 3, cx + 6, cy - 4, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx + 0, cy + 3, cx + 7, cy - 4, color);
  } else if (idx == 3) { // ÷
    winmgr_fill_rect(win, cx - 8, cy - 1, 16, 2, color);
    winmgr_fill_rect(win, cx - 2, cy - 7, 4, 3, color);
    winmgr_fill_rect(win, cx - 2, cy + 5, 4, 3, color);
  } else if (idx == 7) { // ×
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 6, cy - 6, cx + 6, cy + 6, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 5, cy - 6, cx + 7, cy + 6, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 6, cy + 6, cx + 6, cy - 6, color);
    gfx_draw_line(win->surface, win->surface_w, win->surface_h, win->surface_w, cx - 5, cy + 6, cx + 7, cy - 6, color);
  } else if (idx == 11) { // -
    winmgr_fill_rect(win, cx - 8, cy - 1, 16, 2, color);
  } else if (idx == 15) { // +
    winmgr_fill_rect(win, cx - 8, cy - 1, 16, 2, color);
    winmgr_fill_rect(win, cx - 1, cy - 8, 2, 16, color);
  } else if (idx == 17) { // .
    winmgr_fill_rect(win, cx - 2, cy + 5, 4, 4, color);
  } else if (idx == 18) { // =
    winmgr_fill_rect(win, cx - 8, cy - 4, 16, 2, color);
    winmgr_fill_rect(win, cx - 8, cy + 3, 16, 2, color);
  } else {
    // Numbers
    static const char num_chars[19] = {'?', '?', '?', '?', '7', '8', '9', '?', '4', '5', '6', '?', '1', '2', '3', '?', '0', '?', '?'};
    char n = num_chars[idx];
    if (n != '?') {
      calc_draw_bold_char(win, cx - 8, cy - 8, n, color, 2);
    }
  }
}

void calculator_draw(window_t *win) {
  calc_app_t *calc = get_calc(win);
  if (!win || !calc)
    return;

  // Window Background
  winmgr_fill_rect(win, 0, 32, win->width, win->height - 32, 0xFF1C1C1E);

  // Proportional Display Area Height (compact like Windows Calculator)
  int display_h = (win->height <= 420) ? 80 : 120;
  int start_y = 32 + display_h;

  // Display background
  winmgr_fill_rect(win, 0, 32, win->width, display_h, 0xFF18181A);

  // 1. History Expression (Top Right)
  if (calc->history[0] != 0) {
    int expr_w = calc_measure_expr(calc->history);
    int expr_x = win->width - expr_w - 20;
    if (expr_x < 12) expr_x = 12;
    int expr_y = 32 + (display_h <= 90 ? 12 : 35);
    calc_draw_expr(win, expr_x, expr_y, calc->history, 0xFF8E8E93);
  }

  // 2. Main Number Result (Below expression, Right-aligned)
  int len = strlen(calc->display);
  int scale = (display_h <= 90) ? 3 : 4;
  if (len > 7 && scale > 3) scale = 3;
  if (len > 9) scale = 2;
  int char_w = 8 * scale;
  int main_w = len * char_w;
  int txt_x = win->width - main_w - 20;
  if (txt_x < 12) txt_x = 12;
  int txt_y = 32 + (display_h <= 90 ? 38 : 75);
  if (scale == 2) txt_y += (display_h <= 90 ? 6 : 8);

  anim_tick(&calc->error_shake_anim, 0.016f);
  if (calc->error_shake_anim.active) {
    win->needs_redraw = 1;
    WIN_DIRTY(win);
  }
  txt_x += (int)calc->error_shake_anim.current_val;

  uint32_t text_color = calc->is_error ? 0xFFFF453A : 0xFFFFFFFF;
  for (int i = 0; i < len; i++) {
    uint8_t ch = (uint8_t)calc->display[i];
    for (int py = 0; py < 8; py++) {
      uint8_t row = font8x8_basic[ch][py];
      for (int px = 0; px < 8; px++) {
        if (row & (1 << (7 - px))) {
          winmgr_fill_rect(win, txt_x + i * char_w + px * scale,
                           txt_y + py * scale, scale, scale, text_color);
        }
      }
    }
  }

  // 3. Button Grid (5 rows x 4 cols)
  int bh = (win->height - start_y) / 5;
  int bw = win->width / 4;
  if (bh < 15) bh = 15;
  if (bw < 15) bw = 15;

  // Button Grid background (fills hair-thin 1px grid seams between tiles)
  winmgr_fill_rect(win, 0, start_y, win->width, win->height - start_y, 0xFF141416);

  for (int r = 0; r < 5; r++) {
    int c = 0;
    while (c < 4) {
      int bx = c * bw;
      int by = start_y + r * bh;
      int cur_bw = (r == 4 && c == 0) ? (bw * 2) : bw;
      if (c == 3) cur_bw = win->width - bx;
      int cur_bh = (r == 4) ? (win->height - by) : bh;

      int idx = 0;
      if (r < 4) idx = r * 4 + c;
      else {
        if (c == 0) idx = 16;
        else if (c == 2) idx = 17;
        else if (c == 3) idx = 18;
      }

      anim_tick(&calc->btn_anim[idx], 0.016f);
      if (calc->btn_anim[idx].active) {
        win->needs_redraw = 1;
        WIN_DIRTY(win);
      }
      anim_tick(&calc->bg_flash_anims[idx], 0.016f);
      if (calc->bg_flash_anims[idx].active) {
        win->needs_redraw = 1;
        WIN_DIRTY(win);
      }

      float flash_val = calc->bg_flash_anims[idx].current_val;

      // Top row (r == 0) and rightmost column (c == 3) are Nokia XL golden yellow gradient!
      int is_gold = (r == 0) || (c == 3);

      uint32_t top_col, bot_col;
      if (is_gold) {
        // Nokia XL signature matte golden yellow: soft, warm, velvety, NOT shiny
        top_col = 0xFFECA60C;
        bot_col = 0xFFD69202;
      } else {
        // Matte dark charcoal tiles
        top_col = 0xFF242427;
        bot_col = 0xFF1E1E21;
      }

      if (flash_val > 0.0f) {
        top_col = calc_blend_press(top_col, flash_val, is_gold);
        bot_col = calc_blend_press(bot_col, flash_val, is_gold);
      }

      // Tile rectangle leaving a crisp 1px hairline border
      int tile_x = bx + (c > 0 ? 1 : 0);
      int tile_y = by + 1;
      int tile_w = cur_bw - (c > 0 ? 1 : 0);
      int tile_h = cur_bh - 1;

      // Draw matte gradient tile
      winmgr_fill_rect_gradient_v(win, tile_x, tile_y, tile_w, tile_h, top_col, bot_col);

      // Glyph center
      int cx = (r == 4 && c == 0) ? (bx + bw / 2) : (bx + cur_bw / 2);
      int cy = by + cur_bh / 2;

      calc_draw_btn_glyph(win, cx, cy, idx, 0xFFFFFFFF);

      if (r == 4 && c == 0) c += 2;
      else c += 1;
    }
  }
}

void calculator_click(window_t *win, int mx, int my, int buttons) {
  calc_app_t *calc = get_calc(win);
  if (!calc)
    return;

  int is_click = (buttons & 1) && !(calc->prev_buttons & 1);
  calc->prev_buttons = buttons;

  if (!is_click)
    return;

  int display_h = (win->height <= 420) ? 80 : 120;
  int start_y = 32 + display_h;

  if (my < start_y)
    return;

  int bh = (win->height - start_y) / 5;
  int bw = win->width / 4;
  if (bh <= 0 || bw <= 0) return;

  int r = (my - start_y) / bh;
  int c = mx / bw;

  if (r < 0 || r >= 5 || c < 0 || c >= 4) return;

  int idx = 0;
  char cmd = 0;
  if (r == 0) {
    if (c == 0) { cmd = 'C'; idx = 0; }
    else if (c == 1) { cmd = '%'; idx = 1; }
    else if (c == 2) { cmd = '\b'; idx = 2; }
    else if (c == 3) { cmd = '/'; idx = 3; }
  } else if (r == 1) {
    if (c == 0) { cmd = '7'; idx = 4; }
    else if (c == 1) { cmd = '8'; idx = 5; }
    else if (c == 2) { cmd = '9'; idx = 6; }
    else if (c == 3) { cmd = '*'; idx = 7; }
  } else if (r == 2) {
    if (c == 0) { cmd = '4'; idx = 8; }
    else if (c == 1) { cmd = '5'; idx = 9; }
    else if (c == 2) { cmd = '6'; idx = 10; }
    else if (c == 3) { cmd = '-'; idx = 11; }
  } else if (r == 3) {
    if (c == 0) { cmd = '1'; idx = 12; }
    else if (c == 1) { cmd = '2'; idx = 13; }
    else if (c == 2) { cmd = '3'; idx = 14; }
    else if (c == 3) { cmd = '+'; idx = 15; }
  } else if (r == 4) {
    if (c <= 1) { cmd = '0'; idx = 16; }
    else if (c == 2) { cmd = '.'; idx = 17; }
    else if (c == 3) { cmd = '='; idx = 18; }
  }

  anim_start_spring(&calc->btn_anim[idx], 0.95f, 1.0f, SPRING_BOUNCY_K, SPRING_BOUNCY_D);
  anim_start_spring(&calc->bg_flash_anims[idx], 1.0f, 0.0f, 150.0f, 15.0f);

  if (cmd != 0) {
    calc_process_input(calc, cmd);
    win->needs_redraw = 1;
    WIN_DIRTY(win);
  }
}

void calculator_on_key(window_t *win, int key, char ascii) {
  calc_app_t *calc = get_calc(win);
  if (!calc || ascii == 0)
    return;
  (void)key;
  if (ascii == 'x' || ascii == 'X') ascii = '*';
  if (ascii == '\r') ascii = '=';
  if (ascii == 'c' || ascii == 'c') ascii = 'C';
  calc_process_input(calc, ascii);
  win->needs_redraw = 1;
  WIN_DIRTY(win);
}

void calculator_on_scroll(void *w, int direction) {
  window_t *win = (window_t *)w;
  calc_app_t *calc = get_calc(win);
  if (!calc) return;

  if (direction > 0) {
    if (calc->font_scale < 5)
      calc->font_scale++;
  } else {
    if (calc->font_scale > 1)
      calc->font_scale--;
  }
  win->needs_redraw = 1;
}

static void calculator_on_close(void *w) {
  window_t *win = (window_t *)w;
  calc_app_t *calc = get_calc(win);
  if (calc) {
    kfree(calc);
    win->user_data = 0;
  }
}

void calculator_init() {
  window_t *win = winmgr_create_window(-1, -1, 280, 400, "Calculator");
  if (!win) return;
  win->flags |= WINDOW_FLAG_FIXED_SIZE;
  win->is_floating = 1;
  win->width = 280;
  win->height = 400;
  win->saved_w = 280;
  win->saved_h = 400;
  winmgr_set_window_size_limits(win, 280, 400, 280, 400);

  calc_app_t *calc = (calc_app_t *)kmalloc(sizeof(calc_app_t));
  if (!calc) {
    winmgr_close_window(win);
    return;
  }

  for (int i = 0; i < (int)sizeof(calc_app_t); i++) ((char *)calc)[i] = 0;
  calc->win = win;
  strcpy(calc->display, "0");
  calc->history[0] = 0;
  calc->new_entry = 1;
  calc->font_scale = 2;
  calc->is_error = 0;
  for (int i = 0; i < 19; i++) {
      anim_init_val(&calc->btn_anim[i], 1.0f);
      anim_init_val(&calc->bg_flash_anims[i], 0.0f);
  }
  anim_init_val(&calc->error_shake_anim, 0.0f);

  win->user_data = calc;
  win->draw = (void (*)(void *))calculator_draw;
  win->on_mouse = (void (*)(void *, int, int, int))calculator_click;
  win->on_key = (void (*)(void *, int, char))calculator_on_key;
  win->on_scroll = (void (*)(void *, int))calculator_on_scroll;
  win->on_close = calculator_on_close;
  win->bg_color = 0xFF1C1C1E;
  win->app_type = 1;
  win->cursor_pos = -1;
  win->needs_redraw = 1;
}
