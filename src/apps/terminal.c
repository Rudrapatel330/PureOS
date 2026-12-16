#include "../kernel/ui_layout.h"
#include "terminal.h"
#include "../fs/fs.h"
#include "../kernel/clipboard.h"
#include "../kernel/heap.h"
#include "../kernel/theme.h"
#include "../kernel/window.h"
#include "autocomplete.h"

// Helper to get length
int term_strlen(const char *str) {
  int len = 0;
  while (str[len])
    len++;
  return len;
}

// Helper to string compare
int term_strcmp(const char *s1, const char *s2) {
  while (*s1 && (*s1 == *s2)) {
    s1++;
    s2++;
  }
  return *(const unsigned char *)s1 - *(const unsigned char *)s2;
}

// Advanced Terminal State
#define MAX_LINES 200
#define LINE_LEN 128

typedef struct {
  char lines[MAX_LINES][LINE_LEN];
  int count;
  char input_buf[256];
  int input_pos;
  int scroll_offset;
  // Command History
  char history[32][256];
  int history_count;
  int history_browse;
  char saved_input[256];
  int saved_input_pos;
  int tab_count;
  char current_line[LINE_LEN];
  int current_lp;
  animation_t scroll_anim;
  animation_t pulse_scale;
  animation_t pulse_opacity;
} term_app_t;

// Track the most recently focused terminal window
static window_t *last_active_term = 0;

// Helper: get term_app_t from window
static term_app_t *get_term(void *win) {
  return (term_app_t *)((window_t *)win)->user_data;
}

void term_render_win(window_t *win) {
  if (!win)
    return;
  win->needs_redraw = 1;
  WIN_DIRTY(win);
}

void term_print_line_to(window_t *win, const char *text) {
  term_app_t *t = get_term(win);
  if (!t)
    return;

  if (t->count < MAX_LINES) {
    int idx = t->count++;
    int i = 0;
    while (text[i] && i < LINE_LEN - 1) {
      t->lines[idx][i] = text[i];
      i++;
    }
    t->lines[idx][i] = 0;
  } else {
    for (int i = 0; i < MAX_LINES - 1; i++) {
      for (int j = 0; j < LINE_LEN; j++)
        t->lines[i][j] = t->lines[i + 1][j];
    }
    int i = 0;
    while (text[i] && i < LINE_LEN - 1) {
      t->lines[MAX_LINES - 1][i] = text[i];
      i++;
    }
    t->lines[MAX_LINES - 1][i] = 0;
  }
  
  // Start slide up animation
  int fs = ui_get_font_scale();
  anim_start_spring(&t->scroll_anim, (float)(fs + 2), 0.0f, 400.0f, 30.0f);
  
  term_render_win(win);
}

#include "../shell/shell.h"
 
extern void print_serial(const char *str);
 
void terminal_handle_key_win(window_t *win, char c) {
  term_app_t *t = get_term(win);
  if (!t)
    return;

  // Tab completion
  if (c == '\t') {
    t->tab_count++;
    autocomplete(t->input_buf, &t->input_pos, t->tab_count - 1);
    term_render_win(win);
    return;
  }
  // Reset tab count on any other key
  t->tab_count = 0;

  if (c == '\n') {
    // Start pulse animation at cursor
    anim_start_spring(&t->pulse_scale, 1.0f, 1.4f, 150.0f, 15.0f);
    anim_start_spring(&t->pulse_opacity, 0.2f, 0.0f, 100.0f, 20.0f);

    t->input_buf[t->input_pos] = 0;
    term_print_line_to(win, t->input_buf);

    // Save to history (if non-empty)
    if (t->input_pos > 0) {
      int idx = t->history_count % 32;
      for (int i = 0; i < 256; i++) {
        t->history[idx][i] = t->input_buf[i];
        if (!t->input_buf[i])
          break;
      }
      t->history_count++;
    }
    t->history_browse = -1;

    shell_execute(win, t->input_buf);

    t->input_pos = 0;
    t->input_buf[0] = 0;
  } else if (c == '\b') {
    if (t->input_pos > 0) {
      t->input_pos--;
      t->input_buf[t->input_pos] = 0;
    }
  } else {
    if (t->input_pos < 200) {
      t->input_buf[t->input_pos++] = c;
      t->input_buf[t->input_pos] = 0;
    }
  }
  term_render_win(win);
}

void terminal_on_key(void *win, int key, char c) {
  int fs = ui_get_font_scale();
  term_app_t *t = get_term(win);
  if (!t)
    return;

  // Track last active terminal
  last_active_term = (window_t *)win;

  // Arrow Up = History previous
  if (key == 0x48) {
    if (t->history_count == 0)
      return;

    if (t->history_browse == -1) {
      for (int i = 0; i < 256; i++) {
        t->saved_input[i] = t->input_buf[i];
        if (!t->input_buf[i])
          break;
      }
      t->saved_input_pos = t->input_pos;
      t->history_browse = t->history_count;
    }

    if (t->history_browse > 0 && t->history_browse > t->history_count - 32) {
      t->history_browse--;
      int idx = t->history_browse % 32;
      t->input_pos = 0;
      while (t->history[idx][t->input_pos]) {
        t->input_buf[t->input_pos] = t->history[idx][t->input_pos];
        t->input_pos++;
      }
      t->input_buf[t->input_pos] = 0;
    }
    term_render_win((window_t *)win);
    return;
  }

  // Arrow Down = History next
  if (key == 0x50) {
    if (t->history_browse == -1)
      return;

    t->history_browse++;
    if (t->history_browse >= t->history_count) {
      t->history_browse = -1;
      for (int i = 0; i < 256; i++) {
        t->input_buf[i] = t->saved_input[i];
        if (!t->saved_input[i])
          break;
      }
      t->input_pos = t->saved_input_pos;
    } else {
      int idx = t->history_browse % 32;
      t->input_pos = 0;
      while (t->history[idx][t->input_pos]) {
        t->input_buf[t->input_pos] = t->history[idx][t->input_pos];
        t->input_pos++;
      }
      t->input_buf[t->input_pos] = 0;
    }
    term_render_win((window_t *)win);
    return;
  }

  // Page Up = Scroll up
  if (key == 0x49) {
    int old_offset = t->scroll_offset;
    t->scroll_offset += 5;
    int line_h = fs + 2;
    int visible_lines = ((window_t *)win)->height > (fs + 22)
                            ? (((window_t *)win)->height - (fs + 22)) / line_h
                            : 16;
    int max_scroll = t->count > visible_lines ? t->count - visible_lines : 0;
    if (t->scroll_offset > max_scroll)
      t->scroll_offset = max_scroll;
    int delta = t->scroll_offset - old_offset;
    if (delta != 0) {
      int content_y = 34;
      int content_h = ((window_t *)win)->height - 34;
      int dy = -delta * line_h;
      extern void winmgr_scroll_content(window_t *win, int rx, int ry, int rw, int rh, int dy);
      winmgr_scroll_content((window_t *)win, 0, content_y, ((window_t *)win)->width, content_h, dy);
      term_render_win((window_t *)win);
    }
    return;
  }
  // Page Down = Scroll down
  if (key == 0x51) {
    int old_offset = t->scroll_offset;
    t->scroll_offset -= 5;
    if (t->scroll_offset < 0)
      t->scroll_offset = 0;
    int delta = t->scroll_offset - old_offset;
    if (delta != 0) {
      int line_h = fs + 2;
      int content_y = 34;
      int content_h = ((window_t *)win)->height - 34;
      int dy = -delta * line_h;
      extern void winmgr_scroll_content(window_t *win, int rx, int ry, int rw, int rh, int dy);
      winmgr_scroll_content((window_t *)win, 0, content_y, ((window_t *)win)->width, content_h, dy);
      term_render_win((window_t *)win);
    }
    return;
  }
  if (c != 0) {
    t->scroll_offset = 0;
    t->history_browse = -1;
    terminal_handle_key_win((window_t *)win, c);
  }
}

void terminal_on_copy(window_t *win) {
  term_app_t *t = get_term(win);
  if (!t)
    return;
  // Copy the current input buffer content
  clipboard_copy(t->input_buf);
}

void terminal_on_paste(window_t *win, const char *text) {
  term_app_t *t = get_term(win);
  if (!t || !text)
    return;

  // Append text to input buffer
  for (int i = 0; text[i] && t->input_pos < 200; i++) {
    t->input_buf[t->input_pos++] = text[i];
  }
  t->input_buf[t->input_pos] = 0;
  term_render_win(win);
}

void terminal_on_scroll(void *win, int direction) {
  int fs = ui_get_font_scale();
  term_app_t *t = get_term(win);
  if (!t)
    return;

  int line_h = fs + 2;
  int old_offset = t->scroll_offset;

  if (direction > 0) {
    t->scroll_offset += 1;
    int visible_lines = ((window_t *)win)->height > (fs + 22)
                            ? (((window_t *)win)->height - (fs + 22)) / line_h
                            : 16;
    int max_scroll = t->count > visible_lines ? t->count - visible_lines : 0;
    if (t->scroll_offset > max_scroll)
      t->scroll_offset = max_scroll;
  } else {
    t->scroll_offset -= 1;
    if (t->scroll_offset < 0)
      t->scroll_offset = 0;
  }

  int delta = t->scroll_offset - old_offset;
  if (delta != 0) {
    int content_y = 34;
    int content_h = ((window_t *)win)->height - 34;
    int dy = -delta * line_h;
    extern void winmgr_scroll_content(window_t *win, int rx, int ry, int rw, int rh, int dy);
    winmgr_scroll_content((window_t *)win, 0, content_y, ((window_t *)win)->width, content_h, dy);
    term_render_win((window_t *)win);
  }
}

void terminal_draw(window_t *win) {
  int fs = ui_get_font_scale();
  term_app_t *t = get_term(win);
  if (!t)
    return;

  int line_h = fs + 2;
  int content_h = win->height - (fs + 22);
  int visible_lines = content_h / line_h;

  int max_scroll = t->count > visible_lines ? t->count - visible_lines : 0;
  if (t->scroll_offset > max_scroll)
    t->scroll_offset = max_scroll;
  if (t->scroll_offset < 0)
    t->scroll_offset = 0;

  int end = t->count - t->scroll_offset;
  if (end < 0)
    end = 0;
  int start = end - (visible_lines - 1);
  if (start < 0)
    start = 0;

  anim_tick(&t->scroll_anim, 0.016f);
  if (t->scroll_anim.active) {
      win->needs_redraw = 1;
      WIN_DIRTY(win);
  }

  int dirty_top = 0;
  int dirty_bot = win->height;
  int is_partial = (win->sub_dirty_active && !win->needs_redraw);
  if (is_partial) {
    dirty_top = win->sub_dirty.y;
    dirty_bot = win->sub_dirty.y + win->sub_dirty.h;
  }

  int cy = 36 + (int)t->scroll_anim.current_val;
  for (int i = start; i < end && i < MAX_LINES; i++) {
    if (!is_partial || (cy + line_h >= dirty_top && cy <= dirty_bot)) {
      winmgr_draw_text_mono(win, 6, cy, t->lines[i], 0xFFFFFFFF); // Crisp monospace text
    }
    cy += line_h;
  }

  char prompt[256] = "> ";
  int p = 2;
  for (int i = 0; t->input_buf[i] && p < 254; i++)
    prompt[p++] = t->input_buf[i];
  prompt[p] = 0;

  if (!is_partial || (cy + line_h >= dirty_top && cy <= dirty_bot)) {
    winmgr_draw_text_mono(win, 6, cy, prompt, 0xFFFFFFFF); // Clean monospace prompt
  }

  // Fading Cursor
  extern uint32_t get_timer_ticks(void);
  uint32_t ticks = get_timer_ticks();
  int cycle = ticks % 40; // Approx 2 seconds if 20 ticks/sec
  int val = (cycle < 20) ? (cycle * 255 / 20) : ((40 - cycle) * 255 / 20);
  uint32_t cursor_color = 0xFF000000 | (val << 16) | (val << 8) | val;
  int cursor_x = 6 + winmgr_measure_text_mono(prompt);
  winmgr_draw_text_mono(win, cursor_x, cy, "_", cursor_color);
  
  anim_tick(&t->pulse_scale, 0.016f);
  anim_tick(&t->pulse_opacity, 0.016f);
  if (t->pulse_scale.active || t->pulse_opacity.active) {
      win->needs_redraw = 1;
      WIN_DIRTY(win);
  }
  
  if (t->pulse_opacity.current_val > 0.01f) {
      int px = cursor_x; 
      int py = cy + 4; 
      int radius = (int)(10.0f * t->pulse_scale.current_val);
      uint32_t a = (uint32_t)(t->pulse_opacity.current_val * 255.0f);
      if (a > 255) a = 255;
      uint32_t color = (a << 24) | 0x00FFFFFF; 
      winmgr_draw_rounded_rect_ex(win, px - radius, py - radius, radius*2, radius*2, 0, 2, color, radius);
  }

  extern window_t *active_window;
  if (active_window == win && !t->scroll_anim.active && !t->pulse_scale.active && !t->pulse_opacity.active) {
    winmgr_invalidate_rect(win, cursor_x, cy, 16, line_h);
  }

  if (t->scroll_offset > 0) {
    winmgr_draw_text(win, win->width - 30, 36, "^^", 0xFF89B4FA); // Blue accent
  }
}

static void terminal_on_close(void *w) {
  window_t *win = (window_t *)w;
  if (win->user_data) {
    kfree(win->user_data);
    win->user_data = 0;
  }
  if (last_active_term == win) {
    last_active_term = 0;
  }
}

void terminal_init() {
  int fs = ui_get_font_scale();
  window_t *win = winmgr_create_window(-1, -1, 640, 440, "Terminal");
  if (!win) {
    print_serial("TERMINAL: Failed to create window (OOM)\n");
    return;
  }

  term_app_t *t = (term_app_t *)kmalloc(sizeof(term_app_t));
  if (!t) {
    print_serial("TERMINAL: Failed to allocate state (OOM)\n");
    winmgr_close_window(win);
    return;
  }

  for (int i = 0; i < (int)sizeof(term_app_t); i++)
    ((char *)t)[i] = 0;
  t->history_browse = -1;
  t->scroll_offset = 0;

  win->user_data = t;
  win->style = STYLE_TERMINAL;
  win->bg_color = 0xFF000000;
  win->app_type = 0; // Explicitly set terminal type
  win->blur_enabled = 0;
  win->on_key = terminal_on_key;
  win->on_copy = (void (*)(void *))terminal_on_copy;
  win->on_paste = (void (*)(void *, const char *))terminal_on_paste;
  win->on_scroll = (void (*)(void *, int))terminal_on_scroll;
  win->draw = (void (*)(void *))terminal_draw;
  win->on_close = terminal_on_close;
  win->cursor_pos = -1;
  winmgr_set_window_size_limits(win, 420, 260, 0, 0);

  last_active_term = win;
  t->current_lp = 0;
  t->current_line[0] = 0;
  anim_init_val(&t->scroll_anim, 0.0f);
  anim_init_val(&t->pulse_scale, 1.0f);
  anim_init_val(&t->pulse_opacity, 0.0f);
  term_print_line_to(win, "PureOS Terminal v2.0");
}

void terminal_clear() {
  int fs = ui_get_font_scale();
  // This needs to know which terminal - use last_active_term
  if (last_active_term && last_active_term->user_data) {
    term_app_t *t = (term_app_t *)last_active_term->user_data;
    t->count = 0;
    t->scroll_offset = 0;
    term_print_line_to(last_active_term, "PureOS Terminal v2.0");
  }
}

void terminal_print(window_t *win, const char *text) {
  if (!win || !win->user_data)
    return;
  term_app_t *t = (term_app_t *)win->user_data;

  for (int i = 0; text[i]; i++) {
    if (text[i] == '\n') {
      t->current_line[t->current_lp] = 0;
      term_print_line_to(win, t->current_line);
      t->current_lp = 0;
      t->current_line[0] = 0;
    } else if (text[i] >= ' ' && text[i] <= '~') {
      if (t->current_lp < LINE_LEN - 1) {
        t->current_line[t->current_lp++] = text[i];
        t->current_line[t->current_lp] = 0;
      }
    }
  }
  term_render_win(win);
}

void term_print(const char *text) {
  if (last_active_term && last_active_term->user_data) {
    terminal_print(last_active_term, text);
  }
}

void terminal_process_command(const char *c) { (void)c; }
