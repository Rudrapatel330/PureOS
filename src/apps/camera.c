#include "../kernel/ui_layout.h"
#include "../kernel/heap.h"
#include "../kernel/string.h"
#include "../kernel/window.h"
#include "../fs/vfs.h"
#include "../drivers/camera.h"

extern int ui_dirty;
extern void print_serial(const char *);

/* Non-zero while at least one Camera window is open (kept in the driver so
   camera_update() can skip its test-pattern work when nobody can see it). */
int camera_app_visible = 0;

typedef struct {
  camera_ctx_t *cam_ctx;
  int is_active;
} camera_app_state_t;

static void camera_draw_cb(void *w) {
  window_t *win = (window_t *)w;
  camera_app_state_t *state = (camera_app_state_t *)win->user_data;

  // Draw background (Opaque Black)
  winmgr_fill_rect(win, 2, 24, win->width - 4, win->height - 26, 0xFF000000);

  if (state && state->cam_ctx && state->cam_ctx->frame_buffer) {
    int src_w = state->cam_ctx->width;
    int src_h = state->cam_ctx->height;
    int dst_w = src_w * 2;
    int dst_h = src_h * 2;

    // Center upscaled video in window
    int off_x = (win->width - dst_w) / 2;
    int off_y = (win->height - dst_h) / 2 + 12;

    if (off_x < 2) off_x = 2;
    if (off_y < 24) off_y = 24;

    if (off_x >= win->surface_w || off_y >= win->surface_h) return;

    uint32_t *src = state->cam_ctx->frame_buffer;
    uint32_t *dst = win->surface;

    int max_h = (dst_h < (win->surface_h - off_y)) ? dst_h : (win->surface_h - off_y);
    int max_w = (dst_w < (win->surface_w - off_x)) ? dst_w : (win->surface_w - off_x);

    for (int y = 0; y < max_h; y++) {
      uint32_t *dst_row = &dst[(off_y + y) * win->surface_w];
      uint32_t *src_row = &src[(y / 2) * src_w];
      for (int x = 0; x < max_w; x++) {
        dst_row[off_x + x] = 0xFF000000 | src_row[x / 2];
      }
    }
  } else {
    winmgr_draw_text(win, 50, 100, "Camera Not Found", 0xFFFFFF);
  }
}

static void camera_on_close(void *w) {
  window_t *win = (window_t *)w;
  camera_app_state_t *state = (camera_app_state_t *)win->user_data;
  if (state) {
    kfree(state);
    win->user_data = NULL;
  }
  camera_app_visible = 0;
}

void camera_app_init() {
  window_t *win = winmgr_create_window(-1, -1, 360, 320, "Camera");
  if (!win) return;
  winmgr_set_window_size_limits(win, 360, 320, 0, 0);

  camera_app_state_t *state = kmalloc(sizeof(camera_app_state_t));
  memset(state, 0, sizeof(camera_app_state_t));

  state->cam_ctx = camera_get_ctx();
  if (state->cam_ctx) {
    state->is_active = 1;
  }

  win->user_data = state;
  win->draw = camera_draw_cb;
  win->on_close = camera_on_close;
  win->bg_color = 0xFF000000;
}

void camera_app_update() {
  extern window_t windows[];
  camera_app_visible = 0;
  for (int i = 0; i < MAX_WINDOWS; i++) {
    if (windows[i].id != 0 && windows[i].draw == camera_draw_cb) {
      camera_app_visible = 1;
      camera_app_state_t *state = (camera_app_state_t *)windows[i].user_data;
      if (state && state->is_active && state->cam_ctx) {
        windows[i].needs_redraw = 1;
        WIN_DIRTY(&windows[i]);
      }
    }
  }
}
