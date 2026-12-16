#include "../kernel/ui_layout.h"
#include "../drivers/video_dev.h"
#include "../kernel/heap.h"
#include "../kernel/string.h"
#include "../kernel/window.h"
#include "../kernel/task.h"

extern int ui_dirty;
extern void print_serial(const char *);

/* Rust-based video acceleration (from rust/src/video_accel.rs) */
extern int vmsvga_video_should_decode(void);
extern void vmsvga_scaled_blit(
    const uint32_t *src, uint32_t src_w, uint32_t src_h,
    uint32_t *dst, uint32_t surface_w,
    uint32_t dst_x, uint32_t dst_y_offset,
    uint32_t dst_w, uint32_t dst_h);

/* Compositor dirty rect — only redraw the video window, not the whole screen */
extern void compositor_invalidate_rect(int x, int y, int w, int h);

typedef struct {
  video_ctx_t *v_ctx;
  uint32_t last_tick;
  char current_file[128];
  volatile int frame_ready;
} videoplayer_state_t;

static void videoplayer_thread(void);

static void videoplayer_draw_cb(void *w) {
  window_t *win = (window_t *)w;
  videoplayer_state_t *state = (videoplayer_state_t *)win->user_data;

  if (state && state->v_ctx && state->v_ctx->frame_buffer) {
    int src_w = state->v_ctx->width;
    int src_h = state->v_ctx->height;
    
    int dst_w = win->width;
    int dst_h = win->height - 24;

    if (dst_w <= 0 || dst_h <= 0) return;

    // Fast scaled blit using Rust precomputed lookup tables (no per-pixel division)
    vmsvga_scaled_blit(
        state->v_ctx->frame_buffer,
        (uint32_t)src_w, (uint32_t)src_h,
        win->surface, (uint32_t)win->surface_w,
        0, 24,
        (uint32_t)dst_w, (uint32_t)dst_h);
  } else {
    // Draw background (Opaque Black) only if there is no video loaded
    winmgr_fill_rect(win, 0, 24, win->width, win->height - 24, 0xFF000000);
    int fs = ui_get_font_scale();
    winmgr_draw_text(win, (win->width - 120) / 2, (win->height - fs) / 2, "No Video Loaded", 0xFFFFFF);
  }
}

static void videoplayer_on_close(void *w) {
  window_t *win = (window_t *)w;
  videoplayer_state_t *state = (videoplayer_state_t *)win->user_data;
  if (state) {
    if (state->v_ctx) {
      video_close(state->v_ctx);
      state->v_ctx = NULL;
    }
    kfree(state);
    win->user_data = NULL;
  }
}

static void videoplayer_on_key(void *w, int key, char c) {
  // Media controls could go here
}

void videoplayer_init(const char *path) {
  window_t *win = winmgr_create_window(-1, -1, 640, 480, "Video Player");
  if (!win)
    return;

  videoplayer_state_t *state = kmalloc(sizeof(videoplayer_state_t));
  memset(state, 0, sizeof(videoplayer_state_t));

  win->user_data = state;
  win->draw = videoplayer_draw_cb;
  win->on_key = videoplayer_on_key;
  win->on_close = videoplayer_on_close;
  win->app_type = 8;          // APP_VIDEOPLAYER
  win->bg_color = 0xFF000000; // Black background for video
  winmgr_set_window_size_limits(win, 480, 340, 0, 0);

  if (!path)
    path = "/VIDEOTES.MP4";

  if (path) {
    state->v_ctx = video_open(path);
    if (state->v_ctx) {
      strncpy(win->title, "Video Player - Playing", 31);
    } else {
      strncpy(win->title, "Video Player - Error", 31);
    }
  }

  extern task_t* create_task(void (*entry)(), char *name);
  extern int videoplayer_task_running;
  if (!videoplayer_task_running) {
      videoplayer_task_running = 1;
      task_t *vtask = create_task(videoplayer_thread, "VideoDecoder");
      if (vtask) {
          vtask->priority = 10; // High priority for smooth video playback
          vtask->home_cpu = 1;  // Steer towards Core 1 (leaving Core 0 for UI)
          vtask->last_cpu = 1;
      }
  }
}

int videoplayer_task_running = 0;

static inline void videoplayer_yield(void) {
  __asm__ volatile("int $49");
}

static void videoplayer_thread(void) {
  while (videoplayer_task_running) {
    if (!vmsvga_video_should_decode()) {
      videoplayer_yield();
      continue;
    }

    int found = 0;
    int did_work = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) {
      if (windows[i].id != 0 && windows[i].draw == videoplayer_draw_cb) {
        found = 1;
        videoplayer_state_t *state = (videoplayer_state_t *)windows[i].user_data;
        if (state && state->v_ctx && state->v_ctx->is_playing) {
          // If the UI hasn't consumed the last frame, don't overwrite it immediately.
          // This prevents tearing and limits decode speed to the display refresh rate.
          if (!state->frame_ready) {
            int ret = video_decode_frame(state->v_ctx);
            if (ret > 0) {
              state->frame_ready = 1;
              did_work = 1; // Produced a frame, yield to let UI draw it
            } else if (ret == 0) {
              did_work = 0; // Did some work, but no frame yet, DO NOT yield, keep decoding
            } else {
              did_work = 1; // Error or EOF, yield
            }
          } else {
             did_work = 1; // Waiting for UI to draw, yield
          }
        }
      }
    }

    if (!found) {
      videoplayer_task_running = 0;
      break;
    }
    
    // Only yield if we produced a frame, or if we are waiting for the UI.
    if (did_work) {
       videoplayer_yield();
    }
  }
}

// In kernel loop, we check for decoded frames to update the UI thread-safely
void videoplayer_update() {
  for (int i = 0; i < MAX_WINDOWS; i++) {
    if (windows[i].draw == videoplayer_draw_cb) {
      videoplayer_state_t *state = (videoplayer_state_t *)windows[i].user_data;
      if (state && state->v_ctx && state->frame_ready) {
        state->frame_ready = 0;
        // Use winmgr_invalidate_rect to set a sub_dirty region for just the video playback area.
        winmgr_invalidate_rect(&windows[i], 0, 24, windows[i].width, windows[i].height - 24);
        windows[i].needs_redraw = 1;
      }
    }
  }
}
