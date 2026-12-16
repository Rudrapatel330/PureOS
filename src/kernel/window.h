#ifndef WINDOW_H
#define WINDOW_H

#include "anim.h"
#include "gfx_2d.h"
#include "spinlock.h"
#include <stdint.h>

typedef struct {
  int x, y, w, h;
} rect_t;

#define MAX_WINDOWS 32

/* WIN_DIRTY(w): Mark a window as needing a repaint.
 * This is the correct replacement for ui_dirty = 1.
 * It only recomposites the pixels inside this window instead of the full screen.
 * Usage:  WIN_DIRTY(win);  or  WIN_DIRTY(my_win_ptr);
 */
void compositor_invalidate_rect(int x, int y, int w, int h);
#define WIN_DIRTY(w) do { \
    (w)->needs_redraw = 1; \
    compositor_invalidate_rect((w)->x, (w)->y, (w)->width, (w)->height); \
} while(0)

// Window Flags
#define WINDOW_FLAG_NONE 0x00
#define WINDOW_FLAG_NO_TITLEBAR 0x01
#define WINDOW_FLAG_NO_BORDER 0x02
#define WINDOW_FLAG_NO_CONTROLS 0x04
#define WINDOW_FLAG_TRANSPARENT 0x08
#define WINDOW_FLAG_NON_INTERACTIVE 0x10
#define WINDOW_FLAG_FIXED_SIZE 0x20
#define WINDOW_FLAG_WIDGET 0x40
#define WINDOW_FLAG_NO_CLOSE 0x80
#define WINDOW_FLAG_OPAQUE 0x100

// Linux DRM-aligned per-plane blend equations and scaling filters
typedef enum {
  WIN_BLEND_PIXEL_NONE = 0, // Ignore per-pixel alpha; blend only by global opacity
  WIN_BLEND_PREMULTI   = 1, // RGB is already pre-multiplied by pixel alpha
  WIN_BLEND_COVERAGE   = 2  // Straight ARGB: multiply RGB by (src_a * opacity / 255)
} win_blend_mode_t;

typedef enum {
  WIN_SCALE_FILTER_NEAREST  = 0, // Fast 16.16 nearest-neighbor sampling
  WIN_SCALE_FILTER_BILINEAR = 1  // Exact 16-bit normalized bilinear filtering
} win_scale_filter_t;

typedef struct {
  uint32_t title_color;
  uint32_t title_text_shadow;
  uint32_t border_light;
  uint32_t border_dark;
  uint32_t bg_color;
} window_style_t;

// Predefined Styles
#define STYLE_DEFAULT                                                          \
  (window_style_t){0x000080, 0x000000, 0xFFFFFF, 0x808080, 0xC0C0C0}
#define STYLE_DARK                                                             \
  (window_style_t){0x333333, 0x000000, 0x666666, 0x222222, 0x444444}
#define STYLE_TERMINAL                                                         \
  (window_style_t){0x000000, 0x000000, 0x00FF00, 0x004400, 0x000000}

typedef struct {
  int id;
  int owner_pid; // Process ID of the application that owns this window
  int x, y;
  int prev_x, prev_y; // For smart redraw
  int width, height;
  char title[32];
  uint32_t bg_color;
  window_style_t style;
  // Simple state
  int is_dragging;
  int gpu_drag_active;
  int drag_offset_x;
  int drag_offset_y;

  // Resize state
  int is_resizing;
  int resize_edge;
  int min_w, min_h;
  int max_w, max_h;

  // Phase 3: Window States
  int is_minimized;
  int is_maximized;
  int saved_x, saved_y, saved_w, saved_h;
  int is_snapped; // 1=left, 2=right, 3=top(maximized via snap)
  int is_floating; // 1=exempt from auto-tiling in tiling mode

  // Text Buffer
  char text_buffer[256];
  int cursor_pos;

  // Generic Callbacks
  int needs_redraw;
  void (*draw)(void *win);
  void (*on_mouse)(void *win, int mx, int my, int buttons);
  void (*on_key)(void *win, int key, char ascii);
  void (*on_scroll)(void *win, int direction);
  void (*on_copy)(void *win);
  void (*on_cut)(void *win);
  void (*on_paste)(void *win, const char *text);
  void (*on_drop)(void *win, const char *source_path, const char *name, int is_dir, int is_cut);
  void (*on_close)(void *win);
  void *user_data; // Per-window app state (e.g. terminal instance)
  int app_type;    // 0=terminal, 1=calculator, 2=editor, 3=computer, 4=paint,
                   // 5=files

  // === Legacy/App-specific fields (migrating) ===
  // Editor State
  char **editor_lines;
  int editor_line_count;
  int editor_max_lines;
  int editor_scroll_y;
  int editor_scroll_x;
  int editor_cursor_row;
  int editor_cursor_col;
  int editor_syntax_mode;

  // Paint State
  uint32_t *paint_canvas;
  uint32_t paint_color;
  int paint_brush_size;
  int paint_prev_x;
  int paint_prev_y;

  // SysMon State
  int sysmon_history[60];
  uint32_t sysmon_last_tick;
  uint32_t sysmon_uptime;

  // File Manager / Computer State
  void *files; // For simplicity
  int file_count;
  int selected_file_idx;

  // Selection state
  int sel_start;
  int sel_end;

  // Animation State (New Engine)
  int is_animating;
  int anim_mode; // 1=Open/Restore, 2=Minimize
  animation_t anim_x;
  animation_t anim_y;
  animation_t anim_w;
  animation_t anim_h;

  // Phase 1: Compositor Support & Surface Commit Atomicity
  uint32_t *surface;           // Active draw/staging buffer (matches committed_surface at rest)
  int surface_w;               // Width of active buffer
  int surface_h;               // Height of active buffer
  uint32_t *committed_surface; // Immutable committed snapshot scanned out by compositor
  int committed_w;
  int committed_h;
  uint32_t *staging_surface;   // Back/staging buffer used during staged redraws, resizes, or IPC
  int staging_w;
  int staging_h;
  uint32_t *retired_surface;   // Prior committed buffer awaiting deferred reclamation
  volatile int scanout_refs;   // Active compositor/GPU-drag readers pinning committed_surface
  uint32_t commit_seq;         // Monotonic surface commit counter
  spinlock_irq_t commit_lock;  // Synchronizes surface pointer swaps and dirty flags
  uint8_t opacity;   // 0 to 255 (255 = opaque)
  uint8_t blend_mode;     // win_blend_mode_t (PIXEL_NONE, PREMULTI, COVERAGE)
  uint8_t scaling_filter; // win_scale_filter_t (NEAREST, BILINEAR)

  // Opacity Animation
  animation_t anim_opacity;
  int fading_mode; // 0=None, 1=Fade In, 2=Fade Out

  // Phase 4: Scaling & Warp Support
  float scale;            // 1.0 = Normal size
  animation_t anim_scale; // For scale animations

  // Scroll state
  int scroll_position;
  int content_height;
  int visible_height;
  int max_scroll;
  int scroll_line_height;

  // Momentum
  float vel_x;
  float vel_y;

  int hover_btn; // 0=none, 1=min, 2=max, 3=close

  // Phase 3: Blur Support
  int blur_enabled;
  uint8_t blur_strength;

  // Legacy support (to be removed or adapted)
  int taskbar_x;
  int taskbar_y;
  int launch_x;
  int launch_y;
  int pinch_top;

  // Sub-window dirty rect tracking
  int sub_dirty_active;
  rect_t sub_dirty;



  // Virtual workspace support
  int workspace; // 0-3: which workspace this window belongs to
  int ws_hidden; // 1 = hidden because on a different workspace
  int is_sticky; // 1 = visible on all workspaces (taskbar, desktop, etc.)
  int exists;    // 1 = window slot is in use

  uint32_t flags;
  int always_on_top;
  int watchdog; // Frame-based counter to clear stuck animations

  int in_frame_render; // 1 = window manager is rendering titlebar chrome/frame; 0 = app rendering (clipped to y >= 32)

  // 64-slice mesh for high-fidelity warping
  float mesh_lx[64];
  float mesh_rx[64];
  float mesh_ty[64];
} window_t;

void winmgr_damage_window_motion(window_t *win, int old_x, int old_y, int new_x, int new_y);

extern window_t *active_window;
extern window_t windows[MAX_WINDOWS];
extern int window_z_order[MAX_WINDOWS];
extern int window_count;

void winmgr_init();
window_t *winmgr_create_window(int x, int y, int w, int h, const char *title);
window_t *winmgr_create_widget(int x, int y, int w, int h, const char *title);
window_t *winmgr_get_window_by_app_type(int app_type);
void winmgr_set_window_size_limits(window_t *win, int min_w, int min_h, int max_w, int max_h);
int winmgr_get_resize_edge(window_t *win, int mx, int my);
void winmgr_invalidate_rect(window_t *win, int x, int y, int w, int h);
void winmgr_blit(window_t *dst, int dx, int dy, const uint32_t *src, int sw,
                 int sh, int sx, int sy, int w, int h);
void winmgr_blend_blit(window_t *dst, int dx, int dy, const uint32_t *src,
                       int sw, int sh, int sx, int sy, int w, int h,
                       uint8_t alpha);
void winmgr_scroll_content(window_t *win, int rx, int ry, int rw, int rh, int dy);
void winmgr_fill_rect(window_t *win, int x, int y, int w, int h,
                      uint32_t color);
void winmgr_draw_rounded_rect_ex(window_t *win, int x, int y, int w, int h,
                                 uint32_t bg_color, int border_thickness,
                                 uint32_t border_color, int radius);
void winmgr_draw_rect(window_t *win, int x, int y, int w, int h,
                      uint32_t color);
void winmgr_draw_line(window_t *win, int x1, int y1, int x2, int y2,
                      uint32_t color);
void winmgr_draw_line_aa(window_t *win, int x1, int y1, int x2, int y2,
                         uint32_t color);
void winmgr_draw_circle_solid(window_t *win, int cx, int cy, int radius,
                              uint32_t color);
void winmgr_draw_circle_aa(window_t *win, int cx, int cy, int radius,
                           uint32_t color);
void winmgr_fill_rounded_rect(window_t *win, int x, int y, int w, int h,
                              int radius, uint32_t color);
void winmgr_draw_rounded_rect(window_t *win, int x, int y, int w, int h,
                              int radius, uint32_t color);
void winmgr_fill_polygon(window_t *win, const gfx_point_t *points, int count,
                         uint32_t color);
void winmgr_fill_rect_gradient_v(window_t *win, int x, int y, int w, int h,
                                 uint32_t col_top, uint32_t col_bot);
void winmgr_fill_rect_gradient_h(window_t *win, int x, int y, int w, int h,
                                 uint32_t col_left, uint32_t col_right);
void winmgr_fill_rect_gradient_radial(window_t *win, int cx, int cy, int radius,
                                      uint32_t col_center, uint32_t col_edge);
void winmgr_fill_rect_gradient_angle(window_t *win, int cx, int cy, int radius,
                                     uint32_t col_start, uint32_t col_end);
void winmgr_draw_arc_aa(window_t *win, int x, int y, int radius, int quadrant,
                        uint32_t color);
void winmgr_put_pixel(window_t *win, int x, int y, uint32_t color);
void winmgr_draw_text(window_t *win, int x, int y, const char *text,
                      uint32_t color);
void winmgr_draw_text_mono(window_t *win, int x, int y, const char *text,
                           uint32_t color);
void winmgr_draw_char_mono(window_t *win, int x, int y, unsigned char c,
                           uint32_t color);
int winmgr_measure_text(const char *text);
int winmgr_measure_text_mono(const char *text);
int winmgr_get_mono_cell_width(void);
void winmgr_render_all();
void winmgr_render_text_all();
void winmgr_render_titlebar(window_t *win);
void winmgr_render_window(window_t *win);
void winmgr_set_blur(window_t *win, int enabled, uint8_t strength);

// Surface State vs. Commit Atomicity API (Linux DRM atomic swap model)
int winmgr_prepare_staging_surface(window_t *win, int w, int h);
int winmgr_commit_surface(window_t *win);
void winmgr_abort_staged_draw(window_t *win);
uint32_t *winmgr_begin_ipc_staging(window_t *win, int *out_w, int *out_h);
int winmgr_commit_ipc_frame(window_t *win);
uint32_t *winmgr_acquire_committed_surface(window_t *win, int *out_w, int *out_h);
void winmgr_release_committed_surface(window_t *win);
void winmgr_reclaim_retired_surfaces(void);
void winmgr_free_window_surfaces(window_t *win);

// Render all (flush updates)
void winmgr_flush_updates();
// Animation Helper
void start_window_anim(window_t *win, int sx, int sy, int sw, int sh, int ex,
                       int ey, int ew, int eh, float duration, int type);
void start_window_spring(window_t *win, int sx, int sy, int sw, int sh, int ex,
                         int ey, int ew, int eh, float stiffness,
                         float damping);
void draw_anim_ghost(window_t *win, rect_t clip);
void winmgr_init_mesh(window_t *win);

void winmgr_draw_button(window_t *win, int x, int y, int w, int h,
                        const char *label);
void window_handle_key(int key, char c);
// Returns 1 if handled/consumed
int window_handle_mouse(window_t *win, int mx, int my, int buttons, int is_click);
int winmgr_handle_mouse_global(int mx, int my, int buttons);
void winmgr_handle_scroll(int mx, int my, int scroll);
void winmgr_close_window(window_t *win);
void winmgr_close_active(void);
void winmgr_bring_to_front(window_t *win);
// Tiling & Layout Modes
typedef enum {
  LAYOUT_FLOATING = 0,
  LAYOUT_MASTER_STACK = 1,
  LAYOUT_GRID = 2,
  LAYOUT_TABBED = 3,
  LAYOUT_MONOCLE = 4,
  LAYOUT_COUNT
} wm_layout_t;

void winmgr_set_layout(wm_layout_t layout);
wm_layout_t winmgr_get_layout(void);
const char *winmgr_get_layout_name(void);
const char *winmgr_get_layout_badge(void);
void winmgr_cycle_layout(void);
void winmgr_tile_recalculate(int animate);
void winmgr_toggle_floating(window_t *win);
void winmgr_promote_master(window_t *win);
void winmgr_focus_next_tile(int direction);
void winmgr_swap_tile(int direction);
void winmgr_adjust_master_ratio(float delta);
void winmgr_cycle_gaps(void);
int winmgr_get_gap_size(void);

extern window_t windows[MAX_WINDOWS];
extern int window_count;

#endif
