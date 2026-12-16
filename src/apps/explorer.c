#include "../kernel/ui_layout.h"
// explorer.c - Windows "This PC" Style File Explorer
#include "../fs/fat.h"
#include "../fs/fs.h"
#include "../fs/vfs.h"
#include "../gui/explorer_icons.h"
#include "../kernel/clipboard.h"
#include "../kernel/dragdrop.h"
#include "../kernel/heap.h"
#include "../kernel/string.h"
#include "../kernel/theme.h"
#include "../kernel/window.h"
#include "../ui/ctxmenu.h"
#include "../drivers/usb/mtp.h"
#include "../drivers/rtc.h"
#include <stdint.h>
#include <string.h>

static int get_sidebar_width(void) {
    int fs = ui_get_font_scale();
    return ui_measure_text_width("External Drive", fs) + 60;
}

extern window_t *active_window;
extern int fat_mkdir(const char *path);
extern void print_serial(const char *);
extern int ui_dirty;
extern void winmgr_fill_rect_gradient_v(window_t *win, int x, int y, int w, int h, uint32_t top_color, uint32_t bottom_color);

// ======================== LAYOUT CONSTANTS ========================
// Cards are fixed-height, full-width containers that reserve space so
// nothing overlaps. Each padding is (previous padding + requested offset).
#define EXPLORER_TITLEBAR_H   36 // Card 1: traffic lights + app name
#define EXPLORER_TITLEBAR_PAD 20 // Card 1 left padding (was 12, +8)
#define EXPLORER_NAV_H        36 // Card 2: arrows + current path
#define EXPLORER_NAV_PAD      18 // Card 2 left padding (was 15, +3)
#define EXPLORER_HEADER_H     24 // Column header row
#define EXPLORER_STATUS_H     24 // Status bar
#define EXPLORER_BOTTOM_H     36 // Card 3: create buttons (bottom)
#define EXPLORER_ROW_H        54 // File list row height (large modern Content view)

#define EXPLORER_NAV_Y     (EXPLORER_TITLEBAR_H)
#define EXPLORER_HEADER_Y  (EXPLORER_TITLEBAR_H + EXPLORER_NAV_H)
#define EXPLORER_CONTENT_Y (EXPLORER_HEADER_Y + EXPLORER_HEADER_H)
#define EXPLORER_STATUS_Y(h) ((h) - EXPLORER_BOTTOM_H - EXPLORER_STATUS_H)
#define EXPLORER_BOTTOM_Y(h) ((h) - EXPLORER_BOTTOM_H)
#define EXPLORER_CONTENT_H(h) (EXPLORER_STATUS_Y(h) - EXPLORER_CONTENT_Y)

// Navigation history depth (back/forward stacks)
#define EXPLORER_HISTORY_DEPTH 8
#define EXPLORER_THIS_PC_SENTINEL "THIS_PC"

// ======================== STATE ========================
#define EXPLORER_CACHE_SIZE 16
#define EXPLORER_MAX_ITEMS 512
typedef struct {
  char path[128];
  FileInfo files[EXPLORER_MAX_ITEMS];
  uint32_t phone_handles[EXPLORER_MAX_ITEMS];
  char full_names[EXPLORER_MAX_ITEMS][64];
  int count;
  uint32_t last_used;
  int valid;
} explorer_cache_t;

typedef struct {
  char name[32];
  char full_path[160];
  int is_dir;
  int size;
} search_result_t;

#define MAX_SEARCH_RESULTS 64
 // Wider sidebar for cloud/tags

typedef struct {
  window_t *win;
  int selected_index;
  char explorer_path[128];
  char current_phone_folder[64];
  int scroll_offset;
  int at_this_pc;
  explorer_cache_t dir_cache[EXPLORER_CACHE_SIZE];
  uint32_t explorer_access_counter;
  int sidebar_sel;
  int prev_mouse_buttons;
  int dialog_active;
  char dialog_input[32];
  char popup_msg[64];
  int dialog_cursor;
  search_result_t search_results[MAX_SEARCH_RESULTS];
  int search_count;
  char search_query[32];
  int search_cursor;
  int search_active;
  int search_focus;
  int hover_btn;
  int hovered_index;
  int hovered_sidebar;
  int nav_hover;      // -1 none, 0 back, 1 forward, 2 up
  int bottom_hover;   // -1 none, 0 folder, 1 file, 2 delete
  int is_refreshing;
  int phone_locked;

  // Pinned Folders
  char pinned_paths[8][128];
  char pinned_names[8][32];
  int pinned_count;
  
  // Added Features
  int sort_mode; // 0 = Name, 1 = Size

  // Drag-and-drop state
  int drag_potential;
  int drag_potential_idx;
  int drag_potential_mx;
  int drag_potential_my;
  int drag_hover_idx; // folder being hovered during drag

  // Back/Forward navigation history
  char nav_back[EXPLORER_HISTORY_DEPTH][128];
  int nav_back_count;
  char nav_fwd[EXPLORER_HISTORY_DEPTH][128];
  int nav_fwd_count;

  // Async MTP directory streaming state
  int mtp_async_active;
  int mtp_async_slot;
  int mtp_async_index;
  int mtp_async_total;
  uint32_t mtp_async_storage_id;
  uint32_t mtp_async_parent_handle;
  uint32_t *mtp_async_handles;
  char mtp_async_path[128];
} explorer_app_t;

// Forward Declarations
void explorer_refresh(window_t *win);
void explorer_update(window_t *win);
void explorer_tick_all(void);
static void explorer_show_popup(explorer_app_t *app, const char *msg);
static void action_pin_selected(void);
static void action_copy_selected(void);
static void action_cut_selected(void);
static void action_paste_here(void);
static void action_delete_selected(void);
static void action_new_folder(void);
static void action_rename_selected(void);
static void action_refresh_view(void);
static void action_properties(void);

static inline explorer_app_t *get_explorer_app(void *w) {
  if (!w)
    return NULL;
  return (explorer_app_t *)((window_t *)w)->user_data;
}

static void explorer_show_popup(explorer_app_t *app, const char *msg) {
  if (!app)
    return;
  strcpy(app->popup_msg, msg);
  app->dialog_active = 3;
  WIN_DIRTY(app->win);
}

// ======================== COLORS (MODERN DARK THEME) ========================
#define COL_APP_BG       0xFF0E0E12 // Almost black
#define COL_SIDEBAR_BG   0xFF0E0E12
#define COL_CONTENT_BG   0xFF121218
#define COL_TOOLBAR_BG   0xFF16161C
#define COL_CARD_HOVER   0xFF1C1D28
#define COL_CARD_SEL     0xFF242636
#define COL_ACCENT       0xFF3B82F6 // Blue accent
#define COL_TEXT_WHT     0xFFFFFFFF
#define COL_TEXT_MUTED   0xFFA6ABB6
#define COL_DIVIDER      0xFF1F1F27
#define COL_ADDR_BG      0xFF16161C
#define COL_ADDR_FIELD   0xFF16161C
#define COL_ADDR_EDGE    0xFF2A2A32

// ======================== HELPERS ========================

static void explorer_go_up(explorer_app_t *app) {
  if (app->at_this_pc) return;
  if (strcmp(app->explorer_path, "/phone") == 0 || strcmp(app->explorer_path, "/") == 0) {
    app->at_this_pc = 1;
    app->explorer_path[0] = 0;
    app->current_phone_folder[0] = 0;
    return;
  }
  char *last_slash = 0;
  for (int i = 0; app->explorer_path[i]; i++)
    if (app->explorer_path[i] == '/')
      last_slash = app->explorer_path + i;
  if (last_slash == app->explorer_path)
    app->explorer_path[1] = 0;
  else if (last_slash)
    *last_slash = 0;

  if (strcmp(app->explorer_path, "/phone") == 0) {
    app->current_phone_folder[0] = 0;
  }
}

// ======================== NAVIGATION HISTORY ========================

static void explorer_save_state(explorer_app_t *app, char *out, int max) {
  if (app->at_this_pc) {
    strcpy(out, EXPLORER_THIS_PC_SENTINEL);
  } else {
    strncpy(out, app->explorer_path, max - 1);
    out[max - 1] = 0;
  }
}

static void explorer_restore_state(explorer_app_t *app, const char *state) {
  if (strcmp(state, EXPLORER_THIS_PC_SENTINEL) == 0) {
    app->at_this_pc = 1;
    app->explorer_path[0] = 0;
    app->current_phone_folder[0] = 0;
  } else {
    app->at_this_pc = 0;
    strncpy(app->explorer_path, state, 127);
    app->explorer_path[127] = 0;
    if (strcmp(app->explorer_path, "/phone") == 0) {
      app->current_phone_folder[0] = 0;
    }
  }
}

// Record the current location so Back can return to it, and clear forward
// history (a fresh navigation invalidates the forward stack).
static void explorer_record_back(explorer_app_t *app) {
  if (app->nav_back_count >= EXPLORER_HISTORY_DEPTH) {
    // Shift oldest entry out
    for (int i = 1; i < app->nav_back_count; i++)
      strcpy(app->nav_back[i - 1], app->nav_back[i]);
    app->nav_back_count--;
  }
  explorer_save_state(app, app->nav_back[app->nav_back_count], 128);
  app->nav_back_count++;
  app->nav_fwd_count = 0;
}

static void explorer_nav_back(explorer_app_t *app, window_t *win) {
  if (app->nav_back_count <= 0)
    return;
  // Save current location so Forward can return to it
  if (app->nav_fwd_count < EXPLORER_HISTORY_DEPTH) {
    explorer_save_state(app, app->nav_fwd[app->nav_fwd_count], 128);
    app->nav_fwd_count++;
  }
  app->nav_back_count--;
  explorer_restore_state(app, app->nav_back[app->nav_back_count]);
  app->search_active = 0;
  app->search_query[0] = 0;
  app->selected_index = -1;
  explorer_refresh(win);
}

static void explorer_nav_forward(explorer_app_t *app, window_t *win) {
  if (app->nav_fwd_count <= 0)
    return;
  if (app->nav_back_count < EXPLORER_HISTORY_DEPTH) {
    explorer_save_state(app, app->nav_back[app->nav_back_count], 128);
    app->nav_back_count++;
  }
  app->nav_fwd_count--;
  explorer_restore_state(app, app->nav_fwd[app->nav_fwd_count]);
  app->search_active = 0;
  app->search_query[0] = 0;
  app->selected_index = -1;
  explorer_refresh(win);
}

static void build_display_path(explorer_app_t *app, char *out, int max) {
  // Convert /DOCS/PROJECTS to "Documents > Projects"
  if (app->at_this_pc) {
    strcpy(out, "This PC");
    return;
  }
  if (strncmp(app->explorer_path, "/phone", 6) == 0) {
    strcpy(out, "This PC > Phone Storage");
    if (app->explorer_path[6] == '/') {
      strcat(out, " > ");
      if (app->current_phone_folder[0]) {
        strcat(out, app->current_phone_folder);
      } else {
        strcat(out, "Folder");
      }
    }
    return;
  }
  strcpy(out, "Documents"); // Assuming base is documents for the mockup style
  if (app->explorer_path[0] == '/' && app->explorer_path[1] == 0)
    return;
    
  int start = strlen(out);
  char *p = app->explorer_path;
  if (*p == '/')
    p++;
  while (*p) {
    if (start < max - 4) {
      if (*p == '/') {
        strcat(out, " > ");
        start = strlen(out);
      } else {
        out[start++] = *p;
        out[start] = 0;
      }
    }
    p++;
  }
}

// ======================== PINNING ========================

static void explorer_pin_folder(explorer_app_t *app, const char *name, const char *path) {
  if (app->pinned_count >= 8) return;
  // Check if already pinned
  for (int i = 0; i < app->pinned_count; i++) {
    if (strcmp(app->pinned_paths[i], path) == 0) return;
  }
  strcpy(app->pinned_names[app->pinned_count], name);
  strcpy(app->pinned_paths[app->pinned_count], path);
  app->pinned_count++;
}

static void action_pin_selected(void) {
  // Find current explorer app
  window_t *win = active_window;
  explorer_app_t *app = get_explorer_app(win);
  if (!app || app->selected_index < 0) return;

  int slot = -1;
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
    if (app->dir_cache[i].valid && strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
      slot = i; break;
    }
  }
  if (slot == -1) return;

  FileInfo *fi = &app->dir_cache[slot].files[app->selected_index];
  if (!fi->is_dir) {
    explorer_show_popup(app, "Only folders can be pinned");
    return;
  }

  char full_path[160];
  strcpy(full_path, app->explorer_path);
  if (full_path[strlen(full_path)-1] != '/') strcat(full_path, "/");
  strcat(full_path, fi->name);

  explorer_pin_folder(app, fi->name, full_path);
  win->needs_redraw = 1;
}

static void action_copy_selected(void) {
  window_t *win = active_window;
  if (win && win->on_copy) win->on_copy(win);
}

static void action_cut_selected(void) {
  window_t *win = active_window;
  if (win && win->on_cut) win->on_cut(win);
}

static void action_paste_here(void) {
  window_t *win = active_window;
  if (win && win->on_paste) win->on_paste(win, clipboard_paste());
}

static void action_delete_selected(void) {
  window_t *win = active_window;
  explorer_app_t *app = get_explorer_app(win);
  if (!app || app->selected_index < 0) return;
  
  int slot = -1;
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
    if (app->dir_cache[i].valid && strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
      slot = i; break;
    }
  }
  if (slot == -1) return;

  if (strncmp(app->explorer_path, "/phone", 6) == 0) {
    uint32_t handle = app->dir_cache[slot].phone_handles[app->selected_index];
    print_serial("EXPLORER DELETE PHONE: handle=0x");
    char hb[16]; k_itoa_hex(handle, hb); print_serial(hb); print_serial("\n");
    int res = mtp_delete_object(handle);
    if (res == 0) {
      explorer_show_popup(app, "Deleted from phone");
    } else {
      explorer_show_popup(app, "Delete failed!");
    }
    for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) app->dir_cache[i].valid = 0;
    explorer_refresh(win);
    win->needs_redraw = 1;
    return;
  }

  FileInfo *fi = &app->dir_cache[slot].files[app->selected_index];
  char full_path[160];
  strcpy(full_path, (app->explorer_path[0] == 0) ? "/" : app->explorer_path);
  if (full_path[strlen(full_path) - 1] != '/')
    strcat(full_path, "/");
  strcat(full_path, fi->name);

  print_serial("EXPLORER DELETE: path='"); print_serial(full_path); print_serial("'\n");
  int res = fat_delete_recursive(full_path);
  print_serial("EXPLORER DELETE: result=");
  char rb[12]; k_itoa(res, rb); print_serial(rb); print_serial("\n");
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) app->dir_cache[i].valid = 0;
  explorer_refresh(win);
  win->needs_redraw = 1;
}

static void action_properties(void) {
  window_t *win = active_window;
  explorer_app_t *app = get_explorer_app(win);
  if (!app || app->selected_index < 0) return;
  app->dialog_active = 5;
  win->needs_redraw = 1;
}

static void action_new_folder(void) {
  window_t *win = active_window;
  explorer_app_t *app = get_explorer_app(win);
  if (!app) return;
  app->dialog_active = 1;
  app->dialog_input[0] = 0;
  app->dialog_cursor = 0;
  win->needs_redraw = 1;
}

static void action_refresh_view(void) {
  window_t *win = active_window;
  if (win) {
    explorer_app_t *app = get_explorer_app(win);
    if (app) {
      if (strncmp(app->explorer_path, "/phone", 6) == 0) {
        mtp_close_session();
        app->phone_locked = 0;
      }
      for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) app->dir_cache[i].valid = 0;
      explorer_refresh(win);
    }
  }
}

static void action_rename_selected(void) {
  window_t *win = active_window;
  explorer_app_t *app = get_explorer_app(win);
  if (!app) return;
  
  int slot = -1;
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
    if (app->dir_cache[i].valid && strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
      slot = i; break;
    }
  }
  if (slot == -1 || app->selected_index < 0) return;
  
  app->dialog_active = 4;
  strcpy(app->dialog_input, app->dir_cache[slot].files[app->selected_index].name);
  app->dialog_cursor = strlen(app->dialog_input);
  win->needs_redraw = 1;
}

static void mtp_uint_to_str(uint32_t num, char *s) {
  if (num == 0) {
    s[0] = '0';
    s[1] = 0;
    return;
  }
  char buf[16];
  int i = 0;
  while (num > 0) {
    buf[i++] = (num % 10) + '0';
    num /= 10;
  }
  for (int j = 0; j < i; j++) {
    s[j] = buf[i - 1 - j];
  }
  s[i] = 0;
}

static uint32_t mtp_str_to_uint(const char *s) {
  uint32_t res = 0;
  while (*s >= '0' && *s <= '9') {
    res = res * 10 + (uint32_t)(*s - '0');
    s++;
  }
  return res;
}

static uint32_t explorer_get_phone_handle_from_path(const char *path) {
  if (!path || strncmp(path, "/phone", 6) != 0) return 0;
  if (path[6] != '/') return 0;
  const char *last_seg = path + 7;
  for (int p = 7; path[p]; p++) {
    if (path[p] == '/') last_seg = path + p + 1;
  }
  return mtp_str_to_uint(last_seg);
}

static void explorer_sort_cache(explorer_app_t *app, int slot) {
  if (slot < 0 || slot >= EXPLORER_CACHE_SIZE) return;
  int count = app->dir_cache[slot].count;
  FileInfo *files = app->dir_cache[slot].files;
  
  for (int i = 0; i < count - 1; i++) {
    for (int j = 0; j < count - i - 1; j++) {
      int swap = 0;
      if (files[j].is_dir != files[j+1].is_dir) {
        swap = files[j].is_dir ? 0 : 1;
      } else {
        if (app->sort_mode == 0) { // By name
          swap = (strcmp(files[j].name, files[j+1].name) > 0);
        } else { // By size
          swap = (files[j].size < files[j+1].size);
        }
      }
      if (swap) {
        FileInfo tmp = files[j];
        files[j] = files[j+1];
        files[j+1] = tmp;

        uint32_t thandle = app->dir_cache[slot].phone_handles[j];
        app->dir_cache[slot].phone_handles[j] = app->dir_cache[slot].phone_handles[j+1];
        app->dir_cache[slot].phone_handles[j+1] = thandle;

        char tname[64];
        memcpy(tname, app->dir_cache[slot].full_names[j], 64);
        memcpy(app->dir_cache[slot].full_names[j], app->dir_cache[slot].full_names[j+1], 64);
        memcpy(app->dir_cache[slot].full_names[j+1], tname, 64);
      }
    }
  }
}

// ======================== SEARCH ========================
static void explorer_search_recursive(explorer_app_t *app, const char *path,
                                      const char *query) {
  if (app->search_count >= MAX_SEARCH_RESULTS)
    return;

  int fd = vfs_open(path, 0); // O_RDONLY
  if (fd < 0)
    return;

  int i = 0;
  vfs_dentry_t *node;
  while ((node = vfs_readdir(fd, i++))) {
    if (strcmp(node->name, ".") == 0 || strcmp(node->name, "..") == 0) {
      if (node->inode && node->inode->refcount > 0) node->inode->refcount--;
      kfree(node);
      continue;
    }

    // Match?
    if (strcasestr(node->name, query)) {
      search_result_t *res = &app->search_results[app->search_count++];
      strncpy(res->name, node->name, 31);
      res->name[31] = 0;
      res->is_dir = (node->inode && (node->inode->mode & VFS_DIRECTORY)) ? 1 : 0;
      res->size = node->inode ? node->inode->size : 0;

      // Build full path
      strcpy(res->full_path, path);
      if (res->full_path[strlen(res->full_path) - 1] != '/')
        strcat(res->full_path, "/");
      strcat(res->full_path, node->name);

      if (app->search_count >= MAX_SEARCH_RESULTS) {
        if (node->inode && node->inode->refcount > 0) node->inode->refcount--;
        kfree(node);
        break;
      }
    }

    // Recurse?
    if (node->inode && (node->inode->mode & VFS_DIRECTORY)) {
      char sub[256];
      strcpy(sub, path);
      if (sub[strlen(sub) - 1] != '/')
        strcat(sub, "/");
      strcat(sub, node->name);
      if (node->inode && node->inode->refcount > 0) node->inode->refcount--;
      kfree(node);
      explorer_search_recursive(app, sub, query);
    } else {
      if (node->inode && node->inode->refcount > 0) node->inode->refcount--;
      kfree(node);
    }

    if (app->search_count >= MAX_SEARCH_RESULTS)
      break;
  }

  vfs_close(fd);
}

static void explorer_do_search(explorer_app_t *app) {
  if (strlen(app->search_query) < 1) {
    app->search_active = 0;
    return;
  }
  app->search_count = 0;
  app->search_active = 1;
  explorer_search_recursive(app, "/", app->search_query);
  app->selected_index = -1;
  app->scroll_offset = 0;
  WIN_DIRTY(app->win);
}

// ======================== REFRESH ========================

void explorer_refresh(window_t *win) {
  explorer_app_t *app = get_explorer_app(win);
  if (!app)
    return;

  // If already actively streaming MTP for the same directory, let it continue
  if (app->mtp_async_active) {
    if (strcmp(app->explorer_path, app->mtp_async_path) == 0) {
      return;
    }
    // User navigated away from the directory being streamed: cancel previous stream
    if (app->mtp_async_handles) {
      kfree(app->mtp_async_handles);
      app->mtp_async_handles = NULL;
    }
    app->mtp_async_active = 0;
    app->is_refreshing = 0;
  }

  if (app->is_refreshing)
    return;
  app->is_refreshing = 1;

  char current_expected_path[128];
  strncpy(current_expected_path, app->explorer_path, 127);
  current_expected_path[127] = 0;

  if (app->at_this_pc) {
    if (app->mtp_async_handles) {
      kfree(app->mtp_async_handles);
      app->mtp_async_handles = NULL;
    }
    app->mtp_async_active = 0;
    app->selected_index = -1;
    app->scroll_offset = 0;
    win->scroll_position = 0;
    win->needs_redraw = 1;
    WIN_DIRTY(win);
    app->is_refreshing = 0;
    return;
  }

  // Check multi-dir cache
  int cache_slot = -1;
  int empty_slot = -1;
  int lru_slot = -1;
  uint32_t oldest = 0xFFFFFFFF;

  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
    if (app->dir_cache[i].valid) {
      if (strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
        cache_slot = i;
        break;
      }
      if (app->dir_cache[i].last_used < oldest) {
        oldest = app->dir_cache[i].last_used;
        lru_slot = i;
      }
    } else {
      if (empty_slot == -1) {
        empty_slot = i;
      }
    }
  }

  if (cache_slot != -1) {
    // Cache Hit - instant directory load from memory with zero I/O!
    app->dir_cache[cache_slot].last_used = ++app->explorer_access_counter;
    app->is_refreshing = 0;
  } else {
    // Cache Miss - pick unused empty slot first, or evict oldest LRU slot
    if (empty_slot != -1) {
      cache_slot = empty_slot;
    } else if (lru_slot != -1) {
      cache_slot = lru_slot;
    } else {
      cache_slot = 0;
    }
    if (strncmp(app->explorer_path, "/phone", 6) == 0) {
      uint32_t parent = 0;
      if (app->explorer_path[6] == '/') {
        char *last_seg = app->explorer_path + 7;
        for (int p = 7; app->explorer_path[p]; p++) {
          if (app->explorer_path[p] == '/') last_seg = app->explorer_path + p + 1;
        }
        parent = mtp_str_to_uint(last_seg);
      }

      // Pre-initialize cache slot for progressive display
      strncpy(app->dir_cache[cache_slot].path, app->explorer_path, 127);
      app->dir_cache[cache_slot].path[127] = 0;
      app->dir_cache[cache_slot].count = 0;
      app->dir_cache[cache_slot].valid = 1;
      app->dir_cache[cache_slot].last_used = ++app->explorer_access_counter;
      win->needs_redraw = 1;
      WIN_DIRTY(win);

      uint32_t *handles = NULL;
      int count = 0;
      uint32_t st_id = 0;
      int stream_res = mtp_fetch_handles(parent, &handles, &count, &st_id);

      if (stream_res < 0) {
        app->dir_cache[cache_slot].valid = 0;
        if (stream_res == -2) {
          app->phone_locked = 1;
          explorer_show_popup(app, "Unlock phone & tap Allow");
        }
        app->is_refreshing = 0;
      } else if (count == 0) {
        app->phone_locked = 0;
        app->dir_cache[cache_slot].count = 0;
        app->dir_cache[cache_slot].valid = 1;
        app->is_refreshing = 0;
      } else {
        // Start async incremental loading - main loop will tick 2 items per frame
        app->phone_locked = 0;
        app->mtp_async_active = 1;
        app->mtp_async_slot = cache_slot;
        app->mtp_async_index = 0;
        app->mtp_async_total = (count < EXPLORER_MAX_ITEMS) ? count : EXPLORER_MAX_ITEMS;
        app->mtp_async_storage_id = st_id;
        app->mtp_async_parent_handle = parent;
        app->mtp_async_handles = handles;
        strncpy(app->mtp_async_path, app->explorer_path, 127);
        app->mtp_async_path[127] = 0;
        app->is_refreshing = 1; // Kept active so UI shows "loading..." until completed
      }
    } else {
      app->dir_cache[cache_slot].count =
          fs_list_files(app->explorer_path, app->dir_cache[cache_slot].files, EXPLORER_MAX_ITEMS);
      for (int k = 0; k < app->dir_cache[cache_slot].count; k++) {
        strncpy(app->dir_cache[cache_slot].full_names[k], app->dir_cache[cache_slot].files[k].name, 63);
        app->dir_cache[cache_slot].full_names[k][63] = 0;
      }
      strncpy(app->dir_cache[cache_slot].path, app->explorer_path, 127);
      app->dir_cache[cache_slot].path[127] = 0;
      app->dir_cache[cache_slot].valid = 1;
      app->dir_cache[cache_slot].last_used = ++app->explorer_access_counter;
      app->is_refreshing = 0;
    }
  }

  if (!app->mtp_async_active) {
    explorer_sort_cache(app, cache_slot);
    app->is_refreshing = 0;
  }

  app->selected_index = -1;
  app->scroll_offset = 0;
  win->scroll_position = 0;
  win->needs_redraw = 1;
  WIN_DIRTY(win);

  // If path changed during handling, trigger refresh for new destination
  if (strcmp(app->explorer_path, current_expected_path) != 0) {
    app->is_refreshing = 0;
    explorer_refresh(win);
  }
}

void explorer_update(window_t *win) {
  explorer_app_t *app = get_explorer_app(win);
  if (!app || !app->mtp_async_active)
    return;

  // Abort if path changed
  if (strcmp(app->explorer_path, app->mtp_async_path) != 0) {
    if (app->mtp_async_handles) {
      kfree(app->mtp_async_handles);
      app->mtp_async_handles = NULL;
    }
    app->mtp_async_active = 0;
    app->is_refreshing = 0;
    return;
  }

  int slot = app->mtp_async_slot;
  if (slot < 0 || slot >= EXPLORER_CACHE_SIZE) {
    if (app->mtp_async_handles) {
      kfree(app->mtp_async_handles);
      app->mtp_async_handles = NULL;
    }
    app->mtp_async_active = 0;
    app->is_refreshing = 0;
    return;
  }

  // Fetch 2 items per tick to guarantee butter-smooth 60fps pacing
  int batch = 2;
  for (int b = 0; b < batch && app->mtp_async_index < app->mtp_async_total; b++) {
    int i = app->mtp_async_index;
    int out_idx = app->dir_cache[slot].count;
    if (out_idx >= EXPLORER_MAX_ITEMS)
      break;

    uint32_t handle = app->mtp_async_handles[i];
    mtp_object_entry_t entry;
    if (mtp_fetch_single_object_info(handle, app->mtp_async_storage_id, &entry) == 0) {
      strncpy(app->dir_cache[slot].files[out_idx].name, entry.name, 31);
      app->dir_cache[slot].files[out_idx].name[31] = 0;
      app->dir_cache[slot].files[out_idx].size = (int)entry.size_bytes;
      app->dir_cache[slot].files[out_idx].is_dir = entry.is_dir;
      app->dir_cache[slot].files[out_idx].is_symlink = 0;
      app->dir_cache[slot].phone_handles[out_idx] = entry.handle;
      strncpy(app->dir_cache[slot].full_names[out_idx], entry.name, 63);
      app->dir_cache[slot].full_names[out_idx][63] = 0;
      app->dir_cache[slot].count = out_idx + 1;
      app->dir_cache[slot].valid = 1;
    }
    app->mtp_async_index++;
  }

  win->needs_redraw = 1;
  WIN_DIRTY(win);
  extern int ui_dirty;
  ui_dirty = 1;

  if (app->mtp_async_index >= app->mtp_async_total || app->mtp_async_index >= EXPLORER_MAX_ITEMS) {
    // All items fetched! Sort directory and complete refresh
    explorer_sort_cache(app, slot);
    if (app->mtp_async_handles) {
      kfree(app->mtp_async_handles);
      app->mtp_async_handles = NULL;
    }
    app->mtp_async_active = 0;
    app->is_refreshing = 0;
    win->needs_redraw = 1;
    WIN_DIRTY(win);
  }
}

void explorer_tick_all(void) {
  extern int window_count;
  extern int window_z_order[];
  extern window_t windows[];

  for (int i = 0; i < window_count; i++) {
    int idx = window_z_order[i];
    if (idx >= 0 && idx < 32 && windows[idx].id != 0 && windows[idx].app_type == 5 && windows[idx].user_data) {
      explorer_app_t *app = (explorer_app_t *)windows[idx].user_data;
      if (app && app->mtp_async_active) {
        explorer_update(&windows[idx]);
        break; // Only service one MTP device stream per frame
      }
    }
  }
}

// ======================== DRAWING UI ========================

static void draw_sidebar(window_t *win) {
  int fs = ui_get_font_scale();
  explorer_app_t *app = get_explorer_app(win);
  if (!app) return;
  int h = win->height;
  
  winmgr_fill_rect(win, 0, EXPLORER_TITLEBAR_H, get_sidebar_width(), h - EXPLORER_TITLEBAR_H, COL_SIDEBAR_BG);
  winmgr_fill_rect(win, get_sidebar_width() - 1, EXPLORER_TITLEBAR_H, 1, h - EXPLORER_TITLEBAR_H, COL_DIVIDER);

  int phone_conn = mtp_is_connected();
  const char* dev_items[4] = {"My Computer", "Local Disk (C:)", "Phone Storage", NULL};
  const char* dev_icons[4] = {"\xF0\x9F\x92\xBB", "\xF0\x9F\x92\xBD", "\xF0\x9F\x93\xB1", NULL};

  struct { const char* section; const char* items[4]; const char* icons[4]; int count; } menu[] = {
    {"FAVORITES", {"Home", "Documents", "Downloads", "Pictures"}, {"\xF0\x9F\x8F\xA0", "\xF0\x9F\x93\x84", "\xF0\x9F\x93\xA5", "\xF0\x9F\x96\xBC"}, 4},
    {"DEVICES", {dev_items[0], dev_items[1], dev_items[2], dev_items[3]}, {dev_icons[0], dev_icons[1], dev_icons[2], dev_icons[3]}, 3}
  };

  int y = EXPLORER_HEADER_Y + 8;
  int sel_idx = 0;
  
  for (int s = 0; s < 2; s++) {
    winmgr_draw_text(win, 12, y, menu[s].section, COL_TEXT_MUTED);
    y += fs + 12;
    
    for (int i = 0; i < menu[s].count; i++) {
        if (sel_idx == app->sidebar_sel) {
            winmgr_draw_rounded_rect_ex(win, 8, y - 6, get_sidebar_width() - 16, (fs + 14), COL_CARD_SEL, 0, 0, 6);
        } else if (sel_idx == app->hovered_sidebar) {
            winmgr_draw_rounded_rect_ex(win, 8, y - 6, get_sidebar_width() - 16, (fs + 14), COL_CARD_HOVER, 0, 0, 6);
        }
        
        // Draw icon then text
        uint32_t text_col = COL_TEXT_WHT;
        if (s == 1 && i == 2 && !phone_conn) {
            text_col = COL_TEXT_MUTED;
        }
        winmgr_draw_text(win, 15, y, menu[s].icons[i], text_col);
        winmgr_draw_text(win, 40, y, menu[s].items[i], text_col);
        y += fs + 18;
        sel_idx++;
    }
    y += 10;
  }
}

// Card 1: Traffic lights + app name in a fixed-size, full-width container.
// Reserved so the content below never overlaps it.
static void draw_titlebar(window_t *win) {
  int fs = ui_get_font_scale();
  int w = win->width;

  // Container background (full width, fixed height) - subtle vertical gradient
  winmgr_fill_rect_gradient_v(win, 0, 0, w, EXPLORER_TITLEBAR_H, 0xFF1A1A24, COL_SIDEBAR_BG);
  winmgr_fill_rect(win, 0, EXPLORER_TITLEBAR_H - 1, w, 1, COL_DIVIDER);

  // Traffic lights (macOS style, left) - drawn at the SAME coordinates the
  // window manager hit-tests (window.c:1339-1366), so close/min/max work.
  int btn_y = 14;
  int btn_sz = 12;
  int btn_spacing = 8;
  int start_x = 12;

  // Red / Close
  uint32_t close_col = (win->hover_btn == 3) ? 0xFFFF6666 : 0xFFFF5F57;
  winmgr_draw_circle_solid(win, start_x + btn_sz/2, btn_y + btn_sz/2, btn_sz/2, close_col);
  if (win->hover_btn == 3)
    winmgr_draw_text(win, start_x + 3, btn_y + 1, "x", 0x80000000);

  // Yellow / Minimize
  uint32_t min_col = (win->hover_btn == 1) ? 0xFFFFFF00 : 0xFFFEBC2E;
  winmgr_draw_circle_solid(win, start_x + btn_sz + btn_spacing + btn_sz/2, btn_y + btn_sz/2, btn_sz/2, min_col);
  if (win->hover_btn == 1)
    winmgr_draw_text(win, start_x + btn_sz + btn_spacing + 3, btn_y + 1, "-", 0x80000000);

  // Green / Maximize
  uint32_t max_col = (win->hover_btn == 2) ? 0xFF00FF00 : 0xFF28C840;
  winmgr_draw_circle_solid(win, start_x + (btn_sz + btn_spacing)*2 + btn_sz/2, btn_y + btn_sz/2, btn_sz/2, max_col);
  if (win->hover_btn == 2)
    winmgr_draw_text(win, start_x + (btn_sz + btn_spacing)*2 + 3, btn_y + 1, "+", 0x80000000);

  // App name (centered, slightly larger)
  int tfs = fs + 2;
  int tw = ui_measure_text_width("EXPLORER", tfs);
  ui_draw_text_scaled(win, (w - tw) / 2, (EXPLORER_TITLEBAR_H - tfs) / 2, "EXPLORER", COL_TEXT_WHT, tfs);
}

static void draw_header(window_t *win) {
  int fs = ui_get_font_scale();
  explorer_app_t *app = get_explorer_app(win);
  if (!app) return;
  int w = win->width;

  // Search Bar (right side of Card 2, below the titlebar container)
  int sw = 200;
  int sx = w - sw - 15;
  int sy = EXPLORER_NAV_Y + (EXPLORER_NAV_H - 28) / 2;
  winmgr_draw_rounded_rect_ex(win, sx, sy, sw, 28, COL_ADDR_BG, 1,
                              app->search_focus ? COL_ACCENT : COL_ADDR_EDGE, 8);

  if (strlen(app->search_query) == 0 && !app->search_focus) {
    winmgr_draw_text(win, sx + 10, sy + 7, "Search files...", COL_TEXT_MUTED);
  } else {
    winmgr_draw_text_mono(win, sx + 10, sy + 7, app->search_query, COL_TEXT_WHT);
    if (app->search_focus) {
      int cur_x = sx + 10 + winmgr_measure_text_mono(app->search_query);
      winmgr_fill_rect(win, cur_x, sy + 7, 2, fs, COL_TEXT_WHT);
    }
  }
}

// Draw a chevron arrow icon with lines (dir: 0=left, 1=right, 2=up)
static void draw_nav_arrow(window_t *win, int cx, int cy, int size, uint32_t color, int dir) {
  if (dir == 0) { // left
    winmgr_draw_line(win, cx + size, cy - size, cx, cy, color);
    winmgr_draw_line(win, cx, cy, cx + size, cy + size, color);
  } else if (dir == 1) { // right
    winmgr_draw_line(win, cx - size, cy - size, cx, cy, color);
    winmgr_draw_line(win, cx, cy, cx - size, cy + size, color);
  } else { // up
    winmgr_draw_line(win, cx - size, cy + size, cx, cy, color);
    winmgr_draw_line(win, cx, cy, cx + size, cy + size, color);
  }
}

static void draw_navigation_toolbar(window_t *win) {
  explorer_app_t *app = get_explorer_app(win);
  if (!app) return;
  int fs = ui_get_font_scale();
  int w = win->width;

  // Card 2 container (full width, fixed height) - arrows + current path
  winmgr_fill_rect(win, 0, EXPLORER_NAV_Y, w, EXPLORER_NAV_H, COL_TOOLBAR_BG);
  winmgr_fill_rect(win, 0, EXPLORER_NAV_Y + EXPLORER_NAV_H - 1, w, 1, COL_DIVIDER);

  int ax = EXPLORER_NAV_PAD;
  int bs = 28;   // icon button size
  int gap = 6;
  int by = EXPLORER_NAV_Y + (EXPLORER_NAV_H - bs) / 2;
  int cy = by + bs / 2;
  int ar = 7;
  int hover = app->nav_hover;

  // Back button
  uint32_t back_en = (app->nav_back_count > 0);
  winmgr_draw_rounded_rect_ex(win, ax, by, bs, bs, (hover == 0) ? COL_CARD_HOVER : COL_ADDR_BG, 1, COL_ADDR_EDGE, 6);
  draw_nav_arrow(win, ax + bs/2, cy, ar,
                 back_en ? ((hover == 0) ? COL_ACCENT : COL_TEXT_WHT) : COL_TEXT_MUTED, 0);

  // Forward button
  int fx = ax + bs + gap;
  uint32_t fwd_en = (app->nav_fwd_count > 0);
  winmgr_draw_rounded_rect_ex(win, fx, by, bs, bs, (hover == 1) ? COL_CARD_HOVER : COL_ADDR_BG, 1, COL_ADDR_EDGE, 6);
  draw_nav_arrow(win, fx + bs/2, cy, ar,
                 fwd_en ? ((hover == 1) ? COL_ACCENT : COL_TEXT_WHT) : COL_TEXT_MUTED, 1);

  // Up button
  int ux = fx + bs + gap;
  winmgr_draw_rounded_rect_ex(win, ux, by, bs, bs, (hover == 2) ? COL_CARD_HOVER : COL_ADDR_BG, 1, COL_ADDR_EDGE, 6);
  draw_nav_arrow(win, ux + bs/2, cy, ar, (hover == 2) ? COL_ACCENT : COL_TEXT_WHT, 2);

  // Current directory path field (same card, fills remaining width)
  int pbx = ux + bs + gap;
  int pbe = w - 230; // Room for the search bar
  if (pbe < pbx + 60)
    pbe = pbx + 60;
  int pbw = pbe - pbx;
  int pby = EXPLORER_NAV_Y + (EXPLORER_NAV_H - 28) / 2;
  winmgr_draw_rounded_rect_ex(win, pbx, pby, pbw, 28, COL_ADDR_BG, 1, COL_ADDR_EDGE, 8);

  char path_display[128];
  if (app->at_this_pc) {
    strcpy(path_display, "This PC");
  } else if (strncmp(app->explorer_path, "/phone", 6) == 0) {
    strcpy(path_display, "This PC > Galaxy Phone");
    if (app->explorer_path[6] == '/') {
      strcat(path_display, " > ");
      if (app->current_phone_folder[0]) {
        strcat(path_display, app->current_phone_folder);
      } else {
        strcat(path_display, "Folder");
      }
    }
  } else {
    strcpy(path_display, "C: ");
    strcat(path_display, app->explorer_path);
  }

  // Truncate path so it never spills over the card
  int avail = pbw - 42;
  if (avail < 16)
    avail = 16;
  int tw = ui_measure_text_width(path_display, fs);
  if (tw > avail) {
    int len = strlen(path_display);
    if (len > 1) {
      int per = tw / len;
      if (per < 1)
        per = 1;
      int keep = (avail - ui_measure_text_width("...", fs)) / per;
      if (keep < 0)
        keep = 0;
      if (keep > len)
        keep = len;
      char tmp[128];
      int k;
      for (k = 0; k < keep && k < 124; k++)
        tmp[k] = path_display[k];
      tmp[k] = 0;
      strcat(tmp, "...");
      strcpy(path_display, tmp);
    }
  }

  winmgr_draw_text(win, pbx + 10, pby + 7, "\xF0\x9F\x93\x81", COL_ACCENT);
  winmgr_draw_text(win, pbx + 35, pby + 7, path_display, COL_TEXT_WHT);
}

static void draw_column_headers(window_t *win) {
  int tx = get_sidebar_width();
  int ty = EXPLORER_HEADER_Y;
  int w = win->width - tx;
  
  winmgr_fill_rect(win, tx, ty, w, EXPLORER_HEADER_H, COL_SIDEBAR_BG);
  winmgr_fill_rect(win, tx, ty + EXPLORER_HEADER_H - 1, w, 1, COL_DIVIDER);
  
  winmgr_draw_text(win, tx + 60, ty + 4, "Name", COL_TEXT_MUTED);
  int right_x = tx + w - 242;
  if (right_x > tx + 200) {
    winmgr_draw_text(win, right_x, ty + 4, "Date modified / Size", COL_TEXT_MUTED);
  }
}

static void get_file_type_and_icon(FileInfo *fi, const char *full_name, const uint32_t **out_icon_48, const char **out_type_desc) {
  if (fi->is_dir) {
    if (strncmp(fi->name, "Local Disk", 10) == 0 || strncmp(fi->name, "Ram Disk", 8) == 0 || strncmp(fi->name, "Phone Storage", 13) == 0) {
      *out_icon_48 = icon_drive_48;
      *out_type_desc = "Local Disk";
    } else {
      *out_icon_48 = icon_folder_48;
      *out_type_desc = "Folder";
    }
    return;
  }
  
  if (fi->is_symlink) {
    *out_icon_48 = icon_file_48;
    *out_type_desc = "Shortcut";
    return;
  }
  
  const char *check_name = (full_name && full_name[0]) ? full_name : fi->name;
  int len = strlen(check_name);
  if (len >= 4) {
    char ext[8];
    int dot_idx = -1;
    for (int k = len - 1; k >= 0 && k >= len - 6; k--) {
      if (check_name[k] == '.') {
        dot_idx = k;
        break;
      }
    }
    if (dot_idx >= 0) {
      int elen = 0;
      for (int k = dot_idx; k < len && elen < 7; k++) {
        char c = check_name[k];
        ext[elen++] = (c >= 'a' && c <= 'z') ? (c - 32) : c;
      }
      ext[elen] = 0;
      
      if (strcmp(ext, ".PDF") == 0) {
        *out_icon_48 = icon_pdf_48;
        *out_type_desc = "PDF Document";
        return;
      } else if (strcmp(ext, ".PNG") == 0 || strcmp(ext, ".JPG") == 0 || strcmp(ext, ".BMP") == 0 || strcmp(ext, ".JPEG") == 0 || strcmp(ext, ".RAW") == 0) {
        *out_icon_48 = icon_image_48;
        *out_type_desc = "Image File";
        return;
      } else if (strcmp(ext, ".MP4") == 0 || strcmp(ext, ".MPG") == 0 || strcmp(ext, ".AVI") == 0 || strcmp(ext, ".MKV") == 0) {
        *out_icon_48 = icon_video_48;
        *out_type_desc = "Media File";
        return;
      } else if (strcmp(ext, ".APP") == 0 || strcmp(ext, ".EXE") == 0 || strcmp(ext, ".BIN") == 0) {
        *out_icon_48 = icon_app_48;
        *out_type_desc = "Application";
        return;
      } else if (strcmp(ext, ".PPT") == 0 || strcmp(ext, ".PPTX") == 0 || strcmp(ext, ".DECK") == 0) {
        *out_icon_48 = icon_file_48;
        *out_type_desc = "Presentation";
        return;
      } else if (strcmp(ext, ".TXT") == 0 || strcmp(ext, ".LOG") == 0 || strcmp(ext, ".MD") == 0 || strcmp(ext, ".C") == 0 || strcmp(ext, ".H") == 0) {
        *out_icon_48 = icon_file_48;
        *out_type_desc = "Text Document";
        return;
      }
    }
  }
  
  *out_icon_48 = icon_file_48;
  *out_type_desc = "File";
}

static void format_file_size_str(FileInfo *fi, char *out, int max_len) {
  (void)max_len;
  if (fi->is_dir) {
    out[0] = 0;
    return;
  }
  
  if (fi->size >= 1024 * 1024) {
    uint32_t mb = fi->size / (1024 * 1024);
    uint32_t frac = ((fi->size % (1024 * 1024)) * 100) / (1024 * 1024);
    char buf_int[16], buf_frac[16];
    k_itoa(mb, buf_int);
    k_itoa(frac, buf_frac);
    strcpy(out, "Size: ");
    strcat(out, buf_int);
    strcat(out, ".");
    if (frac < 10) strcat(out, "0");
    strcat(out, buf_frac);
    strcat(out, " MB");
  } else if (fi->size >= 1024) {
    uint32_t kb = fi->size / 1024;
    uint32_t frac = ((fi->size % 1024) * 10) / 1024;
    char buf_int[16], buf_frac[16];
    k_itoa(kb, buf_int);
    k_itoa(frac, buf_frac);
    strcpy(out, "Size: ");
    strcat(out, buf_int);
    if (kb < 10 && frac > 0) {
      strcat(out, ".");
      strcat(out, buf_frac);
    }
    strcat(out, " KB");
  } else if (fi->size > 0) {
    char buf_int[16];
    k_itoa(fi->size, buf_int);
    strcpy(out, "Size: ");
    strcat(out, buf_int);
    strcat(out, " B");
  } else {
    strcpy(out, "Size: 0 KB");
  }
}

static void format_file_date_str(FileInfo *fi, char *out, int max_len) {
  (void)fi;
  rtc_time_t t;
  rtc_read(&t);
  
  int year = t.year;
  if (year < 100) year += 2000;
  if (year < 2024 || year > 2099) year = 2026;
  int month = t.month;
  if (month < 1 || month > 12) month = 9;
  int day = t.day;
  if (day < 1 || day > 31) day = 25;
  int hour = t.hour;
  if (hour > 23) hour = 12;
  int minute = t.minute;
  if (minute > 59) minute = 0;
  
  char buf[48];
  char tmp[16];
  strcpy(buf, "Date modified: ");
  
  if (day < 10) strcat(buf, "0");
  k_itoa(day, tmp); strcat(buf, tmp);
  strcat(buf, "-");
  
  if (month < 10) strcat(buf, "0");
  k_itoa(month, tmp); strcat(buf, tmp);
  strcat(buf, "-");
  
  k_itoa(year, tmp); strcat(buf, tmp);
  strcat(buf, " ");
  
  if (hour < 10) strcat(buf, "0");
  k_itoa(hour, tmp); strcat(buf, tmp);
  strcat(buf, ":");
  
  if (minute < 10) strcat(buf, "0");
  k_itoa(minute, tmp); strcat(buf, tmp);
  
  strncpy(out, buf, max_len - 1);
  out[max_len - 1] = 0;
}

static void draw_file_list_row(window_t *win, FileInfo *fi, const char *full_name, int x, int y, int w, int h, int selected, int hovered, int drag_hover) {
    if (drag_hover) {
        winmgr_draw_rounded_rect_ex(win, x + 6, y + 2, w - 12, h - 4, 0xFF18324F, 1, COL_ACCENT, 6);
    } else if (selected) {
        winmgr_draw_rounded_rect_ex(win, x + 6, y + 2, w - 12, h - 4, 0xFF242636, 1, 0xFF3D4258, 6);
    } else if (hovered) {
        winmgr_draw_rounded_rect_ex(win, x + 6, y + 2, w - 12, h - 4, 0xFF1C1D28, 1, 0xFF2A2D3C, 6);
    }

    // Determine icon and type
    const uint32_t *icon_data = icon_file_48;
    const char *type_desc = "File";
    get_file_type_and_icon(fi, full_name, &icon_data, &type_desc);

    // Render large 32x32 icon centered vertically
    int icon_sz = 32;
    int icon_x = x + 16;
    int icon_y = y + (h - icon_sz) / 2;
    draw_bitmap_argb_scaled(win, icon_x, icon_y, icon_sz, icon_sz, 48, 48, icon_data);

    // Display name: prefer full_name if available
    const char *name_ptr = (full_name && full_name[0]) ? full_name : fi->name;

    // Right-aligned metadata columns (Date modified & Size)
    int right_w = 230;
    int right_x = x + w - right_w - 12;
    int name_x = icon_x + icon_sz + 12; // x + 60

    if (right_x < name_x + 120) {
        right_x = name_x + 120;
    }

    // Truncate name if it extends past right_x
    char name_display[80];
    int max_name_w = right_x - name_x - 16;
    if (max_name_w < 50) max_name_w = 50;
    int fs = ui_get_font_scale();
    int nw = ui_measure_text_width(name_ptr, fs);
    if (nw > max_name_w) {
        int len = strlen(name_ptr);
        int per = nw / (len > 0 ? len : 1);
        if (per < 1) per = 1;
        int keep = (max_name_w - ui_measure_text_width("...", fs)) / per;
        if (keep < 0) keep = 0;
        if (keep > len) keep = len;
        if (keep > 70) keep = 70;
        strncpy(name_display, name_ptr, keep);
        name_display[keep] = 0;
        strcat(name_display, "...");
    } else {
        strncpy(name_display, name_ptr, 79);
        name_display[79] = 0;
    }

    // Line 1: Primary File Name (Prominent, crisp white, bold)
    int line1_y = y + 8;
    winmgr_draw_text(win, name_x, line1_y, name_display, COL_TEXT_WHT);
    winmgr_draw_text(win, name_x + 1, line1_y, name_display, COL_TEXT_WHT);

    // Line 2: Secondary detail (Type: Application / Folder / etc.)
    char sub_text[64];
    if (fi->is_dir) {
        if (strncmp(fi->name, "Local Disk", 10) == 0 || strncmp(fi->name, "Ram Disk", 8) == 0 || strncmp(fi->name, "Phone Storage", 13) == 0) {
            strcpy(sub_text, "Drive");
        } else {
            strcpy(sub_text, "Folder");
        }
    } else {
        strcpy(sub_text, "Type: ");
        strcat(sub_text, type_desc);
    }
    int line2_y = y + 29;
    winmgr_draw_text(win, name_x, line2_y, sub_text, COL_TEXT_MUTED);

    // Right Column Line 1: Date modified
    char date_buf[48];
    format_file_date_str(fi, date_buf, sizeof(date_buf));
    winmgr_draw_text(win, right_x, line1_y, date_buf, COL_TEXT_MUTED);

    // Right Column Line 2: Size
    char size_buf[32];
    format_file_size_str(fi, size_buf, sizeof(size_buf));
    if (size_buf[0]) {
        winmgr_draw_text(win, right_x, line2_y, size_buf, COL_TEXT_MUTED);
    }
}


static void draw_file_list(window_t *win) {
  explorer_app_t *app = get_explorer_app(win);
  if (!app) return;
  int w = win->width;
  int content_y = EXPLORER_CONTENT_Y;
  int content_h = EXPLORER_CONTENT_H(win->height);
  int content_x = get_sidebar_width();

  winmgr_fill_rect(win, content_x, content_y, w - content_x, content_h, COL_CONTENT_BG);

  if (app->at_this_pc) {
    win->max_scroll = 0;
    FileInfo c_drive;
    strcpy(c_drive.name, "Local Disk (C:)");
    c_drive.is_dir = 1;
    c_drive.size = 0;
    draw_file_list_row(win, &c_drive, NULL, content_x, content_y, w - content_x, EXPLORER_ROW_H,
                       (app->selected_index == 0), (app->hovered_index == 0), 0);
                       
    FileInfo r_drive;
    strcpy(r_drive.name, "Ram Disk (R:)");
    r_drive.is_dir = 1;
    r_drive.size = 0;
    draw_file_list_row(win, &r_drive, NULL, content_x, content_y + EXPLORER_ROW_H, w - content_x, EXPLORER_ROW_H,
                       (app->selected_index == 1), (app->hovered_index == 1), 0);

    FileInfo p_drive;
    if (mtp_is_connected()) {
      strcpy(p_drive.name, "Phone Storage (Galaxy M35)");
    } else {
      strcpy(p_drive.name, "Phone Storage (Not Connected)");
    }
    p_drive.is_dir = 1;
    p_drive.size = 0;
    draw_file_list_row(win, &p_drive, NULL, content_x, content_y + EXPLORER_ROW_H * 2, w - content_x, EXPLORER_ROW_H,
                       (app->selected_index == 2), (app->hovered_index == 2), 0);
    return;
  }

  int slot = -1;
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
    if (app->dir_cache[i].valid && strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
      slot = i; break;
    }
  }

  if (slot == -1 || app->dir_cache[slot].count == 0) {
    win->max_scroll = 0;
    if (app->is_refreshing && strncmp(app->explorer_path, "/phone", 6) == 0) {
      winmgr_draw_text(win, content_x + 20, content_y + 20, "Loading phone items...", COL_TEXT_MUTED);
    } else if (app->phone_locked && strncmp(app->explorer_path, "/phone", 6) == 0) {
      winmgr_draw_text(win, content_x + 20, content_y + 20, "Phone is locked or USB permission pending.", COL_TEXT_WHT);
      winmgr_draw_text(win, content_x + 20, content_y + 46, "1. Unlock your phone screen.", COL_TEXT_MUTED);
      winmgr_draw_text(win, content_x + 20, content_y + 68, "2. Tap 'Allow access to phone data' on your phone.", COL_TEXT_MUTED);
      winmgr_draw_text(win, content_x + 20, content_y + 90, "3. Click 'Phone Storage' in the sidebar to refresh.", COL_TEXT_MUTED);
    } else {
      winmgr_draw_text(win, content_x + 20, content_y + 20, "This folder is empty", COL_TEXT_MUTED);
    }
    return;
  }

  int f_count = app->dir_cache[slot].count;
  FileInfo *f_cache = app->dir_cache[slot].files;
  int row_h = EXPLORER_ROW_H;
  win->max_scroll = (f_count * row_h > content_h) ? (f_count * row_h - content_h) : 0;

  // Check if there's an active drag-over highlight on this window
  int active_drag_hover = (file_drag_is_active() && app->drag_hover_idx >= 0);

  for (int i = 0; i < f_count; i++) {
    int fy = content_y + i * row_h - win->scroll_position;
    if (fy + row_h < content_y || fy > EXPLORER_STATUS_Y(win->height)) continue;
    int is_drag_hover = (active_drag_hover && i == app->drag_hover_idx);
    int is_hovered = (i == app->hovered_index) && !is_drag_hover;
    const char *full_nm = app->dir_cache[slot].full_names[i];
    draw_file_list_row(win, &f_cache[i], full_nm, content_x, fy, w - content_x, row_h, 
                      (i == app->selected_index), is_hovered, is_drag_hover);
  }
}

static void draw_search_results(window_t *win) {
  explorer_app_t *app = get_explorer_app(win);
  if (!app) return;
  int w = win->width;
  int content_y = EXPLORER_CONTENT_Y;
  int content_h = EXPLORER_CONTENT_H(win->height);
  int content_x = get_sidebar_width();

  winmgr_fill_rect(win, content_x, content_y, w - content_x, content_h, COL_CONTENT_BG);

  if (app->search_count == 0) {
    winmgr_draw_text(win, content_x + 20, content_y + 30, "No results found.", COL_TEXT_MUTED);
    return;
  }

  int row_h = EXPLORER_ROW_H;
  win->max_scroll = (app->search_count * row_h > content_h) ? (app->search_count * row_h - content_h) : 0;

  for (int i = 0; i < app->search_count; i++) {
    int fy = content_y + i * row_h - win->scroll_position;
    if (fy + row_h < content_y || fy > EXPLORER_STATUS_Y(win->height)) continue;

    FileInfo fi;
    strcpy(fi.name, app->search_results[i].name);
    fi.is_dir = app->search_results[i].is_dir;
    fi.size = app->search_results[i].size;
    
    draw_file_list_row(win, &fi, app->search_results[i].name, content_x, fy, w - content_x, row_h, 
                      (i == app->selected_index), (i == app->hovered_index), 0);
  }
}

static void draw_status_bar(window_t *win) {
  explorer_app_t *app = get_explorer_app(win);
  if (!app) return;
  int w = win->width;
  int sy = EXPLORER_STATUS_Y(win->height);

  winmgr_fill_rect(win, 0, sy, w, EXPLORER_STATUS_H, COL_SIDEBAR_BG);
  winmgr_fill_rect(win, 0, sy, w, 1, COL_DIVIDER);

  char status[64];
  int count = 0;
  int slot = -1;
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
    if (app->dir_cache[i].valid && strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
      slot = i; break;
    }
  }
  if (app->search_active) count = app->search_count;
  else if (app->at_this_pc) count = 3;
  else if (slot != -1) count = app->dir_cache[slot].count;

  k_itoa(count, status);
  if (app->is_refreshing && strncmp(app->explorer_path, "/phone", 6) == 0) {
    if (app->mtp_async_active && app->mtp_async_total > 0) {
      char tot_str[16];
      strcat(status, " / ");
      k_itoa(app->mtp_async_total, tot_str);
      strcat(status, tot_str);
    }
    strcat(status, " items (loading...)");
  } else {
    strcat(status, " items");
  }
  winmgr_draw_text(win, 12, sy + 6, status, COL_TEXT_MUTED);
  
  // OS Name branding
  winmgr_draw_text(win, w - 80, sy + 10, "Pure OS", COL_TEXT_MUTED);
}

// Shared geometry for the Card 3 create buttons (draw + hit-test agree).
// which: 0 = +Folder, 1 = +File, 2 = Delete
static void explorer_bottom_button_rect(window_t *win, int which, int *x, int *y, int *w, int *h) {
  *y = EXPLORER_BOTTOM_Y(win->height) + (EXPLORER_BOTTOM_H - 24) / 2;
  *h = 24;
  int bx = win->width - 15;
  if (which == 2) {
    bx -= 70;
    *w = 70;
  } else if (which == 1) {
    bx -= 70 + 20 + 80;
    *w = 80;
  } else {
    bx -= 70 + 20 + 80 + 20 + 90;
    *w = 90;
  }
  *x = bx;
}

// Card 3: File / folder create buttons, full width, at the bottom
static void draw_bottom_bar(window_t *win) {
  int fs = ui_get_font_scale();
  explorer_app_t *app = get_explorer_app(win);
  if (!app) return;
  int w = win->width;
  int by = EXPLORER_BOTTOM_Y(win->height);

  winmgr_fill_rect(win, 0, by, w, EXPLORER_BOTTOM_H, COL_TOOLBAR_BG);
  winmgr_fill_rect(win, 0, by, w, 1, COL_DIVIDER);

  int bx, byy, bw, bh;
  const char *labels[3] = {"+ Folder", "+ File", "Delete"};
  int hover = app->bottom_hover;

  for (int which = 0; which < 3; which++) {
    explorer_bottom_button_rect(win, which, &bx, &byy, &bw, &bh);
    uint32_t bg = COL_ADDR_BG;
    uint32_t edge = COL_ADDR_EDGE;
    uint32_t fg = COL_TEXT_WHT;
    if (which == 0) {
      // Primary action: accent filled
      bg = COL_ACCENT;
      edge = COL_ACCENT;
      fg = 0xFFFFFFFF;
      if (hover == 0) bg = 0xFF5B9BF8;
    } else {
      if (hover == which) bg = COL_CARD_HOVER;
    }
    winmgr_draw_rounded_rect_ex(win, bx, byy, bw, bh, bg, 1, edge, 6);
    winmgr_draw_text(win, bx + 5, byy + (bh - fs) / 2, labels[which], fg);
  }
}

static void draw_input_dialog(window_t *win) {
  int fs = ui_get_font_scale();
  explorer_app_t *app = get_explorer_app(win);
  if (!app || !app->dialog_active)
    return;

  int dw = 280, dh = 110;
  int dx = (win->width - dw) / 2;
  int dy = (win->height - dh) / 2;

  // Dialog background (Opaque)
  winmgr_fill_rect(win, dx, dy, dw, dh, 0xFF1A1A24);
  winmgr_draw_rect(win, dx, dy, dw, dh, COL_ACCENT);

  if (app->dialog_active == 3) {
    winmgr_draw_text(win, dx + 10, dy + 8, "Transfer Status", COL_TEXT_WHT);
    winmgr_draw_text(win, dx + 16, dy + 44, app->popup_msg, COL_TEXT_WHT);

    winmgr_fill_rect(win, dx + 105, dy + 75, 70, (fs + 8), COL_ACCENT); 
    winmgr_draw_text(win, dx + 130, dy + 81, "OK", COL_TEXT_WHT);
    return;
  }

  if (app->dialog_active == 5) {
    int dw = 320, dh = 240;
    int dx = (win->width - dw) / 2;
    int dy = (win->height - dh) / 2;

    winmgr_fill_rect(win, dx, dy, dw, dh, 0xFF1A1A24);
    winmgr_draw_rect(win, dx, dy, dw, dh, COL_ACCENT);

    winmgr_draw_text(win, dx + 10, dy + 8, "Properties", COL_TEXT_WHT);

    int slot = -1;
    for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
      if (app->dir_cache[i].valid && strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
        slot = i; break;
      }
    }
    
    if (slot != -1 && app->selected_index >= 0 && app->selected_index < app->dir_cache[slot].count) {
       FileInfo *fi = &app->dir_cache[slot].files[app->selected_index];
       char full_path[160];
       strcpy(full_path, app->explorer_path);
       if (full_path[strlen(full_path)-1] != '/') strcat(full_path, "/");
       strcat(full_path, fi->name);

       vfs_stat_t st;
       if (vfs_stat(full_path, &st) == 0) {
           char buf[64];
           winmgr_draw_text(win, dx + 20, dy + 40, "Name:", COL_TEXT_MUTED);
           winmgr_draw_text(win, dx + 80, dy + 40, fi->name, COL_TEXT_WHT);

           winmgr_draw_text(win, dx + 20, dy + 60, "Type:", COL_TEXT_MUTED);
           const char *t = "File"; if (fi->is_dir) t = "Folder"; if (fi->is_symlink) t = "Shortcut";
           winmgr_draw_text(win, dx + 80, dy + 60, t, COL_TEXT_WHT);

           winmgr_draw_text(win, dx + 20, dy + 80, "Size:", COL_TEXT_MUTED);
           k_itoa(st.st_size, buf); strcat(buf, " Bytes");
           winmgr_draw_text(win, dx + 80, dy + 80, buf, COL_TEXT_WHT);

           winmgr_draw_text(win, dx + 20, dy + 100, "Owner:", COL_TEXT_MUTED);
           strcpy(buf, "UID: "); k_itoa(st.st_uid, buf + 5);
           strcat(buf, " / GID: "); k_itoa(st.st_gid, buf + strlen(buf));
           winmgr_draw_text(win, dx + 80, dy + 100, buf, COL_TEXT_WHT);

           winmgr_draw_text(win, dx + 20, dy + 120, "Mode:", COL_TEXT_MUTED);
           int mode = st.st_mode & 0777;
           char mstr[10] = "rwxrwxrwx";
           for (int i=0; i<9; i++) {
               if (!(mode & (1 << (8-i)))) mstr[i] = '-';
           }
           winmgr_draw_text(win, dx + 80, dy + 120, mstr, COL_TEXT_WHT);
           
           winmgr_draw_text(win, dx + 20, dy + 140, "Path:", COL_TEXT_MUTED);
           winmgr_draw_text(win, dx + 80, dy + 140, full_path, COL_TEXT_WHT);
       }
    }

    winmgr_fill_rect(win, dx + 125, dy + dh - 40, 70, (fs + 8), COL_ACCENT); 
    winmgr_draw_text(win, dx + 150, dy + dh - 36, "OK", COL_TEXT_WHT);
    return;
  }

  // Title
  const char *title = "";
  if (app->dialog_active == 1) title = "New Folder";
  else if (app->dialog_active == 2) title = "New File";
  else if (app->dialog_active == 4) title = "Rename Item";
  winmgr_draw_text(win, dx + 10, dy + 8, title, COL_TEXT_WHT);

  // Input field
  winmgr_fill_rect(win, dx + 12, dy + 40, dw - 24, 22, COL_ADDR_FIELD);
  winmgr_draw_rect(win, dx + 12, dy + 40, dw - 24, 22, COL_ADDR_EDGE);
  winmgr_draw_text_mono(win, dx + 16, dy + 44, app->dialog_input, COL_TEXT_WHT);
  extern uint32_t get_timer_ticks(void);
  if ((get_timer_ticks() / 20) % 2 == 0) {
    char tmp_inp[64];
    int ilen = app->dialog_cursor;
    if (ilen > (int)strlen(app->dialog_input)) ilen = strlen(app->dialog_input);
    memcpy(tmp_inp, app->dialog_input, ilen);
    tmp_inp[ilen] = 0;
    int cur_x = dx + 16 + winmgr_measure_text_mono(tmp_inp);
    winmgr_fill_rect(win, cur_x, dy + 43, 2, 16, COL_TEXT_WHT);
  }

  // Actions
  winmgr_fill_rect(win, dx + 60, dy + 75, 70, (fs + 8), COL_APP_BG);
  winmgr_draw_text(win, dx + 85, dy + 79, "OK", COL_TEXT_WHT);

  winmgr_fill_rect(win, dx + 150, dy + 75, 70, (fs + 8), COL_CARD_SEL);
  winmgr_draw_text(win, dx + 162, dy + 79, "Cancel", COL_TEXT_WHT);
}

// ======================== MAIN DRAW ========================

void explorer_draw(window_t *win) {
  explorer_app_t *app = get_explorer_app(win);
  if (!app) return;
  
  // App Background (entire window)
  winmgr_fill_rect(win, 0, 0, win->width, win->height, COL_APP_BG);

  // Draw file list/search results first so headers can properly "clip" them by drawing over them
  if (app->search_active) {
      draw_search_results(win);
  } else {
      draw_file_list(win);
  }

  // Note: draw order matters. Background -> layout components -> overlays
  draw_titlebar(win);          // Card 1: traffic lights + app name
  draw_sidebar(win);
  draw_navigation_toolbar(win); // Card 2: arrows + current path
  draw_header(win);            // Search bar (right side of Card 2)
  draw_column_headers(win);

  draw_status_bar(win);
  draw_bottom_bar(win);        // Card 3: create buttons
  draw_input_dialog(win);
}

// ======================== FILE ACTIONS ========================

void explorer_open_file(window_t *win, int index) {
  explorer_app_t *app = get_explorer_app(win);
  if (!app)
    return;
  char final_path[160];
  int is_dir = 0;

  if (app->at_this_pc) {
    if (index == 0) {
      explorer_record_back(app);
      strcpy(app->explorer_path, "/");
      app->at_this_pc = 0;
      app->search_active = 0;
      explorer_refresh(win);
    } else if (index == 1) {
      explorer_record_back(app);
      strcpy(app->explorer_path, "/ram");
      app->at_this_pc = 0;
      app->search_active = 0;
      explorer_refresh(win);
    } else if (index == 2) {
      if (mtp_is_connected() || mtp_rescan_if_needed()) {
        mtp_close_session();
        explorer_record_back(app);
        strcpy(app->explorer_path, "/phone");
        app->current_phone_folder[0] = 0;
        app->phone_locked = 0;
        app->at_this_pc = 0;
        app->search_active = 0;
        for (int c = 0; c < EXPLORER_CACHE_SIZE; c++) {
          if (strncmp(app->dir_cache[c].path, "/phone", 6) == 0) {
            app->dir_cache[c].valid = 0;
          }
        }
        explorer_refresh(win);
      } else {
        explorer_show_popup(app, "Phone not connected via USB");
        win->needs_redraw = 1;
      }
    }
    return;
  }

  if (app->search_active) {
    if (index < 0 || index >= app->search_count)
      return;
    strcpy(final_path, app->search_results[index].full_path);
    is_dir = app->search_results[index].is_dir;
  } else {
    int slot = -1;
    for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
      if (app->dir_cache[i].valid &&
          strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
        slot = i;
        break;
      }
    }
    if (slot == -1 || index < 0 || index >= app->dir_cache[slot].count)
      return;

    char *name = app->dir_cache[slot].files[index].name;

    // . and ..
    if (strcmp(name, ".") == 0) {
      explorer_refresh(win);
      return;
    }
    if (strcmp(name, "..") == 0) {
      explorer_record_back(app);
      explorer_go_up(app);
      explorer_refresh(win);
      return;
    }

    is_dir = app->dir_cache[slot].files[index].is_dir;

    if (strncmp(app->explorer_path, "/phone", 6) == 0) {
      if (app->mtp_async_active) {
        if (app->mtp_async_handles) {
          kfree(app->mtp_async_handles);
          app->mtp_async_handles = NULL;
        }
        app->mtp_async_active = 0;
        app->is_refreshing = 0;
      }
      if (is_dir) {
        char hbuf[16];
        mtp_uint_to_str(app->dir_cache[slot].phone_handles[index], hbuf);
        strcpy(final_path, app->explorer_path);
        int plen = strlen(final_path);
        if (plen > 0 && final_path[plen - 1] != '/')
          strcat(final_path, "/");
        strcat(final_path, hbuf);

        strncpy(app->current_phone_folder, name, 63);
        app->current_phone_folder[63] = 0;

        explorer_record_back(app);
        strcpy(app->explorer_path, final_path);
        app->search_active = 0;
        app->search_query[0] = 0;
        app->search_cursor = 0;
        app->at_this_pc = 0;
        explorer_refresh(win);
        return;
      } else {
        uint32_t handle = app->dir_cache[slot].phone_handles[index];
        char *raw_name = app->dir_cache[slot].full_names[index];
        if (!raw_name[0]) raw_name = name;

        char safe_name[32];
        make_safe_ram_name(raw_name, safe_name, 31);

        char ram_dest[160];
        strcpy(ram_dest, "/ram/");
        strcat(ram_dest, safe_name);

        vfs_stat_t st;
        int is_cached = (vfs_stat(ram_dest, &st) == 0 && st.size > 0);
        if (!is_cached) {
          print_serial("EXPLORER MTP: Pulling file to ");
          print_serial(ram_dest);
          print_serial("\n");

          int r = mtp_pull_file(handle, ram_dest);
          if (r <= 0) {
            explorer_show_popup(app, "Failed to download from phone");
            return;
          }
        } else {
          print_serial("EXPLORER MTP: Using cached file in /ram\n");
        }
        strcpy(final_path, ram_dest);
      }
    } else {
      strcpy(final_path, (app->explorer_path[0] == 0) ? "/" : app->explorer_path);
      int path_len = strlen(final_path);
      if (path_len > 0 && final_path[path_len - 1] != '/')
        strcat(final_path, "/");
      strcat(final_path, name);
    }
  }

  if (is_dir) {
    explorer_record_back(app);
    strcpy(app->explorer_path, final_path);
    app->search_active = 0; // Exit search when entering folder
    app->search_query[0] = 0;
    app->search_cursor = 0;
    app->at_this_pc = 0;
    explorer_refresh(win);
    return;
  }

  // Case-insensitive Extension Check
  char *name_only = final_path;
  for (int i = 0; final_path[i]; i++)
    if (final_path[i] == '/')
      name_only = &final_path[i + 1];

  extern void editor_open(const char *fn);
  int len = strlen(name_only);
  if (len >= 4) {
    char *ext = name_only + len - 4;
    char ext_up[5];
    for (int k = 0; k < 4; k++) {
      char c = ext[k];
      ext_up[k] = (c >= 'a' && c <= 'z') ? c - 32 : c;
    }
    ext_up[4] = 0;

    if (strcmp(ext_up, ".RAW") == 0) {
      extern void paint_open(const char *);
      paint_open(final_path);
      return;
    } else if (strcmp(ext_up, ".PDF") == 0) {
      extern void pdfreader_open(const char *);
      pdfreader_open(final_path);
      return;
    } else if (strcmp(ext_up, ".PNG") == 0 || strcmp(ext_up, ".BMP") == 0 || strcmp(ext_up, ".JPG") == 0 || strcmp(ext_up, "JPEG") == 0) {
      extern void photos_open(const char *);
      photos_open(final_path);
      return;
    } else if (strcmp(ext_up, ".MP4") == 0 || strcmp(ext_up, ".MPG") == 0) {
      extern void videoplayer_init(const char *);
      videoplayer_init(final_path);
      return;
    } else if (strcmp(ext_up, ".PPT") == 0 || strcmp(ext_up, ".PPTX") == 0 || strcmp(ext_up, ".DECK") == 0) {
      extern void purepoint_open(const char *);
      purepoint_open(final_path);
      return;
    } else if (strcmp(ext_up, ".APP") == 0) {
      char base[24];
      strcpy(base, name_only);
      base[len - 4] = 0;
      if (strcmp(base, "TERMINAL") == 0) {
        extern void terminal_init();
        terminal_init();
      } else if (strcmp(base, "EDITOR") == 0) {
        extern void editor_init();
        editor_init();
      } else if (strcmp(base, "CALC") == 0) {
        extern void calculator_init();
        calculator_init();
      } else if (strcmp(base, "PAINT") == 0) {
        extern void paint_init();
        paint_init();
      } else if (strcmp(base, "TASKMGR") == 0) {
        extern void taskmgr_init();
        taskmgr_init();
      } else if (strcmp(base, "PDFREADER") == 0) {
        extern void pdfreader_init();
        pdfreader_init();
      } else if (strcmp(base, "PUREPOINT") == 0 || strcmp(base, "POWERPOINT") == 0) {
        extern void purepoint_init();
        purepoint_init();
      }
      return;
    }
  }
  editor_open(final_path);
}

static void dialog_confirm(window_t *win) {
  explorer_app_t *app = get_explorer_app(win);
  if (!app)
    return;
  if (app->dialog_cursor == 0) {
    app->dialog_active = 0;
    return;
  }

  char full_path[160];
  strcpy(full_path, app->explorer_path);
  if (full_path[strlen(full_path) - 1] != '/')
    strcat(full_path, "/");
  strcat(full_path, app->dialog_input);

  if (app->dialog_active == 1) {
    fs_mkdir(full_path);
  } else if (app->dialog_active == 2) {
    fs_write(full_path, (const uint8_t *)"", 0);
  } else if (app->dialog_active == 4) {
    // Rename operation
    int slot = -1;
    for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
      if (app->dir_cache[i].valid && strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
        slot = i; break;
      }
    }
    if (slot != -1 && app->selected_index >= 0) {
      char old_path[160];
      strcpy(old_path, app->explorer_path);
      if (old_path[strlen(old_path) - 1] != '/') strcat(old_path, "/");
      strcat(old_path, app->dir_cache[slot].files[app->selected_index].name);
      
      vfs_move_file(old_path, full_path);
    }
  }

  app->dialog_active = 0;
  app->dialog_input[0] = 0;
  app->dialog_cursor = 0;
  // Invalidate all caches after mutation
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++)
    app->dir_cache[i].valid = 0;
  explorer_refresh(win);
}

// ======================== SHORTCUTS ========================

static void explorer_on_copy(void *w) {
  window_t *win = (window_t *)w;
  explorer_app_t *app = get_explorer_app(win);
  if (!app)
    return;

  int slot = -1;
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
    if (app->dir_cache[i].valid &&
        strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
      slot = i;
      break;
    }
  }
  if (app->at_this_pc || slot == -1 || app->selected_index < 0 ||
      app->selected_index >= app->dir_cache[slot].count)
    return;
  if (strcmp(app->dir_cache[slot].files[app->selected_index].name, ".") == 0 ||
      strcmp(app->dir_cache[slot].files[app->selected_index].name, "..") == 0)
    return;

  char full_path[160];
  uint32_t phone_handle = 0;
  char *raw_name = app->dir_cache[slot].full_names[app->selected_index];
  if (!raw_name[0]) raw_name = app->dir_cache[slot].files[app->selected_index].name;

  if (strncmp(app->explorer_path, "/phone", 6) == 0) {
    phone_handle = app->dir_cache[slot].phone_handles[app->selected_index];

    if (app->dir_cache[slot].files[app->selected_index].is_dir) {
      strcpy(full_path, app->explorer_path);
      if (full_path[strlen(full_path) - 1] != '/') strcat(full_path, "/");
      strcat(full_path, raw_name);
    } else {
      char safe_name[32];
      make_safe_ram_name(raw_name, safe_name, 31);

      char ram_dest[160];
      strcpy(ram_dest, "/ram/");
      strcat(ram_dest, safe_name);

      vfs_stat_t st;
      if (vfs_stat(ram_dest, &st) != 0 || st.size == 0) {
        mtp_pull_file(phone_handle, ram_dest);
      }
      strcpy(full_path, ram_dest);
    }
    clipboard_set_phone_info(phone_handle, raw_name);
  } else {
    strcpy(full_path, (app->explorer_path[0] == 0) ? "/" : app->explorer_path);
    if (full_path[strlen(full_path) - 1] != '/')
      strcat(full_path, "/");
    strcat(full_path, app->dir_cache[slot].files[app->selected_index].name);
    clipboard_set_phone_info(0, "");
  }

  clipboard_copy(full_path);
  clipboard_set_operation(CLIPBOARD_OP_COPY);

  char msg[64];
  strcpy(msg, "Copied ");
  strcat(msg, app->dir_cache[slot].files[app->selected_index].name);
  explorer_show_popup(app, msg);
  win->needs_redraw = 1;
}

static void explorer_on_cut(void *w) {
  window_t *win = (window_t *)w;
  explorer_app_t *app = get_explorer_app(win);
  if (!app)
    return;

  int slot = -1;
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
    if (app->dir_cache[i].valid &&
        strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
      slot = i;
      break;
    }
  }
  if (app->at_this_pc || slot == -1 || app->selected_index < 0 ||
      app->selected_index >= app->dir_cache[slot].count)
    return;
  if (strcmp(app->dir_cache[slot].files[app->selected_index].name, ".") == 0 ||
      strcmp(app->dir_cache[slot].files[app->selected_index].name, "..") == 0)
    return;

  char full_path[160];
  uint32_t phone_handle = 0;
  char *raw_name = app->dir_cache[slot].full_names[app->selected_index];
  if (!raw_name[0]) raw_name = app->dir_cache[slot].files[app->selected_index].name;

  if (strncmp(app->explorer_path, "/phone", 6) == 0) {
    phone_handle = app->dir_cache[slot].phone_handles[app->selected_index];

    if (app->dir_cache[slot].files[app->selected_index].is_dir) {
      strcpy(full_path, app->explorer_path);
      if (full_path[strlen(full_path) - 1] != '/') strcat(full_path, "/");
      strcat(full_path, raw_name);
    } else {
      char safe_name[32];
      make_safe_ram_name(raw_name, safe_name, 31);

      char ram_dest[160];
      strcpy(ram_dest, "/ram/");
      strcat(ram_dest, safe_name);

      vfs_stat_t st;
      if (vfs_stat(ram_dest, &st) != 0 || st.size == 0) {
        mtp_pull_file(phone_handle, ram_dest);
      }
      strcpy(full_path, ram_dest);
    }
    clipboard_set_phone_info(phone_handle, raw_name);
  } else {
    strcpy(full_path, (app->explorer_path[0] == 0) ? "/" : app->explorer_path);
    if (full_path[strlen(full_path) - 1] != '/')
      strcat(full_path, "/");
    strcat(full_path, app->dir_cache[slot].files[app->selected_index].name);
    clipboard_set_phone_info(0, "");
  }

  clipboard_copy(full_path);
  clipboard_set_operation(CLIPBOARD_OP_CUT);

  char msg[64];
  strcpy(msg, "Cut ");
  strcat(msg, app->dir_cache[slot].files[app->selected_index].name);
  explorer_show_popup(app, msg);
  win->needs_redraw = 1;
}

static void explorer_on_paste(void *w, const char *path) {
  window_t *win = (window_t *)w;
  explorer_app_t *app = get_explorer_app(win);
  if (!app)
    return;

  if (app->at_this_pc || !path || path[0] == 0)
    return;

  int op = clipboard_get_operation();
  if (op == CLIPBOARD_OP_NONE) {
    explorer_show_popup(app, "Nothing to paste.");
    win->needs_redraw = 1;
    return;
  }

  uint32_t src_phone_handle = clipboard_get_phone_handle();
  const char *phone_fn = clipboard_get_phone_filename();

  const char *filename = path;
  if (phone_fn && phone_fn[0]) {
    filename = phone_fn;
  } else {
    for (int i = 0; path[i]; i++) {
      if (path[i] == '/' || path[i] == '\\')
        filename = &path[i + 1];
    }
  }

  int dest_is_phone = (strncmp(app->explorer_path, "/phone", 6) == 0);
  uint32_t target_parent_handle = 0;
  char dest_path[160] = {0};

  if (dest_is_phone) {
    target_parent_handle = explorer_get_phone_handle_from_path(app->explorer_path);
  } else {
    strcpy(dest_path, (app->explorer_path[0] == 0) ? "/" : app->explorer_path);
    if (dest_path[strlen(dest_path) - 1] != '/')
      strcat(dest_path, "/");
    strcat(dest_path, filename);
  }

  char msg[64] = "Transfer failed!";
  int is_cut = (op == CLIPBOARD_OP_CUT);

  print_serial("EXPLORER PASTE: Src='"); print_serial(path);
  print_serial("' filename='"); print_serial(filename);
  print_serial("' src_phone=0x");
  char dbg[16]; k_itoa_hex(src_phone_handle, dbg); print_serial(dbg);
  print_serial(" dest_is_phone="); k_itoa(dest_is_phone, dbg); print_serial(dbg);
  print_serial(" target_parent=0x"); k_itoa_hex(target_parent_handle, dbg); print_serial(dbg);
  print_serial("\n");

  if (dest_is_phone) {
    if (src_phone_handle != 0) {
      if (src_phone_handle == target_parent_handle) {
        explorer_show_popup(app, "Error: Same location!");
        win->needs_redraw = 1;
        return;
      }
      int transferred = 0;
      if (is_cut) {
        if (mtp_move_object(src_phone_handle, target_parent_handle) == 0) {
          transferred = 1;
        } else {
          if (strncmp(path, "/ram/", 5) == 0 && mtp_push_file(path, target_parent_handle, filename) >= 0) {
            mtp_delete_object(src_phone_handle);
            transferred = 1;
          }
        }
        if (transferred) {
          if (strncmp(path, "/ram/", 5) == 0) vfs_unlink(path);
          strcpy(msg, "Move completed!");
          clipboard_set_operation(CLIPBOARD_OP_NONE);
          clipboard_set_phone_info(0, "");
        }
      } else {
        if (mtp_copy_object(src_phone_handle, target_parent_handle) == 0) {
          transferred = 1;
        } else {
          if (strncmp(path, "/ram/", 5) == 0 && mtp_push_file(path, target_parent_handle, filename) >= 0) {
            transferred = 1;
          }
        }
        if (transferred) {
          strcpy(msg, "Copy completed!");
        }
      }
    } else {
      int r = mtp_push_file(path, target_parent_handle, filename);
      if (r >= 0) {
        if (is_cut) {
          vfs_unlink(path);
          clipboard_set_operation(CLIPBOARD_OP_NONE);
          strcpy(msg, "Move completed!");
        } else {
          strcpy(msg, "Copy completed!");
        }
      } else {
        strcpy(msg, "Phone transfer failed!");
      }
    }
  } else {
    if (strcmp(path, dest_path) == 0) {
      explorer_show_popup(app, "Error: Same location!");
      win->needs_redraw = 1;
      return;
    }
    if (src_phone_handle != 0) {
      int res = vfs_copy_file(path, dest_path);
      if (res == 0) {
        if (is_cut) {
          mtp_delete_object(src_phone_handle);
          if (strncmp(path, "/ram/", 5) == 0) vfs_unlink(path);
          clipboard_set_operation(CLIPBOARD_OP_NONE);
          clipboard_set_phone_info(0, "");
          strcpy(msg, "Move completed!");
        } else {
          strcpy(msg, "Copy completed!");
        }
      }
    } else {
      if (op == CLIPBOARD_OP_COPY) {
        int res = vfs_copy_file(path, dest_path);
        if (res == 0) strcpy(msg, "Copy completed!");
      } else if (op == CLIPBOARD_OP_CUT) {
        int res = vfs_move_file(path, dest_path);
        if (res == 0) {
          strcpy(msg, "Move completed!");
          clipboard_set_operation(CLIPBOARD_OP_NONE);
        }
      }
    }
  }

  explorer_show_popup(app, msg);
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++)
    app->dir_cache[i].valid = 0;
  explorer_refresh(win);
  win->needs_redraw = 1;
}

// ======================== DRAG & DROP ========================

static void explorer_on_drop(void *w, const char *source_path, const char *name, int is_dir, int is_cut) {
  window_t *win = (window_t *)w;
  explorer_app_t *app = get_explorer_app(win);
  if (!app) return;

  uint32_t src_phone_handle = file_drag_get_phone_handle();

  int slot = -1;
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
    if (app->dir_cache[i].valid && strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
      slot = i; break;
    }
  }

  int dest_is_phone = 0;
  uint32_t target_parent_handle = 0;
  char dest_path[160] = {0};

  if (app->hovered_sidebar >= 0) {
    if (app->hovered_sidebar == 0) strcpy(dest_path, "/");
    else if (app->hovered_sidebar == 1) strcpy(dest_path, "/Documents");
    else if (app->hovered_sidebar == 2) strcpy(dest_path, "/Downloads");
    else if (app->hovered_sidebar == 3) strcpy(dest_path, "/Pictures");
    else if (app->hovered_sidebar == 4) return; // My Computer (can't drop here)
    else if (app->hovered_sidebar == 5) strcpy(dest_path, "/");
    else if (app->hovered_sidebar == 6) {
      dest_is_phone = 1;
      target_parent_handle = 0;
    } else return;

    if (!dest_is_phone) {
      if (dest_path[strlen(dest_path) - 1] != '/') strcat(dest_path, "/");
      strcat(dest_path, name);
    }
  } else if (strncmp(app->explorer_path, "/phone", 6) == 0) {
    dest_is_phone = 1;
    if (app->drag_hover_idx >= 0 && slot != -1 && app->drag_hover_idx < app->dir_cache[slot].count &&
        app->dir_cache[slot].files[app->drag_hover_idx].is_dir) {
      target_parent_handle = app->dir_cache[slot].phone_handles[app->drag_hover_idx];
    } else {
      target_parent_handle = explorer_get_phone_handle_from_path(app->explorer_path);
    }
  } else {
    dest_is_phone = 0;
    if (app->drag_hover_idx >= 0 && slot != -1 && app->drag_hover_idx < app->dir_cache[slot].count &&
        app->dir_cache[slot].files[app->drag_hover_idx].is_dir) {
      char *folder_name = app->dir_cache[slot].files[app->drag_hover_idx].name;
      strcpy(dest_path, (app->explorer_path[0] == 0) ? "/" : app->explorer_path);
      if (dest_path[strlen(dest_path) - 1] != '/') strcat(dest_path, "/");
      strcat(dest_path, folder_name);
      strcat(dest_path, "/");
      strcat(dest_path, name);
    } else {
      strcpy(dest_path, (app->explorer_path[0] == 0) ? "/" : app->explorer_path);
      if (dest_path[strlen(dest_path) - 1] != '/') strcat(dest_path, "/");
      strcat(dest_path, name);
    }
  }

  // Clear hover highlight
  app->drag_hover_idx = -1;
  app->hovered_sidebar = -1;

  print_serial("EXPLORER DROP: Src='"); print_serial(source_path);
  print_serial("' name='"); print_serial(name);
  print_serial("' src_phone=0x");
  char dbg[16]; k_itoa_hex(src_phone_handle, dbg); print_serial(dbg);
  print_serial(" dest_is_phone="); k_itoa(dest_is_phone, dbg); print_serial(dbg);
  print_serial(" target_parent=0x"); k_itoa_hex(target_parent_handle, dbg); print_serial(dbg);
  print_serial("\n");

  char msg[64] = "Transfer failed!";

  if (dest_is_phone) {
    if (src_phone_handle != 0) {
      uint32_t cur_parent = explorer_get_phone_handle_from_path(app->explorer_path);
      if (target_parent_handle == cur_parent && app->drag_hover_idx < 0) {
        explorer_show_popup(app, "Same location!");
        win->needs_redraw = 1;
        return;
      }
      if (src_phone_handle == target_parent_handle) {
        explorer_show_popup(app, "Cannot drop into itself!");
        win->needs_redraw = 1;
        return;
      }

      int transferred = 0;
      if (is_cut) {
        if (mtp_move_object(src_phone_handle, target_parent_handle) == 0) {
          transferred = 1;
        } else {
          if (strncmp(source_path, "/ram/", 5) == 0 && mtp_push_file(source_path, target_parent_handle, name) >= 0) {
            mtp_delete_object(src_phone_handle);
            transferred = 1;
          }
        }
        if (transferred) {
          if (strncmp(source_path, "/ram/", 5) == 0) vfs_unlink(source_path);
          strcpy(msg, "Moved successfully!");
        }
      } else {
        if (mtp_copy_object(src_phone_handle, target_parent_handle) == 0) {
          transferred = 1;
        } else {
          if (strncmp(source_path, "/ram/", 5) == 0 && mtp_push_file(source_path, target_parent_handle, name) >= 0) {
            transferred = 1;
          }
        }
        if (transferred) {
          strcpy(msg, "Copied successfully!");
        }
      }
    } else {
      int r = mtp_push_file(source_path, target_parent_handle, name);
      if (r >= 0) {
        if (is_cut) {
          vfs_unlink(source_path);
          strcpy(msg, "Moved successfully!");
        } else {
          strcpy(msg, "Copied successfully!");
        }
      } else {
        strcpy(msg, "Phone transfer failed!");
      }
    }
  } else {
    if (strcmp(source_path, dest_path) == 0) {
      explorer_show_popup(app, "Same location!");
      win->needs_redraw = 1;
      return;
    }
    if (src_phone_handle != 0) {
      int res = vfs_copy_file(source_path, dest_path);
      if (res == 0) {
        if (is_cut) {
          mtp_delete_object(src_phone_handle);
          if (strncmp(source_path, "/ram/", 5) == 0) vfs_unlink(source_path);
          strcpy(msg, "Moved successfully!");
        } else {
          strcpy(msg, "Copied successfully!");
        }
      }
    } else {
      if (is_cut) {
        int res = vfs_move_file(source_path, dest_path);
        if (res == 0) strcpy(msg, "Moved successfully!");
      } else {
        int res = vfs_copy_file(source_path, dest_path);
        if (res == 0) strcpy(msg, "Copied successfully!");
      }
    }
  }

  explorer_show_popup(app, msg);
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++)
    app->dir_cache[i].valid = 0;
  explorer_refresh(win);
  win->needs_redraw = 1;
}

// ======================== INPUT HANDLERS ========================

void explorer_handle_key(window_t *win, int key, char ascii) {
  explorer_app_t *app = get_explorer_app(win);
  if (!app)
    return;

  if (app->dialog_active == 3 || app->dialog_active == 5) {
    if (key == 0x1C || key == 0x01 || ascii == '\n') {
      app->dialog_active = 0;
      win->needs_redraw = 1;
    }
    return;
  }

  if (app->dialog_active) {
    if (key == 0x1C) {
      dialog_confirm(win);
      win->needs_redraw = 1;
      return;
    }
    if (key == 0x01) {
      app->dialog_active = 0;
      app->dialog_input[0] = 0;
      app->dialog_cursor = 0;
      win->needs_redraw = 1;
      return;
    }
    if (key == 0x0E && app->dialog_cursor > 0) {
      app->dialog_input[--app->dialog_cursor] = 0;
      win->needs_redraw = 1;
      return;
    }
    if (ascii >= 32 && ascii < 127 && app->dialog_cursor < 24) {
      app->dialog_input[app->dialog_cursor++] =
          (ascii >= 'a' && ascii <= 'z') ? ascii - 32 : ascii;
      app->dialog_input[app->dialog_cursor] = 0;
      win->needs_redraw = 1;
    }
    return;
  }

  if (key == 0x1E) { // 'A' key - test for redraw issue
    print_serial("EXPLORER: Manually triggering redraw\n");
    win->needs_redraw = 1;
  }

  if (key == 0x53) { // Delete key
    print_serial("EXPLORER: Delete key pressed\n");
    action_delete_selected();
    return;
  }

  if (key == 0x0E || ascii == '\b') {
    if (app->search_focus) {
      if (app->search_cursor > 0) {
        app->search_query[--app->search_cursor] = 0;
        explorer_do_search(app);
      }
      return;
    }
    if (!app->at_this_pc) {
      explorer_record_back(app);
      explorer_go_up(app);
      explorer_refresh(win);
    }
    if (app->search_focus) {
      explorer_do_search(app);
      app->search_focus = 0;
      return;
    }
    if (app->selected_index >= 0) {
      explorer_open_file(win, app->selected_index);
    }
  } else if (app->search_focus && ascii >= 32 && ascii < 127 &&
             app->search_cursor < 31) {
    app->search_query[app->search_cursor++] = ascii;
    app->search_query[app->search_cursor] = 0;
    explorer_do_search(app); // Instant search
    win->needs_redraw = 1;
  }
}

void explorer_on_scroll(window_t *win, int direction) {
  explorer_app_t *app = get_explorer_app(win);
  if (!app)
    return;
  // Wheel UP (direction > 0) -> scroll viewport UP -> decrease scroll_position
  // Move 60 pixels per notch for smooth but snappy feel
  int new_pos = win->scroll_position - direction * 60;
  if (new_pos < 0)
    new_pos = 0;
  if (new_pos > win->max_scroll)
    new_pos = win->max_scroll;

  if (new_pos != win->scroll_position) {
    win->scroll_position = new_pos;
    win->needs_redraw = 1;
    WIN_DIRTY(win);
  }
}

void explorer_handle_mouse(window_t *win, int mx, int my, int buttons) {
  int fs = ui_get_font_scale();
  explorer_app_t *app = get_explorer_app(win);
  if (!app)
    return;

  int rx = mx;
  int ry = my;
  int w = win->width;

  // Layout parameters matching drawing functions
  int content_x = get_sidebar_width();
  int content_y = EXPLORER_CONTENT_Y;
  
  // Check for file drag-over events (bit 4 set by window manager routing)
  int file_drag_active = file_drag_is_active();
  if (file_drag_active && !(buttons & 3) && !(buttons & 4)) {
    // This is a button-0 event but not from drag routing - check if we finished a drag
    app->prev_mouse_buttons = 0;
    app->drag_potential = 0;
    return;
  }

  // HOVER DETECTION - Side bar
  int new_hover_sb = -1;
  if (rx < get_sidebar_width() && ry >= EXPLORER_TITLEBAR_H) {
    int y = EXPLORER_HEADER_Y + 8;
    int sel_idx = 0;
    int counts[2] = {4, 3};
    for (int s = 0; s < 2; s++) {
      y += fs + 12; // section header
      for (int i = 0; i < counts[s]; i++) {
        if (ry >= y - 6 && ry < y + fs + 12) {
          new_hover_sb = sel_idx;
        }
        y += fs + 18;
        sel_idx++;
      }
      y += 10;
    }
  }

  if (new_hover_sb != app->hovered_sidebar) {
    app->hovered_sidebar = new_hover_sb;
    winmgr_invalidate_rect(win, 0, 32, get_sidebar_width(), win->height - 32);
  }

  // HOVER DETECTION - Content area
  int new_hover = -1;
  int row_h = EXPLORER_ROW_H;
  int slot = -1;
  for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
    if (app->dir_cache[i].valid && strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
      slot = i; break;
    }
  }

  if (rx >= content_x && ry >= content_y && ry < EXPLORER_STATUS_Y(win->height)) {
      int local_y = ry - content_y + win->scroll_position;
      if (local_y >= 0) {
          new_hover = local_y / row_h;
          int max_items = (slot != -1) ? app->dir_cache[slot].count : 0;
          if (app->search_active) max_items = app->search_count;
          else if (app->at_this_pc) max_items = 3;
          if (new_hover >= max_items) new_hover = -1;
      }
  }
  if (new_hover != app->hovered_index) {
    int old_hover = app->hovered_index;
    app->hovered_index = new_hover;
    int rw = win->width - content_x;
    if (old_hover >= 0) {
      int fy = content_y + old_hover * row_h - win->scroll_position;
      if (fy + row_h >= content_y && fy <= EXPLORER_STATUS_Y(win->height)) {
        winmgr_invalidate_rect(win, content_x, fy, rw, row_h);
      }
    }
    if (new_hover >= 0) {
      int fy = content_y + new_hover * row_h - win->scroll_position;
      if (fy + row_h >= content_y && fy <= EXPLORER_STATUS_Y(win->height)) {
        winmgr_invalidate_rect(win, content_x, fy, rw, row_h);
      }
    }
  }

  // HOVER DETECTION - Nav icon buttons (Card 2)
  int new_nav_hover = -1;
  if (ry >= EXPLORER_NAV_Y && ry < EXPLORER_HEADER_Y) {
    int ax = EXPLORER_NAV_PAD;
    int bs = 28, gap = 6;
    if (rx >= ax && rx < ax + bs) new_nav_hover = 0;
    else if (rx >= ax + bs + gap && rx < ax + 2 * (bs + gap)) new_nav_hover = 1;
    else if (rx >= ax + 2 * (bs + gap) && rx < ax + 3 * bs + 2 * gap) new_nav_hover = 2;
  }
  if (new_nav_hover != app->nav_hover) {
    app->nav_hover = new_nav_hover;
    winmgr_invalidate_rect(win, 0, EXPLORER_NAV_Y, get_sidebar_width() + 150, 32);
  }

  // HOVER DETECTION - Bottom buttons (Card 3)
  int new_bottom_hover = -1;
  if (ry >= EXPLORER_BOTTOM_Y(win->height)) {
    int bx, byy, bw, bh;
    for (int which = 0; which < 3; which++) {
      explorer_bottom_button_rect(win, which, &bx, &byy, &bw, &bh);
      if (rx >= bx && rx < bx + bw && ry >= byy && ry < byy + bh) {
        new_bottom_hover = which;
        break;
      }
    }
  }
  if (new_bottom_hover != app->bottom_hover) {
    app->bottom_hover = new_bottom_hover;
    winmgr_invalidate_rect(win, 0, EXPLORER_BOTTOM_Y(win->height), win->width, 32);
  }

  // Handle routed file drag-over
  if (file_drag_active && (buttons & 4)) {
    int actual_buttons = buttons & 3;

    // Set drag_hover_idx only for folders
    int drag_hover = new_hover;
    if (drag_hover >= 0 && slot != -1 && !app->search_active) {
      if (!app->dir_cache[slot].files[drag_hover].is_dir) {
        drag_hover = -1;
      }
    }
    if (drag_hover != app->drag_hover_idx) {
      app->drag_hover_idx = drag_hover;
      win->needs_redraw = 1;
    }

    if (actual_buttons == 0) {
      // The drop is handled by window manager now via on_drop callback
      // DO NOT clear drag_hover_idx here, on_drop needs it to know the target!
    }
    return;
  }

  // Buttons state tracking for drag detection
  int actual_buttons = buttons & 3;

  // Button released
  if (!actual_buttons) {
    if (app->drag_potential) {
      // Potential drag didn't start - handle as click open
      app->drag_potential = 0;
      app->prev_mouse_buttons = 0;
      // If we had a selected item, open it (click-to-open behavior)
      if (new_hover != -1) {
        explorer_open_file(win, new_hover);
      }
      return;
    }
    app->prev_mouse_buttons = 0;
    return;
  }

  // Button held - check for drag initiation
  if (app->prev_mouse_buttons) {
    if (app->drag_potential && (actual_buttons & 1)) {
      int dx = rx - app->drag_potential_mx;
      int dy = ry - app->drag_potential_my;
      if (dx * dx + dy * dy > 25) {
        // Initiate drag
        int slot = -1;
        for (int i = 0; i < EXPLORER_CACHE_SIZE; i++) {
          if (app->dir_cache[i].valid && strcmp(app->dir_cache[i].path, app->explorer_path) == 0) {
            slot = i; break;
          }
        }
        if (slot != -1 && app->drag_potential_idx >= 0 && app->drag_potential_idx < app->dir_cache[slot].count) {
          char full_path[160];
          int is_phone = (strncmp(app->explorer_path, "/phone", 6) == 0);
          uint32_t handle = 0;
          char *drag_filename = app->dir_cache[slot].files[app->drag_potential_idx].name;
          if (is_phone) {
            handle = app->dir_cache[slot].phone_handles[app->drag_potential_idx];
            char *raw_name = app->dir_cache[slot].full_names[app->drag_potential_idx];
            if (!raw_name[0]) raw_name = app->dir_cache[slot].files[app->drag_potential_idx].name;
            drag_filename = raw_name;

            if (app->dir_cache[slot].files[app->drag_potential_idx].is_dir) {
              strcpy(full_path, app->explorer_path);
              if (full_path[strlen(full_path) - 1] != '/') strcat(full_path, "/");
              strcat(full_path, raw_name);
            } else {
              char safe_name[32];
              make_safe_ram_name(raw_name, safe_name, 31);

              char ram_dest[160];
              strcpy(ram_dest, "/ram/");
              strcat(ram_dest, safe_name);

              vfs_stat_t st;
              if (vfs_stat(ram_dest, &st) != 0 || st.size == 0) {
                mtp_pull_file(handle, ram_dest);
              }
              strcpy(full_path, ram_dest);
            }
          } else {
            strcpy(full_path, (app->explorer_path[0] == 0) ? "/" : app->explorer_path);
            if (full_path[strlen(full_path) - 1] != '/') strcat(full_path, "/");
            strcat(full_path, app->dir_cache[slot].files[app->drag_potential_idx].name);
          }

          int is_cut = 1;
          file_drag_start(win, full_path,
                         drag_filename,
                         app->dir_cache[slot].files[app->drag_potential_idx].is_dir,
                         is_cut,
                         win->x + rx, win->y + ry);
          file_drag_set_phone_handle(handle);
        }
        app->drag_potential = 0;
      }
    }
    return;
  }

  // New button press
  app->prev_mouse_buttons = actual_buttons;

  // Handle Right Click
  if (buttons & 2) {
    // If hovering over a file/folder in the grid
    if (new_hover != -1) {
      app->selected_index = new_hover;
      win->needs_redraw = 1;

      static ctxmenu_item_t folder_items[] = {
        {"Open", 0}, 
        {"Pin to Sidebar", action_pin_selected},
        {0, 0},
        {"Copy", action_copy_selected},
        {"Cut", action_cut_selected},
        {"Rename", action_rename_selected},
        {"Delete", action_delete_selected},
        {0, 0},
        {"Properties", action_properties}
      };
      
      // Global coordinates for ctxmenu_show
      ctxmenu_show(win->x + mx, win->y + my, folder_items, 9);
      return;
    }
    // Right click on empty area
    else if (rx >= content_x && ry >= content_y && ry < EXPLORER_STATUS_Y(win->height)) {
       static ctxmenu_item_t empty_items[] = {
         {"New Folder", action_new_folder},
         {"Paste", action_paste_here},
         {0, 0},
         {"Refresh", action_refresh_view},
         {"Sort By Name", 0}
       };
       ctxmenu_show(win->x + mx, win->y + my, empty_items, 5);
       return;
    }
  }

  if (app->dialog_active == 3) {
    int dw = 280, dh = 110;
    int dx = (win->width - dw) / 2;
    int dy = (win->height - dh) / 2;
    if (rx >= dx + 105 && rx < dx + 175 && ry >= dy + 75 && ry < dy + 99) {
      app->dialog_active = 0;
      win->needs_redraw = 1;
    }
    return;
  }

  if (app->dialog_active == 5) {
    int dw = 320, dh = 240;
    int dx = (win->width - dw) / 2;
    int dy = (win->height - dh) / 2;
    if (rx >= dx + 125 && rx < dx + 195 && ry >= dy + dh - 40 && ry < dy + dh - 10) {
      app->dialog_active = 0;
      win->needs_redraw = 1;
    }
    return;
  }

  if (app->dialog_active) {
    int dw = 280, dh = 110;
    int dx = (win->width - dw) / 2;
    int dy = (win->height - dh) / 2;

    if (rx >= dx + 60 && rx < dx + 130 && ry >= dy + 75 && ry < dy + 99) {
      dialog_confirm(win);
      win->needs_redraw = 1;
    }
    else if (rx >= dx + 150 && rx < dx + 220 && ry >= dy + 75 && ry < dy + 99) {
      app->dialog_active = 0;
      app->dialog_input[0] = 0;
      app->dialog_cursor = 0;
      win->needs_redraw = 1;
    }
    return;
  }

  // Handle Sidebar Click
  if (new_hover_sb != -1) {
    app->sidebar_sel = new_hover_sb;
    win->needs_redraw = 1;
    app->search_active = 0;
    app->selected_index = -1;
    explorer_record_back(app);
    app->at_this_pc = 0;
    
    if (new_hover_sb == 0) strcpy(app->explorer_path, "/"); // Home
    else if (new_hover_sb == 1) strcpy(app->explorer_path, "/Documents");
    else if (new_hover_sb == 2) strcpy(app->explorer_path, "/Downloads");
    else if (new_hover_sb == 3) strcpy(app->explorer_path, "/Pictures");
    else if (new_hover_sb == 4) app->at_this_pc = 1; // My Computer
    else if (new_hover_sb == 5) strcpy(app->explorer_path, "/"); // Local Disk C:
    else if (new_hover_sb == 6) { // Phone Storage
      if (mtp_is_connected() || mtp_rescan_if_needed()) {
        mtp_close_session();
        strcpy(app->explorer_path, "/phone");
        app->current_phone_folder[0] = 0;
        app->phone_locked = 0;
        for (int c = 0; c < EXPLORER_CACHE_SIZE; c++) {
          if (strncmp(app->dir_cache[c].path, "/phone", 6) == 0) {
            app->dir_cache[c].valid = 0;
          }
        }
      } else {
        explorer_show_popup(app, "Phone not connected via USB");
        win->needs_redraw = 1;
        return;
      }
    }
    
    explorer_refresh(win);
    return;
  }

  // Card 2: Search Bar + Navigation hit tests
  int nav_top = EXPLORER_NAV_Y;
  int nav_bot = EXPLORER_HEADER_Y;

  if (ry >= nav_top && ry < nav_bot) {
    int ax = EXPLORER_NAV_PAD;
    int bs = 28, gap = 6;

    // Search bar (right side)
    if (rx >= w - 215) {
      app->search_focus = 1;
      win->needs_redraw = 1;
      return;
    }

    // Back button
    if (rx >= ax && rx < ax + bs) {
      explorer_nav_back(app, win);
      return;
    }
    // Forward button
    if (rx >= ax + bs + gap && rx < ax + 2 * (bs + gap)) {
      explorer_nav_forward(app, win);
      return;
    }
    // Up button
    if (rx >= ax + 2 * (bs + gap) && rx < ax + 3 * bs + 2 * gap) {
      explorer_record_back(app);
      explorer_go_up(app);
      explorer_refresh(win);
      return;
    }
    // Path field click -> refresh
    if (rx >= ax + 3 * bs + 3 * gap) {
      explorer_refresh(win);
      return;
    }
    app->search_focus = 0;
    win->needs_redraw = 1;
    return;
  }

  // Column Headers (below Card 2)
  if (ry >= EXPLORER_HEADER_Y && ry < EXPLORER_CONTENT_Y && rx >= get_sidebar_width()) {
    return; // No-op for now
  }

  // Card 3: Create buttons at the bottom
  int bot_top = EXPLORER_BOTTOM_Y(win->height);
  if (ry >= bot_top) {
    int bx, byy, bw, bh;
    for (int which = 0; which < 3; which++) {
      explorer_bottom_button_rect(win, which, &bx, &byy, &bw, &bh);
      if (rx >= bx && rx < bx + bw && ry >= byy && ry < byy + bh) {
        if (which == 0) { // + Folder
          app->dialog_active = 1;
          app->dialog_input[0] = 0;
          app->dialog_cursor = 0;
          win->needs_redraw = 1;
        } else if (which == 1) { // + File
          app->dialog_active = 2;
          app->dialog_input[0] = 0;
          app->dialog_cursor = 0;
          win->needs_redraw = 1;
        } else { // Delete
          action_delete_selected();
        }
        return;
      }
    }
    app->search_focus = 0;
    win->needs_redraw = 1;
    return;
  }

  // Content Area Hit Test
  if (new_hover != -1) {
      app->search_focus = 0;
      if (actual_buttons & 1) {
        // Left click: set drag potential (defer open to mouse up)
        app->drag_potential = 1;
        app->drag_potential_idx = new_hover;
        app->drag_potential_mx = rx;
        app->drag_potential_my = ry;
        app->selected_index = new_hover;
        win->needs_redraw = 1;
      } else {
        app->selected_index = new_hover;
        win->needs_redraw = 1;
      }
  } else if (rx >= content_x && ry >= content_y && ry < EXPLORER_STATUS_Y(win->height)) {
      app->search_focus = 0;
      app->selected_index = -1; // Deselect
      win->needs_redraw = 1;
  }
}

static void explorer_on_close(void *w) {
  window_t *win = (window_t *)w;
  if (win->user_data) {
    explorer_app_t *app = (explorer_app_t *)win->user_data;
    if (app->mtp_async_handles) {
      kfree(app->mtp_async_handles);
      app->mtp_async_handles = NULL;
    }
    app->mtp_async_active = 0;
    kfree(win->user_data);
    win->user_data = 0;
  }
}

void explorer_init() {
  window_t *win = winmgr_create_window(-1, -1, 800, 600, "Explorer");
  if (!win) {
    print_serial("EXPLORER: Failed to create window (OOM)\n");
    return;
  }

  explorer_app_t *app = (explorer_app_t *)kmalloc(sizeof(explorer_app_t));
  if (!app) {
    winmgr_close_window(win);
    return;
  }
  for (int i = 0; i < (int)sizeof(explorer_app_t); i++)
    ((char *)app)[i] = 0;

  app->win = win;
  win->user_data = app;

  win->draw = (void (*)(void *))explorer_draw;
  win->on_mouse = (void (*)(void *, int, int, int))explorer_handle_mouse;
  win->on_key = (void (*)(void *, int, char))explorer_handle_key;
  win->on_scroll = (void (*)(void *, int))explorer_on_scroll;
  win->on_copy = explorer_on_copy;
  win->on_cut = explorer_on_cut;
  win->on_paste = explorer_on_paste;
  win->on_drop = explorer_on_drop;
  win->on_close = explorer_on_close;
  win->bg_color = 0xFFFFFFFF; // Pure White
  win->app_type = 5;
  win->blur_enabled = 0;        // Opaque
  win->scroll_line_height = 30; // smooth scroll
  win->flags |= WINDOW_FLAG_NO_TITLEBAR; // Prevent OS from drawing double titlebar
  winmgr_set_window_size_limits(win, 540, 380, 0, 0);

  // Reset state
  app->at_this_pc = 0;
  strcpy(app->explorer_path, "/");
  app->dialog_active = 0;
  app->selected_index = -1;
  app->hover_btn = -1;
  app->hovered_index = -1;
  app->hovered_sidebar = -1;
  app->nav_hover = -1;
  app->bottom_hover = -1;
  app->sort_mode = 0;
  app->drag_potential = 0;
  app->drag_potential_idx = -1;
  app->drag_hover_idx = -1;

  // Ensure standard folders exist
  fat_mkdir("/Downloads");
  fat_mkdir("/Desktop");
  fat_mkdir("/Documents");
  fat_mkdir("/Pictures");
  fat_mkdir("/Recents");

  // Default Pins
  strcpy(app->pinned_names[0], "Work");
  strcpy(app->pinned_paths[0], "/Documents/Work");
  strcpy(app->pinned_names[1], "Personal");
  strcpy(app->pinned_paths[1], "/Documents/Personal");
  app->pinned_count = 2;
  fat_mkdir("/Documents/Work");
  fat_mkdir("/Documents/Personal");

  explorer_refresh(win);
  win->needs_redraw = 1;
}

void explorer_open_phone(void) {
  extern int window_count;
  extern int window_z_order[];
  extern window_t windows[];
  extern void winmgr_bring_to_front(window_t *w);
  extern int ui_dirty;

  window_t *target_win = NULL;
  for (int i = 0; i < window_count; i++) {
    int idx = window_z_order[i];
    if (idx >= 0 && idx < 32 && windows[idx].id != 0 && windows[idx].app_type == 5 && windows[idx].user_data) {
      target_win = &windows[idx];
      break;
    }
  }

  if (!target_win) {
    // No explorer window open yet - create one!
    explorer_init();
    // Find the newly created window
    for (int i = 0; i < window_count; i++) {
      int idx = window_z_order[i];
      if (idx >= 0 && idx < 32 && windows[idx].id != 0 && windows[idx].app_type == 5 && windows[idx].user_data) {
        target_win = &windows[idx];
        break;
      }
    }
  }

  if (target_win) {
    target_win->is_minimized = 0;
    target_win->ws_hidden = 0;
    winmgr_bring_to_front(target_win);

    explorer_app_t *app = (explorer_app_t *)target_win->user_data;
    if (app) {
      app->sidebar_sel = 6; // Phone Storage
      app->at_this_pc = 0;
      app->search_active = 0;
      app->selected_index = -1;
      app->phone_locked = 0;
      app->current_phone_folder[0] = 0;
      strcpy(app->explorer_path, "/phone");

      mtp_close_session();

      // Invalidate phone caches
      for (int c = 0; c < EXPLORER_CACHE_SIZE; c++) {
        if (strncmp(app->dir_cache[c].path, "/phone", 6) == 0) {
          app->dir_cache[c].valid = 0;
        }
      }

      explorer_refresh(target_win);
      target_win->needs_redraw = 1;
      ui_dirty = 1;
    }
  }
}

void explorer_on_phone_hotplug(int connected) {
  static int g_hotplug_busy = 0;
  if (g_hotplug_busy)
    return;
  g_hotplug_busy = 1;

  extern int window_count;
  extern int window_z_order[];
  extern window_t windows[];
  extern int ui_dirty;

  for (int i = 0; i < window_count; i++) {
    int idx = window_z_order[i];
    if (idx >= 0 && idx < 32 && windows[idx].id != 0 && windows[idx].app_type == 5 && windows[idx].user_data) {
      window_t *w = &windows[idx];
      explorer_app_t *app = (explorer_app_t *)w->user_data;
      if (app && app->win == w && !app->is_refreshing) {
        if (app->mtp_async_handles) {
          kfree(app->mtp_async_handles);
          app->mtp_async_handles = NULL;
        }
        app->mtp_async_active = 0;
        app->is_refreshing = 0;

        if (!connected) {
          // If currently browsing phone and it was unplugged, go to This PC
          if (strncmp(app->explorer_path, "/phone", 6) == 0) {
            app->at_this_pc = 1;
            app->sidebar_sel = 4;
            strcpy(app->explorer_path, "/");
          }
        }
        // Invalidate phone caches
        for (int c = 0; c < EXPLORER_CACHE_SIZE; c++) {
          if (strncmp(app->dir_cache[c].path, "/phone", 6) == 0) {
            app->dir_cache[c].valid = 0;
          }
        }
        explorer_refresh(w);
        w->needs_redraw = 1;
        ui_dirty = 1;
      }
    }
  }
  g_hotplug_busy = 0;
}

