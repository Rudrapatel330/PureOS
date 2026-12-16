#include "../../fs/fs.h"
#include "../../gui/explorer_icons.h"
#include "../../kernel/wm/clipboard.h"
#include "../../kernel/config.h"
#include "../../kernel/mm/heap.h"
#include "../../kernel/sched/spinlock.h"
#include "../../kernel/string.h"
#include "../../kernel/sched/task.h"
#include "../../kernel/wm/theme.h"
#include "../../kernel/wm/ui_layout.h"
#include "../../kernel/wm/window.h"

extern void print_serial(const char *s);
extern window_t *winmgr_create_window(int x, int y, int w, int h,
                                      const char *title);
extern void winmgr_bring_to_front(window_t *win);
extern void winmgr_close_window(window_t *win);
extern task_t *create_task(void (*entry)(), char *name);
extern void task_set_priority(int pid, int priority);
extern task_t *get_task_by_name(const char *name);
extern int msg_receive(msg_t *msg);
extern void exit(int status);
extern int ui_dirty;
extern int ctrl_pressed;

typedef struct {
  window_t *win;
  char buffer[8192];
  char filename[128];
  int scroll_y;
  int dialog_mode; // 0=None, 1=Save As, 2=Open
  int cursor_blink;
  int running;
  int cursor_pos;
  int selected_all;
  spinlock_irq_t lock;
  int was_btn;
  FileInfo files[128];
  int file_count;
  int dialog_scroll_y;
  char current_dir[128];
  char full_path[128];

  // Modern UI States
  int menu_open;          // 0=None, 1=File menu, 2=Edit menu
  int hover_menu;         // 0..6 for menu bar items, -1 for none
  int hover_menu_item;    // 0..4 for File, 10..15 for Edit, -1 for none
  int hover_tool;         // 0..9 for toolbar icons, -1 for none
  int mx, my;             // Mouse position tracking
  int is_modified;        // 1 if document has unsaved edits
  char undo_buffer[8192]; // 1-level undo snapshot
  int undo_cursor_pos;
  int has_undo;

  // Text Selection
  int sel_start;
  int sel_end;
  int is_selecting;
} editor_app_t;

static inline editor_app_t *get_editor(void *w) {
  return (editor_app_t *)((window_t *)w)->user_data;
}

static inline void get_selection_bounds(editor_app_t *ed, int *start,
                                        int *end) {
  if (ed->selected_all) {
    *start = 0;
    *end = (int)strlen(ed->buffer);
    return;
  }
  if (ed->sel_start >= 0 && ed->sel_end >= 0 && ed->sel_start != ed->sel_end) {
    if (ed->sel_start < ed->sel_end) {
      *start = ed->sel_start;
      *end = ed->sel_end;
    } else {
      *start = ed->sel_end;
      *end = ed->sel_start;
    }
  } else {
    *start = -1;
    *end = -1;
  }
}

static inline int has_selection(editor_app_t *ed) {
  int s, e;
  get_selection_bounds(ed, &s, &e);
  return (s >= 0 && e > s);
}

static uint8_t ed_read_buf[65536];

/* ======================== GEOMETRY & LAYOUT ======================== */

#define MENUBAR_Y 32
#define MENUBAR_H 24
#define TOOLBAR_Y (MENUBAR_Y + MENUBAR_H) // 56
#define TOOLBAR_H 34
#define TABBAR_Y (TOOLBAR_Y + TOOLBAR_H) // 90
#define TABBAR_H 28
#define TEXT_Y (TABBAR_Y + TABBAR_H) // 118
#define STATUS_H 22

static int editor_pos_from_xy(editor_app_t *ed, window_t *win, int rx, int ry) {
  int target_line = ed->scroll_y + (ry - (TEXT_Y + 6)) / 16;
  if (target_line < 0)
    target_line = 0;

  int cell_w = winmgr_get_mono_cell_width();
  int cur_line = 0;
  int cur_x = 14;
  int pos = 0;
  int len = (int)strlen(ed->buffer);
  int width = win ? win->width : 600;

  while (pos < len) {
    char c = ed->buffer[pos];
    int cw = (c == '\t') ? (cell_w * 4) : cell_w;

    if (c != '\n' && cur_x + cw > width - 16) {
      cur_line++;
      cur_x = 14;
    }

    if (cur_line == target_line) {
      if (c == '\n') {
        break;
      }
      if (rx < cur_x + cw / 2) {
        break;
      }
      if (cur_x + cw > width - 16 || pos + 1 >= len || ed->buffer[pos + 1] == '\n') {
        if (rx < cur_x + cw) {
          pos++;
          break;
        }
      }
    } else if (cur_line > target_line) {
      break;
    }

    if (c == '\n') {
      cur_line++;
      cur_x = 14;
    } else {
      cur_x += cw;
    }
    pos++;
  }
  return pos;
}

int editor_is_text_area(window_t *win, int mx, int my) {
  if (!win || win->id == 0 || win->app_type != 2 || !win->user_data) return 0;
  editor_app_t *ed = (editor_app_t *)win->user_data;
  if (ed->is_selecting) return 1; // Active drag selection in progress
  if (ed->dialog_mode > 0 || ed->menu_open > 0) return 0;
  int rx = mx - win->x;
  int ry = my - win->y;
  if (rx >= 0 && rx < win->width && ry >= TEXT_Y && ry < win->height - STATUS_H) {
    return 1;
  }
  return 0;
}

/* Forward declarations */
static void editor_handle_input(window_t *win, char c);
static void editor_on_mouse(void *w, int rx, int ry, int buttons);
static void editor_on_key(void *w, int key, char ascii);
static void editor_do_save(const char *path, const char *buffer);
static void editor_action_new(window_t *win, editor_app_t *ed);
static void editor_action_open(window_t *win, editor_app_t *ed);
static void editor_action_save(window_t *win, editor_app_t *ed);
static void editor_action_save_as(window_t *win, editor_app_t *ed);
static void editor_action_undo(window_t *win, editor_app_t *ed);
static void editor_action_redo(window_t *win, editor_app_t *ed);
static void editor_action_cut(window_t *win, editor_app_t *ed);
static void editor_action_copy(window_t *win, editor_app_t *ed);
static void editor_action_paste(window_t *win, editor_app_t *ed);

/* ======================== VECTOR ICON DRAWING ======================== */

static void draw_editor_icon(window_t *win, int icon_type, int ix, int iy,
                             uint32_t col) {
  switch (icon_type) {
  case 0: // New Document (paper with folded corner & center plus)
    winmgr_draw_line(win, ix + 3, iy + 1, ix + 3, iy + 14, col);
    winmgr_draw_line(win, ix + 3, iy + 14, ix + 12, iy + 14, col);
    winmgr_draw_line(win, ix + 12, iy + 5, ix + 12, iy + 14, col);
    winmgr_draw_line(win, ix + 3, iy + 1, ix + 8, iy + 1, col);
    winmgr_draw_line(win, ix + 8, iy + 1, ix + 12, iy + 5, col);
    winmgr_draw_line(win, ix + 8, iy + 1, ix + 8, iy + 5, col);
    winmgr_draw_line(win, ix + 8, iy + 5, ix + 12, iy + 5, col);
    // Center plus
    winmgr_draw_line(win, ix + 5, iy + 9, ix + 10, iy + 9, col);
    winmgr_draw_line(win, ix + 7, iy + 7, ix + 7, iy + 12, col);
    break;

  case 1: // Open Folder
    // Back folder tab
    winmgr_draw_line(win, ix + 2, iy + 3, ix + 6, iy + 3, col);
    winmgr_draw_line(win, ix + 6, iy + 3, ix + 8, iy + 5, col);
    winmgr_draw_line(win, ix + 8, iy + 5, ix + 13, iy + 5, col);
    winmgr_draw_line(win, ix + 13, iy + 5, ix + 13, iy + 12, col);
    winmgr_draw_line(win, ix + 2, iy + 3, ix + 2, iy + 12, col);
    // Front open flap
    winmgr_draw_line(win, ix + 1, iy + 13, ix + 3, iy + 7, col);
    winmgr_draw_line(win, ix + 3, iy + 7, ix + 13, iy + 7, col);
    winmgr_draw_line(win, ix + 13, iy + 7, ix + 15, iy + 13, col);
    winmgr_draw_line(win, ix + 1, iy + 13, ix + 15, iy + 13, col);
    break;

  case 2: // Save Floppy Disk
    winmgr_draw_rect(win, ix + 2, iy + 2, 12, 12, col);
    // Metal sliding shutter
    winmgr_fill_rect(win, ix + 5, iy + 2, 5, 4, col);
    winmgr_put_pixel(win, ix + 7, iy + 3, 0xFFFFFFFF);
    // Paper label area
    winmgr_draw_rect(win, ix + 4, iy + 8, 8, 5, col);
    winmgr_draw_line(win, ix + 5, iy + 10, ix + 10, iy + 10, col);
    break;

  case 3: // Undo (curved counter-clockwise arrow to left)
    // Arrow head pointing left
    winmgr_draw_line(win, ix + 2, iy + 7, ix + 6, iy + 3, col);
    winmgr_draw_line(win, ix + 2, iy + 7, ix + 6, iy + 11, col);
    winmgr_draw_line(win, ix + 3, iy + 7, ix + 6, iy + 4, col);
    winmgr_draw_line(win, ix + 3, iy + 7, ix + 6, iy + 10, col);
    // Curved shaft
    winmgr_draw_line(win, ix + 4, iy + 7, ix + 9, iy + 5, col);
    winmgr_draw_line(win, ix + 4, iy + 8, ix + 9, iy + 6, col);
    winmgr_draw_line(win, ix + 9, iy + 5, ix + 13, iy + 8, col);
    winmgr_draw_line(win, ix + 9, iy + 6, ix + 13, iy + 9, col);
    winmgr_draw_line(win, ix + 13, iy + 8, ix + 13, iy + 12, col);
    winmgr_draw_line(win, ix + 12, iy + 8, ix + 12, iy + 12, col);
    break;

  case 4: // Redo (curved clockwise arrow to right)
    // Arrow head pointing right
    winmgr_draw_line(win, ix + 13, iy + 7, ix + 9, iy + 3, col);
    winmgr_draw_line(win, ix + 13, iy + 7, ix + 9, iy + 11, col);
    winmgr_draw_line(win, ix + 12, iy + 7, ix + 9, iy + 4, col);
    winmgr_draw_line(win, ix + 12, iy + 7, ix + 9, iy + 10, col);
    // Curved shaft
    winmgr_draw_line(win, ix + 11, iy + 7, ix + 6, iy + 5, col);
    winmgr_draw_line(win, ix + 11, iy + 8, ix + 6, iy + 6, col);
    winmgr_draw_line(win, ix + 6, iy + 5, ix + 2, iy + 8, col);
    winmgr_draw_line(win, ix + 6, iy + 6, ix + 2, iy + 9, col);
    winmgr_draw_line(win, ix + 2, iy + 8, ix + 2, iy + 12, col);
    winmgr_draw_line(win, ix + 3, iy + 8, ix + 3, iy + 12, col);
    break;

  case 5: // Cut (Scissors)
    // Crossed blades
    winmgr_draw_line(win, ix + 4, iy + 3, ix + 11, iy + 11, col);
    winmgr_draw_line(win, ix + 11, iy + 3, ix + 4, iy + 11, col);
    // Finger rings
    winmgr_draw_rect(win, ix + 2, iy + 11, 4, 4, col);
    winmgr_draw_rect(win, ix + 10, iy + 11, 4, 4, col);
    break;

  case 6: // Copy (Two overlapping sheets)
    winmgr_draw_rect(win, ix + 5, iy + 1, 8, 10, col);
    winmgr_fill_rect(win, ix + 2, iy + 4, 8, 10,
                     (theme_get_mode() == THEME_DARK) ? 0xFF181A20
                                                      : 0xFFFFFFFF);
    winmgr_draw_rect(win, ix + 2, iy + 4, 8, 10, col);
    winmgr_draw_line(win, ix + 4, iy + 7, ix + 8, iy + 7, col);
    winmgr_draw_line(win, ix + 4, iy + 9, ix + 8, iy + 9, col);
    winmgr_draw_line(win, ix + 4, iy + 11, ix + 7, iy + 11, col);
    break;

  case 7: // Paste (Clipboard with paper)
    winmgr_draw_rect(win, ix + 3, iy + 3, 10, 11, col);
    winmgr_fill_rect(win, ix + 6, iy + 1, 4, 3, col); // Clip
    winmgr_fill_rect(win, ix + 5, iy + 5, 6, 8,
                     (theme_get_mode() == THEME_DARK) ? 0xFF181A20
                                                      : 0xFFFFFFFF);
    winmgr_draw_rect(win, ix + 5, iy + 5, 6, 8, col);
    winmgr_draw_line(win, ix + 6, iy + 7, ix + 9, iy + 7, col);
    winmgr_draw_line(win, ix + 6, iy + 9, ix + 9, iy + 9, col);
    break;

  case 8: // Search / Find (Magnifying glass)
    winmgr_draw_circle_aa(win, ix + 6, iy + 6, 4, col);
    winmgr_draw_line(win, ix + 9, iy + 9, ix + 13, iy + 13, col);
    winmgr_draw_line(win, ix + 10, iy + 9, ix + 14, iy + 13, col);
    break;

  case 9: // Search & Replace Tool
    winmgr_draw_line(win, ix + 3, iy + 12, ix + 12, iy + 3, col);
    winmgr_draw_line(win, ix + 4, iy + 13, ix + 13, iy + 4, col);
    winmgr_draw_rect(win, ix + 11, iy + 2, 4, 4, col);
    winmgr_fill_rect(win, ix + 2, iy + 11, 3, 3, col);
    break;
  }
}

/* ======================== MENUBAR & DROPDOWNS ======================== */

static void draw_editor_file_menu(window_t *win, editor_app_t *ed) {
  int is_dark = (theme_get_mode() == THEME_DARK);
  int drop_x = 8;
  int drop_y = MENUBAR_Y + MENUBAR_H; // 56
  int drop_w = 180;
  int drop_h = 138;

  // Drop shadow
  winmgr_fill_rect(win, drop_x + 3, drop_y + 3, drop_w, drop_h,
                   is_dark ? 0x60000000 : 0x24000000);
  winmgr_fill_rect(win, drop_x + 1, drop_y + 1, drop_w + 1, drop_h + 1,
                   is_dark ? 0x40000000 : 0x14000000);

  // Menu card background
  winmgr_fill_rounded_rect(win, drop_x, drop_y, drop_w, drop_h, 6,
                           is_dark ? 0xFF232632 : 0xFFFFFFFF);
  winmgr_draw_rounded_rect(win, drop_x, drop_y, drop_w, drop_h, 6,
                           is_dark ? 0xFF363B4C : 0xFFD0D4DA);

  const char *items[] = {"New", "Open...", "Save", "Save As...", "Close"};
  const char *shortcuts[] = {"Ctrl+N", "Ctrl+O", "Ctrl+S", "Ctrl+Shift+S",
                             "Ctrl+W"};
  int item_y_offsets[] = {4, 28, 52, 76, 108};

  for (int i = 0; i < 5; i++) {
    int iy = drop_y + item_y_offsets[i];
    int is_hover = (ed->hover_menu_item == i);

    if (is_hover) {
      winmgr_fill_rounded_rect(win, drop_x + 4, iy, drop_w - 8, 22, 4,
                               is_dark ? 0xFF2F3547 : 0xFFEAF1FB);
    }

    uint32_t text_col = is_hover ? (is_dark ? 0xFF64B5F6 : 0xFF1A73E8)
                                 : (is_dark ? 0xFFD8DCE6 : 0xFF2A2D34);
    winmgr_draw_text(win, drop_x + 16, iy + 4, items[i], text_col);
    winmgr_draw_text(win, drop_x + drop_w - 12 - winmgr_measure_text(shortcuts[i]),
                     iy + 4, shortcuts[i], is_dark ? 0xFF828A9C : 0xFF8A909D);
  }

  // Divider above Close
  winmgr_fill_rect(win, drop_x + 8, drop_y + 103, drop_w - 16, 1,
                   is_dark ? 0xFF2F3443 : 0xFFE8ECEF);
}

static void draw_editor_edit_menu(window_t *win, editor_app_t *ed) {
  int is_dark = (theme_get_mode() == THEME_DARK);
  int drop_x = 46;
  int drop_y = MENUBAR_Y + MENUBAR_H; // 56
  int drop_w = 170;
  int drop_h = 162;

  // Drop shadow
  winmgr_fill_rect(win, drop_x + 3, drop_y + 3, drop_w, drop_h,
                   is_dark ? 0x60000000 : 0x24000000);

  // Menu card background
  winmgr_fill_rounded_rect(win, drop_x, drop_y, drop_w, drop_h, 6,
                           is_dark ? 0xFF232632 : 0xFFFFFFFF);
  winmgr_draw_rounded_rect(win, drop_x, drop_y, drop_w, drop_h, 6,
                           is_dark ? 0xFF363B4C : 0xFFD0D4DA);

  const char *items[] = {"Undo", "Redo", "Cut", "Copy", "Paste", "Select All"};
  const char *shortcuts[] = {"Ctrl+Z", "Ctrl+Y", "Ctrl+X",
                             "Ctrl+C", "Ctrl+V", "Ctrl+A"};
  int item_y_offsets[] = {4, 28, 56, 80, 104, 132};

  for (int i = 0; i < 6; i++) {
    int iy = drop_y + item_y_offsets[i];
    int is_hover = (ed->hover_menu_item == (10 + i));

    if (is_hover) {
      winmgr_fill_rounded_rect(win, drop_x + 4, iy, drop_w - 8, 22, 4,
                               is_dark ? 0xFF2F3547 : 0xFFEAF1FB);
    }

    uint32_t text_col = is_hover ? (is_dark ? 0xFF64B5F6 : 0xFF1A73E8)
                                 : (is_dark ? 0xFFD8DCE6 : 0xFF2A2D34);
    winmgr_draw_text(win, drop_x + 16, iy + 4, items[i], text_col);
    winmgr_draw_text(win, drop_x + drop_w - 12 - winmgr_measure_text(shortcuts[i]),
                     iy + 4, shortcuts[i], is_dark ? 0xFF828A9C : 0xFF8A909D);
  }

  // Dividers
  winmgr_fill_rect(win, drop_x + 8, drop_y + 53, drop_w - 16, 1,
                   is_dark ? 0xFF2F3443 : 0xFFE8ECEF);
  winmgr_fill_rect(win, drop_x + 8, drop_y + 128, drop_w - 16, 1,
                   is_dark ? 0xFF2F3443 : 0xFFE8ECEF);
}

/* ======================== MAIN DRAW ======================== */

static void editor_draw(void *w) {
  window_t *win = (window_t *)w;
  editor_app_t *ed = get_editor(win);
  if (!win || !ed)
    return;

  int is_dark = (theme_get_mode() == THEME_DARK);
  win->bg_color = is_dark ? 0xFF1E2028 : 0xFFF0F1F3;

  int width = win->width;
  int height = win->height;

  /* 1. TOP MENU BAR (Flat, clean, borderless buttons without background) */
  winmgr_fill_rect(win, 0, MENUBAR_Y, width, MENUBAR_H,
                   is_dark ? 0xFF1E2028 : 0xFFF0F1F3);
  winmgr_fill_rect(win, 0, MENUBAR_Y + MENUBAR_H - 1, width, 1,
                   is_dark ? 0xFF2B2E3A : 0xFFE2E4E8);

  const char *menus[] = {"File",  "Edit",      "View", "Search",
                         "Tools", "Documents", "Help"};
  int menu_xs[] = {8, 46, 84, 126, 178, 224, 298};
  int menu_ws[] = {36, 36, 40, 50, 44, 72, 40};

  for (int m = 0; m < 7; m++) {
    int mx = menu_xs[m];
    int mw = menu_ws[m];
    int is_active =
        (m == 0 && ed->menu_open == 1) || (m == 1 && ed->menu_open == 2);
    int is_hover = (ed->hover_menu == m);

    if (is_active) {
      winmgr_fill_rounded_rect(win, mx, MENUBAR_Y + 2, mw, 20, 3,
                               is_dark ? 0xFF353A4A : 0xFFD8DCE2);
    } else if (is_hover) {
      winmgr_fill_rounded_rect(win, mx, MENUBAR_Y + 2, mw, 20, 3,
                               is_dark ? 0xFF2D3240 : 0xFFE2E6EC);
    }

    int tw = winmgr_measure_text(menus[m]);
    int tx = mx + (mw - tw) / 2;
    winmgr_draw_text(win, tx, MENUBAR_Y + 4, menus[m],
                     is_dark ? 0xFFD8DCE6 : 0xFF2A2D34);
  }

  /* 2. ICON TOOLBAR */
  winmgr_fill_rect(win, 0, TOOLBAR_Y, width, TOOLBAR_H,
                   is_dark ? 0xFF181A20 : 0xFFF6F7F9);
  winmgr_fill_rect(win, 0, TOOLBAR_Y + TOOLBAR_H - 1, width, 1,
                   is_dark ? 0xFF2B2E3A : 0xFFE2E4E8);

  int tool_xs[] = {8, 36, 64, 100, 128, 164, 192, 220, 256, 284};
  int tool_icon_types[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};

  // Draw 3 subtle vertical dividers
  uint32_t div_col = is_dark ? 0xFF2E3240 : 0xFFD5D8DC;
  winmgr_fill_rect(win, 93, TOOLBAR_Y + 7, 1, 20, div_col);
  winmgr_fill_rect(win, 157, TOOLBAR_Y + 7, 1, 20, div_col);
  winmgr_fill_rect(win, 249, TOOLBAR_Y + 7, 1, 20, div_col);

  for (int t = 0; t < 10; t++) {
    int bx = tool_xs[t];
    int by = TOOLBAR_Y + 4;
    int bsz = 26;
    int is_hover = (ed->hover_tool == t);

    if (is_hover) {
      winmgr_fill_rounded_rect(win, bx, by, bsz, bsz, 4,
                               is_dark ? 0xFF2C3140 : 0xFFE4E7EB);
      winmgr_draw_rounded_rect(win, bx, by, bsz, bsz, 4,
                               is_dark ? 0xFF3D4458 : 0xFFD0D4DA);
    }

    uint32_t icon_col = is_hover ? (is_dark ? 0xFF64B5F6 : 0xFF1A73E8)
                                 : (is_dark ? 0xFFB0B6C4 : 0xFF3C4043);
    draw_editor_icon(win, tool_icon_types[t], bx + 5, by + 5, icon_col);
  }

  /* 3. DOCUMENT TAB BAR */
  winmgr_fill_rect(win, 0, TABBAR_Y, width, TABBAR_H,
                   is_dark ? 0xFF14161B : 0xFFEAECEF);
  winmgr_fill_rect(win, 0, TABBAR_Y + TABBAR_H - 1, width, 1,
                   is_dark ? 0xFF262934 : 0xFFD2D5DC);

  // Compute tab document title
  char display_name[128];
  if (strlen(ed->full_path) > 0) {
    char *slash = strrchr(ed->full_path, '/');
    strcpy(display_name, slash ? slash + 1 : ed->full_path);
  } else if (strcmp(ed->filename, "untitled.txt") == 0 ||
             strlen(ed->filename) == 0) {
    strcpy(display_name, "Unsaved Document 1");
  } else {
    char *slash = strrchr(ed->filename, '/');
    strcpy(display_name, slash ? slash + 1 : ed->filename);
  }

  char tab_title[140];
  if (ed->is_modified || strcmp(ed->filename, "untitled.txt") == 0) {
    tab_title[0] = '*';
    strcpy(tab_title + 1, display_name);
  } else {
    strcpy(tab_title, display_name);
  }

  int tab_x = 8;
  int tab_y = TABBAR_Y + 3;
  int tab_h = TABBAR_H - 3;
  int tab_w = 32 + winmgr_measure_text(tab_title) + 24;
  if (tab_w < 160)
    tab_w = 160;
  if (tab_w > 260)
    tab_w = 260;

  // Active tab card (seamless connection to editor text area)
  uint32_t tab_bg = is_dark ? 0xFF1E212B : 0xFFFFFFFF;
  uint32_t tab_border = is_dark ? 0xFF2F3342 : 0xFFD2D5DC;
  winmgr_fill_rounded_rect(win, tab_x, tab_y, tab_w, tab_h + 2, 4, tab_bg);
  winmgr_draw_rounded_rect(win, tab_x, tab_y, tab_w, tab_h + 2, 4, tab_border);
  winmgr_fill_rect(win, tab_x + 1, tab_y + tab_h - 1, tab_w - 2, 3, tab_bg);

  // Small document icon in tab
  uint32_t tab_doc_col = is_dark ? 0xFF8A92A4 : 0xFF70757F;
  winmgr_draw_rect(win, tab_x + 8, tab_y + 6, 9, 12, tab_doc_col);
  winmgr_draw_line(win, tab_x + 10, tab_y + 9, tab_x + 14, tab_y + 9,
                   tab_doc_col);
  winmgr_draw_line(win, tab_x + 10, tab_y + 11, tab_x + 14, tab_y + 11,
                   tab_doc_col);
  winmgr_draw_line(win, tab_x + 10, tab_y + 13, tab_x + 13, tab_y + 13,
                   tab_doc_col);

  // Tab text
  winmgr_draw_text(win, tab_x + 22, tab_y + 6, tab_title,
                   is_dark ? 0xFFECEFF4 : 0xFF22252A);

  // Tab close 'x'
  int close_btn_x = tab_x + tab_w - 18;
  int close_btn_y = tab_y + 5;
  int is_close_hover =
      (ed->mx >= close_btn_x - 2 && ed->mx < close_btn_x + 14 &&
       ed->my >= close_btn_y - 2 && ed->my < close_btn_y + 14);
  if (is_close_hover) {
    winmgr_draw_circle_solid(win, close_btn_x + 6, close_btn_y + 7, 7,
                             is_dark ? 0xFF34394A : 0xFFE2E4E8);
  }
  uint32_t close_x_col = is_close_hover ? (is_dark ? 0xFFFFFFFF : 0xFF111111)
                                        : (is_dark ? 0xFF7B8394 : 0xFF777788);
  winmgr_draw_text(win, close_btn_x + 2, close_btn_y + 2, "x", close_x_col);

  /* 4. MAIN TEXT AREA */
  int text_h = height - TEXT_Y - STATUS_H;
  if (text_h < 12)
    text_h = 12;

  uint32_t text_bg = is_dark ? 0xFF1E212B : 0xFFFFFFFF;
  uint32_t text_fg = is_dark ? 0xFFE6EAF2 : 0xFF1E2228;
  // Light bluish highlight in light theme! Rich dark blue in dark theme!
  uint32_t sel_bg = is_dark ? 0xFF28558A : 0xFFB9D7FE;
  uint32_t sel_fg = is_dark ? 0xFFFFFFFF : 0xFF0D1E3A;
  uint32_t cursor_col = is_dark ? 0xFF64B5F6 : 0xFF1A73E8;

  winmgr_fill_rect(win, 0, TEXT_Y, width, text_h, text_bg);

  int cx = 14;
  int cy = TEXT_Y + 6;
  int max_y = TEXT_Y + text_h - 16;

  /* Copy buffer locally to avoid holding lock during render */
  char local_buf[8192];
  spinlock_irq_acquire(&ed->lock);
  int buf_len = (int)strlen(ed->buffer);
  if (buf_len > 8191)
    buf_len = 8191;
  for (int i = 0; i < buf_len; i++)
    local_buf[i] = ed->buffer[i];
  local_buf[buf_len] = 0;
  int local_cursor = ed->cursor_pos;
  if (local_cursor > buf_len)
    local_cursor = buf_len;

  int sel_s = -1, sel_e = -1;
  get_selection_bounds(ed, &sel_s, &sel_e);
  spinlock_irq_release(&ed->lock);

  int cell_w = winmgr_get_mono_cell_width();

  // Auto-scroll pass
  char *text1 = local_buf;
  int lx = 14;
  int logical_line = 0;
  int c_index1 = 0;
  while (1) {
    int cw = (*text1 == '\t') ? (cell_w * 4) : cell_w;
    if (*text1 && *text1 != '\n' && lx + cw > width - 16) {
      lx = 14;
      logical_line++;
    }

    if (c_index1 == local_cursor) {
      if (logical_line < ed->scroll_y) {
        ed->scroll_y = logical_line;
        WIN_DIRTY(win);
        win->needs_redraw = 1;
      } else {
        int ly = (TEXT_Y + 6) + (logical_line * 16);
        int screen_cy = ly - (ed->scroll_y * 16);
        if (screen_cy > max_y) {
          ed->scroll_y += ((screen_cy - max_y) / 16) + 1;
          WIN_DIRTY(win);
          win->needs_redraw = 1;
        }
      }
    }
    if (!*text1)
      break;
    if (*text1 == '\n') {
      lx = 14;
      logical_line++;
    } else {
      lx += cw;
    }
    text1++;
    c_index1++;
  }

  // Draw text pass
  char *text = local_buf;
  int current_line = 0;
  int c_index = 0;
  int cursor_draw_x = -1;
  int cursor_draw_y = -1;

  while (*text && cy <= max_y) {
    int cw = (*text == '\t') ? (cell_w * 4) : cell_w;
    if (*text != '\n' && cx + cw > width - 16) {
      cx = 14;
      cy += 16;
      current_line++;
    }

    if (current_line >= ed->scroll_y) {
      if (c_index == local_cursor) {
        cursor_draw_x = cx;
        cursor_draw_y = cy;
      }
      int is_char_selected =
          (sel_s >= 0 && c_index >= sel_s && c_index < sel_e);

      if (*text == '\n') {
        if (is_char_selected) {
          winmgr_fill_rect(win, cx, cy, cell_w, 14, sel_bg);
        }
        cx = 14;
        cy += 16;
        current_line++;
      } else if (*text == '\t') {
        if (is_char_selected) {
          winmgr_fill_rect(win, cx, cy, cw, 14, sel_bg);
        }
        cx += cw;
      } else {
        if (is_char_selected) {
          winmgr_fill_rect(win, cx, cy, cell_w, 14, sel_bg);
          winmgr_draw_char_mono(win, cx, cy, (unsigned char)*text, sel_fg);
        } else {
          winmgr_draw_char_mono(win, cx, cy, (unsigned char)*text, text_fg);
        }
        cx += cell_w;
      }
    } else {
      if (*text == '\n') {
        cx = 14;
        current_line++;
      } else {
        cx += cw;
      }
    }
    text++;
    c_index++;
  }

  if (c_index == local_cursor && current_line >= ed->scroll_y && cy <= max_y) {
    cursor_draw_x = cx;
    cursor_draw_y = cy;
  }

  /* Blinking cursor */
  ed->cursor_blink++;
  if ((ed->cursor_blink / 15) % 2 == 0) {
    if (cursor_draw_x >= 0 && cursor_draw_y >= 0) {
      winmgr_fill_rect(win, cursor_draw_x, cursor_draw_y, 2, 14, cursor_col);
    }
  }

  /* 5. BOTTOM STATUS BAR */
  int sy = height - STATUS_H;
  winmgr_fill_rect(win, 0, sy, width, STATUS_H,
                   is_dark ? 0xFF181A20 : 0xFFF5F6F8);
  winmgr_fill_rect(win, 0, sy, width, 1, is_dark ? 0xFF2B2E3A : 0xFFDCDFE4);

  // Left sidebar toggle icon [ | ]
  int sb_x = 10, sb_y = sy + 3, sb_w = 18, sb_h = 15;
  uint32_t sb_icon_col = is_dark ? 0xFF7D8596 : 0xFF7D828A;
  winmgr_draw_rect(win, sb_x, sb_y, sb_w, sb_h, sb_icon_col);
  winmgr_fill_rect(win, sb_x + 5, sb_y, 1, sb_h, sb_icon_col);

  // Dynamic Line & Column numbers
  int line_num = 1;
  int col_num = 1;
  for (int p = 0; p < local_cursor && p < buf_len; p++) {
    if (local_buf[p] == '\n') {
      line_num++;
      col_num = 1;
    } else {
      col_num++;
    }
  }

  char ln_col[48] = "Ln ";
  char nbuf[16];
  k_itoa(line_num, nbuf);
  strcat(ln_col, nbuf);
  strcat(ln_col, ", Col ");
  k_itoa(col_num, nbuf);
  strcat(ln_col, nbuf);

  // Right status bar items
  int stat_w = 380;
  int stat_x = width - stat_w;
  if (stat_x > 40) {
    uint32_t stat_label_col = is_dark ? 0xFF9DA5B4 : 0xFF4A4E57;
    uint32_t stat_arr_col = is_dark ? 0xFF6C7383 : 0xFF8A909D;
    uint32_t stat_val_col = is_dark ? 0xFFECEFF4 : 0xFF22252A;
    winmgr_draw_text(win, stat_x, sy + 4, "Plain Text", stat_label_col);
    winmgr_draw_text(win, stat_x + 85, sy + 4, "v", stat_arr_col);
    winmgr_draw_text(win, stat_x + 115, sy + 4, "Spaces: 4", stat_label_col);
    winmgr_draw_text(win, stat_x + 195, sy + 4, "v", stat_arr_col);
    winmgr_draw_text(win, stat_x + 225, sy + 4, ln_col, stat_val_col);
    winmgr_draw_text(win, stat_x + 340, sy + 4, "INS", stat_label_col);
  }

  /* 6. DROPDOWN OVERLAYS (Drawn on top of everything) */
  if (ed->menu_open == 1) {
    draw_editor_file_menu(win, ed);
  } else if (ed->menu_open == 2) {
    draw_editor_edit_menu(win, ed);
  }

  /* 7. DIALOG OVERLAY (Open / Save As) */
  if (ed->dialog_mode > 0) {
    int dw = 520, dh = 360;
    int dx = (width - dw) / 2;
    int dy = (height - dh) / 2;

    // Drop shadow
    winmgr_fill_rect(win, dx + 6, dy + 6, dw, dh, 0x60000000);
    winmgr_fill_rounded_rect(win, dx, dy, dw, dh, 8,
                             is_dark ? 0xFF222530 : 0xFFFFFFFF);
    winmgr_draw_rounded_rect(win, dx, dy, dw, dh, 8,
                             is_dark ? 0xFF363B4D : 0xFFCBD0D8);

    const char *title = (ed->dialog_mode == 1) ? "Save As" : "Open Document";

    // Header
    uint32_t dlg_hdr_bg = is_dark ? 0xFF1A1C24 : 0xFFF2F4F7;
    winmgr_fill_rounded_rect(win, dx, dy, dw, 40, 8, dlg_hdr_bg);
    winmgr_fill_rect(win, dx, dy + 32, dw, 8, dlg_hdr_bg);
    winmgr_draw_line(win, dx, dy + 40, dx + dw, dy + 40,
                     is_dark ? 0xFF2B2E3C : 0xFFD8DCE2);
    winmgr_draw_text(win, dx + 18, dy + 12, title,
                     is_dark ? 0xFFECEFF4 : 0xFF1E2228);

    /* Directory label & Up Button */
    int up_hover = (ed->mx >= dx + 14 && ed->mx < dx + 54 &&
                    ed->my >= dy + 50 && ed->my < dy + 76);
    uint32_t up_bg = is_dark ? (up_hover ? 0xFF353A4C : 0xFF2A2E3D)
                             : (up_hover ? 0xFFE2E6EC : 0xFFECEEF2);
    uint32_t up_border = is_dark ? 0xFF3D4358 : 0xFFCBD0D8;
    uint32_t up_text = is_dark ? 0xFFD8DCE6 : 0xFF2A2D34;
    winmgr_fill_rounded_rect(win, dx + 14, dy + 50, 40, 26, 4, up_bg);
    winmgr_draw_rounded_rect(win, dx + 14, dy + 50, 40, 26, 4, up_border);
    winmgr_draw_text(win, dx + 24, dy + 55, "Up", up_text);

    winmgr_draw_text(win, dx + 64, dy + 55, ed->current_dir,
                     is_dark ? 0xFF98A0B2 : 0xFF5A606D);

    /* File List Area */
    int list_y = dy + 86;
    int list_h = 190;
    winmgr_fill_rect(win, dx + 14, list_y, dw - 28, list_h,
                     is_dark ? 0xFF191B22 : 0xFFFAFAFB);
    winmgr_draw_rect(win, dx + 14, list_y, dw - 28, list_h,
                     is_dark ? 0xFF2C303E : 0xFFD8DCE2);

    /* Sort files: folders first, then files */
    for (int i = 0; i < ed->file_count - 1; i++) {
      for (int j = 0; j < ed->file_count - i - 1; j++) {
        if (!ed->files[j].is_dir && ed->files[j + 1].is_dir) {
          FileInfo tmp = ed->files[j];
          ed->files[j] = ed->files[j + 1];
          ed->files[j + 1] = tmp;
        }
      }
    }

    int row_h = 24;
    int y_offset = 0;
    for (int i = 0; i < ed->file_count; i++) {
      int row_y = list_y + y_offset - ed->dialog_scroll_y;
      if (row_y >= list_y && row_y + row_h <= list_y + list_h) {
        if (ed->files[i].is_dir) {
          draw_icon_folder_16(win, dx + 20, row_y + 4);
        } else {
          draw_icon_file_16(win, dx + 20, row_y + 4);
        }

        if (strcmp(ed->filename, ed->files[i].name) == 0) {
          winmgr_fill_rounded_rect(win, dx + 44, row_y + 1, dw - 76, row_h - 2,
                                   3, is_dark ? 0xFF2A384F : 0xFFEAF1FB);
          winmgr_draw_text(win, dx + 48, row_y + 4, ed->files[i].name,
                           is_dark ? 0xFF64B5F6 : 0xFF1A73E8);
        } else {
          winmgr_draw_text(win, dx + 48, row_y + 4, ed->files[i].name,
                           is_dark ? 0xFFD8DCE6 : 0xFF2A2D34);
        }
      }
      y_offset += row_h;
    }

    /* Filename input */
    winmgr_draw_text(win, dx + 14, dy + 290,
                     "File name:", is_dark ? 0xFF98A0B2 : 0xFF5A606D);
    winmgr_fill_rounded_rect(win, dx + 94, dy + 286, dw - 110, 26, 4,
                             is_dark ? 0xFF191B22 : 0xFFFFFFFF);
    winmgr_draw_rounded_rect(win, dx + 94, dy + 286, dw - 110, 26, 4,
                             is_dark ? 0xFF3D4358 : 0xFFCBD0D8);
    winmgr_draw_text(win, dx + 102, dy + 291, ed->filename,
                     is_dark ? 0xFFECEFF4 : 0xFF1E2228);

    if ((ed->cursor_blink / 15) % 2 == 0) {
      int cl = winmgr_measure_text(ed->filename);
      winmgr_fill_rect(win, dx + 102 + cl, dy + 289, 2, 18,
                       is_dark ? 0xFF64B5F6 : 0xFF1A73E8);
    }

    /* Buttons */
    int cancel_hover = (ed->mx >= dx + dw - 150 && ed->mx < dx + dw - 85 &&
                        ed->my >= dy + 322 && ed->my < dy + 350);
    uint32_t cancel_bg = is_dark ? (cancel_hover ? 0xFF353A4C : 0xFF2A2E3D)
                                 : (cancel_hover ? 0xFFE2E6EC : 0xFFECEEF2);
    uint32_t cancel_border = is_dark ? 0xFF3D4358 : 0xFFCBD0D8;
    uint32_t cancel_text = is_dark ? 0xFFD8DCE6 : 0xFF2A2D34;
    winmgr_fill_rounded_rect(win, dx + dw - 150, dy + 322, 65, 28, 4,
                             cancel_bg);
    winmgr_draw_rounded_rect(win, dx + dw - 150, dy + 322, 65, 28, 4,
                             cancel_border);
    winmgr_draw_text(win, dx + dw - 140, dy + 328, "Cancel", cancel_text);

    int ok_hover = (ed->mx >= dx + dw - 75 && ed->mx < dx + dw - 14 &&
                    ed->my >= dy + 322 && ed->my < dy + 350);
    winmgr_fill_rounded_rect(win, dx + dw - 75, dy + 322, 62, 28, 4,
                             ok_hover ? 0xFF1557B0 : 0xFF1A73E8);
    const char *ok_text = (ed->dialog_mode == 1) ? "Save" : "Open";
    winmgr_draw_text(win, dx + dw - 58, dy + 328, ok_text, 0xFFFFFFFF);
  }
}

/* ======================== ACTIONS ======================== */

static void editor_do_save(const char *path, const char *buffer) {
  if (!fs_write(path, (uint8_t *)buffer, strlen(buffer))) {
    print_serial("EDITOR: Save FAILED (disk write error)\n");
    return;
  }
  print_serial("EDITOR: Saved to ");
  print_serial(path);
  print_serial("\n");
}

static void editor_action_new(window_t *win, editor_app_t *ed) {
  spinlock_irq_acquire(&ed->lock);
  strncpy(ed->undo_buffer, ed->buffer, sizeof(ed->undo_buffer) - 1);
  ed->undo_cursor_pos = ed->cursor_pos;
  ed->has_undo = 1;

  ed->buffer[0] = 0;
  ed->cursor_pos = 0;
  ed->scroll_y = 0;
  ed->selected_all = 0;
  strcpy(ed->filename, "untitled.txt");
  ed->full_path[0] = 0;
  ed->is_modified = 0;
  spinlock_irq_release(&ed->lock);

  strcpy(win->title, "*Unsaved Document 1");
  win->needs_redraw = 1;
  WIN_DIRTY(win);
}

static void editor_action_open(window_t *win, editor_app_t *ed) {
  ed->dialog_mode = 2; // Open dialog
  ed->dialog_scroll_y = 0;
  ed->file_count = fs_list_files(ed->current_dir, ed->files, 128);
  win->needs_redraw = 1;
  WIN_DIRTY(win);
}

static void editor_action_save_as(window_t *win, editor_app_t *ed) {
  ed->dialog_mode = 1; // Save As dialog
  ed->dialog_scroll_y = 0;
  ed->file_count = fs_list_files(ed->current_dir, ed->files, 128);
  win->needs_redraw = 1;
  WIN_DIRTY(win);
}

static void editor_action_save(window_t *win, editor_app_t *ed) {
  if (strcmp(ed->filename, "untitled.txt") == 0 || strlen(ed->filename) == 0) {
    editor_action_save_as(win, ed);
  } else {
    editor_do_save(ed->filename, ed->buffer);
    ed->is_modified = 0;
    char *dot = strrchr(ed->filename, '/');
    const char *bname = dot ? dot + 1 : ed->filename;
    strcpy(win->title, bname);
    win->needs_redraw = 1;
    WIN_DIRTY(win);
  }
}

static void editor_action_undo(window_t *win, editor_app_t *ed) {
  if (!ed->has_undo)
    return;
  spinlock_irq_acquire(&ed->lock);
  char tmp[8192];
  strncpy(tmp, ed->buffer, 8191);
  tmp[8191] = 0;
  int tmp_pos = ed->cursor_pos;

  strncpy(ed->buffer, ed->undo_buffer, 8191);
  ed->buffer[8191] = 0;
  ed->cursor_pos = ed->undo_cursor_pos;

  strncpy(ed->undo_buffer, tmp, 8191);
  ed->undo_buffer[8191] = 0;
  ed->undo_cursor_pos = tmp_pos;
  spinlock_irq_release(&ed->lock);

  win->needs_redraw = 1;
  WIN_DIRTY(win);
}

static void editor_action_redo(window_t *win, editor_app_t *ed) {
  editor_action_undo(win, ed);
}

static void editor_action_cut(window_t *win, editor_app_t *ed) {
  int s, e;
  get_selection_bounds(ed, &s, &e);
  spinlock_irq_acquire(&ed->lock);
  strncpy(ed->undo_buffer, ed->buffer, sizeof(ed->undo_buffer) - 1);
  ed->undo_cursor_pos = ed->cursor_pos;
  ed->has_undo = 1;

  if (s >= 0 && e > s) {
    char copy_buf[8192];
    int len = e - s;
    if (len > 8190)
      len = 8190;
    for (int i = 0; i < len; i++)
      copy_buf[i] = ed->buffer[s + i];
    copy_buf[len] = 0;
    clipboard_copy(copy_buf);

    int total_len = (int)strlen(ed->buffer);
    for (int i = e; i <= total_len; i++) {
      ed->buffer[s + (i - e)] = ed->buffer[i];
    }
    ed->cursor_pos = s;
    ed->sel_start = -1;
    ed->sel_end = -1;
    ed->selected_all = 0;
    ed->is_modified = 1;
  } else {
    clipboard_copy(ed->buffer);
    ed->buffer[0] = 0;
    ed->cursor_pos = 0;
    ed->sel_start = -1;
    ed->sel_end = -1;
    ed->selected_all = 0;
    ed->is_modified = 1;
  }
  spinlock_irq_release(&ed->lock);
  win->needs_redraw = 1;
  WIN_DIRTY(win);
}

static void editor_action_copy(window_t *win, editor_app_t *ed) {
  (void)win;
  int s, e;
  get_selection_bounds(ed, &s, &e);
  spinlock_irq_acquire(&ed->lock);
  if (s >= 0 && e > s) {
    char copy_buf[8192];
    int len = e - s;
    if (len > 8190)
      len = 8190;
    for (int i = 0; i < len; i++)
      copy_buf[i] = ed->buffer[s + i];
    copy_buf[len] = 0;
    clipboard_copy(copy_buf);
  } else {
    clipboard_copy(ed->buffer);
  }
  spinlock_irq_release(&ed->lock);
}

static void editor_action_paste(window_t *win, editor_app_t *ed) {
  const char *clip = clipboard_paste();
  if (!clip || !clip[0])
    return;
  spinlock_irq_acquire(&ed->lock);
  strncpy(ed->undo_buffer, ed->buffer, sizeof(ed->undo_buffer) - 1);
  ed->undo_cursor_pos = ed->cursor_pos;
  ed->has_undo = 1;

  int s, e;
  get_selection_bounds(ed, &s, &e);
  if (s >= 0 && e > s) {
    int total_len = (int)strlen(ed->buffer);
    for (int i = e; i <= total_len; i++) {
      ed->buffer[s + (i - e)] = ed->buffer[i];
    }
    ed->cursor_pos = s;
    ed->sel_start = -1;
    ed->sel_end = -1;
    ed->selected_all = 0;
  }

  int cur_len = (int)strlen(ed->buffer);
  int clip_len = (int)strlen(clip);
  if (cur_len + clip_len < 8190) {
    for (int i = cur_len; i >= ed->cursor_pos; i--) {
      ed->buffer[i + clip_len] = ed->buffer[i];
    }
    for (int i = 0; i < clip_len; i++) {
      ed->buffer[ed->cursor_pos + i] = clip[i];
    }
    ed->cursor_pos += clip_len;
    ed->is_modified = 1;
  }
  spinlock_irq_release(&ed->lock);
  win->needs_redraw = 1;
  WIN_DIRTY(win);
}

static void editor_on_copy(void *w) {
  window_t *win = (window_t *)w;
  editor_app_t *ed = get_editor(win);
  if (ed)
    editor_action_copy(win, ed);
}

static void editor_on_cut(void *w) {
  window_t *win = (window_t *)w;
  editor_app_t *ed = get_editor(win);
  if (ed)
    editor_action_cut(win, ed);
}

static void editor_on_paste(void *w, const char *text) {
  window_t *win = (window_t *)w;
  editor_app_t *ed = get_editor(win);
  (void)text;
  if (ed)
    editor_action_paste(win, ed);
}

static void editor_perform_dialog_action(window_t *win) {
  editor_app_t *ed = get_editor(win);
  if (!ed)
    return;

  char full_path[160];
  strcpy(full_path, ed->current_dir);
  if (full_path[strlen(full_path) - 1] != '/')
    strcat(full_path, "/");
  strcat(full_path, ed->filename);

  if (ed->dialog_mode == 1) { // Save As
    editor_do_save(full_path, ed->buffer);
    strcpy(ed->filename, full_path);
    strcpy(ed->full_path, full_path);
    ed->is_modified = 0;
    char *dot = strrchr(ed->filename, '/');
    const char *bname = dot ? dot + 1 : ed->filename;
    strcpy(win->title, bname);
  } else if (ed->dialog_mode == 2) { // Open
    char *fname = (char *)kmalloc(160);
    if (fname) {
      strcpy(fname, full_path);
      msg_t m = {0};
      m.type = MSG_USER + 1;
      m.ptr = fname;
      msg_send_to_name("Editor", &m);
    }
  }
  ed->dialog_mode = 0;
  WIN_DIRTY(win);
  win->needs_redraw = 1;
}

static void editor_on_scroll(void *w, int direction) {
  window_t *win = (window_t *)w;
  editor_app_t *ed = get_editor(win);
  if (!ed)
    return;

  if (ed->dialog_mode > 0) {
    ed->dialog_scroll_y += direction * 24;
    if (ed->dialog_scroll_y < 0)
      ed->dialog_scroll_y = 0;
    int total_h = ed->file_count * 24;
    int max_scroll = total_h > 190 ? total_h - 190 : 0;
    if (ed->dialog_scroll_y > max_scroll)
      ed->dialog_scroll_y = max_scroll;
    WIN_DIRTY(win);
    win->needs_redraw = 1;
    return;
  }

  ed->scroll_y -= direction * 40;
  if (ed->scroll_y < 0)
    ed->scroll_y = 0;
  WIN_DIRTY(win);
  win->needs_redraw = 1;
}

static void editor_handle_input(window_t *win, char c) {
  editor_app_t *ed = get_editor(win);
  if (!ed)
    return;

  if (ed->dialog_mode > 0) {
    int len = (int)strlen(ed->filename);
    if (c == '\n' || c == '\r') {
      editor_perform_dialog_action(win);
    } else if (c == 27) {
      ed->dialog_mode = 0;
    } else if (c == '\b') {
      if (len > 0)
        ed->filename[len - 1] = 0;
    } else if (len < 31 && c >= 32 && c < 127) {
      ed->filename[len] = c;
      ed->filename[len + 1] = 0;
    }
    WIN_DIRTY(win);
    win->needs_redraw = 1;
    return;
  }

  spinlock_irq_acquire(&ed->lock);

  // Save undo snapshot before modifying
  if (!ed->has_undo) {
    strncpy(ed->undo_buffer, ed->buffer, sizeof(ed->undo_buffer) - 1);
    ed->undo_cursor_pos = ed->cursor_pos;
    ed->has_undo = 1;
  }

  int s, e;
  get_selection_bounds(ed, &s, &e);
  if (s >= 0 && e > s) {
    int total_len = (int)strlen(ed->buffer);
    for (int i = e; i <= total_len; i++) {
      ed->buffer[s + (i - e)] = ed->buffer[i];
    }
    ed->cursor_pos = s;
    ed->sel_start = -1;
    ed->sel_end = -1;
    ed->selected_all = 0;
    ed->is_modified = 1;
    if (c == '\b') {
      WIN_DIRTY(win);
      win->needs_redraw = 1;
      spinlock_irq_release(&ed->lock);
      return;
    }
  }

  int len = (int)strlen(ed->buffer);
  if (c == '\b') {
    if (ed->cursor_pos > 0) {
      for (int i = ed->cursor_pos - 1; i <= len; i++) {
        ed->buffer[i] = ed->buffer[i + 1];
      }
      ed->cursor_pos--;
      ed->is_modified = 1;
      WIN_DIRTY(win);
      win->needs_redraw = 1;
      if (len < 10)
        ed->scroll_y = 0;
    }
  } else if (c == '\n' || (c >= 32 && c < 127)) {
    if (len < 8191) {
      for (int i = len; i >= ed->cursor_pos; i--) {
        ed->buffer[i + 1] = ed->buffer[i];
      }
      ed->buffer[ed->cursor_pos] = c;
      ed->cursor_pos++;
      ed->is_modified = 1;
      WIN_DIRTY(win);
      win->needs_redraw = 1;
    }
  }
  spinlock_irq_release(&ed->lock);
}

static void editor_on_mouse(void *w, int rx, int ry, int buttons) {
  window_t *win = (window_t *)w;
  editor_app_t *ed = get_editor(win);
  if (!win || !ed)
    return;

  ed->mx = rx;
  ed->my = ry;

  int old_hover_menu = ed->hover_menu;
  int old_hover_tool = ed->hover_tool;
  int old_hover_item = ed->hover_menu_item;

  ed->hover_menu = -1;
  ed->hover_tool = -1;
  ed->hover_menu_item = -1;

  // 1. Menu bar hover
  if (ry >= MENUBAR_Y && ry < MENUBAR_Y + MENUBAR_H) {
    if (rx >= 8 && rx < 44)
      ed->hover_menu = 0; // File
    else if (rx >= 46 && rx < 82)
      ed->hover_menu = 1; // Edit
    else if (rx >= 84 && rx < 124)
      ed->hover_menu = 2; // View
    else if (rx >= 126 && rx < 176)
      ed->hover_menu = 3; // Search
    else if (rx >= 178 && rx < 222)
      ed->hover_menu = 4; // Tools
    else if (rx >= 224 && rx < 296)
      ed->hover_menu = 5; // Documents
    else if (rx >= 298 && rx < 338)
      ed->hover_menu = 6; // Help
  }

  // 2. Dropdown hover
  if (ed->menu_open == 1) { // File Menu
    int drop_x = 8, drop_y = MENUBAR_Y + MENUBAR_H, drop_w = 180;
    if (rx >= drop_x && rx < drop_x + drop_w) {
      if (ry >= drop_y + 4 && ry < drop_y + 28)
        ed->hover_menu_item = 0; // New
      else if (ry >= drop_y + 28 && ry < drop_y + 52)
        ed->hover_menu_item = 1; // Open...
      else if (ry >= drop_y + 52 && ry < drop_y + 76)
        ed->hover_menu_item = 2; // Save
      else if (ry >= drop_y + 76 && ry < drop_y + 100)
        ed->hover_menu_item = 3; // Save As...
      else if (ry >= drop_y + 108 && ry < drop_y + 132)
        ed->hover_menu_item = 4; // Close
    }
  } else if (ed->menu_open == 2) { // Edit Menu
    int drop_x = 46, drop_y = MENUBAR_Y + MENUBAR_H, drop_w = 170;
    if (rx >= drop_x && rx < drop_x + drop_w) {
      if (ry >= drop_y + 4 && ry < drop_y + 28)
        ed->hover_menu_item = 10; // Undo
      else if (ry >= drop_y + 28 && ry < drop_y + 52)
        ed->hover_menu_item = 11; // Redo
      else if (ry >= drop_y + 56 && ry < drop_y + 78)
        ed->hover_menu_item = 12; // Cut
      else if (ry >= drop_y + 80 && ry < drop_y + 102)
        ed->hover_menu_item = 13; // Copy
      else if (ry >= drop_y + 104 && ry < drop_y + 126)
        ed->hover_menu_item = 14; // Paste
      else if (ry >= drop_y + 130 && ry < drop_y + 154)
        ed->hover_menu_item = 15; // Select All
    }
  }

  // 3. Toolbar icons hover
  if (ry >= TOOLBAR_Y + 4 && ry < TOOLBAR_Y + 30) {
    int tool_xs[] = {8, 36, 64, 100, 128, 164, 192, 220, 256, 284};
    for (int t = 0; t < 10; t++) {
      if (rx >= tool_xs[t] && rx < tool_xs[t] + 26) {
        ed->hover_tool = t;
        break;
      }
    }
  }

  if (old_hover_menu != ed->hover_menu || old_hover_tool != ed->hover_tool ||
      old_hover_item != ed->hover_menu_item) {
    winmgr_invalidate_rect(win, 0, 32, win->width, 56);
  }

  // Text Area Hover and I-Beam Cursor Switching
  extern int current_cursor_type;
  extern void gfx_device_set_cursor_shape(int type);
  extern int ui_dirty;
  extern void compositor_invalidate_rect(int x, int y, int w, int h);
  extern int mouse_x, mouse_y;

  int in_text_area = editor_is_text_area(win, win->x + rx, win->y + ry);

  if (in_text_area) {
    if (current_cursor_type != 2) {
      current_cursor_type = 2;
      gfx_device_set_cursor_shape(2);
      ui_dirty = 1;
      compositor_invalidate_rect(mouse_x - 16, mouse_y - 16, 32, 32);
    }
  } else {
    if (current_cursor_type == 2) {
      current_cursor_type = 0;
      gfx_device_set_cursor_shape(0);
      ui_dirty = 1;
      compositor_invalidate_rect(mouse_x - 16, mouse_y - 16, 32, 32);
    }
  }

  // Handle Drag Selection
  if (buttons & 1) {
    if (in_text_area) {
      if (!ed->is_selecting && !(ed->was_btn & 1)) {
        // Start text selection on mouse down
        int p = editor_pos_from_xy(ed, win, rx, ry);
        ed->cursor_pos = p;
        ed->sel_start = p;
        ed->sel_end = p;
        ed->is_selecting = 1;
        ed->selected_all = 0;
        win->needs_redraw = 1;
        WIN_DIRTY(win);
      } else if (ed->is_selecting) {
        // Continue dragging text selection
        int p = editor_pos_from_xy(ed, win, rx, ry);
        if (p != ed->sel_end) {
          ed->sel_end = p;
          ed->cursor_pos = p;
          win->needs_redraw = 1;
          WIN_DIRTY(win);
        }
      }
    } else if (ed->is_selecting) {
      // Dragging beyond text area boundary while selecting
      int p = editor_pos_from_xy(ed, win, rx, ry);
      if (p != ed->sel_end) {
        ed->sel_end = p;
        ed->cursor_pos = p;
        win->needs_redraw = 1;
        WIN_DIRTY(win);
      }
    }
  } else {
    // Left button released
    if (ed->is_selecting) {
      ed->is_selecting = 0;
      if (ed->sel_start == ed->sel_end) {
        ed->sel_start = -1;
        ed->sel_end = -1;
      }
      win->needs_redraw = 1;
      WIN_DIRTY(win);
    }
  }

  // Click handling for buttons, menus, and dialogs (only on initial press)
  int click = (buttons & 1) && !ed->was_btn;
  ed->was_btn = (buttons & 1);
  if (!click)
    return;

  // DIALOG MODE CLICKS
  if (ed->dialog_mode > 0) {
    int dw = 520, dh = 360;
    int dx = (win->width - dw) / 2;
    int dy = (win->height - dh) / 2;

    // Up button
    if (rx >= dx + 14 && rx < dx + 54 && ry >= dy + 50 && ry < dy + 76) {
      int len = (int)strlen(ed->current_dir);
      if (len > 1) {
        for (int i = len - 1; i >= 0; i--) {
          if (ed->current_dir[i] == '/') {
            ed->current_dir[i] = (i == 0) ? '/' : 0;
            if (i == 0)
              ed->current_dir[1] = 0;
            break;
          }
        }
        ed->dialog_scroll_y = 0;
        ed->file_count = fs_list_files(ed->current_dir, ed->files, 128);
        WIN_DIRTY(win);
        win->needs_redraw = 1;
      }
      return;
    }

    // File list entry clicks
    int list_y = dy + 86;
    if (rx >= dx + 14 && rx < dx + dw - 14 && ry >= list_y &&
        ry < list_y + 190) {
      int idx = (ry - list_y + ed->dialog_scroll_y) / 24;
      if (idx >= 0 && idx < ed->file_count) {
        if (ed->files[idx].is_dir) {
          if (strcmp(ed->files[idx].name, "..") != 0) {
            if (ed->current_dir[strlen(ed->current_dir) - 1] != '/')
              strcat(ed->current_dir, "/");
            strcat(ed->current_dir, ed->files[idx].name);
          }
          ed->dialog_scroll_y = 0;
          ed->file_count = fs_list_files(ed->current_dir, ed->files, 128);
        } else {
          strcpy(ed->filename, ed->files[idx].name);
        }
        WIN_DIRTY(win);
        win->needs_redraw = 1;
      }
      return;
    }

    // Cancel button
    if (rx >= dx + dw - 150 && rx < dx + dw - 85 && ry >= dy + 322 &&
        ry < dy + 350) {
      ed->dialog_mode = 0;
      WIN_DIRTY(win);
      win->needs_redraw = 1;
      return;
    }

    // OK / Action button
    if (rx >= dx + dw - 75 && rx < dx + dw - 14 && ry >= dy + 322 &&
        ry < dy + 350) {
      editor_perform_dialog_action(win);
      return;
    }
    return;
  }

  // FILE DROPDOWN MENU CLICKS
  if (ed->menu_open == 1) {
    if (ed->hover_menu_item == 0) { // New
      editor_action_new(win, ed);
      ed->menu_open = 0;
      return;
    } else if (ed->hover_menu_item == 1) { // Open...
      editor_action_open(win, ed);
      ed->menu_open = 0;
      return;
    } else if (ed->hover_menu_item == 2) { // Save
      editor_action_save(win, ed);
      ed->menu_open = 0;
      return;
    } else if (ed->hover_menu_item == 3) { // Save As...
      editor_action_save_as(win, ed);
      ed->menu_open = 0;
      return;
    } else if (ed->hover_menu_item == 4) { // Close
      winmgr_close_window(win);
      return;
    }
    // Clicking "File" button toggles it off
    if (rx >= 8 && rx < 44 && ry >= MENUBAR_Y && ry < MENUBAR_Y + MENUBAR_H) {
      ed->menu_open = 0;
      win->needs_redraw = 1;
      WIN_DIRTY(win);
      return;
    }
    // Click outside closes the dropdown
    ed->menu_open = 0;
    win->needs_redraw = 1;
    WIN_DIRTY(win);
  } else if (ed->menu_open == 2) { // EDIT DROPDOWN MENU CLICKS
    if (ed->hover_menu_item == 10) {
      editor_action_undo(win, ed);
      ed->menu_open = 0;
      return;
    }
    if (ed->hover_menu_item == 11) {
      editor_action_redo(win, ed);
      ed->menu_open = 0;
      return;
    }
    if (ed->hover_menu_item == 12) {
      editor_action_cut(win, ed);
      ed->menu_open = 0;
      return;
    }
    if (ed->hover_menu_item == 13) {
      editor_action_copy(win, ed);
      ed->menu_open = 0;
      return;
    }
    if (ed->hover_menu_item == 14) {
      editor_action_paste(win, ed);
      ed->menu_open = 0;
      return;
    }
    if (ed->hover_menu_item == 15) {
      ed->selected_all = 1;
      ed->sel_start = 0;
      ed->sel_end = (int)strlen(ed->buffer);
      ed->menu_open = 0;
      win->needs_redraw = 1;
      WIN_DIRTY(win);
      return;
    }
    if (rx >= 46 && rx < 82 && ry >= MENUBAR_Y && ry < MENUBAR_Y + MENUBAR_H) {
      ed->menu_open = 0;
      win->needs_redraw = 1;
      WIN_DIRTY(win);
      return;
    }
    ed->menu_open = 0;
    win->needs_redraw = 1;
    WIN_DIRTY(win);
  }

  // MENUBAR CLICKS
  if (ry >= MENUBAR_Y && ry < MENUBAR_Y + MENUBAR_H) {
    if (rx >= 8 && rx < 44) { // File
      ed->menu_open = (ed->menu_open == 1) ? 0 : 1;
      win->needs_redraw = 1;
      WIN_DIRTY(win);
      return;
    } else if (rx >= 46 && rx < 82) { // Edit
      ed->menu_open = (ed->menu_open == 2) ? 0 : 2;
      win->needs_redraw = 1;
      WIN_DIRTY(win);
      return;
    }
  }

  // TOOLBAR CLICKS
  if (ry >= TOOLBAR_Y + 4 && ry < TOOLBAR_Y + 30) {
    switch (ed->hover_tool) {
    case 0:
      editor_action_new(win, ed);
      break;
    case 1:
      editor_action_open(win, ed);
      break;
    case 2:
      editor_action_save(win, ed);
      break;
    case 3:
      editor_action_undo(win, ed);
      break;
    case 4:
      editor_action_redo(win, ed);
      break;
    case 5:
      editor_action_cut(win, ed);
      break;
    case 6:
      editor_action_copy(win, ed);
      break;
    case 7:
      editor_action_paste(win, ed);
      break;
    case 8:
      ed->selected_all = 1;
      ed->sel_start = 0;
      ed->sel_end = (int)strlen(ed->buffer);
      break;
    case 9:
      break;
    }
    win->needs_redraw = 1;
    WIN_DIRTY(win);
    return;
  }

  // TAB BAR CLOSE BUTTON
  char display_name[128];
  if (strlen(ed->full_path) > 0) {
    char *slash = strrchr(ed->full_path, '/');
    strcpy(display_name, slash ? slash + 1 : ed->full_path);
  } else if (strcmp(ed->filename, "untitled.txt") == 0 ||
             strlen(ed->filename) == 0) {
    strcpy(display_name, "Unsaved Document 1");
  } else {
    char *slash = strrchr(ed->filename, '/');
    strcpy(display_name, slash ? slash + 1 : ed->filename);
  }
  char tab_title[140];
  if (ed->is_modified || strcmp(ed->filename, "untitled.txt") == 0) {
    tab_title[0] = '*';
    strcpy(tab_title + 1, display_name);
  } else {
    strcpy(tab_title, display_name);
  }
  int tab_w = 32 + winmgr_measure_text(tab_title) + 24;
  if (tab_w < 160)
    tab_w = 160;
  if (tab_w > 260)
    tab_w = 260;

  if (rx >= 8 + tab_w - 20 && rx < 8 + tab_w - 4 && ry >= TABBAR_Y + 4 &&
      ry < TABBAR_Y + 22) {
    editor_action_new(win, ed);
    return;
  }
}

static void editor_on_key(void *w, int key, char ascii) {
  window_t *win = (window_t *)w;
  editor_app_t *ed = get_editor(win);
  if (!ed)
    return;

  ed->cursor_blink = 0;
  if (ed->dialog_mode > 0) {
    if (ascii)
      editor_handle_input(win, ascii);
    return;
  }

  spinlock_irq_acquire(&ed->lock);
  int len = (int)strlen(ed->buffer);

  if (ctrl_pressed) {
    if (ascii == 'a' || ascii == 'A') {
      ed->selected_all = 1;
      WIN_DIRTY(win);
      win->needs_redraw = 1;
      spinlock_irq_release(&ed->lock);
      return;
    } else if (ascii == 'n' || ascii == 'N') {
      spinlock_irq_release(&ed->lock);
      editor_action_new(win, ed);
      return;
    } else if (ascii == 'o' || ascii == 'O') {
      spinlock_irq_release(&ed->lock);
      editor_action_open(win, ed);
      return;
    } else if (ascii == 's' || ascii == 'S') {
      spinlock_irq_release(&ed->lock);
      editor_action_save(win, ed);
      return;
    } else if (ascii == 'z' || ascii == 'Z') {
      spinlock_irq_release(&ed->lock);
      editor_action_undo(win, ed);
      return;
    } else if (ascii == 'y' || ascii == 'Y') {
      spinlock_irq_release(&ed->lock);
      editor_action_redo(win, ed);
      return;
    } else if (ascii == 'x' || ascii == 'X') {
      spinlock_irq_release(&ed->lock);
      editor_action_cut(win, ed);
      return;
    } else if (ascii == 'c' || ascii == 'C') {
      spinlock_irq_release(&ed->lock);
      editor_action_copy(win, ed);
      return;
    } else if (ascii == 'v' || ascii == 'V') {
      spinlock_irq_release(&ed->lock);
      editor_action_paste(win, ed);
      return;
    } else if (ascii == 'w' || ascii == 'W') {
      spinlock_irq_release(&ed->lock);
      winmgr_close_window(win);
      return;
    } else if (key == 0x4B) { // KEY_LEFT word
      ed->selected_all = 0;
      ed->sel_start = -1;
      ed->sel_end = -1;
      while (ed->cursor_pos > 0 && ed->buffer[ed->cursor_pos - 1] == ' ')
        ed->cursor_pos--;
      while (ed->cursor_pos > 0 && ed->buffer[ed->cursor_pos - 1] != ' ' &&
             ed->buffer[ed->cursor_pos - 1] != '\n')
        ed->cursor_pos--;
      WIN_DIRTY(win);
      win->needs_redraw = 1;
    } else if (key == 0x4D) { // KEY_RIGHT word
      ed->selected_all = 0;
      ed->sel_start = -1;
      ed->sel_end = -1;
      while (ed->cursor_pos < len && ed->buffer[ed->cursor_pos] == ' ')
        ed->cursor_pos++;
      while (ed->cursor_pos < len && ed->buffer[ed->cursor_pos] != ' ' &&
             ed->buffer[ed->cursor_pos - 1] != '\n')
        ed->cursor_pos++;
      WIN_DIRTY(win);
      win->needs_redraw = 1;
    } else if (ascii == '\b') {
      if (!ed->has_undo) {
        strncpy(ed->undo_buffer, ed->buffer, sizeof(ed->undo_buffer) - 1);
        ed->undo_cursor_pos = ed->cursor_pos;
        ed->has_undo = 1;
      }
      if (ed->selected_all) {
        ed->buffer[0] = 0;
        ed->cursor_pos = 0;
        ed->scroll_y = 0;
        ed->selected_all = 0;
        ed->is_modified = 1;
        WIN_DIRTY(win);
        win->needs_redraw = 1;
        spinlock_irq_release(&ed->lock);
        return;
      }
      int old_pos = ed->cursor_pos;
      while (ed->cursor_pos > 0 && ed->buffer[ed->cursor_pos - 1] == ' ')
        ed->cursor_pos--;
      while (ed->cursor_pos > 0 && ed->buffer[ed->cursor_pos - 1] != ' ' &&
             ed->buffer[ed->cursor_pos - 1] != '\n')
        ed->cursor_pos--;
      int chars_to_remove = old_pos - ed->cursor_pos;
      if (chars_to_remove > 0) {
        for (int i = ed->cursor_pos; i <= len - chars_to_remove; i++) {
          ed->buffer[i] = ed->buffer[i + chars_to_remove];
        }
        ed->is_modified = 1;
        WIN_DIRTY(win);
        win->needs_redraw = 1;
      }
    }
    spinlock_irq_release(&ed->lock);
    return;
  }

  // Navigation Keys
  if (key == 0x4B) { // KEY_LEFT
    ed->selected_all = 0;
    ed->sel_start = -1;
    ed->sel_end = -1;
    if (ed->cursor_pos > 0)
      ed->cursor_pos--;
    WIN_DIRTY(win);
    win->needs_redraw = 1;
    spinlock_irq_release(&ed->lock);
    return;
  } else if (key == 0x4D) { // KEY_RIGHT
    ed->selected_all = 0;
    ed->sel_start = -1;
    ed->sel_end = -1;
    if (ed->cursor_pos < len)
      ed->cursor_pos++;
    WIN_DIRTY(win);
    win->needs_redraw = 1;
    spinlock_irq_release(&ed->lock);
    return;
  } else if (key == 0x48) { // KEY_UP
    ed->selected_all = 0;
    ed->sel_start = -1;
    ed->sel_end = -1;
    int p = ed->cursor_pos - 1;
    while (p > 0 && ed->buffer[p - 1] != '\n')
      p--;
    if (p > 0) {
      int p2 = p - 1;
      if (p2 > 0 && ed->buffer[p2] == '\n')
        p2--;
      while (p2 > 0 && ed->buffer[p2 - 1] != '\n')
        p2--;
      int col = ed->cursor_pos - p;
      int line_len = (p - 1) - p2;
      ed->cursor_pos = p2 + (col < line_len ? col : line_len);
      WIN_DIRTY(win);
      win->needs_redraw = 1;
    }
    spinlock_irq_release(&ed->lock);
    return;
  } else if (key == 0x50) { // KEY_DOWN
    ed->selected_all = 0;
    ed->sel_start = -1;
    ed->sel_end = -1;
    int p = ed->cursor_pos;
    while (p < len && ed->buffer[p] != '\n')
      p++;
    if (p < len) {
      int next_line = p + 1;
      int next_end = next_line;
      while (next_end < len && ed->buffer[next_end] != '\n')
        next_end++;
      int cur_start = ed->cursor_pos;
      while (cur_start > 0 && ed->buffer[cur_start - 1] != '\n')
        cur_start--;
      int col = ed->cursor_pos - cur_start;
      int next_len = next_end - next_line;
      ed->cursor_pos = next_line + (col < next_len ? col : next_len);
      WIN_DIRTY(win);
      win->needs_redraw = 1;
    }
    spinlock_irq_release(&ed->lock);
    return;
  }

  spinlock_irq_release(&ed->lock);

  // Normal text input
  if (ascii) {
    editor_handle_input(win, ascii);
  }
}

/* ======================== THREAD & LIFECYCLE ======================== */

static void editor_thread_entry(void) {
  task_t *self = get_current_task();
  window_t *win = 0;

  for (int i = 0; i < 32; i++) {
    extern window_t windows[];
    if (windows[i].id != 0 && windows[i].owner_pid == self->id) {
      win = &windows[i];
      break;
    }
  }

  msg_t msg;
  int running = 1;
  while (running) {
    if (msg_receive(&msg)) {
      if (!win) {
        for (int i = 0; i < 32; i++) {
          extern window_t windows[];
          if (windows[i].id != 0 && windows[i].owner_pid == self->id) {
            win = &windows[i];
            break;
          }
        }
        if (!win)
          continue;
      }

      if (msg.type == MSG_KEYBOARD) {
        editor_on_key(win, msg.d1, (char)msg.d2);
      } else if (msg.type == MSG_MOUSE_CLICK) {
        editor_on_mouse(win, msg.d1, msg.d2, msg.d3);
      } else if (msg.type == MSG_MOUSE_SCROLL) {
        editor_on_scroll(win, msg.d4);
      } else if (msg.type == MSG_QUIT) {
        running = 0;
        break;
      } else if (msg.type == MSG_USER + 1) {
        char *fname = (char *)msg.ptr;
        if (fname) {
          extern void editor_open_internal(window_t * win, const char *fn);
          editor_open_internal(win, fname);
          kfree(fname);
        }
      }
    } else {
      if (self)
        self->state = TASK_STOPPED;
      __asm__ volatile("int $49");
    }
  }

  exit(0);
}

static void editor_on_close(void *w) {
  window_t *win = (window_t *)w;
  editor_app_t *ed = get_editor(win);
  extern int current_cursor_type;
  if (current_cursor_type == 2) {
    current_cursor_type = 0;
    extern void gfx_device_set_cursor_shape(int type);
    gfx_device_set_cursor_shape(0);
    extern int ui_dirty;
    ui_dirty = 1;
  }
  if (ed) {
    ed->running = 0;
    kfree(ed);
    win->user_data = 0;
  }
}

void editor_init(void) {
  print_serial("EDITOR: Calling winmgr_create_window\n");
  window_t *win = winmgr_create_window(-1, -1, 920, 680, "*Unsaved Document 1");
  if (!win)
    return;

  editor_app_t *ed = (editor_app_t *)kmalloc(sizeof(editor_app_t));
  if (!ed) {
    winmgr_close_window(win);
    return;
  }

  for (int i = 0; i < (int)sizeof(editor_app_t); i++)
    ((char *)ed)[i] = 0;
  ed->win = win;
  strcpy(ed->filename, "untitled.txt");
  strcpy(ed->current_dir, "/");
  ed->cursor_pos = 0;
  ed->running = 1;
  ed->hover_menu = -1;
  ed->hover_menu_item = -1;
  ed->hover_tool = -1;
  ed->is_modified = 0;
  ed->sel_start = -1;
  ed->sel_end = -1;
  ed->is_selecting = 0;
  spinlock_irq_init(&ed->lock);

  win->user_data = ed;
  win->app_type = 2;
  win->bg_color = (theme_get_mode() == THEME_DARK) ? 0xFF1E2028 : 0xFFF0F1F3;
  win->draw = (void (*)(void *))editor_draw;
  win->on_mouse = (void (*)(void *, int, int, int))editor_on_mouse;
  win->on_key = (void (*)(void *, int, char))editor_on_key;
  win->on_scroll = (void (*)(void *, int))editor_on_scroll;
  win->on_copy = editor_on_copy;
  win->on_cut = editor_on_cut;
  win->on_paste = editor_on_paste;
  win->on_close = editor_on_close;
  win->needs_redraw = 1;
  winmgr_set_window_size_limits(win, 520, 360, 0, 0);

  task_t *t = create_task(editor_thread_entry, "Editor");
  if (t) {
    win->owner_pid = t->id;
  }
}

/* ======================== FILE OPEN ======================== */

void editor_open_internal(window_t *win, const char *filename) {
  editor_app_t *ed = get_editor(win);
  if (!ed || !filename || filename[0] == 0)
    return;

  int i = 0;
  while (filename[i] && i < 127) {
    ed->full_path[i] = filename[i];
    i++;
  }
  ed->full_path[i] = 0;

  strcpy(ed->filename, ed->full_path);

  strcpy(ed->current_dir, ed->full_path);
  int last_slash = -1;
  for (int k = 0; ed->current_dir[k]; k++) {
    if (ed->current_dir[k] == '/')
      last_slash = k;
  }
  if (last_slash > 0)
    ed->current_dir[last_slash] = 0;
  else
    strcpy(ed->current_dir, "/");

  extern int vfs_open(const char *path, int flags);
  extern int vfs_read(int fd, uint8_t *buf, uint32_t size);
  extern void vfs_close(int fd);

  int bytes = 0;
  int fd = vfs_open(ed->full_path, 0); // O_RDONLY
  if (fd >= 0) {
    bytes = vfs_read(fd, ed_read_buf, 65000);
    vfs_close(fd);
  }

  if (bytes < 0)
    bytes = 0;
  int copy_bytes = bytes;
  if (copy_bytes > 8191)
    copy_bytes = 8191;

  spinlock_irq_acquire(&ed->lock);
  if (copy_bytes > 0) {
    for (int j = 0; j < copy_bytes; j++)
      ed->buffer[j] = (char)ed_read_buf[j];
    ed->buffer[copy_bytes] = 0;
    ed->cursor_pos = 0;
  } else {
    ed->buffer[0] = 0;
    ed->cursor_pos = 0;
  }
  ed->scroll_y = 0;
  ed->selected_all = 0;
  ed->sel_start = -1;
  ed->sel_end = -1;
  ed->is_selecting = 0;
  ed->is_modified = 0;
  spinlock_irq_release(&ed->lock);

  // Update window title
  char *slash = strrchr(ed->full_path, '/');
  const char *bname = slash ? slash + 1 : ed->full_path;
  strcpy(win->title, bname);

  WIN_DIRTY(win);
  win->needs_redraw = 1;
  winmgr_bring_to_front(win);
}

void editor_open(const char *filename) {
  if (!filename || filename[0] == 0)
    return;

  window_t *target = 0;
  for (int i = 0; i < 32; i++) {
    extern window_t windows[];
    if (windows[i].id != 0 && windows[i].app_type == 2) {
      target = &windows[i];
      break;
    }
  }

  if (!target) {
    editor_init();
    for (int i = 0; i < 32; i++) {
      extern window_t windows[];
      if (windows[i].id != 0 && windows[i].app_type == 2) {
        target = &windows[i];
        break;
      }
    }
  }

  if (target) {
    char *fname = (char *)kmalloc(128);
    if (fname) {
      strcpy(fname, filename);
      msg_t m = {0};
      m.type = MSG_USER + 1;
      m.ptr = fname;
      extern int msg_send(int pid, msg_t *msg);
      int ret = msg_send(target->owner_pid, &m);
      if (ret < 0) {
        kfree(fname);
      }
    }
  }
}
