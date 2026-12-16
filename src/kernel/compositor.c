#include "compositor.h"
#include "../gui/shellbar_color.h"
#include "../drivers/bga.h"
#include "../drivers/vga.h"
#include "../gui/startmenu.h"
#include "../gui/sysmenu.h"
#include "../gui/taskbar.h"
#include "../ui/ctxmenu.h"
#include "desktop.h"
#include "config.h"
#include "gfx_2d.h"
#include "hal/gfx_device.h"
#include "../drivers/vmsvga3d.h"
#include "heap.h"
#include "screen.h"
#include "string.h"
#include "window.h"

extern void startmenu_draw(uint32_t *buffer, rect_t clip);
extern void menubar_draw(uint32_t *buffer, rect_t clip);
extern void sysmenu_draw(uint32_t *buffer, rect_t clip);
extern int lockscreen_active;
extern int mouse_x, mouse_y;
extern window_t *active_window;
extern void print_serial(const char *str);
extern uint64_t get_tsc_freq_ms(void);

#ifndef MAX_WINDOWS
#define MAX_WINDOWS 32
#endif

int alt_tab_active = 0;
int mission_control_active = 0;

static inline uint64_t rdtsc(void) {
  uint32_t lo, hi;
  __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
  return ((uint64_t)hi << 32) | lo;
}

extern void desktop_render_icons(uint32_t *target, rect_t clip);
extern void desktop_render_widgets(uint32_t *target, rect_t clip);
extern int start_menu_open;
extern window_t windows[];
extern int window_count;

int current_fps = 0;
uint64_t compositor_cycles = 0;
static uint64_t last_fps_ns = 0;
static int frames_this_second = 0;

void compositor_blur_rect(uint32_t *buffer, int x, int y, int w, int h,
                          int radius);

#define TILE_SIZE 32
#define TILE_SHIFT 5
#define TILE_GRID_MAX_W 80 // Up to 2560px screen width
#define TILE_GRID_MAX_H 50 // Up to 1600px screen height
#define MAX_COLLAPSED_RECTS 32

static uint8_t tile_grid[TILE_GRID_MAX_H][TILE_GRID_MAX_W];
static uint8_t g_active_tiles[TILE_GRID_MAX_H][TILE_GRID_MAX_W];
static int tile_grid_w = 0;
static int tile_grid_h = 0;
static int g_total_dirty_tiles = 0;

static rect_t collapsed_rects[MAX_COLLAPSED_RECTS];
static int collapsed_count = 0;

// Global references from kernel.c / screen.h
extern uint32_t *backbuffer;
extern uint32_t *desktop_buffer;
extern int screen_width;
extern int screen_height;
extern uint32_t *real_lfb;

// GPU compositor surface for 3D-accelerated presentation
static uint32_t g_gpu_compositor_surface = 0;

window_t *g_gpu_drag_window = 0;
uint32_t g_gpu_drag_snap_a = 0;
uint32_t g_gpu_drag_snap_b = 0;
uint32_t g_gpu_drag_scratch = 0;

// --- CUBE MODE START ---
static inline float c_abs(float x) { return x < 0 ? -x : x; }
static inline float c_sin(float x) {
  while (x > 3.14159f)
    x -= 6.28318f;
  while (x < -3.14159f)
    x += 6.28318f;
  float x2 = x * x;
  return x - (x * x2) / 6.0f + (x * x2 * x2) / 120.0f;
}
static inline float c_cos(float x) { return c_sin(x + 1.57079f); }

int in_cube_mode = 0;
float cube_angle = 0.0f;
float cube_target_angle = 0.0f;
int cube_drag_mx = -1;
uint32_t *ws_buffers[16] = {0};

static void compositor_render_rect(rect_t clip);
static void compositor_invalidate_rect_internal(int x, int y, int w, int h);

void compositor_create_cube_buffers(void) {
  extern int num_workspaces;
  extern int workspace_get_current(void);
  extern void workspace_switch(int idx);
  int old_ws = workspace_get_current();
  for (int i = 0; i < num_workspaces; i++) {
    if (!ws_buffers[i])
      ws_buffers[i] = kmalloc(screen_width * screen_height * 4);
    if (!ws_buffers[i])
      continue;

    workspace_switch(i);
    uint32_t *old_bg = backbuffer;
    backbuffer = ws_buffers[i];

    rect_t screen_r = {0, 0, screen_width, screen_height};
    compositor_render_rect(screen_r);

    backbuffer = old_bg;
  }
  workspace_switch(old_ws);
}

void compositor_free_cube_buffers(void) {
  for (int i = 0; i < 16; i++) {
    if (ws_buffers[i]) {
      kfree(ws_buffers[i]);
      ws_buffers[i] = 0;
    }
  }
}

void compositor_draw_cube(void) {
  extern void fast_fill(uint32_t *, uint32_t, int);
  fast_fill(backbuffer, 0xFF111111, screen_width * screen_height);

  float focal = screen_width * 1.0f;
  float cube_z = screen_width * 1.5f;
  float cube_size = screen_width * 0.5f;

  extern int num_workspaces;
  for (int i = 0; i < num_workspaces; i++) {
    float face_angle = i * 1.57079f - cube_angle;

    while (face_angle > 3.14159f)
      face_angle -= 6.28318f;
    while (face_angle < -3.14159f)
      face_angle += 6.28318f;

    if (c_abs(face_angle) > 1.57079f)
      continue;
    if (!ws_buffers[i])
      continue;

    float cosA = c_cos(face_angle);
    float sinA = c_sin(face_angle);

    float lx = -cube_size;
    float rlx = lx * cosA + cube_size * sinA;
    float rlz = lx * sinA - cube_size * cosA;

    float rx = cube_size;
    float rrx = rx * cosA + cube_size * sinA;
    float rrz = rx * sinA - cube_size * cosA;

    float pzL = rlz + cube_z;
    float pzR = rrz + cube_z;

    int scr_lx = (int)(screen_width / 2.0f + (rlx * focal / pzL));
    int scr_rx = (int)(screen_width / 2.0f + (rrx * focal / pzR));

    if (scr_lx > scr_rx)
      continue;

    for (int x = scr_lx; x <= scr_rx; x++) {
      if (x < 0 || x >= screen_width)
        continue;

      float t = (float)(x - scr_lx) / (float)(scr_rx - scr_lx + 0.001f);
      float z_inv = (1.0f - t) / pzL + t / pzR;
      float u = (t / pzR) / z_inv;

      int tex_x = (int)(u * screen_width);
      if (tex_x < 0)
        tex_x = 0;
      if (tex_x >= screen_width)
        tex_x = screen_width - 1;

      float top_yL = (-screen_height / 2.0f) * focal / pzL;
      float bot_yL = (screen_height / 2.0f) * focal / pzL;
      float top_yR = (-screen_height / 2.0f) * focal / pzR;
      float bot_yR = (screen_height / 2.0f) * focal / pzR;

      float scr_top_y = top_yL * (1.0f - u) + top_yR * u + screen_height / 2.0f;
      float scr_bot_y = bot_yL * (1.0f - u) + bot_yR * u + screen_height / 2.0f;

      int y0 = (int)scr_top_y;
      int y1 = (int)scr_bot_y;
      if (y0 < 0)
        y0 = 0;
      if (y1 >= screen_height)
        y1 = screen_height - 1;

      int col_h = y1 - y0;
      if (col_h <= 0)
        continue;

      uint32_t *src_col = ws_buffers[i];
      int step_y =
          (screen_height << 16) / (int)(scr_bot_y - scr_top_y + 0.001f);
      int tex_y_fixed = 0;
      if (scr_top_y < 0.0f) {
        tex_y_fixed = (int)(-scr_top_y * (float)screen_height * 65536.0f /
                            (scr_bot_y - scr_top_y + 0.001f));
      }

      for (int y = y0; y <= y1; y++) {
        int tex_y = tex_y_fixed >> 16;
        tex_y_fixed += step_y;
        if (tex_y < 0)
          tex_y = 0;
        if (tex_y >= screen_height)
          tex_y = screen_height - 1;
        backbuffer[y * screen_width + x] =
            src_col[tex_y * screen_width + tex_x];
      }
    }
  }
}

void compositor_handle_cube_drag(int mx, int my, int dx, int dy, int btns) {
  extern int num_workspaces;
  if (num_workspaces <= 1)
    return;

  if (btns & 1) {
    if (!in_cube_mode && my < 24) {
      if (c_abs((float)dx) > 2) {
        in_cube_mode = 1;
        cube_drag_mx = mx;
        extern int workspace_get_current(void);
        cube_angle = workspace_get_current() * 1.57079f;
        compositor_create_cube_buffers();
      }
    }
    if (in_cube_mode) {
      float angle_delta = (float)dx * 0.01f;
      cube_angle -= angle_delta;
      cube_drag_mx = mx;
      compositor_invalidate_rect_internal(0, 0, screen_width, screen_height);
    }
  } else {
    if (in_cube_mode) {
      int ws = (int)(cube_angle / 1.57079f + 0.5f);
      if (ws < 0)
        ws = 0;
      if (ws >= num_workspaces)
        ws = num_workspaces - 1;
      cube_target_angle = ws * 1.57079f;
      cube_drag_mx = -1;
    }
  }
}
// --- CUBE MODE END ---

// (moved to top of file)

int disable_animations = 0; // Default to enabled

static int debug_mode = 0;
static int current_should_blur = 0; // Global blur state for the current frame
static int last_bg_blurred = 0;     // Persistence for state change detection
static rect_t overlay_rect = {0, 0, 0, 0};
static int overlay_active = 0;
volatile int force_full_redraw = 0;

uint32_t *blurred_desktop_buffer = 0;
int desktop_blur_dirty = 1;

// Forward declarations needed by multiple functions in this file
extern void simd_memcpy_32(uint32_t *dest, const uint32_t *src, size_t count);
extern void simd_blend_32(uint32_t *dest, const uint32_t *src, uint8_t global_alpha, size_t count);
extern void simd_blend_32_mode(uint32_t *dest, const uint32_t *src, uint8_t global_alpha, size_t count, int blend_mode);
extern void simd_fill_32(uint32_t *dest, uint32_t value, size_t count);
void compositor_picom_liquid_glass(uint32_t *target_buffer, int screen_w, int screen_h, int bx, int by, int bw, int bh, int passes, uint32_t tint_color, int r_corner);

// --- WARP DOWNSAMPLE SCRATCH BUFFER ---
// Lazily allocated on first genie animation, reused across all subsequent ones.
static uint32_t *warp_scratch = 0;
static int warp_scratch_size = 0; // capacity in pixels (w*h)

int magnifier_enabled = 0; // DISABLED BY DEFAULT
float magnifier_scale = 2.0f;

// 32-bit ARGB Blending with Linux DRM pixel blend modes and exact / 255 rounding
uint32_t compositor_blend_color(uint32_t src, uint32_t dst,
                                uint8_t global_alpha, uint8_t blend_mode) {
  if (global_alpha == 0)
    return dst;

  uint32_t ga = (uint32_t)global_alpha;
  uint32_t sr = (src >> 16) & 0xFFU;
  uint32_t sg = (src >> 8) & 0xFFU;
  uint32_t sb = src & 0xFFU;
  uint32_t dr = (dst >> 16) & 0xFFU;
  uint32_t dg = (dst >> 8) & 0xFFU;
  uint32_t db = dst & 0xFFU;

  if (blend_mode == WIN_BLEND_PIXEL_NONE) {
    if (ga == 255U)
      return src | 0xFF000000U;
    uint32_t inv = 255U - ga;
    uint32_t sum_r = sr * ga + dr * inv;
    uint32_t sum_g = sg * ga + dg * inv;
    uint32_t sum_b = sb * ga + db * inv;
    uint32_t r = (sum_r + (sum_r >> 8) + 1U) >> 8;
    uint32_t g = (sum_g + (sum_g >> 8) + 1U) >> 8;
    uint32_t b = (sum_b + (sum_b >> 8) + 1U) >> 8;
    return 0xFF000000U | (r << 16) | (g << 8) | b;
  }

  uint32_t src_alpha = (src >> 24) & 0xFFU;
  uint32_t prod_a = src_alpha * ga;
  uint32_t eff_a = (prod_a + (prod_a >> 8) + 1U) >> 8;
  uint32_t inv_a = (eff_a >= 255U) ? 0U : (255U - eff_a);

  if (blend_mode == WIN_BLEND_PREMULTI) {
    uint32_t sum_r = sr * ga + dr * inv_a;
    uint32_t sum_g = sg * ga + dg * inv_a;
    uint32_t sum_b = sb * ga + db * inv_a;
    uint32_t r = (sum_r + (sum_r >> 8) + 1U) >> 8;
    uint32_t g = (sum_g + (sum_g >> 8) + 1U) >> 8;
    uint32_t b = (sum_b + (sum_b >> 8) + 1U) >> 8;
    if (r > 255U) r = 255U;
    if (g > 255U) g = 255U;
    if (b > 255U) b = 255U;
    return 0xFF000000U | (r << 16) | (g << 8) | b;
  }

  // WIN_BLEND_COVERAGE (straight ARGB)
  if (eff_a == 0U)
    return dst;
  if (eff_a >= 255U)
    return src | 0xFF000000U;

  uint32_t sum_r = sr * eff_a + dr * inv_a;
  uint32_t sum_g = sg * eff_a + dg * inv_a;
  uint32_t sum_b = sb * eff_a + db * inv_a;
  uint32_t r = (sum_r + (sum_r >> 8) + 1U) >> 8;
  uint32_t g = (sum_g + (sum_g >> 8) + 1U) >> 8;
  uint32_t b = (sum_b + (sum_b >> 8) + 1U) >> 8;
  return 0xFF000000U | (r << 16) | (g << 8) | b;
}

// Exact 16-bit normalized bilinear sampler (weight sum strictly 65536 = 256*256)
uint32_t compositor_bilinear_argb(uint32_t c00, uint32_t c10,
                                  uint32_t c01, uint32_t c11,
                                  int u_frac, int v_frac) {
  if (u_frac < 0) u_frac = 0;
  else if (u_frac > 255) u_frac = 255;
  if (v_frac < 0) v_frac = 0;
  else if (v_frac > 255) v_frac = 255;

  if (u_frac == 0 && v_frac == 0)
    return c00;

  uint32_t u = (uint32_t)u_frac;
  uint32_t v = (uint32_t)v_frac;
  uint32_t u_inv = 256U - u;
  uint32_t v_inv = 256U - v;

  uint32_t w00 = u_inv * v_inv;
  uint32_t w10 = u * v_inv;
  uint32_t w01 = u_inv * v;
  uint32_t w11 = u * v;

  uint32_t a = (((c00 >> 24) & 0xFFU) * w00 + ((c10 >> 24) & 0xFFU) * w10 +
                ((c01 >> 24) & 0xFFU) * w01 + ((c11 >> 24) & 0xFFU) * w11 +
                32768U) >>
               16;
  uint32_t r = (((c00 >> 16) & 0xFFU) * w00 + ((c10 >> 16) & 0xFFU) * w10 +
                ((c01 >> 16) & 0xFFU) * w01 + ((c11 >> 16) & 0xFFU) * w11 +
                32768U) >>
               16;
  uint32_t g = (((c00 >> 8) & 0xFFU) * w00 + ((c10 >> 8) & 0xFFU) * w10 +
                ((c01 >> 8) & 0xFFU) * w01 + ((c11 >> 8) & 0xFFU) * w11 +
                32768U) >>
               16;
  uint32_t b = ((c00 & 0xFFU) * w00 + (c10 & 0xFFU) * w10 +
                (c01 & 0xFFU) * w01 + (c11 & 0xFFU) * w11 + 32768U) >>
               16;

  return (a << 24) | (r << 16) | (g << 8) | b;
}

static inline uint32_t bilinear_blend_argb(uint32_t c00, uint32_t c10,
                                           uint32_t c01, uint32_t c11,
                                           int u_frac, int v_frac) {
  return compositor_bilinear_argb(c00, c10, c01, c11, u_frac, v_frac);
}

static inline uint32_t blend_color_32(uint32_t src, uint32_t dst,
                                      uint8_t global_alpha) {
  return compositor_blend_color(src, dst, global_alpha, WIN_BLEND_COVERAGE);
}

// Clip-preserving 16.16 fixed-point scale preparation (mirrors drm_rect_clip_scaled)
int compositor_prepare_scaled_span(int surf_w, int surf_h,
                                   int dst_x, int dst_y, int dst_w, int dst_h,
                                   rect_t clip, int bounds_w, int bounds_h,
                                   comp_scaled_span_t *out) {
  if (!out)
    return 0;
  out->visible = 0;

  if (surf_w <= 0 || surf_h <= 0 || dst_w <= 0 || dst_h <= 0 ||
      bounds_w <= 0 || bounds_h <= 0) {
    return 0;
  }

  int64_t step_x64 = ((int64_t)surf_w << 16) / (int64_t)dst_w;
  int64_t step_y64 = ((int64_t)surf_h << 16) / (int64_t)dst_h;
  const int64_t min_scale_fp = (1LL << 8);   // Up to 256x upscale
  const int64_t max_scale_fp = (512LL << 16); // Up to 512x downscale
  if (step_x64 < min_scale_fp || step_x64 > max_scale_fp ||
      step_y64 < min_scale_fp || step_y64 > max_scale_fp) {
    return 0;
  }

  int cx1 = dst_x;
  int cy1 = dst_y;
  int cx2 = dst_x + dst_w;
  int cy2 = dst_y + dst_h;

  if (clip.x > cx1) cx1 = clip.x;
  if (clip.y > cy1) cy1 = clip.y;
  if (0 > cx1) cx1 = 0;
  if (0 > cy1) cy1 = 0;

  if (clip.x + clip.w < cx2) cx2 = clip.x + clip.w;
  if (clip.y + clip.h < cy2) cy2 = clip.y + clip.h;
  if (bounds_w < cx2) cx2 = bounds_w;
  if (bounds_h < cy2) cy2 = bounds_h;

  if (cx1 >= cx2 || cy1 >= cy2)
    return 0;

  int diff_x = cx1 - dst_x;
  int diff_y = cy1 - dst_y;
  int64_t sx_fp = (int64_t)diff_x * step_x64;
  int64_t sy_fp = (int64_t)diff_y * step_y64;
  int64_t sw_fp = (int64_t)(cx2 - cx1) * step_x64;
  int64_t sh_fp = (int64_t)(cy2 - cy1) * step_y64;

  out->src_x = (int32_t)sx_fp;
  out->src_y = (int32_t)sy_fp;
  out->src_w = (int32_t)sw_fp;
  out->src_h = (int32_t)sh_fp;
  out->dst_x = cx1;
  out->dst_y = cy1;
  out->dst_w = cx2 - cx1;
  out->dst_h = cy2 - cy1;
  out->step_x = (int32_t)step_x64;
  out->step_y = (int32_t)step_y64;
  out->visible = 1;
  return 1;
}

// 32-bit ARGB Scaled Blending (clip-preserving 16.16 scaler + SIMD row blend)
void compositor_scaled_blend(window_t *win, rect_t clip) {
  if (!win || win->id == 0)
    return;
  if (win->anim_mode != 3 && win->scale <= 0.05f)
    return;
  if (win->opacity <= 1)
    return;
  if (win->opacity > 255)
    win->opacity = 255;

  int dw, dh;
  if (win->anim_mode == 3) {
    dw = (int)win->anim_w.current_val;
    dh = (int)win->anim_h.current_val;
  } else {
    dw = (int)(win->width * win->scale);
    dh = (int)(win->height * win->scale);
  }
  if (dw <= 4 || dh <= 4)
    return;

  // Center the scaled window on its original position for a zoom effect
  int dx, dy;
  if (win->anim_mode == 2 || win->anim_mode == 3 || win->anim_mode == 1) {
    dx = (int)win->anim_x.current_val;
    dy = (int)win->anim_y.current_val;
  } else {
    dx = win->x + (win->width - dw) / 2;
    dy = win->y + (win->height - dh) / 2;
  }

  int surf_w = 0, surf_h = 0;
  uint32_t *surf = winmgr_acquire_committed_surface(win, &surf_w, &surf_h);
  if (!surf || surf_w <= 0 || surf_h <= 0)
    return;

  comp_scaled_span_t span_geo;
  if (!compositor_prepare_scaled_span(surf_w, surf_h, dx, dy, dw, dh,
                                      clip, screen_width, screen_height,
                                      &span_geo)) {
    goto out_release;
  }

  uint8_t op = (uint8_t)win->opacity;
  uint8_t blend_mode = win->blend_mode;
  int is_opaque = !(win->flags & WINDOW_FLAG_TRANSPARENT);
  int use_bilinear = (win->scaling_filter == WIN_SCALE_FILTER_BILINEAR);

  // Process destination rows in reentrant 256-pixel stack chunks (zero global BSS hazard)
  uint32_t row_buf[256];
  uint32_t accum_y = (uint32_t)span_geo.src_y;

  for (int y = 0; y < span_geo.dst_h; y++) {
    int cur_dy = span_geo.dst_y + y;
    int src_y0 = (int)(accum_y >> 16);
    int v_frac = (int)((accum_y >> 8) & 0xFFU);
    accum_y += (uint32_t)span_geo.step_y;

    if (src_y0 < 0) src_y0 = 0;
    if (src_y0 >= surf_h) src_y0 = surf_h - 1;
    int src_y1 = (src_y0 + 1 < surf_h) ? (src_y0 + 1) : src_y0;

    const uint32_t *src_row0 = &surf[src_y0 * surf_w];
    const uint32_t *src_row1 = &surf[src_y1 * surf_w];
    uint32_t *dest_row = &backbuffer[cur_dy * screen_width];

    int row_is_interior = (op == 255U && is_opaque &&
                           blend_mode != WIN_BLEND_PIXEL_NONE &&
                           src_y0 >= 14 && src_y0 < surf_h - 14);
    int fast_opaque_none = (op == 255U && blend_mode == WIN_BLEND_PIXEL_NONE);

    uint32_t accum_x = (uint32_t)span_geo.src_x;
    for (int col = 0; col < span_geo.dst_w; col += 256) {
      int chunk = span_geo.dst_w - col;
      if (chunk > 256) chunk = 256;

      if (use_bilinear) {
        for (int i = 0; i < chunk; i++) {
          int sx0 = (int)(accum_x >> 16);
          if (sx0 >= surf_w) sx0 = surf_w - 1;
          int sx1 = (sx0 + 1 < surf_w) ? (sx0 + 1) : sx0;
          int u_frac = (int)((accum_x >> 8) & 0xFFU);
          accum_x += (uint32_t)span_geo.step_x;
          row_buf[i] = compositor_bilinear_argb(
              src_row0[sx0], src_row0[sx1], src_row1[sx0], src_row1[sx1],
              u_frac, v_frac);
        }
      } else {
        for (int i = 0; i < chunk; i++) {
          int sx = (int)(accum_x >> 16);
          if (sx >= surf_w) sx = surf_w - 1;
          accum_x += (uint32_t)span_geo.step_x;
          row_buf[i] = src_row0[sx];
        }
      }

      if (row_is_interior || fast_opaque_none) {
        simd_memcpy_32(&dest_row[span_geo.dst_x + col], row_buf, (size_t)chunk);
      } else {
        simd_blend_32_mode(&dest_row[span_geo.dst_x + col], row_buf, op,
                           (size_t)chunk, blend_mode);
      }
    }
  }

out_release:
  winmgr_release_committed_surface(win);
}
static inline float cubic_bezier(float t, float p0, float p1, float p2,
                                 float p3) {
  float u = 1.0f - t;
  float tt = t * t;
  float uu = u * u;
  float uuu = uu * u;
  float ttt = tt * t;
  return uuu * p0 + 3.0f * uu * t * p1 + 3.0f * u * tt * p2 + ttt * p3;
}

// S-curve sigmoid: maps [0,1] -> [0,1] with a smooth inflection
static inline float s_curve(float t, float steepness) {
  (void)steepness;
  if (t <= 0.0f) return 0.0f;
  if (t >= 1.0f) return 1.0f;
  // Double-smoothstep for clean S-curve inflection
  float ss = t * t * (3.0f - 2.0f * t);
  return ss * ss * (3.0f - 2.0f * ss);
}

// 32-bit ARGB Genie Effect (Warp) Blending
void compositor_warp_blend(window_t *win, rect_t clip) {
  if (!win || win->id == 0 || (!win->surface && !win->committed_surface))
    return;

  // Skip rendering if fully transparent (early animation frames)
  if (win->opacity <= 1)
    return;

  // Failsafe: If marked as animating but no spatial animations are active,
  // do not attempt to warp/stretch the window. This prevents "Black Box"
  // desyncs.
  if (!win->anim_x.active && !win->anim_y.active && !win->anim_w.active &&
      !win->anim_h.active) {
    win->is_animating = 0;
    return;
  }

  // Ensure mesh arrays exist before accessing
  if (!win->mesh_lx || !win->mesh_rx || !win->mesh_ty) {
    win->is_animating = 0;
    return;
  }

  // anim_x, anim_y drive the top-left position
  // anim_w, anim_h drive the current dimensions
  int cur_x = (int)win->anim_x.current_val;
  int cur_y = (int)win->anim_y.current_val;
  int cur_w = (int)win->anim_w.current_val;
  int cur_h = (int)win->anim_h.current_val;

  // Safety check: large or NaN animations can cause huge loop counts
  if (cur_w <= 2 || cur_h <= 2 || cur_w > 4000 || cur_h > 4000)
    return;

  // Additional sanity checks for positions
  if (cur_x < -10000 || cur_x > 10000 || cur_y < -10000 || cur_y > 10000) {
    win->is_animating = 0;
    win->anim_x.active = 0;
    win->anim_y.active = 0;
    return;
  }

  // Genie progress: how far along the animation is (0 = full window, 1 = icon)
  // Use the width shrinkage as the absolute source of truth for progression
  float progress = 0.0f;
  if (win->width > 0)
    progress = 1.0f - (float)(cur_w) / (float)win->width;
  if (progress < 0)
    progress = 0;
  if (progress > 1)
    progress = 1;

  // === CONTINUOUS VERTICAL TEXTURE MAPPING ===
  // Compute bezier control points for a per-scanline source-Y mapping.
  // R = height shrinkage ratio (1.0 = full window, 0.0 = icon).
  // This replaces the coarse 63-sample mesh_ty[] interpolation that caused
  // visible horizontal seam lines at quad boundaries.
  float R_tex = (float)cur_h / (float)win->height;
  if (R_tex < 0.0f)
    R_tex = 0.0f;
  if (R_tex > 1.0f)
    R_tex = 1.0f;
  float optimal_p_tex = R_tex / 3.0f;
  if (optimal_p_tex > 0.8f)
    optimal_p_tex = 0.8f;
  float tex_p1, tex_p2;
  if (!win->pinch_top) {
    tex_p1 = optimal_p_tex;
    tex_p2 = 0.05f;
  } else {
    tex_p1 = 0.95f;
    tex_p2 = 1.0f - optimal_p_tex;
  }

  // === SEPARATE VERTICAL TIMING (Stretching Effect) ===
  // Delay the rigid edge's descent, and anchor the vacuum tip.
  float inv_p = 1.0f - progress;
  float inv_p2 = inv_p * inv_p;
  float inv_p5 = inv_p2 * inv_p2 * inv_p;
  float p2 = progress * progress;
  float p5 = p2 * p2 * progress;

  float prog_top, prog_bot;
  if (win->pinch_top) {
    // Dock is above: top edge anchors faster, bottom edge lags exponentially
    prog_top = 1.0f - inv_p5;
    prog_bot = p5;
  } else {
    // Dock is below (standard): bottom edge anchors faster, top edge lags
    // exponentially
    prog_top = p5;
    prog_bot = 1.0f - inv_p5;
  }

  int ty_target = (win->launch_y >= 0) ? win->launch_y : win->taskbar_y;
  if (ty_target < 0)
    ty_target = screen_height;

  int start_y = win->y;
  int start_bottom = win->y + win->height;
  int target_y = ty_target - 16;
  int target_bottom = ty_target + 16; // Icon size (32) centered

  // Override cur_y and cur_h with independent stretching bounds
  cur_y = start_y + (int)((target_y - start_y) * prog_top);
  int cur_bottom =
      start_bottom + (int)((target_bottom - start_bottom) * prog_bot);
  cur_h = cur_bottom - cur_y;
  if (cur_h < 2)
    cur_h = 2;

  // === PRE-LOOP: Hoist loop-invariant calculations ===
  // The dock icon X as the horizontal attractor for the Bézier bend
  int tx = (win->launch_x >= 0) ? win->launch_x : win->taskbar_x;
  int win_center = win->x + win->width / 2;
  float tx_dist = (tx >= 0) ? (float)(tx - win_center) : 0.0f;
  float bend_limit = (float)win->width * 0.6f;

  // Ease-in-out warp progress: smooth acceleration/deceleration of the funnel
  float wp = progress * progress * (3.0f - 2.0f * progress);

  // Horizontal anchor ratio — where on the width the funnel converges
  float rel_x = 0.5f;
  if (tx >= 0 && win->width > 0) {
    rel_x = (float)(tx - win->x) / (float)win->width;
    if (rel_x < 0.0f)
      rel_x = 0.0f;
    if (rel_x > 1.0f)
      rel_x = 1.0f;
  }

  // Pre-calculate fixed-point constants for vertical loop
  int surf_w = 0, surf_h = 0;
  uint32_t *surf = winmgr_acquire_committed_surface(win, &surf_w, &surf_h);
  if (!surf || surf_w <= 0 || surf_h <= 0)
    return;
  int h_fixed = (surf_h << 16) / cur_h;

  // === MESH-DRIVEN QUAD RENDERING (63 Slices) ===
  for (int i = 0; i < 63; i++) {
    // Screen Y boundaries for this horizontal strip (quad)
    int y0 = cur_y + (i * cur_h) / 63;
    int y1 = cur_y + ((i + 1) * cur_h) / 63;

    // Skip quad if it's entirely outside the clip/screen
    if (y1 < clip.y || y0 >= clip.y + clip.h)
      continue;
    if (y1 < 0 || y0 >= screen_height)
      continue;

    // Mesh boundaries for top and bottom of this strip
    float lx0 = win->mesh_lx[i];
    float rx0 = win->mesh_rx[i];
    float lx1 = win->mesh_lx[i + 1];
    float rx1 = win->mesh_rx[i + 1];

    // Draw rows within this quad
    for (int sy = y0; sy < y1; sy++) {
      if (sy < clip.y || sy >= clip.y + clip.h)
        continue;
      if (sy < 0 || sy >= screen_height)
        continue;

      // Linear interpolation factor within the quad (for horizontal bounds)
      float t = (y1 > y0) ? (float)(sy - y0) / (float)(y1 - y0) : 0.0f;

      // Interpolate horizontal bounds from mesh
      float clx = lx0 * (1.0f - t) + lx1 * t;
      float crx = rx0 * (1.0f - t) + rx1 * t;

      // Continuous per-scanline vertical texture mapping via cubic bezier.
      // This eliminates the horizontal seam lines caused by the old
      // piecewise-linear mesh_ty[] interpolation across 63 quads.
      float norm_y = (cur_h > 0) ? (float)(sy - cur_y) / (float)cur_h : 0.0f;
      if (norm_y < 0.0f)
        norm_y = 0.0f;
      if (norm_y > 1.0f)
        norm_y = 1.0f;
      float u_t = 1.0f - norm_y;
      float cty = 3.0f * u_t * u_t * norm_y * tex_p1 +
                  3.0f * u_t * norm_y * norm_y * tex_p2 +
                  norm_y * norm_y * norm_y;

      int irx = (int)clx;
      int irw = (int)(crx - clx);
      if (irw < 2)
        continue;

      // Vertical source Y mapping (fractional for bilinear)
      int src_y_fixed = (int)(cty * (float)surf_h * 256.0f);
      int src_y0 = src_y_fixed >> 8;
      if (src_y0 < 0)
        src_y0 = 0;
      if (src_y0 >= surf_h)
        src_y0 = surf_h - 1;
      int src_y1 = (src_y0 + 1 < surf_h) ? src_y0 + 1 : src_y0;
      int v_frac = src_y_fixed & 0xFF;

      // Horizontal source step
      int step_x = (irw > 0) ? ((surf_w << 16) / irw) : 0;

      uint32_t *dest_row = &backbuffer[sy * screen_width];
      uint32_t *src_row0 = &surf[src_y0 * surf_w];
      uint32_t *src_row1 = &surf[src_y1 * surf_w];

      for (int x = 0; x < irw; x++) {
        int cur_dx = irx + x;
        if (cur_dx < clip.x || cur_dx >= clip.x + clip.w)
          continue;
        if (cur_dx < 0 || cur_dx >= screen_width)
          continue;

        int u_fixed = x * step_x;
        int src_x0 = u_fixed >> 16;
        if (src_x0 < 0)
          src_x0 = 0;
        if (src_x0 >= surf_w)
          src_x0 = surf_w - 1;
        int src_x1 = (src_x0 + 1 < surf_w) ? src_x0 + 1 : src_x0;
        int u_frac = (u_fixed >> 8) & 0xFF;

        uint32_t c00 = src_row0[src_x0];
        uint32_t c10 = src_row0[src_x1];
        uint32_t c01 = src_row1[src_x0];
        uint32_t c11 = src_row1[src_x1];

        uint32_t src_px =
            bilinear_blend_argb(c00, c10, c01, c11, u_frac, v_frac);

        if ((src_px >> 24) > 0) {
          dest_row[cur_dx] =
              compositor_blend_color(src_px, dest_row[cur_dx], win->opacity,
                                     win->blend_mode);
        }
      }
    }
  }
  winmgr_release_committed_surface(win);
}

// --- DOWNSAMPLED GENIE WARP ---
// Renders the genie warp at reduced resolution into a scratch buffer,
// then upscale-blits to the backbuffer. This is 4-16x cheaper than
// the full-res warp for large windows during the transient animation.
static void compositor_warp_blend_downsampled(window_t *win, rect_t clip) {
  if (!win || win->id == 0 || (!win->surface && !win->committed_surface))
    return;
  if (win->opacity <= 1)
    return;
  if (!win->anim_x.active && !win->anim_y.active && !win->anim_w.active &&
      !win->anim_h.active) {
    win->is_animating = 0;
    return;
  }
  if (!win->mesh_lx || !win->mesh_rx || !win->mesh_ty) {
    win->is_animating = 0;
    return;
  }

  int cur_w = (int)win->anim_w.current_val;
  int cur_h = (int)win->anim_h.current_val;
  if (cur_w <= 2 || cur_h <= 2 || cur_w > 4000 || cur_h > 4000) {
    // Too small or too big — skip or let safety in full-res handle it
    return;
  }

  // Pick downsample factor based on warp pixel count.
  // Adaptive downsampling: ds=2 for medium windows, ds=3 for large windows (>120K pixels)
  // to sustain 60-120 FPS smoothly without CPU stalls.
  int pixel_count = cur_w * cur_h;
  int ds = 1;
  if (pixel_count > 30000)
    ds = 2; // half resolution: 4x faster
  if (pixel_count > 120000)
    ds = 3; // third resolution: 9x faster for large surfaces

  // For tiny warps, use full-res
  if (ds == 1) {
    compositor_warp_blend(win, clip);
    return;
  }

  // Compute the warp's screen AABB for the scratch buffer dimensions
  float progress = 0.0f;
  if (win->width > 0)
    progress = 1.0f - (float)(cur_w) / (float)win->width;
  if (progress < 0)
    progress = 0;
  if (progress > 1)
    progress = 1;

  // Replicate the vertical stretching from compositor_warp_blend
  float inv_p = 1.0f - progress;
  float inv_p2 = inv_p * inv_p;
  float inv_p5 = inv_p2 * inv_p2 * inv_p;
  float p2 = progress * progress;
  float p5 = p2 * p2 * progress;
  float prog_top, prog_bot;
  if (win->pinch_top) {
    prog_top = 1.0f - inv_p5;
    prog_bot = p5;
  } else {
    prog_top = p5;
    prog_bot = 1.0f - inv_p5;
  }
  int ty_target = (win->launch_y >= 0) ? win->launch_y : win->taskbar_y;
  if (ty_target < 0)
    ty_target = screen_height;
  int start_y = win->y;
  int start_bottom = win->y + win->height;
  int target_y = ty_target - 16;
  int target_bottom = ty_target + 16;
  int aabb_y = start_y + (int)((target_y - start_y) * prog_top);
  int aabb_bottom =
      start_bottom + (int)((target_bottom - start_bottom) * prog_bot);
  int aabb_h = aabb_bottom - aabb_y;
  if (aabb_h < 2)
    aabb_h = 2;

  // Find horizontal extent from mesh
  int aabb_x = (int)win->mesh_lx[0];
  int aabb_right = (int)win->mesh_rx[0];
  for (int m = 1; m < 64; m++) {
    if ((int)win->mesh_lx[m] < aabb_x)
      aabb_x = (int)win->mesh_lx[m];
    if ((int)win->mesh_rx[m] > aabb_right)
      aabb_right = (int)win->mesh_rx[m];
  }
  int aabb_w = aabb_right - aabb_x;
  if (aabb_w < 2)
    aabb_w = 2;

  // Scratch buffer dimensions (downsampled)
  int sw = (aabb_w + ds - 1) / ds;
  int sh = (aabb_h + ds - 1) / ds;
  if (sw < 2 || sh < 2) {
    compositor_warp_blend(win, clip);
    return;
  }

  // Ensure scratch buffer is large enough — allocate 512x512 initially so it never reallocates mid-flight
  int needed = sw * sh;
  if (needed > warp_scratch_size || !warp_scratch) {
    int alloc_size = needed + needed / 2;
    if (alloc_size < 512 * 512)
      alloc_size = 512 * 512;
    extern void *kmalloc(size_t);
    extern void kfree(void *);
    if (warp_scratch)
      kfree(warp_scratch);
    warp_scratch = (uint32_t *)kmalloc(alloc_size * sizeof(uint32_t));
    if (!warp_scratch) {
      warp_scratch_size = 0;
      compositor_warp_blend(win, clip);
      return;
    }
    warp_scratch_size = alloc_size;
  }

  // Fast clear scratch to fully transparent
  memset(warp_scratch, 0, sw * sh * sizeof(uint32_t));

  int surf_w = 0, surf_h = 0;
  uint32_t *surf = winmgr_acquire_committed_surface(win, &surf_w, &surf_h);
  if (!surf || surf_w <= 0 || surf_h <= 0)
    return;

  // --- Run the warp loop at reduced resolution into the scratch buffer ---
  // Texture mapping setup (identical to compositor_warp_blend)
  float R_tex = (float)aabb_h / (float)win->height;
  if (R_tex < 0.0f)
    R_tex = 0.0f;
  if (R_tex > 1.0f)
    R_tex = 1.0f;
  float optimal_p_tex = R_tex / 3.0f;
  if (optimal_p_tex > 0.8f)
    optimal_p_tex = 0.8f;
  float tex_p1, tex_p2;
  if (!win->pinch_top) {
    tex_p1 = optimal_p_tex;
    tex_p2 = 0.05f;
  } else {
    tex_p1 = 0.95f;
    tex_p2 = 1.0f - optimal_p_tex;
  }

  float wp = progress * progress * (3.0f - 2.0f * progress);
  int tx = (win->launch_x >= 0) ? win->launch_x : win->taskbar_x;
  int win_center = win->x + win->width / 2;
  float tx_dist = (tx >= 0) ? (float)(tx - win_center) : 0.0f;
  float bend_limit = (float)win->width * 0.6f;
  (void)tx_dist;
  (void)bend_limit;
  (void)wp;

  for (int i = 0; i < 63; i++) {
    int y0 = aabb_y + (i * aabb_h) / 63;
    int y1 = aabb_y + ((i + 1) * aabb_h) / 63;

    // Clamp to screen
    if (y1 < 0 || y0 >= screen_height)
      continue;
    if (y1 < clip.y || y0 >= clip.y + clip.h)
      continue;

    float lx0 = win->mesh_lx[i];
    float rx0 = win->mesh_rx[i];
    float lx1 = win->mesh_lx[i + 1];
    float rx1 = win->mesh_rx[i + 1];

    // Step through scanlines at ds-pixel intervals
    for (int sy = y0; sy < y1; sy += ds) {
      if (sy < 0 || sy >= screen_height)
        continue;
      if (sy < clip.y || sy >= clip.y + clip.h)
        continue;

      float t = (y1 > y0) ? (float)(sy - y0) / (float)(y1 - y0) : 0.0f;
      float clx = lx0 * (1.0f - t) + lx1 * t;
      float crx = rx0 * (1.0f - t) + rx1 * t;

      float norm_y = (aabb_h > 0) ? (float)(sy - aabb_y) / (float)aabb_h : 0.0f;
      if (norm_y < 0.0f)
        norm_y = 0.0f;
      if (norm_y > 1.0f)
        norm_y = 1.0f;
      float u_t = 1.0f - norm_y;
      float cty = 3.0f * u_t * u_t * norm_y * tex_p1 +
                  3.0f * u_t * norm_y * norm_y * tex_p2 +
                  norm_y * norm_y * norm_y;

      int irx = (int)clx;
      int irw = (int)(crx - clx);
      if (irw < 2)
        continue;

      int src_y_fixed = (int)(cty * (float)surf_h * 256.0f);
      int src_y0 = src_y_fixed >> 8;
      if (src_y0 < 0)
        src_y0 = 0;
      if (src_y0 >= surf_h)
        src_y0 = surf_h - 1;
      int src_y1_s = (src_y0 + 1 < surf_h) ? src_y0 + 1 : src_y0;
      int v_frac = src_y_fixed & 0xFF;

      int step_x = (irw > 0) ? ((surf_w << 16) / irw) : 0;
      uint32_t *src_row0 = &surf[src_y0 * surf_w];
      uint32_t *src_row1 = &surf[src_y1_s * surf_w];

      // Destination row in scratch buffer
      int scratch_row = (sy - aabb_y) / ds;
      if (scratch_row < 0 || scratch_row >= sh)
        continue;

      for (int x = 0; x < irw; x += ds) {
        int cur_dx = irx + x;
        if (cur_dx < 0 || cur_dx >= screen_width)
          continue;

        int scratch_col = (cur_dx - aabb_x) / ds;
        if (scratch_col < 0 || scratch_col >= sw)
          continue;

        int u_fixed = x * step_x;
        int src_x0 = u_fixed >> 16;
        if (src_x0 < 0)
          src_x0 = 0;
        if (src_x0 >= surf_w)
          src_x0 = surf_w - 1;
        int src_x1_s = (src_x0 + 1 < surf_w) ? src_x0 + 1 : src_x0;
        int u_frac = (u_fixed >> 8) & 0xFF;

        uint32_t c00 = src_row0[src_x0];
        uint32_t c10 = src_row0[src_x1_s];
        uint32_t c01 = src_row1[src_x0];
        uint32_t c11 = src_row1[src_x1_s];

        uint32_t px = bilinear_blend_argb(c00, c10, c01, c11, u_frac, v_frac);
        if ((px >> 24) > 0)
          warp_scratch[scratch_row * sw + scratch_col] = px;
      }
    }
  }

  // --- Upscale-blit scratch buffer to backbuffer with bilinear filter + SIMD blend ---
  comp_scaled_span_t up_geo;
  if (compositor_prepare_scaled_span(sw, sh, aabb_x, aabb_y, sw * ds, sh * ds,
                                     clip, screen_width, screen_height, &up_geo)) {
    uint32_t row_buf[256];
    uint32_t accum_y = (uint32_t)up_geo.src_y;
    for (int y = 0; y < up_geo.dst_h; y++) {
      int sy_out = up_geo.dst_y + y;
      int sy0 = (int)(accum_y >> 16);
      if (sy0 >= sh) sy0 = sh - 1;
      int sy1 = (sy0 + 1 < sh) ? (sy0 + 1) : sy0;
      int vf = (int)((accum_y >> 8) & 0xFFU);
      accum_y += (uint32_t)up_geo.step_y;

      const uint32_t *srow0 = &warp_scratch[sy0 * sw];
      const uint32_t *srow1 = &warp_scratch[sy1 * sw];
      uint32_t *dest_row = &backbuffer[sy_out * screen_width];
      uint32_t accum_x = (uint32_t)up_geo.src_x;

      for (int col = 0; col < up_geo.dst_w; col += 256) {
        int chunk = up_geo.dst_w - col;
        if (chunk > 256) chunk = 256;
        for (int i = 0; i < chunk; i++) {
          int sx0 = (int)(accum_x >> 16);
          if (sx0 >= sw) sx0 = sw - 1;
          int sx1 = (sx0 + 1 < sw) ? (sx0 + 1) : sx0;
          int uf = (int)((accum_x >> 8) & 0xFFU);
          accum_x += (uint32_t)up_geo.step_x;
          row_buf[i] = compositor_bilinear_argb(
              srow0[sx0], srow0[sx1], srow1[sx0], srow1[sx1], uf, vf);
        }
        simd_blend_32_mode(&dest_row[up_geo.dst_x + col], row_buf,
                           win->opacity, (size_t)chunk, win->blend_mode);
      }
    }
  }
  winmgr_release_committed_surface(win);
}

// Helper: Intersect two rects
int rect_intersect(rect_t a, rect_t b, rect_t *out) {
  int x1 = (a.x > b.x) ? a.x : b.x;
  int y1 = (a.y > b.y) ? a.y : b.y;
  int x2 = (a.x + a.w < b.x + b.w) ? a.x + a.w : b.x + b.w;
  int y2 = (a.y + a.h < b.y + b.h) ? a.y + a.h : b.y + b.h;

  if (x1 < x2 && y1 < y2) {
    if (out) {
      out->x = x1;
      out->y = y1;
      out->w = x2 - x1;
      out->h = y2 - y1;
    }
    return 1;
  }
  return 0;
}

// Helper: Union of two rects (Bounding Box)
void rect_union(rect_t a, rect_t b, rect_t *out) {
  int x1 = (a.x < b.x) ? a.x : b.x;
  int y1 = (a.y < b.y) ? a.y : b.y;
  int x2 = (a.x + a.w > b.x + b.w) ? a.x + a.w : b.x + b.w;
  int y2 = (a.y + a.h > b.y + b.h) ? a.y + a.h : b.y + b.h;
  out->x = x1;
  out->y = y1;
  out->w = x2 - x1;
  out->h = y2 - y1;
}

// Helper: Clip rect to screen
static void rect_clip_screen(rect_t *r) {
  if (r->x < 0) {
    r->w += r->x;
    r->x = 0;
  }
  if (r->y < 0) {
    r->h += r->y;
    r->y = 0;
  }
  if (r->x + r->w > screen_width)
    r->w = screen_width - r->x;
  if (r->y + r->h > screen_height)
    r->h = screen_height - r->y;

  if (r->w < 0)
    r->w = 0;
  if (r->h < 0)
    r->h = 0;
}

// Helper: Check if rect A contains rect B
static int rect_contains(rect_t a, rect_t b) {
  return (b.x >= a.x && b.y >= a.y && (b.x + b.w) <= (a.x + a.w) &&
          (b.y + b.h) <= (a.y + a.h));
}

void compositor_reset_history() {
  memset(tile_grid, 0, sizeof(tile_grid));
  g_total_dirty_tiles = 0;
  force_full_redraw = 5; // Force next 5 frames to be full-screen
}

void compositor_init() {
  if (screen_width > 0 && screen_height > 0) {
    tile_grid_w = (screen_width + TILE_SIZE - 1) >> TILE_SHIFT;
    tile_grid_h = (screen_height + TILE_SIZE - 1) >> TILE_SHIFT;
    if (tile_grid_w > TILE_GRID_MAX_W) tile_grid_w = TILE_GRID_MAX_W;
    if (tile_grid_h > TILE_GRID_MAX_H) tile_grid_h = TILE_GRID_MAX_H;
  }

  // G3: Pitch consistency guard — warn if screen_pitch diverges from screen_width*4
  extern int screen_pitch;
  if (screen_pitch != 0 && screen_pitch != screen_width * 4) {
    print_serial("COMPOSITOR WARNING: screen_pitch != screen_width*4 — present may misalign\n");
  }

  compositor_reset_history();
  compositor_invalidate_rect(0, 0, screen_width, screen_height);

  // GPU 3D compositor surface DISABLED: VirtualBox's VMSVGA emulation always
  // displays the 2D BAR1 framebuffer. SVGA3dCmdPresent writes to a GPU surface
  // that is never scanned out to the screen, so the 3D path causes ghost
  // artifacts (cursor trail, stale blocks) because the 2D update_rect/flip
  // calls are skipped while the display still reads from BAR1.
  // The 3D driver infrastructure remains available for future use with
  // SVGA screen objects or GMR-based blits.
  // g_gpu_compositor_surface = gfx_device_create_surface_3d(screen_width, screen_height, 2);
  g_gpu_compositor_surface = 0;
}

static void compositor_invalidate_rect_internal(int x, int y, int w, int h) {
  rect_t r = {x, y, w, h};
  rect_clip_screen(&r);
  if (r.w <= 0 || r.h <= 0)
    return;
  if (screen_width <= 0 || screen_height <= 0)
    return;

  if (tile_grid_w <= 0 || tile_grid_h <= 0) {
    tile_grid_w = (screen_width + TILE_SIZE - 1) >> TILE_SHIFT;
    tile_grid_h = (screen_height + TILE_SIZE - 1) >> TILE_SHIFT;
    if (tile_grid_w > TILE_GRID_MAX_W) tile_grid_w = TILE_GRID_MAX_W;
    if (tile_grid_h > TILE_GRID_MAX_H) tile_grid_h = TILE_GRID_MAX_H;
  }

  int tx0 = r.x >> TILE_SHIFT;
  int ty0 = r.y >> TILE_SHIFT;
  int tx1 = (r.x + r.w - 1) >> TILE_SHIFT;
  int ty1 = (r.y + r.h - 1) >> TILE_SHIFT;

  if (tx0 < 0) tx0 = 0;
  if (ty0 < 0) ty0 = 0;
  if (tx1 >= tile_grid_w) tx1 = tile_grid_w - 1;
  if (ty1 >= tile_grid_h) ty1 = tile_grid_h - 1;

  // Multi-page synchronous presentation copies damage to all active VRAM pages in a single
  // pass, so dirty tiles only need a lifespan of 1 frame, eliminating redundant passes.
  uint8_t lifespan = 1;

  for (int ty = ty0; ty <= ty1; ty++) {
    for (int tx = tx0; tx <= tx1; tx++) {
      if (tile_grid[ty][tx] == 0) {
        g_total_dirty_tiles++;
      }
      tile_grid[ty][tx] = lifespan;
    }
  }
}

damage_rect_t compositor_damage_empty(void) {
  return (damage_rect_t){0x7FFFFFFF, 0x7FFFFFFF, -0x7FFFFFFF, -0x7FFFFFFF};
}

int compositor_damage_is_valid(damage_rect_t d) {
  return d.x1 < d.x2 && d.y1 < d.y2;
}

void compositor_damage_merge_rect(damage_rect_t *dst, rect_t add) {
  if (!dst || add.w <= 0 || add.h <= 0)
    return;
  int ax2 = add.x + add.w;
  int ay2 = add.y + add.h;
  if (add.x < dst->x1) dst->x1 = add.x;
  if (add.y < dst->y1) dst->y1 = add.y;
  if (ax2   > dst->x2) dst->x2 = ax2;
  if (ay2   > dst->y2) dst->y2 = ay2;
}

rect_t compositor_damage_to_rect(damage_rect_t d) {
  if (!compositor_damage_is_valid(d))
    return (rect_t){0, 0, 0, 0};
  return (rect_t){d.x1, d.y1, d.x2 - d.x1, d.y2 - d.y1};
}

rect_t compositor_damage_from_fp16(int32_t x1_fp, int32_t y1_fp,
                                   int32_t x2_fp, int32_t y2_fp) {
  int x1 = x1_fp >> 16;
  int y1 = y1_fp >> 16;
  int x2 = (x2_fp >> 16) + ((x2_fp & 0xFFFF) ? 1 : 0);
  int y2 = (y2_fp >> 16) + ((y2_fp & 0xFFFF) ? 1 : 0);
  if (x2 <= x1 || y2 <= y1)
    return (rect_t){0, 0, 0, 0};
  return (rect_t){x1, y1, x2 - x1, y2 - y1};
}

void compositor_invalidate_union_rect(rect_t a, rect_t b, int pad) {
  damage_rect_t merged = compositor_damage_empty();
  compositor_damage_merge_rect(&merged, a);
  compositor_damage_merge_rect(&merged, b);
  if (!compositor_damage_is_valid(merged))
    return;
  if (pad > 0) {
    merged.x1 -= pad;
    merged.y1 -= pad;
    merged.x2 += pad;
    merged.y2 += pad;
  }
  rect_t r = compositor_damage_to_rect(merged);
  compositor_invalidate_rect(r.x, r.y, r.w, r.h);
}

void compositor_invalidate_rect(int x, int y, int w, int h) {
  compositor_invalidate_rect_internal(x, y, w, h);

  if (startmenu_is_active()) {
    startmenu_invalidate_glass_if_intersect(x, y, w, h);
  }
  if (sysmenu_is_active()) {
    sysmenu_invalidate_glass_if_intersect(x, y, w, h);
  }
}

int compositor_needs_render(void) { return compositor_is_dirty(); }

void compositor_invalidate_window(window_t *win) {
  if (!win) return;
  if (win->is_animating) {
    // When animating, invalidate current moving animated bounds only.
    // Do not invalidate static target bounds during active animations to avoid duplicate ghosts.
    int ax = (int)win->anim_x.current_val;
    int ay = (int)win->anim_y.current_val;
    int aw = (int)win->anim_w.current_val;
    int ah = (int)win->anim_h.current_val;
    compositor_invalidate_rect(ax - 8, ay - 8, aw + 16, ah + 16);
  } else if (win->is_dragging || win->is_resizing) {
    compositor_invalidate_rect(win->x - 4, win->y - 4, win->width + 8,
                               win->height + 8);
  } else if (win->anim_scale.active || win->scale != 1.0f) {
    float s = win->scale > 1.0f ? win->scale : 1.0f;
    int sw = (int)(win->width * s) + 32;
    int sh = (int)(win->height * s) + 32;
    int cx = win->x + win->width / 2;
    int cy = win->y + win->height / 2;
    compositor_invalidate_rect(cx - sw / 2, cy - sh / 2, sw, sh);
  } else {
    compositor_invalidate_rect(win->x, win->y, win->width, win->height);
  }
}

void compositor_set_debug(int enabled) { debug_mode = enabled; }

int compositor_is_dirty() {
  return g_total_dirty_tiles > 0 || force_full_redraw > 0;
}

void mmio_wc_fence(void) {
  __asm__ volatile("sfence" ::: "memory");
}

// MMIO-optimized row copy using 128-bit movntdq bursts (with movnti head/tail).
// Streams writes directly through the CPU write-combining buffers into
// 64-byte PCIe burst transactions without polluting L1/L2 caches.
static void mmio_memcpy_wc_nofence(volatile void *dest, const void *src,
                                   size_t bytes) {
  if (!dest || !src || bytes == 0)
    return;

  uint8_t *d = (uint8_t *)(uintptr_t)dest;
  const uint8_t *s = (const uint8_t *)src;

  while (bytes > 0 && ((uintptr_t)d & 3U)) {
    *(volatile uint8_t *)d = *s;
    d++;
    s++;
    bytes--;
  }

  while (bytes >= 4 && ((uintptr_t)d & 15U)) {
    uint32_t v;
    __builtin_memcpy(&v, s, 4);
    __asm__ volatile("movnti %1, (%0)" : : "r"(d), "r"(v) : "memory");
    d += 4;
    s += 4;
    bytes -= 4;
  }

  if (bytes >= 64) {
    size_t bursts = bytes >> 6;
    if (((uintptr_t)s & 15U) == 0) {
      __asm__ volatile(
          "1:\n\t"
          "movdqa (%[s]), %%xmm0\n\t"
          "movdqa 16(%[s]), %%xmm1\n\t"
          "movdqa 32(%[s]), %%xmm2\n\t"
          "movdqa 48(%[s]), %%xmm3\n\t"
          "movntdq %%xmm0, (%[d])\n\t"
          "movntdq %%xmm1, 16(%[d])\n\t"
          "movntdq %%xmm2, 32(%[d])\n\t"
          "movntdq %%xmm3, 48(%[d])\n\t"
          "add $64, %[s]\n\t"
          "add $64, %[d]\n\t"
          "dec %[n]\n\t"
          "jnz 1b\n\t"
          : [d] "+r"(d), [s] "+r"(s), [n] "+r"(bursts)
          :
          : "xmm0", "xmm1", "xmm2", "xmm3", "memory");
    } else {
      __asm__ volatile(
          "1:\n\t"
          "movdqu (%[s]), %%xmm0\n\t"
          "movdqu 16(%[s]), %%xmm1\n\t"
          "movdqu 32(%[s]), %%xmm2\n\t"
          "movdqu 48(%[s]), %%xmm3\n\t"
          "movntdq %%xmm0, (%[d])\n\t"
          "movntdq %%xmm1, 16(%[d])\n\t"
          "movntdq %%xmm2, 32(%[d])\n\t"
          "movntdq %%xmm3, 48(%[d])\n\t"
          "add $64, %[s]\n\t"
          "add $64, %[d]\n\t"
          "dec %[n]\n\t"
          "jnz 1b\n\t"
          : [d] "+r"(d), [s] "+r"(s), [n] "+r"(bursts)
          :
          : "xmm0", "xmm1", "xmm2", "xmm3", "memory");
    }
    bytes &= 63U;
  }

  while (bytes >= 16) {
    __asm__ volatile("movdqu (%[s]), %%xmm0\n\t"
                     "movntdq %%xmm0, (%[d])\n\t"
                     :
                     : [d] "r"(d), [s] "r"(s)
                     : "xmm0", "memory");
    d += 16;
    s += 16;
    bytes -= 16;
  }

  while (bytes >= 4) {
    uint32_t v;
    __builtin_memcpy(&v, s, 4);
    __asm__ volatile("movnti %1, (%0)" : : "r"(d), "r"(v) : "memory");
    d += 4;
    s += 4;
    bytes -= 4;
  }

  while (bytes > 0) {
    *(volatile uint8_t *)d = *s;
    d++;
    s++;
    bytes--;
  }
}

void mmio_memcpy_wc(volatile void *dest, const void *src, size_t bytes) {
  mmio_memcpy_wc_nofence(dest, src, bytes);
  mmio_wc_fence();
}

void mmio_memset_wc(volatile void *dest, uint32_t pixel, size_t pixel_count) {
  if (!dest || pixel_count == 0)
    return;

  uint8_t *d = (uint8_t *)(uintptr_t)dest;
  size_t bytes = pixel_count * 4U;

  // Handle sub-dword misalignment if any
  if (((uintptr_t)d & 3U) != 0) {
    volatile uint32_t *p = (volatile uint32_t *)dest;
    for (size_t i = 0; i < pixel_count; i++) {
      p[i] = pixel;
    }
    mmio_wc_fence();
    return;
  }

  while (bytes >= 4 && ((uintptr_t)d & 15U)) {
    __asm__ volatile("movnti %1, (%0)" : : "r"(d), "r"(pixel) : "memory");
    d += 4;
    bytes -= 4;
  }

  if (bytes >= 16) {
    size_t qchunks = bytes >> 6;
    __asm__ volatile("movd %[val], %%xmm0\n\t"
                     "pshufd $0, %%xmm0, %%xmm0\n\t"
                     :
                     : [val] "r"(pixel)
                     : "xmm0");
    if (qchunks > 0) {
      __asm__ volatile("1:\n\t"
                       "movntdq %%xmm0, (%[d])\n\t"
                       "movntdq %%xmm0, 16(%[d])\n\t"
                       "movntdq %%xmm0, 32(%[d])\n\t"
                       "movntdq %%xmm0, 48(%[d])\n\t"
                       "add $64, %[d]\n\t"
                       "dec %[n]\n\t"
                       "jnz 1b\n\t"
                       : [d] "+r"(d), [n] "+r"(qchunks)
                       :
                       : "xmm0", "memory");
      bytes &= 63U;
    }
    while (bytes >= 16) {
      __asm__ volatile("movntdq %%xmm0, (%[d])\n\t"
                       :
                       : [d] "r"(d)
                       : "xmm0", "memory");
      d += 16;
      bytes -= 16;
    }
  }

  while (bytes >= 4) {
    __asm__ volatile("movnti %1, (%0)" : : "r"(d), "r"(pixel) : "memory");
    d += 4;
    bytes -= 4;
  }
  mmio_wc_fence();
}

static inline int compositor_ptr_is_iomem(const void *ptr) {
  extern graphics_device_t *current_gfx_device;
  if (current_gfx_device && current_gfx_device->is_iomem) {
    return 1;
  }
  uintptr_t addr = (uintptr_t)ptr;
  return (addr >= 0xE0000000ULL && addr < 0x100000000ULL) ||
         (addr >= 0xFFFF890000000000ULL);
}

static void present_rect(rect_t r) {
  extern graphics_device_t *current_gfx_device;

  // Bounds check: clamp rect to screen to prevent OOB writes
  if (r.x < 0) {
    r.w += r.x;
    r.x = 0;
  }
  if (r.y < 0) {
    r.h += r.y;
    r.y = 0;
  }
  if (r.x + r.w > screen_width)
    r.w = screen_width - r.x;
  if (r.y + r.h > screen_height)
    r.h = screen_height - r.y;
  if (r.w <= 0 || r.h <= 0)
    return;

  // === GPU 3D FAST PATH ===
  // When a GPU compositor surface exists, DMA the dirty sub-rect from the
  // CPU backbuffer directly to the GPU surface, then issue a hardware present.
  // This bypasses the slow MMIO copy entirely.
  if (g_gpu_compositor_surface && gfx_device_has_3d()) {
    const uint32_t *src = &backbuffer[r.y * screen_width + r.x];
    gfx_device_upload_surface_subrect_3d(
        g_gpu_compositor_surface, src,
        screen_width * 4,  /* pitch = full backbuffer row stride in bytes */
        r.x, r.y, r.w, r.h);
    gfx_device_present_surface_subrect_3d(
        g_gpu_compositor_surface,
        r.x, r.y, r.w, r.h);
    return;
  }

  // === CPU FALLBACK PATH ===
  uint32_t *base = (current_gfx_device && current_gfx_device->lfb_base)
                       ? current_gfx_device->lfb_base
                       : gfx_device_get_render_buffer();
  if (!base || !backbuffer)
    return;

  extern int screen_pitch;
  int is_mmio = compositor_ptr_is_iomem(base);

  // Sync damage to active hardware pages.
  // Only hardware CRT-flipping drivers (BGA triple-buffering) maintain 3 distinct
  // VRAM pages that the CRT controller flips between.
  // Command/FIFO-driven drivers (VMSVGA, VirtIO-GPU) present via host flush from
  // a single scanout surface at offset 0 — writing to page 1 wastes 50% PCI MMIO bandwidth.
  extern int bga_triple_buffering_enabled;
  int num_pages = bga_triple_buffering_enabled ? 3 : 1;
  uintptr_t page_stride = (uintptr_t)screen_pitch * screen_height;

  if (is_mmio) {
    // MMIO fast path: use 128-bit movntdq + movnti across write-combining
    // burst buffers, then emit a single sfence per presentation batch.
    for (int p = 0; p < num_pages; p++) {
      uint8_t *page_base = (uint8_t *)base + p * page_stride;
      for (int y = 0; y < r.h; y++) {
        const uint32_t *src_row = &backbuffer[(r.y + y) * screen_width + r.x];
        uint8_t *dst_row = page_base + (r.y + y) * screen_pitch + r.x * 4;
        mmio_memcpy_wc_nofence(dst_row, src_row, (size_t)r.w * 4U);
      }
    }
    mmio_wc_fence();
  } else if (r.w == screen_width && screen_pitch == screen_width * 4) {
    // RAM fast path: contiguous block copy across all active pages
    for (int p = 0; p < num_pages; p++) {
      uint8_t *page_base = (uint8_t *)base + p * page_stride;
      memcpy(page_base + r.y * screen_pitch, &backbuffer[r.y * screen_width],
             r.w * r.h * 4);
    }
  } else {
    // RAM slow path: line-by-line copy across all active pages
    for (int p = 0; p < num_pages; p++) {
      uint8_t *page_base = (uint8_t *)base + p * page_stride;
      for (int y = 0; y < r.h; y++) {
        uint8_t *dst_ptr = page_base + (r.y + y) * screen_pitch + r.x * 4;
        int src_offset = (r.y + y) * screen_width + r.x;
        memcpy(dst_ptr, &backbuffer[src_offset], r.w * 4);
      }
    }
  }
}

void compositor_clear_vram() {
  extern int bga_triple_buffering_enabled;
  extern graphics_device_t *current_gfx_device;

  // E2: If hardware fill_rect is supported (VMSVGA), clear VRAM via GPU command
  if (current_gfx_device && current_gfx_device->fill_rect) {
    current_gfx_device->fill_rect(0, 0, screen_width, screen_height, 0xFF000000);
  }

  uint32_t *page0 = (current_gfx_device && current_gfx_device->lfb_base)
                        ? current_gfx_device->lfb_base
                        : real_lfb;

  extern int screen_pitch;
  if (backbuffer && page0) {
    int num_pages = bga_triple_buffering_enabled ? 3 : 1;
    int is_mmio = compositor_ptr_is_iomem(page0);
    uintptr_t page_stride = (uintptr_t)screen_pitch * screen_height;

    for (int p = 0; p < num_pages; p++) {
      uint8_t *dst_page = (uint8_t *)page0 + p * page_stride;
      if (screen_pitch == screen_width * 4) {
        size_t total_bytes = (size_t)screen_width * screen_height * 4U;
        if (is_mmio) {
          mmio_memcpy_wc_nofence(dst_page, backbuffer, total_bytes);
        } else {
          memcpy(dst_page, backbuffer, total_bytes);
        }
      } else {
        for (int y = 0; y < screen_height; y++) {
          void *dst_row = dst_page + y * screen_pitch;
          const void *src_row = &backbuffer[y * screen_width];
          if (is_mmio) {
            mmio_memcpy_wc_nofence(dst_row, src_row, (size_t)screen_width * 4U);
          } else {
            memcpy(dst_row, src_row, (size_t)screen_width * 4U);
          }
        }
      }
    }
    if (is_mmio) {
      mmio_wc_fence();
    }
  }
}

int fast_sqrt(int n) {
    if (n <= 0) return 0;
    int x = n;
    int y = (x + 1) / 2;
    while (y < x) {
        x = y;
        y = (x + n / x) / 2;
    }
    return x;
}

static void draw_rounded_wallpaper(uint32_t *target, uint32_t *source, rect_t clip, int screen_width, int screen_height) {
  if (!target || !source || clip.w <= 0 || clip.h <= 0) return;
  int x0 = (clip.x < 0) ? 0 : clip.x;
  int y0 = (clip.y < 0) ? 0 : clip.y;
  int x1 = (clip.x + clip.w > screen_width) ? screen_width : (clip.x + clip.w);
  int y1 = (clip.y + clip.h > screen_height) ? screen_height : (clip.y + clip.h);
  int w = x1 - x0;
  int h = y1 - y0;
  if (w > 0 && h > 0) {
    extern void gfx_blit_rect(uint32_t *dest, const uint32_t *src, int width, int height, int dest_pitch, int src_pitch);
    gfx_blit_rect(&target[y0 * screen_width + x0], &source[y0 * screen_width + x0], w, h, screen_width, screen_width);
  }
  return;

  int wx = 52 + 10;
  int wy = 10;
  int ww = screen_width - wx - 10;
  int wh = screen_height - wy - 10;
  int radius = 16;
  int shadow_size = 40;
  uint32_t bg_col = g_shellbar_color; // Dynamic from wallpaper

  int inner_x1 = wx + shadow_size;
  int inner_y1 = wy + shadow_size;
  int inner_x2 = wx + ww - shadow_size;
  int inner_y2 = wy + wh - shadow_size;

  for (int y = clip.y; y < clip.y + clip.h; y++) {
    // Fast interior scanline path for middle rows
    if (y >= inner_y1 && y < inner_y2) {
      // 1. Left border + shadow region: clip.x to inner_x1
      int left_end = (clip.x + clip.w < inner_x1) ? (clip.x + clip.w) : inner_x1;
      for (int x = clip.x; x < left_end; x++) {
        uint32_t *dst = &target[y * screen_width + x];
        int dist = x - wx;
        if (dist >= 0) {
          if (dist == 0) {
            *dst = g_shellbar_border;
          } else if (dist <= shadow_size) {
            int ratio = 100 - (dist * 100 / shadow_size);
            int alpha = (120 * ratio * ratio) / 10000;
            uint32_t p = source[y * screen_width + x];
            uint32_t pr = (((p >> 16) & 0xFF) * (255 - alpha)) / 255;
            uint32_t pg = (((p >> 8) & 0xFF) * (255 - alpha)) / 255;
            uint32_t pb = ((p & 0xFF) * (255 - alpha)) / 255;
            *dst = 0xFF000000 | (pr << 16) | (pg << 8) | pb;
          } else {
            *dst = source[y * screen_width + x];
          }
        } else {
          *dst = bg_col;
        }
      }

      // 2. Pure unshadowed central body: inner_x1 to inner_x2 (SIMD FAST COPY)
      int mid_start = (clip.x > inner_x1) ? clip.x : inner_x1;
      int mid_end = (clip.x + clip.w < inner_x2) ? (clip.x + clip.w) : inner_x2;
      if (mid_end > mid_start) {
        simd_memcpy_32(&target[y * screen_width + mid_start], &source[y * screen_width + mid_start], mid_end - mid_start);
      }

      // 3. Right shadow + border region: inner_x2 to clip.x + clip.w
      int right_start = (clip.x > inner_x2) ? clip.x : inner_x2;
      for (int x = right_start; x < clip.x + clip.w; x++) {
        uint32_t *dst = &target[y * screen_width + x];
        int dist = (wx + ww - 1) - x;
        if (dist >= 0) {
          if (dist == 0) {
            *dst = g_shellbar_border;
          } else if (dist <= shadow_size) {
            int ratio = 100 - (dist * 100 / shadow_size);
            int alpha = (120 * ratio * ratio) / 10000;
            uint32_t p = source[y * screen_width + x];
            uint32_t pr = (((p >> 16) & 0xFF) * (255 - alpha)) / 255;
            uint32_t pg = (((p >> 8) & 0xFF) * (255 - alpha)) / 255;
            uint32_t pb = ((p & 0xFF) * (255 - alpha)) / 255;
            *dst = 0xFF000000 | (pr << 16) | (pg << 8) | pb;
          } else {
            *dst = source[y * screen_width + x];
          }
        } else {
          *dst = bg_col;
        }
      }
      continue;
    }

    // Top and bottom rows (containing rounded corners)
    for (int x = clip.x; x < clip.x + clip.w; x++) {
      uint32_t *dst = &target[y * screen_width + x];
      int dist = shadow_size + 1;
      if (x < wx + radius && y < wy + radius) {
        int dx = (wx + radius) - x;
        int dy = (wy + radius) - y;
        dist = radius - fast_sqrt(dx * dx + dy * dy);
      } else if (x > wx + ww - 1 - radius && y < wy + radius) {
        int dx = x - (wx + ww - 1 - radius);
        int dy = (wy + radius) - y;
        dist = radius - fast_sqrt(dx * dx + dy * dy);
      } else if (x < wx + radius && y > wy + wh - 1 - radius) {
        int dx = (wx + radius) - x;
        int dy = y - (wy + wh - 1 - radius);
        dist = radius - fast_sqrt(dx * dx + dy * dy);
      } else if (x > wx + ww - 1 - radius && y > wy + wh - 1 - radius) {
        int dx = x - (wx + ww - 1 - radius);
        int dy = y - (wy + wh - 1 - radius);
        dist = radius - fast_sqrt(dx * dx + dy * dy);
      } else {
        int d_left = x - wx;
        int d_right = (wx + ww - 1) - x;
        int d_top = y - wy;
        int d_bot = (wy + wh - 1) - y;
        dist = d_left;
        if (d_right < dist) dist = d_right;
        if (d_top < dist) dist = d_top;
        if (d_bot < dist) dist = d_bot;
      }

      if (dist >= 0) {
        if (dist == 0) {
          *dst = g_shellbar_border;
        } else {
          uint32_t p = source[y * screen_width + x];
          if (dist <= shadow_size) {
            int ratio = 100 - (dist * 100 / shadow_size);
            int alpha = (120 * ratio * ratio) / 10000;
            uint32_t pr = (p >> 16) & 0xFF;
            uint32_t pg = (p >> 8) & 0xFF;
            uint32_t pb = p & 0xFF;
            pr = (pr * (255 - alpha)) / 255;
            pg = (pg * (255 - alpha)) / 255;
            pb = (pb * (255 - alpha)) / 255;
            *dst = 0xFF000000 | (pr << 16) | (pg << 8) | pb;
          } else {
            *dst = p;
          }
        }
      } else {
        *dst = bg_col;
      }
    }
  }
}

static uint32_t *g_baked_wallpaper = NULL;
static int g_baked_wallpaper_w = 0;
static int g_baked_wallpaper_h = 0;
int g_baked_wallpaper_valid = 0;
static uint32_t *g_baked_wallpaper_cache[4] = {NULL, NULL, NULL, NULL};
static int g_baked_cache_w = 0;
static int g_baked_cache_h = 0;

static void compositor_ensure_wallpaper_baked(uint32_t *source, int screen_width, int screen_height) {
  if (!source || screen_width <= 0 || screen_height <= 0)
    return;

  static int last_baked_wp = -1;
  extern os_config_t global_config;
  int cur_wp = global_config.wallpaper_index;

  // Ultra-fast path: If wallpaper is already baked for current index and resolution, return immediately!
  if (g_baked_wallpaper && g_baked_wallpaper_valid && cur_wp == last_baked_wp &&
      g_baked_wallpaper_w == screen_width && g_baked_wallpaper_h == screen_height) {
    return;
  }

  if (g_baked_wallpaper && (g_baked_wallpaper_w != screen_width || g_baked_wallpaper_h != screen_height)) {
    extern void kfree(void *ptr);
    kfree(g_baked_wallpaper);
    g_baked_wallpaper = NULL;
    g_baked_wallpaper_valid = 0;
    last_baked_wp = -1;
  }

  if (!g_baked_wallpaper) {
    uint32_t screen_bytes = screen_width * screen_height * 4;
    extern void *kmalloc(size_t size);
    g_baked_wallpaper = (uint32_t *)kmalloc(screen_bytes);
    if (g_baked_wallpaper) {
      memset(g_baked_wallpaper, 0, screen_bytes);
    }
    g_baked_wallpaper_w = screen_width;
    g_baked_wallpaper_h = screen_height;
    g_baked_wallpaper_valid = 0;
    last_baked_wp = -1;
  }

  if (!g_baked_wallpaper)
    return;

  // Invalidate cache if resolution changed
  if (g_baked_cache_w != screen_width || g_baked_cache_h != screen_height) {
    for (int i = 0; i < 4; i++) {
      if (g_baked_wallpaper_cache[i]) {
        extern void kfree(void *ptr);
        kfree(g_baked_wallpaper_cache[i]);
        g_baked_wallpaper_cache[i] = NULL;
      }
    }
    g_baked_cache_w = screen_width;
    g_baked_cache_h = screen_height;
    last_baked_wp = -1;
  }

  // Instant hit from pre-baked cache (Zero CPU calculation!)
  if (cur_wp >= 0 && cur_wp < 4 && g_baked_wallpaper_cache[cur_wp]) {
    simd_memcpy_32(g_baked_wallpaper, g_baked_wallpaper_cache[cur_wp], screen_width * screen_height);
    g_baked_wallpaper_valid = 1;
    last_baked_wp = cur_wp;
    return;
  }

  if (!g_baked_wallpaper_valid || cur_wp != last_baked_wp) {
    rect_t full_screen = {0, 0, screen_width, screen_height};
    draw_rounded_wallpaper(g_baked_wallpaper, source, full_screen, screen_width, screen_height);
    g_baked_wallpaper_valid = 1;
    last_baked_wp = cur_wp;

    // Cache this baked wallpaper for instant subsequent switching
    if (cur_wp >= 0 && cur_wp < 4 && !g_baked_wallpaper_cache[cur_wp]) {
      extern void *kmalloc(size_t size);
      g_baked_wallpaper_cache[cur_wp] = (uint32_t *)kmalloc(screen_width * screen_height * sizeof(uint32_t));
      if (g_baked_wallpaper_cache[cur_wp]) {
        simd_memcpy_32(g_baked_wallpaper_cache[cur_wp], g_baked_wallpaper, screen_width * screen_height);
      }
    }
  }
}

void compositor_prebake_wallpaper(void) {
  extern uint32_t *desktop_buffer;
  if (desktop_buffer && screen_width > 0 && screen_height > 0) {
    compositor_ensure_wallpaper_baked(desktop_buffer, screen_width, screen_height);
  }
}

void compositor_invalidate_wallpaper_cache(void) {
  g_baked_wallpaper_valid = 0;
  startmenu_invalidate_glass();
  sysmenu_invalidate_glass();
}

static int blurred_desktop_w = 0;
static int blurred_desktop_h = 0;

void compositor_ensure_blurred_desktop(void) {
  if (screen_width <= 0 || screen_height <= 0)
    return;

  if (blurred_desktop_buffer && (blurred_desktop_w != screen_width || blurred_desktop_h != screen_height)) {
    extern void kfree(void *ptr);
    kfree(blurred_desktop_buffer);
    blurred_desktop_buffer = NULL;
    desktop_blur_dirty = 1;
  }

  if (!blurred_desktop_buffer) {
    extern void *kmalloc(size_t size);
    blurred_desktop_buffer = (uint32_t *)kmalloc(screen_width * screen_height * sizeof(uint32_t));
    if (blurred_desktop_buffer) {
      memset(blurred_desktop_buffer, 0, screen_width * screen_height * sizeof(uint32_t));
    }
    blurred_desktop_w = screen_width;
    blurred_desktop_h = screen_height;
    desktop_blur_dirty = 1;
  }

  if (blurred_desktop_buffer && desktop_blur_dirty) {
    extern uint32_t *desktop_buffer;
    if (desktop_buffer) {
      extern void simd_memcpy_32(uint32_t *dest, const uint32_t *src, size_t count);
      simd_memcpy_32(blurred_desktop_buffer, desktop_buffer, screen_width * screen_height);
      compositor_picom_liquid_glass(blurred_desktop_buffer, screen_width, screen_height, 0, 0, screen_width, screen_height, 2, 0, 0);
      desktop_blur_dirty = 0;
    }
  }
}

void compositor_invalidate_blur_cache(void) {
  desktop_blur_dirty = 1;
}

void compositor_update_blurred_region(rect_t rect, int radius) {
  if (screen_width <= 0 || screen_height <= 0)
    return;
  compositor_ensure_blurred_desktop();
  if (!blurred_desktop_buffer)
    return;

  if (radius < 2)
    radius = 2;
  if (radius > 16)
    radius = 16;

  // Picom damage pattern: Pad dirty region by blur radius so boundary pixels sample correctly without clipping
  int px1 = rect.x - radius;
  int py1 = rect.y - radius;
  int px2 = rect.x + rect.w + radius;
  int py2 = rect.y + rect.h + radius;

  if (px1 < 0) px1 = 0;
  if (py1 < 0) py1 = 0;
  if (px2 > screen_width) px2 = screen_width;
  if (py2 > screen_height) py2 = screen_height;

  int pw = px2 - px1;
  int ph = py2 - py1;
  if (pw <= 0 || ph <= 0)
    return;

  // Step 1: Copy crisp desktop pixels into blurred_desktop_buffer for padded region
  extern uint32_t *desktop_buffer;
  compositor_ensure_wallpaper_baked(desktop_buffer, screen_width, screen_height);
  if (g_baked_wallpaper && g_baked_wallpaper_valid) {
    for (int cy = py1; cy < py2; cy++) {
      simd_memcpy_32(&blurred_desktop_buffer[cy * screen_width + px1],
                     &g_baked_wallpaper[cy * screen_width + px1], pw);
    }
  } else if (desktop_buffer) {
    rect_t pr = {px1, py1, pw, ph};
    draw_rounded_wallpaper(blurred_desktop_buffer, desktop_buffer, pr, screen_width, screen_height);
  } else {
    extern void simd_fill_32(uint32_t *dest, uint32_t value, size_t count);
    for (int cy = py1; cy < py2; cy++) {
      simd_fill_32(&blurred_desktop_buffer[cy * screen_width + px1], 0xFF000000, pw);
    }
  }

  // Step 2: Apply sliding-window box blur on padded region
  compositor_blur_rect(blurred_desktop_buffer, px1, py1, pw, ph, radius);
}

static void compositor_render_rect(rect_t clip) {
  extern int screen_width;
  extern int screen_height;
  extern uint32_t *backbuffer;
  extern uint32_t *desktop_buffer;

  if (!backbuffer || screen_width <= 0 || screen_height <= 0)
    return;

  extern window_t windows[];
  extern int window_z_order[];
  extern int window_count;
  extern int mouse_x, mouse_y;
  extern int ui_dirty;
  extern window_t *active_window;
  extern void desktop_render_icons(uint32_t *target, rect_t clip);
  extern void menubar_draw(uint32_t *buffer, rect_t clip);
  extern void taskbar_draw(uint32_t *buffer, rect_t clip);
  extern void startmenu_draw(uint32_t *buffer, rect_t clip);
  extern int start_menu_open;

  // 1. Desktop/Clear Pass
  extern int lockscreen_active;
  if (lockscreen_active) {
    return; // Do not render anything if lockscreen is active; it handles its
            // own display
  }

  int skip_desktop = 0;
  // Check if any opaque non-animating window completely covers the clip rect
  extern int window_count;
  extern int window_z_order[];
  extern window_t windows[];
  for (int w_idx = window_count - 1; w_idx >= 0; w_idx--) {
    int win_idx = window_z_order[w_idx];
    if (win_idx < 0 || win_idx >= MAX_WINDOWS)
      continue;
    window_t *w = &windows[win_idx];
    if (w->id == 0 || w->ws_hidden || (w->is_minimized && !w->is_animating))
      continue;
    if (w->is_animating || w->opacity < 255 || w->scale != 1.0f)
      continue;
    if (w->blur_enabled || (w->flags & WINDOW_FLAG_TRANSPARENT) || (w->flags & WINDOW_FLAG_WIDGET))
      continue;
    rect_t win_r = {w->x, w->y, w->width, w->height};
    if (rect_contains(win_r, clip)) {
      int in_corner = 0;
      if (!(w->flags & WINDOW_FLAG_OPAQUE) && !w->is_maximized && !(w->flags & WINDOW_FLAG_NO_BORDER)) {
        if (clip.x < w->x + 8 && clip.y < w->y + 8) in_corner = 1;
        if (clip.x + clip.w > w->x + w->width - 8 && clip.y < w->y + 8) in_corner = 1;
        if (clip.x < w->x + 8 && clip.y + clip.h > w->y + w->height - 8) in_corner = 1;
        if (clip.x + clip.w > w->x + w->width - 8 && clip.y + clip.h > w->y + w->height - 8) in_corner = 1;
      }
      if (!in_corner) {
        skip_desktop = 1;
        break;
      }
    }
  }

  if (!skip_desktop) {
    if (desktop_buffer) {
      // Use exact clip rendering without padding. Padded rendering was
      // overwriting the global backbuffer outside the clip bounds, causing
      // sysmenu flickering and torn UI artifacts.
      int r = 0;
      rect_t padded = {clip.x - r, clip.y - r, clip.w + r * 2, clip.h + r * 2};

      // Clamp padded rect to screen bounds with strict positive checks
      if (padded.x < 0) {
        padded.w += padded.x;
        padded.x = 0;
      }
      if (padded.y < 0) {
        padded.h += padded.y;
        padded.y = 0;
      }
      if (padded.x + padded.w > screen_width)
        padded.w = screen_width - padded.x;
      if (padded.y + padded.h > screen_height)
        padded.h = screen_height - padded.y;

      if (padded.w > 0 && padded.h > 0) {
        compositor_ensure_wallpaper_baked(desktop_buffer, screen_width, screen_height);
        if (g_baked_wallpaper && g_baked_wallpaper_valid) {
          extern void gfx_blit_rect(uint32_t *dest, const uint32_t *src, int width, int height, int dest_pitch, int src_pitch);
          gfx_blit_rect(&backbuffer[padded.y * screen_width + padded.x],
                        &g_baked_wallpaper[padded.y * screen_width + padded.x],
                        padded.w, padded.h, screen_width, screen_width);
        } else {
          draw_rounded_wallpaper(backbuffer, desktop_buffer, padded, screen_width, screen_height);
        }
        desktop_render_icons(backbuffer, padded);
        desktop_render_widgets(backbuffer, padded);

      }
    } else {
      // Fallback: Fill with solid black
      extern void gfx_fill_rect(uint32_t *dest, uint32_t color, int width, int height, int dest_pitch);
      gfx_fill_rect(&backbuffer[clip.y * screen_width + clip.x], 0xFF000000, clip.w, clip.h, screen_width);
    }
  }

  // 2. Window Pass (3-layered)
  for (int pass = 0; pass < 3; pass++) {
    for (int w_idx = 0; w_idx < window_count; w_idx++) {
      int win_idx = window_z_order[w_idx];
      if (win_idx < 0 || win_idx >= MAX_WINDOWS)
        continue;
      window_t *win = &windows[win_idx];
      if (win->id == 0 || win->ws_hidden ||
          (win->is_minimized && !win->is_animating))
        continue;

      if (win == g_gpu_drag_window)
        continue;

      // Pass 0: Desktop Widgets (always_on_top == 0 && WIDGET)
      // Pass 1: Standard Windows (always_on_top == 0 && !WIDGET)
      // Pass 2: Always-on-top Windows (always_on_top == 1)
      if (pass == 0) {
        if (win->always_on_top || !(win->flags & WINDOW_FLAG_WIDGET))
          continue;
      } else if (pass == 1) {
        if (win->always_on_top || (win->flags & WINDOW_FLAG_WIDGET))
          continue;
      } else if (pass == 2) {
        if (!win->always_on_top)
          continue;
      }

      rect_t win_r = {win->x, win->y, win->width, win->height};
      if (win->is_animating) {
        if (win->anim_mode == 3) {
          // Snap/Scale animation: exact bounds from anim_x, anim_y, anim_w, anim_h
          win_r.x = (int)win->anim_x.current_val;
          win_r.y = (int)win->anim_y.current_val;
          win_r.w = (int)win->anim_w.current_val;
          win_r.h = (int)win->anim_h.current_val;
        } else {
          // Compute a tight AABB from the mesh + anim values for Warp/Genie (modes 1 & 2)
          int ax = (int)win->mesh_lx[0];
          int arx = (int)win->mesh_rx[0];
          for (int m = 1; m < 64; m++) {
            if ((int)win->mesh_lx[m] < ax)
              ax = (int)win->mesh_lx[m];
            if ((int)win->mesh_rx[m] > arx)
              arx = (int)win->mesh_rx[m];
          }
          // Vertical extent from anim values
          int ay = (int)win->anim_y.current_val;
          int ah = (int)win->anim_h.current_val;
          // Also include the taskbar target area
          int ty = (win->launch_y >= 0) ? win->launch_y : win->taskbar_y;
          if (ty >= 0 && ty < ay) {
            ah += (ay - ty) + 48;
            ay = ty - 48;
          }
          if (ty >= 0 && ty > ay + ah)
            ah = ty - ay + 48;
          // Pad by 48px for warp overshoot
          win_r.x = ax - 48;
          win_r.y = ay - 48;
          win_r.w = (arx - ax) + 96;
          win_r.h = ah + 96;
        }
        // Clamp to screen
        if (win_r.x < 0) {
          win_r.w += win_r.x;
          win_r.x = 0;
        }
        if (win_r.y < 0) {
          win_r.h += win_r.y;
          win_r.y = 0;
        }
        if (win_r.x + win_r.w > screen_width)
          win_r.w = screen_width - win_r.x;
        if (win_r.y + win_r.h > screen_height)
          win_r.h = screen_height - win_r.y;
      }

      rect_t overlap;
      int intersects = rect_intersect(clip, win_r, &overlap);
      if (!intersects)
        continue;

      // F2: Multi-pass Occlusion Culling across Widgets (Pass 0), Standard Windows (Pass 1), and Always-on-top (Pass 2)
      int occluded = 0;
      if (intersects && !win->is_animating) {
        rect_t test_overlap = overlap;
        test_overlap.x += 1;
        test_overlap.y += 1;
        test_overlap.w -= 2;
        test_overlap.h -= 2;

        for (int check_pass = pass; check_pass < 3 && !occluded; check_pass++) {
          int start_idx = (check_pass == pass) ? (w_idx + 1) : 0;
          for (int hi = start_idx; hi < window_count; hi++) {
            int upper_idx = window_z_order[hi];
            if (upper_idx < 0 || upper_idx >= MAX_WINDOWS)
              continue;
            window_t *upper = &windows[upper_idx];
            if (upper->id == 0 || upper->ws_hidden || upper->is_minimized ||
                upper->is_animating || upper->opacity < 255 || upper->scale != 1.0f)
              continue;

            // Verify that `upper` belongs to the check_pass layer
            if (check_pass == 0) {
              if (upper->always_on_top || !(upper->flags & WINDOW_FLAG_WIDGET))
                continue;
            } else if (check_pass == 1) {
              if (upper->always_on_top || (upper->flags & WINDOW_FLAG_WIDGET))
                continue;
            } else if (check_pass == 2) {
              if (!upper->always_on_top)
                continue;
            }

            // Translucent / blurred / liquid glass windows cannot fully occlude
            if ((upper->blur_enabled && upper->blur_strength > 0) || (upper->flags & WINDOW_FLAG_TRANSPARENT))
              continue;

            rect_t ur = {upper->x, upper->y, upper->width, upper->height};
            if (rect_contains(ur, test_overlap)) {
              occluded = 1;
              break;
            }
          }
        }
      }
      if (occluded)
        continue;

      if (win->is_animating && !disable_animations) {
        // Use Warp/Genie effect for Open and Minimize ONLY (Modes 1 and 2)
        if (win->anim_mode == 1 || win->anim_mode == 2)
          compositor_warp_blend_downsampled(win, clip);
        else
          compositor_scaled_blend(win, clip);
        continue;
      }

      if (win->scale != 1.0f) {
        compositor_scaled_blend(win, clip);
        continue;
      }

      int surf_w = 0, surf_h = 0;
      uint32_t *surf = winmgr_acquire_committed_surface(win, &surf_w, &surf_h);
      if (!surf || surf_w <= 0 || surf_h <= 0) {
        continue;
      }

      int surf_off_x = overlap.x - win->x;
      int surf_off_y = overlap.y - win->y;

      if (surf_off_x < 0) {
        overlap.w += surf_off_x;
        overlap.x -= surf_off_x;
        surf_off_x = 0;
      }
      if (surf_off_y < 0) {
        overlap.h += surf_off_y;
        overlap.y -= surf_off_y;
        surf_off_y = 0;
      }
      if (surf_off_x + overlap.w > surf_w) {
        overlap.w = surf_w - surf_off_x;
      }
      if (surf_off_y + overlap.h > surf_h) {
        overlap.h = surf_h - surf_off_y;
      }
      if (overlap.w <= 0 || overlap.h <= 0) {
        winmgr_release_committed_surface(win);
        continue;
      }

      uint32_t *src_start =
          &surf[surf_off_y * surf_w + surf_off_x];
      uint32_t *dst_start = &backbuffer[overlap.y * screen_width + overlap.x];

      if (win->blur_enabled && win->blur_strength > 0 && (win->flags & WINDOW_FLAG_TRANSPARENT)) {
        int radius = win->blur_strength;
        if (radius > 16)
          radius = 16;
        if (radius < 2)
          radius = 2;

        int passes = radius / 3;
        if (passes < 2)
          passes = 2;
        if (passes > 3)
          passes = 3;

        // True real-time Dual-Kawase blur of whatever is currently in backbuffer
        // (desktop wallpaper, lower windows, desktop icons, taskbar/dock):
        // Passing tint=0 ensures the blurred backdrop retains its natural lighting
        // without harsh muddy darkening. Window's own translucent surface provides styling.
        compositor_picom_liquid_glass(backbuffer, screen_width, screen_height,
                                      overlap.x, overlap.y, overlap.w,
                                      overlap.h, passes, 0, 0);
      }

      int corner_r = 14;
      int has_rounded_corners = (!win->is_maximized && !(win->flags & WINDOW_FLAG_NO_BORDER));

      if (win->opacity == 255 && (!win->blur_enabled || win->blur_strength == 0) && !(win->flags & WINDOW_FLAG_TRANSPARENT)) {
        if (!has_rounded_corners || (surf_off_y >= corner_r && surf_off_y + overlap.h <= win->height - corner_r)) {
          extern void gfx_blit_rect(uint32_t *dest, const uint32_t *src, int width, int height, int dest_pitch, int src_pitch);
          gfx_blit_rect(dst_start, src_start, overlap.w, overlap.h, screen_width, surf_w);
          winmgr_release_committed_surface(win);
          continue;
        }
      }

      for (int cy = 0; cy < overlap.h; cy++) {
        int win_row = surf_off_y + cy;
        uint32_t *d_ptr = dst_start + cy * screen_width;
        const uint32_t *s_ptr = src_start + cy * surf_w;

        int row_touches_corners = has_rounded_corners &&
          (win_row < corner_r || win_row >= win->height - corner_r);

        if (win->opacity == 255 && (!win->blur_enabled || win->blur_strength == 0) &&
            !row_touches_corners && !(win->flags & WINDOW_FLAG_TRANSPARENT) &&
            win->blend_mode != WIN_BLEND_PIXEL_NONE) {
          simd_memcpy_32(d_ptr, s_ptr, overlap.w);
        } else if (win->opacity == 255 && win->blend_mode == WIN_BLEND_PIXEL_NONE) {
          simd_memcpy_32(d_ptr, s_ptr, overlap.w);
        } else {
          simd_blend_32_mode(d_ptr, s_ptr, win->opacity, overlap.w, win->blend_mode);
        }
      }
      winmgr_release_committed_surface(win);
    }
  }

  // 3. UI Overlays
  int is_fullscreen =
      (active_window && active_window->id != 0 && active_window->is_maximized &&
       !(active_window->flags & WINDOW_FLAG_WIDGET));
  if (!is_fullscreen) {
    extern void action_center_draw(uint32_t *buffer, int clip_x, int clip_y, int clip_w, int clip_h);
    action_center_draw(backbuffer, clip.x, clip.y, clip.w, clip.h);
  }
  sysmenu_draw(backbuffer, clip);
  taskbar_draw(backbuffer, clip);
  startmenu_draw(backbuffer, clip);
  extern void desktop_render_search(uint32_t *target, rect_t clip);
  desktop_render_search(backbuffer, clip);
  extern void hudmenu_draw(uint32_t *buffer, rect_t clip);
  hudmenu_draw(backbuffer, clip);

  // 3.5 Notification Toast (Bottom-right)
  extern void notification_draw(uint32_t *buffer, rect_t clip);
  notification_draw(backbuffer, clip);

  // 4. Context Menu (if visible)
  extern void ctxmenu_draw_target(int mx, int my, uint32_t *target);
  ctxmenu_draw_target(mouse_x, mouse_y, backbuffer);

  // 5. Shutdown Confirmation Modal (if visible)
  extern void shutdown_confirm_draw_target(int mx, int my, uint32_t *target);
  shutdown_confirm_draw_target(mouse_x, mouse_y, backbuffer);
}

void compositor_draw_magnifier(uint32_t *target, int mx, int my) {
  if (!magnifier_enabled || !backbuffer)
    return;

  int lens_size = 160;
  int src_size = (int)(lens_size / magnifier_scale);
  int half_lens = lens_size / 2;
  int half_src = src_size / 2;

  int lx = mx - half_lens;
  int ly = my - half_lens;

  // Fixed-point scaling (16.16)
  int step = (src_size << 16) / lens_size;

  for (int y = 0; y < lens_size; y++) {
    int gy = ly + y;
    if (gy < 0 || gy >= screen_height)
      continue;

    int sy = (my - half_src) + ((y * step) >> 16);
    if (sy < 0 || sy >= screen_height)
      continue;

    uint32_t *dst_row = &target[gy * screen_width];
    uint32_t *src_row = &backbuffer[sy * screen_width];

    for (int x = 0; x < lens_size; x++) {
      int gx = lx + x;
      if (gx < 0 || gx >= screen_width)
        continue;

      int sx = (mx - half_src) + ((x * step) >> 16);
      if (sx < 0 || sx >= screen_width)
        continue;

      // Simple border logic
      int dx = x - half_lens;
      int dy = y - half_lens;
      int dist_sq = dx * dx + dy * dy;
      int r_inner = half_lens - 2;
      int r_outer = half_lens;

      if (dist_sq < r_inner * r_inner) {
        dst_row[gx] = src_row[sx];
      } else if (dist_sq < r_outer * r_outer) {
        dst_row[gx] = 0xFFCCCCCC; // Silver metal border
      }
    }
  }
}

static volatile int g_in_compositor_render = 0;

void compositor_render() {
  if (__sync_lock_test_and_set(&g_in_compositor_render, 1)) {
    return;
  }

  if (!backbuffer || screen_width <= 0 || screen_height <= 0) {
    __sync_lock_release(&g_in_compositor_render);
    return;
  }

  uint64_t comp_start = rdtsc();

  extern int sysmenu_is_animating(void);
  if (sysmenu_is_active() && sysmenu_is_animating()) {
    int sx, sy, sw, sh;
    sysmenu_get_rect(&sx, &sy, &sw, &sh);
    compositor_invalidate_rect_internal(sx - 2, sy - 2, sw + 4, sh + 4);
  }

  // Same anti-ghost guard for the action center
  extern int action_center_is_active(void);
  extern int action_center_is_animating(void);
  extern void action_center_get_rect(int *x, int *y, int *w, int *h);
  if (action_center_is_active() && action_center_is_animating()) {
    int ax, ay, aw, ah;
    action_center_get_rect(&ax, &ay, &aw, &ah);
    compositor_invalidate_rect_internal(ax, ay, aw, ah);
  }

  // Anti-ghost guard for the start menu
  extern int startmenu_is_active(void);
  extern int startmenu_is_animating(void);
  extern int startmenu_get_x(void);
  extern int startmenu_get_y(void);
  extern int startmenu_get_w(void);
  extern int startmenu_get_h(void);
  if (startmenu_is_active() && startmenu_is_animating()) {
    int sm_x = startmenu_get_x();
    int sm_y = startmenu_get_y();
    int sm_w = startmenu_get_w();
    int sm_h = startmenu_get_h();
    compositor_invalidate_rect_internal(sm_x - 2, sm_y - 2, sm_w + 4, sm_h + 34);
  }

  // Single pre-composite flush so all dirty rects in this frame observe one
  // atomic commit generation instead of redrawing mid-strip-loop.
  extern void winmgr_flush_updates(void);
  winmgr_flush_updates();

  if (g_total_dirty_tiles == 0 && force_full_redraw <= 0) {
    winmgr_reclaim_retired_surfaces();
    __sync_lock_release(&g_in_compositor_render);
    return;
  }

  extern int mouse_x, mouse_y;
  extern int mission_control_active;
  extern ctxmenu_t context_menu;

  extern graphics_device_t *current_gfx_device;
  int has_buffer =
      (current_gfx_device && current_gfx_device->has_triple_buffer);

  extern int window_z_order[];
  extern int window_count;
  int any_window_animating = 0;
  for (int i = 0; i < window_count; i++) {
    int idx = window_z_order[i];
    if (idx >= 0 && idx < MAX_WINDOWS) {
      window_t *w = &windows[idx];
      if (!w->is_dragging && (w->is_animating || w->fading_mode != 0 || w->vel_x != 0 ||
          w->vel_y != 0 || w->anim_scale.active)) {
        any_window_animating = 1;
        break;
      }
    }
  }

  extern int startmenu_is_animating();
  if (startmenu_is_animating())
    any_window_animating = 1;

  extern int taskbar_is_animating(void);
  if (taskbar_is_animating())
    any_window_animating = 1;

  extern int sysmenu_is_animating(void);
  if (sysmenu_is_animating())
    any_window_animating = 1;

  if (action_center_is_animating())
    any_window_animating = 1;

  extern int desktop_icons_animating(void);
  if (desktop_icons_animating())
    any_window_animating = 1;

  int force_full = mission_control_active || force_full_redraw > 0;
  if (in_cube_mode) {
    force_full = 1;
  }
  if (!any_window_animating && tile_grid_w > 0 && tile_grid_h > 0 &&
      g_total_dirty_tiles >= (tile_grid_w * tile_grid_h * 3 / 4)) {
    force_full = 1;
  }

  memset(g_active_tiles, 0, sizeof(g_active_tiles));
  collapsed_count = 0;

  if (force_full) {
    rect_t screen = {0, 0, screen_width, screen_height};
    collapsed_rects[0] = screen;
    collapsed_count = 1;
  } else {
    // Use working_grid for visited tracking during greedy rectangle extraction,
    // preserving g_active_tiles so presented tiles are properly retired after presentation.
    uint8_t working_grid[TILE_GRID_MAX_H][TILE_GRID_MAX_W];
    for (int y = 0; y < tile_grid_h; y++) {
      for (int x = 0; x < tile_grid_w; x++) {
        if (tile_grid[y][x] > 0) {
          working_grid[y][x] = 1;
          g_active_tiles[y][x] = 1;
        } else {
          working_grid[y][x] = 0;
          g_active_tiles[y][x] = 0;
        }
      }
    }

    // O(tiles) 2D greedy rectangle extraction
    for (int y = 0; y < tile_grid_h && collapsed_count < MAX_COLLAPSED_RECTS - 1; y++) {
      for (int x = 0; x < tile_grid_w && collapsed_count < MAX_COLLAPSED_RECTS - 1; x++) {
        if (!working_grid[y][x])
          continue;

        // Expand horizontally
        int w = 1;
        while (x + w < tile_grid_w && working_grid[y][x + w]) {
          w++;
        }

        // Expand vertically
        int h = 1;
        while (y + h < tile_grid_h) {
          int row_match = 1;
          for (int k = 0; k < w; k++) {
            if (!working_grid[y + h][x + k]) {
              row_match = 0;
              break;
            }
          }
          if (!row_match)
            break;
          h++;
        }

        // Clear visited tiles in working grid
        for (int dy = 0; dy < h; dy++) {
          for (int dx = 0; dx < w; dx++) {
            working_grid[y + dy][x + dx] = 0;
          }
        }

        rect_t r;
        r.x = x * TILE_SIZE;
        r.y = y * TILE_SIZE;
        r.w = w * TILE_SIZE;
        r.h = h * TILE_SIZE;
        if (r.x + r.w > screen_width) r.w = screen_width - r.x;
        if (r.y + r.h > screen_height) r.h = screen_height - r.y;

        collapsed_rects[collapsed_count++] = r;
      }
    }

    // Residual pass: merge any remaining tiles if collapsed_count hit capacity
    int min_x = 99999, min_y = 99999, max_x = -1, max_y = -1;
    int has_leftover = 0;
    for (int y = 0; y < tile_grid_h; y++) {
      for (int x = 0; x < tile_grid_w; x++) {
        if (working_grid[y][x]) {
          has_leftover = 1;
          if (x < min_x) min_x = x;
          if (y < min_y) min_y = y;
          if (x > max_x) max_x = x;
          if (y > max_y) max_y = y;
          working_grid[y][x] = 0;
        }
      }
    }
    if (has_leftover && collapsed_count < MAX_COLLAPSED_RECTS) {
      rect_t r;
      r.x = min_x * TILE_SIZE;
      r.y = min_y * TILE_SIZE;
      r.w = (max_x - min_x + 1) * TILE_SIZE;
      r.h = (max_y - min_y + 1) * TILE_SIZE;
      if (r.x + r.w > screen_width) r.w = screen_width - r.x;
      if (r.y + r.h > screen_height) r.h = screen_height - r.y;
      collapsed_rects[collapsed_count++] = r;
    }

    // Consolidate touching or overlapping rectangles so that windows and touching
    // UI elements are never sliced into fragmented strips across visible VRAM.
    // During active animations on single-buffered displays, merge nearby rects
    // within 32px so animating windows always update atomically in one pass.
    int merge_pad = (any_window_animating && !has_buffer && !(g_gpu_compositor_surface && gfx_device_has_3d())) ? 32 : 1;
    int merged_any = 1;
    while (merged_any) {
      merged_any = 0;
      for (int i = 0; i < collapsed_count; i++) {
        for (int j = i + 1; j < collapsed_count; j++) {
          rect_t exp_i = collapsed_rects[i];
          exp_i.x -= merge_pad;
          exp_i.y -= merge_pad;
          exp_i.w += merge_pad * 2;
          exp_i.h += merge_pad * 2;
          rect_t inter;
          if (rect_intersect(exp_i, collapsed_rects[j], &inter)) {
            rect_union(collapsed_rects[i], collapsed_rects[j], &collapsed_rects[i]);
            if (collapsed_rects[i].x < 0) {
              collapsed_rects[i].w += collapsed_rects[i].x;
              collapsed_rects[i].x = 0;
            }
            if (collapsed_rects[i].y < 0) {
              collapsed_rects[i].h += collapsed_rects[i].y;
              collapsed_rects[i].y = 0;
            }
            if (collapsed_rects[i].x + collapsed_rects[i].w > screen_width)
              collapsed_rects[i].w = screen_width - collapsed_rects[i].x;
            if (collapsed_rects[i].y + collapsed_rects[i].h > screen_height)
              collapsed_rects[i].h = screen_height - collapsed_rects[i].y;

            for (int k = j; k < collapsed_count - 1; k++) {
              collapsed_rects[k] = collapsed_rects[k + 1];
            }
            collapsed_count--;
            merged_any = 1;
            break;
          }
        }
        if (merged_any) break;
      }
    }

    // If any tiles still couldn't fit in collapsed_rects (capacity exceeded),
    // mark them not active so they are retried on the next frame rather than decremented.
    for (int y = 0; y < tile_grid_h; y++) {
      for (int x = 0; x < tile_grid_w; x++) {
        if (working_grid[y][x]) {
          g_active_tiles[y][x] = 0;
        }
      }
    }
  }



  if (force_full) {
    // G3: force_full_redraw decrement moved to after successful present (see below)

    if (in_cube_mode) {
      if (cube_drag_mx == -1) {
        float diff = cube_target_angle - cube_angle;
        if (c_abs(diff) < 0.01f) {
          cube_angle = cube_target_angle;
          in_cube_mode = 0;
          extern void workspace_switch(int);
          int new_ws = (int)(cube_angle / 1.57079f + 0.5f);
          workspace_switch(new_ws);
          force_full_redraw = 2;
          compositor_free_cube_buffers();
          goto end_cube;
        } else {
          cube_angle += diff * 0.1f;
          compositor_invalidate_rect_internal(0, 0, screen_width,
                                              screen_height);
        }
      }
      compositor_draw_cube();
      goto post_render;
    end_cube:;
    }

    rect_t screen = {0, 0, screen_width, screen_height};
    compositor_render_rect(screen);

    if (mission_control_active) {
      int total = screen_width * screen_height;
      uint32_t *p = backbuffer;
      for (int i = 0; i < total; i++) {
        uint32_t src = p[i];
        uint32_t rb = (src & 0x00FF00FF) * 80;
        uint32_t g = (src & 0x0000FF00) * 80;
        p[i] = 0xFF000000 | ((rb >> 8) & 0x00FF00FF) | ((g >> 8) & 0x0000FF00);
      }

      extern int window_z_order[];
      extern int window_count;
      extern window_t windows[];
      int open_count = 0;
      int open_indices[32];
      for (int i = 0; i < window_count && open_count < 32; i++) {
        int widx = window_z_order[i];
        if (widx < 0 || widx >= MAX_WINDOWS) continue;
        window_t *win = &windows[widx];
        if (win->id != 0)
          open_indices[open_count++] = widx;
      }

      if (open_count > 0) {
        int cols = (open_count > 6) ? 4 : (open_count > 2 ? 3 : 2);
        int rows = (open_count + cols - 1) / cols;
        int pad = 24;
        int top_margin = 50;
        int thumb_w = (screen_width - pad * (cols + 1)) / cols;
        int thumb_h =
            (screen_height - top_margin - pad * (rows + 1) - 60) / rows;
        if (thumb_h > 300)
          thumb_h = 300;

        vga_draw_string_lfb(screen_width / 2 - 60, 20, "Mission Control",
                            0xFFFFFFFF, backbuffer);

        for (int i = 0; i < open_count; i++) {
          int col = i % cols;
          int row = i / cols;
          int tx = pad + col * (thumb_w + pad);
          int ty = top_margin + pad + row * (thumb_h + pad + 20);
          window_t *win = &windows[open_indices[i]];
          extern window_t *active_window;
          int is_active_win = (win == active_window);

          uint32_t card_col = is_active_win ? 0xFF2A4A6A : 0xFF2A2A38;
          for (int cy = 0; cy < thumb_h + 20; cy++) {
            for (int cx = 0; cx < thumb_w; cx++) {
              int gx = tx + cx, gy = ty + cy;
              if (gx < 0 || gx >= screen_width || gy < 0 || gy >= screen_height)
                continue;
              int r = 8, draw = 1;
              if (cx < r && cy < r) {
                int ddx = r - cx - 1, ddy = r - cy - 1;
                if (ddx * ddx + ddy * ddy >= r * r)
                  draw = 0;
              } else if (cx >= thumb_w - r && cy < r) {
                int ddx = cx - (thumb_w - r), ddy = r - cy - 1;
                if (ddx * ddx + ddy * ddy >= r * r)
                  draw = 0;
              } else if (cx < r && cy >= thumb_h + 20 - r) {
                int ddx = r - cx - 1, ddy = cy - (thumb_h + 20 - r);
                if (ddx * ddx + ddy * ddy >= r * r)
                  draw = 0;
              } else if (cx >= thumb_w - r && cy >= thumb_h + 20 - r) {
                int ddx = cx - (thumb_w - r), ddy = cy - (thumb_h + 20 - r);
                if (ddx * ddx + ddy * ddy >= r * r)
                  draw = 0;
              }
              if (draw)
                backbuffer[gy * screen_width + gx] = card_col;
            }
          }

          if (is_active_win) {
            for (int bx = 0; bx < thumb_w; bx++) {
              backbuffer[ty * screen_width + tx + bx] = 0xFF4488CC;
              backbuffer[(ty + thumb_h + 19) * screen_width + tx + bx] =
                  0xFF4488CC;
            }
            for (int by = 0; by < thumb_h + 20; by++) {
              backbuffer[(ty + by) * screen_width + tx] = 0xFF4488CC;
              backbuffer[(ty + by) * screen_width + tx + thumb_w - 1] =
                  0xFF4488CC;
            }
          }

          int t_sw = 0, t_sh = 0;
          uint32_t *t_surf = winmgr_acquire_committed_surface(win, &t_sw, &t_sh);
          if (t_surf && t_sw > 0 && t_sh > 0) {
            for (int dy = 0; dy < thumb_h; dy++) {
              int gy = ty + 18 + dy;
              if (gy < 0 || gy >= screen_height)
                continue;
              int src_y = (dy * t_sh) / thumb_h;
              uint32_t *src_row = &t_surf[src_y * t_sw];
              uint32_t *dst_row = &backbuffer[gy * screen_width];
              for (int dx = 0; dx < thumb_w - 8; dx++) {
                int gx = tx + 4 + dx;
                if (gx < 0 || gx >= screen_width)
                  continue;
                int src_x = (dx * t_sw) / (thumb_w - 8);
                dst_row[gx] = src_row[src_x];
              }
            }
            winmgr_release_committed_surface(win);
          }
        }
      }
    }
  } else {
    for (int i = 0; i < collapsed_count; i++) {
      compositor_render_rect(collapsed_rects[i]);
    }
  }

  if (debug_mode) {
    for (int i = 0; i < collapsed_count; i++) {
      rect_t r = collapsed_rects[i];
      for (int x = r.x; x < r.x + r.w; x++) {
        if (x >= 0 && x < screen_width) {
          if (r.y >= 0 && r.y < screen_height)
            backbuffer[r.y * screen_width + x] = 0xFFFF0000;
          if (r.y + r.h - 1 >= 0 && r.y + r.h - 1 < screen_height)
            backbuffer[(r.y + r.h - 1) * screen_width + x] = 0xFFFF0000;
        }
      }
      for (int y = r.y; y < r.y + r.h; y++) {
        if (y >= 0 && y < screen_height) {
          if (r.x >= 0 && r.x < screen_width)
            backbuffer[y * screen_width + r.x] = 0xFFFF0000;
          if (r.x + r.w - 1 >= 0 && r.x + r.w - 1 < screen_width)
            backbuffer[y * screen_width + r.x + r.w - 1] = 0xFFFF0000;
        }
      }
    }
  }

post_render:


  uint32_t *vram = gfx_device_get_render_buffer();
  if (vram) {
    // G2: Cursor Overlay — draw magnifier into backbuffer temporarily if enabled,
    // but cursor is drawn directly into VRAM after present (never into backbuffer).
    // This eliminates the destructive save/restore cycle that caused cursor-edge flicker.

    // Save magnifier area if enabled (magnifier modifies backbuffer, must be restored)
    uint32_t saved_mag_bg[160 * 160]; // max magnifier size
    int mag_save_x = 0, mag_save_y = 0, mag_save_w = 0, mag_save_h = 0;
    if (magnifier_enabled) {
      mag_save_w = 160;
      mag_save_h = 160;
      mag_save_x = mouse_x - mag_save_w / 2;
      mag_save_y = mouse_y - mag_save_h / 2;
      // Save the region magnifier will overwrite
      for (int y = 0; y < mag_save_h; y++) {
        int py = mag_save_y + y;
        if (py < 0 || py >= screen_height) continue;
        for (int x = 0; x < mag_save_w; x++) {
          int px = mag_save_x + x;
          if (px < 0 || px >= screen_width) continue;
          saved_mag_bg[y * mag_save_w + x] = backbuffer[py * screen_width + px];
        }
      }
      compositor_draw_magnifier(backbuffer, mouse_x, mouse_y);
    }

    // Present all changes to VRAM atomically (backbuffer is cursor-free)
    extern graphics_device_t *current_gfx_device;
    int has_buffer =
        (current_gfx_device && current_gfx_device->has_triple_buffer);
    int use_hw_cursor = (current_gfx_device && current_gfx_device->has_hw_cursor);
    int gpu_presenting = (g_gpu_compositor_surface && gfx_device_has_3d());

    int presented = 1;

    // Fix flicker & keep background widgets (like SysMon) live:
    // When doing GPU fast-path drag, update Snapshot A with any background
    // dirty rects so they are preserved under the moving window, and present dirty rects
    // that do not intersect the dragged window directly to VRAM.
    if (g_gpu_drag_window) {
        extern int screen_pitch;
        rect_t drag_r = { g_gpu_drag_window->x, g_gpu_drag_window->y,
                          g_gpu_drag_window->width, g_gpu_drag_window->height };
        int presented_any = 0;

        for (int i = 0; i < collapsed_count; i++) {
            rect_t r = collapsed_rects[i];

            // 1. Sync updated pixels to Snapshot A in VRAM via WC bursts
            int vram_mmio = compositor_ptr_is_iomem(vram);
            for (int y = 0; y < r.h; y++) {
                int py = r.y + y;
                if (py >= 0 && py < screen_height) {
                    void *dst_row = (uint8_t*)vram + g_gpu_drag_snap_a + py * screen_pitch + r.x * 4;
                    const void *src_row = backbuffer + py * screen_width + r.x;
                    if (vram_mmio) {
                        mmio_memcpy_wc_nofence(dst_row, src_row, (size_t)r.w * 4U);
                    } else {
                        memcpy(dst_row, src_row, (size_t)r.w * 4U);
                    }
                }
            }
            if (vram_mmio) {
                mmio_wc_fence();
            }

            // 2. If the dirty rect does NOT intersect the dragged window, present it to visible VRAM
            rect_t inter;
            if (!rect_intersect(r, drag_r, &inter)) {
                present_rect(r);
                if (!gpu_presenting) {
                    extern void gfx_device_update_rect(int x, int y, int w, int h);
                    gfx_device_update_rect(r.x, r.y, r.w, r.h);
                }
                presented_any = 1;
            }
        }

        if (!presented_any) {
            presented = 0;
        }
        goto skip_render;
    }

    if (force_full) {
      // Only wait on real hardware beam retrace if the driver exposes one;
      // virtual display pacing is already phase-locked by desktop_task().
      if (!has_buffer && !gpu_presenting && current_gfx_device &&
          current_gfx_device->wait_vsync)
        gfx_device_wait_vsync();
      rect_t screen = {0, 0, screen_width, screen_height};
      present_rect(screen);
      if (!gpu_presenting) {
        extern void gfx_device_update_rect(int x, int y, int w, int h);
        gfx_device_update_rect(0, 0, screen_width, screen_height);
      }
    } else {
      if (!has_buffer && !gpu_presenting && current_gfx_device &&
          current_gfx_device->wait_vsync)
        gfx_device_wait_vsync();
      // PERF: Present each dirty rect individually. A single bounding box
      // spanning opposite corners of the screen forces a massive full-screen
      // MMIO transfer, which is incredibly slow over PCI.
      for (int i = 0; i < collapsed_count; i++) {
        present_rect(collapsed_rects[i]);
        if (!gpu_presenting) {
          extern void gfx_device_update_rect(int x, int y, int w, int h);
          gfx_device_update_rect(collapsed_rects[i].x, collapsed_rects[i].y,
                                 collapsed_rects[i].w, collapsed_rects[i].h);
        }
      }
      if (!use_hw_cursor) {
        rect_t mouse_r = {mouse_x - 10, mouse_y - 10, 32, 32};
        int mouse_covered = 0;
        for (int i = 0; i < collapsed_count; i++) {
          if (rect_contains(collapsed_rects[i], mouse_r)) {
            mouse_covered = 1;
            break;
          }
        }
        if (!mouse_covered) {
          present_rect(mouse_r);
          if (!gpu_presenting) {
            gfx_device_update_rect(mouse_r.x, mouse_r.y, mouse_r.w, mouse_r.h);
          }
        }
      }
    }

    // G2: Draw software cursor directly into VRAM (not backbuffer) when no HW cursor.
    // This means cursor pixels never contaminate the backbuffer, eliminating the
    // destructive save/restore loop entirely.
    if (!use_hw_cursor) {
      extern void kernel_draw_mouse_to_buffer(uint32_t *target, int mx, int my);
      kernel_draw_mouse_to_buffer(vram, mouse_x, mouse_y);
      extern int last_mouse_x, last_mouse_y;
      last_mouse_x = mouse_x;
      last_mouse_y = mouse_y;
      if (gpu_presenting) {
        rect_t cur_r = {mouse_x - 10, mouse_y - 10, 32, 32};
        if (cur_r.x < 0) { cur_r.w += cur_r.x; cur_r.x = 0; }
        if (cur_r.y < 0) { cur_r.h += cur_r.y; cur_r.y = 0; }
        if (cur_r.x + cur_r.w > screen_width) cur_r.w = screen_width - cur_r.x;
        if (cur_r.y + cur_r.h > screen_height) cur_r.h = screen_height - cur_r.y;
        if (cur_r.w > 0 && cur_r.h > 0) {
          uint32_t saved_cur_bg[32 * 32];
          for (int cy = 0; cy < cur_r.h; cy++) {
            memcpy(&saved_cur_bg[cy * cur_r.w], &backbuffer[(cur_r.y + cy) * screen_width + cur_r.x], cur_r.w * 4);
          }
          kernel_draw_mouse_to_buffer(backbuffer, mouse_x, mouse_y);
          const uint32_t *src = &backbuffer[cur_r.y * screen_width + cur_r.x];
          gfx_device_upload_surface_subrect_3d(g_gpu_compositor_surface, src, screen_width * 4, cur_r.x, cur_r.y, cur_r.w, cur_r.h);
          gfx_device_present_surface_subrect_3d(g_gpu_compositor_surface, cur_r.x, cur_r.y, cur_r.w, cur_r.h);
          for (int cy = 0; cy < cur_r.h; cy++) {
            memcpy(&backbuffer[(cur_r.y + cy) * screen_width + cur_r.x], &saved_cur_bg[cy * cur_r.w], cur_r.w * 4);
          }
        }
      }
    } else {
      // HW cursor: just update position, host GPU renders it
      extern void gfx_device_set_cursor_pos(int x, int y);
      gfx_device_set_cursor_pos(mouse_x, mouse_y);
    }

  skip_render:

    // Restore magnifier area in backbuffer (if it was drawn)
    if (magnifier_enabled && mag_save_w > 0) {
      for (int y = 0; y < mag_save_h; y++) {
        int py = mag_save_y + y;
        if (py < 0 || py >= screen_height) continue;
        for (int x = 0; x < mag_save_w; x++) {
          int px = mag_save_x + x;
          if (px < 0 || px >= screen_width) continue;
          backbuffer[py * screen_width + px] = saved_mag_bg[y * mag_save_w + x];
        }
      }
    }

    // GPU 3D path: flush 3D FIFO commands (upload + present already queued).
    // Skip gfx_device_flip() which issues SVGA_CMD_UPDATE from the empty 2D BAR1.
    if (gpu_presenting) {
      extern void svga3d_fifo_sync(void);
      svga3d_fifo_sync();
    } else {
      if (presented)
        gfx_device_flip();
    }

    // Update tile ages only if presented to display
    if (presented) {
      // G3: Decrement force_full_redraw only after successful present
      if (force_full && force_full_redraw > 0)
        force_full_redraw--;

      for (int y = 0; y < tile_grid_h; y++) {
        for (int x = 0; x < tile_grid_w; x++) {
          if ((force_full || g_active_tiles[y][x]) && tile_grid[y][x] > 0) {
            tile_grid[y][x]--;
            if (tile_grid[y][x] == 0) {
              g_total_dirty_tiles--;
            }
          }
        }
      }
      if (g_total_dirty_tiles < 0)
        g_total_dirty_tiles = 0;
    }
  }

  uint64_t comp_end = rdtsc();
  __sync_lock_release(&g_in_compositor_render);
  winmgr_reclaim_retired_surfaces();
  compositor_cycles = comp_end - comp_start;

  extern uint64_t get_timer_ns_hires(void);
  uint64_t now_fps_ns = get_timer_ns_hires();
  if (last_fps_ns == 0) {
    last_fps_ns = now_fps_ns;
  }
  frames_this_second++;
  if (now_fps_ns - last_fps_ns >= 1000000000ULL) {
    int new_fps = frames_this_second;
    frames_this_second = 0;
    last_fps_ns = now_fps_ns;
    if (new_fps != current_fps) {
      current_fps = new_fps;
      compositor_invalidate_rect_internal(210, 0, 320, 24);
    } else {
      current_fps = new_fps;
    }
  }

  if (compositor_cycles > 1000000) {
    // Log: "Slow compositor frame: %llu cycles, %d rects"
  }
}

void compositor_set_overlay(int x, int y, int w, int h, int enabled) {
  if (!enabled) {
    if (overlay_active) {
      compositor_invalidate_rect(overlay_rect.x, overlay_rect.y, overlay_rect.w,
                                 overlay_rect.h);
      overlay_active = 0;
    }
    return;
  }
  if (!overlay_active) {
    overlay_active = 1;
    overlay_rect.x = x;
    overlay_rect.y = y;
    overlay_rect.w = w;
    overlay_rect.h = h;
    compositor_invalidate_rect(x, y, w, h);
  } else if (x != overlay_rect.x || y != overlay_rect.y ||
             w != overlay_rect.w || h != overlay_rect.h) {
    compositor_invalidate_rect(overlay_rect.x, overlay_rect.y, overlay_rect.w,
                               overlay_rect.h);
    overlay_rect.x = x;
    overlay_rect.y = y;
    overlay_rect.w = w;
    overlay_rect.h = h;
    compositor_invalidate_rect(x, y, w, h);
  }
}

void compositor_blur_rect(uint32_t *buffer, int x, int y, int w, int h,
                          int radius) {
  if (x < 0) {
    w += x;
    x = 0;
  }
  if (y < 0) {
    h += y;
    y = 0;
  }
  if (x + w > screen_width)
    w = screen_width - x;
  if (y + h > screen_height)
    h = screen_height - y;
  if (w <= 0 || h <= 0)
    return;

  if (!buffer || radius <= 0)
    return;

  // Clamp rect to screen bounds
  int x1 = (x < 0) ? 0 : x;
  int y1 = (y < 0) ? 0 : y;
  int x2 = (x + w > screen_width) ? screen_width : x + w;
  int y2 = (y + h > screen_height) ? screen_height : y + h;

  int bw = x2 - x1;
  int bh = y2 - y1;
  if (bw <= 0 || bh <= 0)
    return;

  // Cap radius for performance and stability
  if (radius > 20)
    radius = 20;
  if (radius < 2)
    radius = 2;

  const int r = radius;
  const int div = (2 * r + 1);
  const uint32_t inv_div = (1 << 16) / div; // Fast division multiplier
  const int32_t max_sum = 255 * div;

  // Static line buffer sized for up to ~8K width displays
  static uint32_t line_buf[8192];
  if (bw > 8192 || bh > 8192) {
    return;
  }

  // Horizontal pass - Robust sliding window
  for (int j = y1; j < y2; j++) {
    int32_t r_sum = 0, g_sum = 0,
            b_sum = 0; // Use signed to detect drift/underflow
    uint32_t *row = &buffer[j * screen_width];

    // Initial sum for the first window [x1-r, x1+r]
    for (int i = -r; i <= r; i++) {
      int sx = x1 + i;
      if (sx < 0)
        sx = 0;
      if (sx >= screen_width)
        sx = screen_width - 1;
      uint32_t p = row[sx];
      r_sum += (p >> 16) & 0xFF;
      g_sum += (p >> 8) & 0xFF;
      b_sum += p & 0xFF;
    }

    for (int i = 0; i < bw; i++) {
      // Store current average using fast multiplicative division
      line_buf[i] = 0xFF000000 | ((((r_sum * inv_div) >> 16) & 0xFF) << 16) |
                    ((((g_sum * inv_div) >> 16) & 0xFF) << 8) |
                    (((b_sum * inv_div) >> 16) & 0xFF);

      // Slide window: remove left, add right
      int out_x = x1 + i - r;
      int in_x = x1 + i + r + 1;

      if (out_x < 0)
        out_x = 0;
      if (out_x >= screen_width)
        out_x = screen_width - 1;
      if (in_x < 0)
        in_x = 0;
      if (in_x >= screen_width)
        in_x = screen_width - 1;

      uint32_t p_out = row[out_x];
      uint32_t p_in = row[in_x];

      r_sum += (int32_t)((p_in >> 16) & 0xFF) - (int32_t)((p_out >> 16) & 0xFF);
      g_sum += (int32_t)((p_in >> 8) & 0xFF) - (int32_t)((p_out >> 8) & 0xFF);
      b_sum += (int32_t)(p_in & 0xFF) - (int32_t)(p_out & 0xFF);

      // Safety clamp to prevent neon color glitches from drift
      if (r_sum < 0)
        r_sum = 0;
      else if (r_sum > max_sum)
        r_sum = max_sum;
      if (g_sum < 0)
        g_sum = 0;
      else if (g_sum > max_sum)
        g_sum = max_sum;
      if (b_sum < 0)
        b_sum = 0;
      else if (b_sum > max_sum)
        b_sum = max_sum;
    }
    memcpy(&row[x1], line_buf, bw * 4);
  }

  // Vertical pass - Robust sliding window
  for (int i = x1; i < x2; i++) {
    int32_t r_sum = 0, g_sum = 0, b_sum = 0;

    // Initial sum for the first window [y1-r, y1+r]
    for (int j = -r; j <= r; j++) {
      int sy = y1 + j;
      if (sy < 0)
        sy = 0;
      if (sy >= screen_height)
        sy = screen_height - 1;
      uint32_t p = buffer[sy * screen_width + i];
      r_sum += (p >> 16) & 0xFF;
      g_sum += (p >> 8) & 0xFF;
      b_sum += p & 0xFF;
    }

    for (int j = 0; j < bh; j++) {
      // Fast multiplicative division
      line_buf[j] = 0xFF000000 | ((((r_sum * inv_div) >> 16) & 0xFF) << 16) |
                    ((((g_sum * inv_div) >> 16) & 0xFF) << 8) |
                    (((b_sum * inv_div) >> 16) & 0xFF);

      int out_y = y1 + j - r;
      int in_y = y1 + j + r + 1;

      if (out_y < 0)
        out_y = 0;
      if (out_y >= screen_height)
        out_y = screen_height - 1;
      if (in_y < 0)
        in_y = 0;
      if (in_y >= screen_height)
        in_y = screen_height - 1;

      uint32_t p_out = buffer[out_y * screen_width + i];
      uint32_t p_in = buffer[in_y * screen_width + i];

      r_sum += (int32_t)((p_in >> 16) & 0xFF) - (int32_t)((p_out >> 16) & 0xFF);
      g_sum += (int32_t)((p_in >> 8) & 0xFF) - (int32_t)((p_out >> 8) & 0xFF);
      b_sum += (int32_t)(p_in & 0xFF) - (int32_t)(p_out & 0xFF);

      if (r_sum < 0)
        r_sum = 0;
      else if (r_sum > max_sum)
        r_sum = max_sum;
      if (g_sum < 0)
        g_sum = 0;
      else if (g_sum > max_sum)
        g_sum = max_sum;
      if (b_sum < 0)
        b_sum = 0;
      else if (b_sum > max_sum)
        b_sum = max_sum;
    }

    for (int j = 0; j < bh; j++) {
      buffer[(y1 + j) * screen_width + i] = line_buf[j];
    }
  }
}

// Picom Dual Kawase Software Implementation (Translated from Picom's glsl
// shaders)
#define MAX_KAWASE_PASSES 5

// --- GPU BLUR POOL (Phase D) ---
int g_gpu_blur_enabled = 1;             // Runtime toggle (mirrors g_gpu_compositor_surface)
#define GPU_BLUR_MAX_LEVELS 6           // passes <= 5 -> levels = passes + 1
static uint32_t gpu_blur_sids[GPU_BLUR_MAX_LEVELS] = {0};
static int gpu_blur_dim_w[GPU_BLUR_MAX_LEVELS] = {0};
static int gpu_blur_dim_h[GPU_BLUR_MAX_LEVELS] = {0};
static int gpu_blur_pool_bw = 0, gpu_blur_pool_bh = 0, gpu_blur_pool_levels = 0;
static uint32_t *gpu_blur_result = 0;   // Full-res (bw * bh) scratch for download
static int gpu_blur_result_cap = 0;     // Capacity in pixels

// Measure-first gate (per GPU_Integration_Fix_Plan 3.2)
static int gpu_blur_m_samples = 0;      // Calls measured so far
static uint64_t gpu_blur_gpu_sum = 0;
static uint64_t gpu_blur_cpu_sum = 0;

static uint32_t *dk_buffers[MAX_KAWASE_PASSES] = {0};
static int dk_alloc_w[MAX_KAWASE_PASSES] = {0};
static int dk_alloc_h[MAX_KAWASE_PASSES] = {0};

static int gpu_blur_ensure_pool(int bw, int bh, int levels) {
  if (levels <= 0 || levels > GPU_BLUR_MAX_LEVELS || bw <= 0 || bh <= 0)
    return 0;

  // If pool dimensions or level count changed, recreate surfaces
  if (gpu_blur_pool_bw != bw || gpu_blur_pool_bh != bh || gpu_blur_pool_levels != levels) {
    for (int i = 0; i < GPU_BLUR_MAX_LEVELS; i++) {
      if (gpu_blur_sids[i]) {
        gfx_device_destroy_surface_3d(gpu_blur_sids[i]);
        gpu_blur_sids[i] = 0;
      }
    }

    int cur_w = bw;
    int cur_h = bh;
    gpu_blur_dim_w[0] = cur_w;
    gpu_blur_dim_h[0] = cur_h;

    for (int i = 1; i < levels; i++) {
      cur_w /= 2;
      cur_h /= 2;
      if (cur_w < 1) cur_w = 1;
      if (cur_h < 1) cur_h = 1;
      gpu_blur_dim_w[i] = cur_w;
      gpu_blur_dim_h[i] = cur_h;
    }

    for (int i = 0; i < levels; i++) {
      gpu_blur_sids[i] = gfx_device_create_surface_3d(gpu_blur_dim_w[i], gpu_blur_dim_h[i], 2 /* SVGA3D_A8R8G8B8 */);
      if (!gpu_blur_sids[i]) {
        for (int j = 0; j <= i; j++) {
          if (gpu_blur_sids[j]) {
            gfx_device_destroy_surface_3d(gpu_blur_sids[j]);
            gpu_blur_sids[j] = 0;
          }
        }
        gpu_blur_pool_bw = 0;
        gpu_blur_pool_bh = 0;
        gpu_blur_pool_levels = 0;
        return 0;
      }
    }
    gpu_blur_pool_bw = bw;
    gpu_blur_pool_bh = bh;
    gpu_blur_pool_levels = levels;
  }

  // Ensure download scratch capacity
  int req_cap = bw * bh;
  if (!gpu_blur_result || gpu_blur_result_cap < req_cap) {
    if (gpu_blur_result) {
      kfree(gpu_blur_result);
      gpu_blur_result = 0;
      gpu_blur_result_cap = 0;
    }
    gpu_blur_result = (uint32_t *)kmalloc(req_cap * sizeof(uint32_t));
    if (!gpu_blur_result) {
      gpu_blur_result_cap = 0;
      return 0;
    }
    gpu_blur_result_cap = req_cap;
  }

  return 1;
}

void gpu_blur_pool_free(void) {
  for (int i = 0; i < GPU_BLUR_MAX_LEVELS; i++) {
    if (gpu_blur_sids[i]) {
      gfx_device_destroy_surface_3d(gpu_blur_sids[i]);
      gpu_blur_sids[i] = 0;
    }
  }
  gpu_blur_pool_bw = 0;
  gpu_blur_pool_bh = 0;
  gpu_blur_pool_levels = 0;
  if (gpu_blur_result) {
    kfree(gpu_blur_result);
    gpu_blur_result = 0;
    gpu_blur_result_cap = 0;
  }
}

static inline uint32_t dk_sample(uint32_t *buf, int bw, int bh, int x, int y) {
  if (x < 0)
    x = 0;
  else if (x >= bw)
    x = bw - 1;
  if (y < 0)
    y = 0;
  else if (y >= bh)
    y = bh - 1;
  return buf[y * bw + x];
}

static void picom_dual_kawase_down(uint32_t *src, int sw, int sh, uint32_t *dst,
                                   int dw, int dh, int offset) {
  for (int y = 0; y < dh; y++) {
    for (int x = 0; x < dw; x++) {
      int sx = (x * sw) / dw;
      int sy = (y * sh) / dh;

      uint32_t c = dk_sample(src, sw, sh, sx, sy);
      uint32_t tl = dk_sample(src, sw, sh, sx - offset, sy - offset);
      uint32_t tr = dk_sample(src, sw, sh, sx + offset, sy - offset);
      uint32_t bl = dk_sample(src, sw, sh, sx - offset, sy + offset);
      uint32_t br = dk_sample(src, sw, sh, sx + offset, sy + offset);

      uint32_t r =
          (((c >> 16) & 0xFF) * 4 + ((tl >> 16) & 0xFF) + ((tr >> 16) & 0xFF) +
           ((bl >> 16) & 0xFF) + ((br >> 16) & 0xFF)) /
          8;
      uint32_t g =
          (((c >> 8) & 0xFF) * 4 + ((tl >> 8) & 0xFF) + ((tr >> 8) & 0xFF) +
           ((bl >> 8) & 0xFF) + ((br >> 8) & 0xFF)) /
          8;
      uint32_t b = ((c & 0xFF) * 4 + (tl & 0xFF) + (tr & 0xFF) + (bl & 0xFF) +
                    (br & 0xFF)) /
                   8;

      dst[y * dw + x] = 0xFF000000 | (r << 16) | (g << 8) | b;
    }
  }
}

static void picom_dual_kawase_up(uint32_t *src, int sw, int sh, uint32_t *dst,
                                 int dw, int dh, int offset) {
  for (int y = 0; y < dh; y++) {
    for (int x = 0; x < dw; x++) {
      int sx = (x * sw) / dw;
      int sy = (y * sh) / dh;

      uint32_t tl = dk_sample(src, sw, sh, sx - offset, sy - offset);
      uint32_t tr = dk_sample(src, sw, sh, sx + offset, sy - offset);
      uint32_t bl = dk_sample(src, sw, sh, sx - offset, sy + offset);
      uint32_t br = dk_sample(src, sw, sh, sx + offset, sy + offset);

      uint32_t t = dk_sample(src, sw, sh, sx, sy - offset);
      uint32_t b_p = dk_sample(src, sw, sh, sx, sy + offset);
      uint32_t l = dk_sample(src, sw, sh, sx - offset, sy);
      uint32_t r_p = dk_sample(src, sw, sh, sx + offset, sy);

      uint32_t r = (((tl >> 16) & 0xFF) + ((tr >> 16) & 0xFF) +
                    ((bl >> 16) & 0xFF) + ((br >> 16) & 0xFF) +
                    (((t >> 16) & 0xFF) + ((b_p >> 16) & 0xFF) +
                     ((l >> 16) & 0xFF) + ((r_p >> 16) & 0xFF)) *
                        2) /
                   12;
      uint32_t g = (((tl >> 8) & 0xFF) + ((tr >> 8) & 0xFF) +
                    ((bl >> 8) & 0xFF) + ((br >> 8) & 0xFF) +
                    (((t >> 8) & 0xFF) + ((b_p >> 8) & 0xFF) +
                     ((l >> 8) & 0xFF) + ((r_p >> 8) & 0xFF)) *
                        2) /
                   12;
      uint32_t b_c =
          ((tl & 0xFF) + (tr & 0xFF) + (bl & 0xFF) + (br & 0xFF) +
           ((t & 0xFF) + (b_p & 0xFF) + (l & 0xFF) + (r_p & 0xFF)) * 2) /
          12;

      dst[y * dw + x] = 0xFF000000 | (r << 16) | (g << 8) | b_c;
    }
  }
}

static uint8_t picom_get_noise(int x, int y) {
  uint32_t n = x + y * 57;
  n = (n << 13) ^ n;
  return (n * (n * n * 15731 + 789221) + 1376312589) & 0xFF;
}

static void picom_apply_glass(uint32_t *target_buffer, int screen_w, int screen_h,
                              int bx, int by, int bw, int bh,
                              uint32_t *src_pix, int pw, int ph,
                              uint32_t tint_color, int r_corner, int env_shift) {
  uint32_t tint_r = (tint_color >> 16) & 0xFF;
  uint32_t tint_g = (tint_color >> 8) & 0xFF;
  uint32_t tint_b = tint_color & 0xFF;
  uint32_t tint_a = (tint_color >> 24) & 0xFF;

  for (int y = 0; y < bh; y++) {
    int sy = by + y;
    if (sy < 0 || sy >= screen_h)
      continue;
    for (int x = 0; x < bw; x++) {
      int sx = bx + x;
      if (sx < 0 || sx >= screen_w)
        continue;

      if (r_corner > 0) {
        int in_corner = 0;
        if (x < r_corner && y < r_corner) {
          int dx = r_corner - x - 1;
          int dy = r_corner - y - 1;
          if (dx * dx + dy * dy >= r_corner * r_corner)
            in_corner = 1;
        } else if (x >= bw - r_corner && y < r_corner) {
          int dx = x - (bw - r_corner);
          int dy = r_corner - y - 1;
          if (dx * dx + dy * dy >= r_corner * r_corner)
            in_corner = 1;
        } else if (x < r_corner && y >= bh - r_corner) {
          int dx = r_corner - x - 1;
          int dy = y - (bh - r_corner);
          if (dx * dx + dy * dy >= r_corner * r_corner)
            in_corner = 1;
        } else if (x >= bw - r_corner && y >= bh - r_corner) {
          int dx = x - (bw - r_corner);
          int dy = y - (bh - r_corner);
          if (dx * dx + dy * dy >= r_corner * r_corner)
            in_corner = 1;
        }
        if (in_corner)
          continue;
      }

      int r, g, b_c;
      if (pw == bw && ph == bh) {
        // Fast direct sample for full-resolution blur buffer (GPU path)
        uint32_t c = src_pix[y * bw + x];
        r = (c >> 16) & 0xFF;
        g = (c >> 8) & 0xFF;
        b_c = c & 0xFF;
      } else {
        // Bilinear interpolation from blur buffer (CPU path)
        int fx = (x * (pw - 1) * 256) / (bw > 1 ? bw - 1 : 1);
        int fy = (y * (ph - 1) * 256) / (bh > 1 ? bh - 1 : 1);
        int ix = fx >> 8;
        int iy = fy >> 8;
        int fx_frac = fx & 0xFF;
        int fy_frac = fy & 0xFF;
        int ix1 = ix + 1 < pw ? ix + 1 : ix;
        int iy1 = iy + 1 < ph ? iy + 1 : iy;

        uint32_t c00 = src_pix[iy * pw + ix];
        uint32_t c10 = src_pix[iy * pw + ix1];
        uint32_t c01 = src_pix[iy1 * pw + ix];
        uint32_t c11 = src_pix[iy1 * pw + ix1];

        int inv_fx = 256 - fx_frac;
        int inv_fy = 256 - fy_frac;

        r = (((c00 >> 16) & 0xFF) * inv_fx * inv_fy +
             ((c10 >> 16) & 0xFF) * fx_frac * inv_fy +
             ((c01 >> 16) & 0xFF) * inv_fx * fy_frac +
             ((c11 >> 16) & 0xFF) * fx_frac * fy_frac) >> 16;
        g = (((c00 >> 8) & 0xFF) * inv_fx * inv_fy +
             ((c10 >> 8) & 0xFF) * fx_frac * inv_fy +
             ((c01 >> 8) & 0xFF) * inv_fx * fy_frac +
             ((c11 >> 8) & 0xFF) * fx_frac * fy_frac) >> 16;
        b_c = ((c00 & 0xFF) * inv_fx * inv_fy +
               (c10 & 0xFF) * fx_frac * inv_fy +
               (c01 & 0xFF) * inv_fx * fy_frac +
               (c11 & 0xFF) * fx_frac * fy_frac) >> 16;
      }

      // Subtle Frosted Texture
      int noise = (picom_get_noise(sx, sy) & 0xF) - 5;
      r += noise + env_shift;
      g += noise + env_shift;
      b_c += noise + env_shift;

      if (r > 255)
        r = 255;
      else if (r < 0)
        r = 0;
      if (g > 255)
        g = 255;
      else if (g < 0)
        g = 0;
      if (b_c > 255)
        b_c = 255;
      else if (b_c < 0)
        b_c = 0;

      // iOS Glass Gradient: lighter at top-left, darker at bottom-right
      int diag = (x * 255) / bw + (y * 255) / bh; // 0 to 510
      int local_tint_r = tint_r;
      int local_tint_g = tint_g;
      int local_tint_b = tint_b;
      int local_tint_a = tint_a;

      // Add subtle diagonal glassy shine (for cards/panels, not pure wallpaper blur)
      if (diag < 255 && tint_color != 0) {
        int glow = (255 - diag) / 6; // soft subtle brightness overlay
        local_tint_r = (local_tint_r * (255 - glow) + 255 * glow) / 255;
        local_tint_g = (local_tint_g * (255 - glow) + 255 * glow) / 255;
        local_tint_b = (local_tint_b * (255 - glow) + 255 * glow) / 255;
        local_tint_a = local_tint_a + glow;
        if (local_tint_a > 255)
          local_tint_a = 255;
      }

      if (local_tint_a > 0) {
        r = (r * (255 - local_tint_a) + local_tint_r * local_tint_a) / 255;
        g = (g * (255 - local_tint_a) + local_tint_g * local_tint_a) / 255;
        b_c = (b_c * (255 - local_tint_a) + local_tint_b * local_tint_a) / 255;
      }

      target_buffer[sy * screen_w + sx] =
          0xFF000000 | (r << 16) | (g << 8) | b_c;
    }
  }
}

static void compositor_picom_liquid_glass_cpu(
    uint32_t *target_buffer, int screen_w, int screen_h,
    int bx, int by, int bw, int bh, int passes,
    uint32_t tint_color, int r_corner) {

  int cur_w = bw;
  int cur_h = bh;
  int pass_w[MAX_KAWASE_PASSES];
  int pass_h[MAX_KAWASE_PASSES];

  for (int i = 0; i < passes; i++) {
    cur_w /= 2;
    cur_h /= 2;
    if (cur_w < 1)
      cur_w = 1;
    if (cur_h < 1)
      cur_h = 1;

    pass_w[i] = cur_w;
    pass_h[i] = cur_h;

    if (!dk_buffers[i] || dk_alloc_w[i] < cur_w || dk_alloc_h[i] < cur_h) {
      if (dk_buffers[i])
        kfree(dk_buffers[i]);
      dk_buffers[i] = (uint32_t *)kmalloc(cur_w * cur_h * 4);
      dk_alloc_w[i] = cur_w;
      dk_alloc_h[i] = cur_h;
    }
    if (!dk_buffers[i])
      return;
  }

  cur_w = bw / 2;
  cur_h = bh / 2;
  if (cur_w < 1)
    cur_w = 1;
  if (cur_h < 1)
    cur_h = 1;

  long long total_brightness = 0;
  int sample_count = 0;

  for (int y = 0; y < cur_h; y++) {
    for (int x = 0; x < cur_w; x++) {
      int sx = bx + (x * bw) / cur_w;
      int sy = by + (y * bh) / cur_h;

      if (sx < 0)
        sx = 0;
      else if (sx >= screen_w)
        sx = screen_w - 1;
      if (sy < 0)
        sy = 0;
      else if (sy >= screen_h)
        sy = screen_h - 1;

      uint32_t c = target_buffer[sy * screen_w + sx];
      uint32_t tl = target_buffer[(sy > 0 ? sy - 1 : sy) * screen_w +
                                  (sx > 0 ? sx - 1 : sx)];
      uint32_t tr = target_buffer[(sy > 0 ? sy - 1 : sy) * screen_w +
                                  (sx < screen_w - 1 ? sx + 1 : sx)];
      uint32_t bl = target_buffer[(sy < screen_h - 1 ? sy + 1 : sy) * screen_w +
                                  (sx > 0 ? sx - 1 : sx)];
      uint32_t br = target_buffer[(sy < screen_h - 1 ? sy + 1 : sy) * screen_w +
                                  (sx < screen_w - 1 ? sx + 1 : sx)];

      uint32_t r =
          (((c >> 16) & 0xFF) * 4 + ((tl >> 16) & 0xFF) + ((tr >> 16) & 0xFF) +
           ((bl >> 16) & 0xFF) + ((br >> 16) & 0xFF)) /
          8;
      uint32_t g =
          (((c >> 8) & 0xFF) * 4 + ((tl >> 8) & 0xFF) + ((tr >> 8) & 0xFF) +
           ((bl >> 8) & 0xFF) + ((br >> 8) & 0xFF)) /
          8;
      uint32_t b_c = ((c & 0xFF) * 4 + (tl & 0xFF) + (tr & 0xFF) + (bl & 0xFF) +
                      (br & 0xFF)) /
                     8;

      total_brightness += (r + g + b_c) / 3;
      sample_count++;

      dk_buffers[0][y * cur_w + x] = 0xFF000000 | (r << 16) | (g << 8) | b_c;
    }
  }

  int avg_brightness =
      sample_count > 0 ? (int)(total_brightness / sample_count) : 128;
  int env_shift = (r_corner > 0 || tint_color != 0) ? ((128 - avg_brightness) / 10) : 0;

  int pw = cur_w, ph = cur_h;
  for (int i = 1; i < passes; i++) {
    int nw = pw / 2;
    int nh = ph / 2;
    if (nw < 1)
      nw = 1;
    if (nh < 1)
      nh = 1;
    picom_dual_kawase_down(dk_buffers[i - 1], pw, ph, dk_buffers[i], nw, nh, 1);
    pw = nw;
    ph = nh;
  }

  for (int i = passes - 1; i > 0; i--) {
    int nw = pass_w[i - 1];
    int nh = pass_h[i - 1];
    picom_dual_kawase_up(dk_buffers[i], pw, ph, dk_buffers[i - 1], nw, nh, 1);
    pw = nw;
    ph = nh;
  }

  picom_apply_glass(target_buffer, screen_w, screen_h, bx, by, bw, bh,
                    dk_buffers[0], pw, ph, tint_color, r_corner, env_shift);
}

static int compositor_picom_liquid_glass_gpu(
    uint32_t *target_buffer, int screen_w, int screen_h,
    int bx, int by, int bw, int bh, int passes,
    uint32_t tint_color, int r_corner) {

  // 1. Guards
  if (!g_gpu_blur_enabled || !gfx_device_has_3d())
    return 0;

  // Hardware texture capability guard:
  // VMSVGA 3D StretchBlt requires hardware texture sampling on SVGA3D_A8R8G8B8 surfaces.
  // In VirtualBox, 3D texture caps are limited and StretchBlt is unsupported, returning
  // unscaled/unblurred surfaces. Fall back to CPU blur immediately (mirrors desktop.c:1044).
  if (!svga3d_dev.has_3d ||
      !(svga3d_dev.format_support[SVGA3D_A8R8G8B8] & SVGA3DFORMAT_OP_TEXTURE)) {
    return 0;
  }

  if (bx < 0 || by < 0 || bx + bw > screen_w || by + bh > screen_h)
    return 0;
  if (bw < 4 || bh < 4)
    return 0;
  if (passes > MAX_KAWASE_PASSES)
    passes = MAX_KAWASE_PASSES;
  if (passes < 1)
    passes = 1;

  int levels = passes + 1;

  // 2. Ensure surface pool and download scratch
  if (!gpu_blur_ensure_pool(bw, bh, levels))
    return 0;

  uint64_t t_gpu_start = rdtsc();

  // 3. Upload source region to level 0 surface (stride is screen_w * 4 bytes)
  gfx_device_upload_surface_3d(gpu_blur_sids[0],
                               (void *)&target_buffer[by * screen_w + bx],
                               screen_w * 4);

  // Measure-first benchmarking against CPU path
  uint64_t t_cpu = 0;
  int is_measuring = (gpu_blur_m_samples < 5);
  if (is_measuring) {
    uint64_t c0 = rdtsc();
    compositor_picom_liquid_glass_cpu(target_buffer, screen_w, screen_h,
                                      bx, by, bw, bh, passes,
                                      tint_color, r_corner);
    uint64_t c1 = rdtsc();
    t_cpu = c1 - c0;
  }

  uint64_t t_blit_start = rdtsc();

  // 4. Downsample passes (linear filtering 2:1)
  for (int i = 1; i < levels; i++) {
    int res = gfx_device_stretch_blit_3d(
        gpu_blur_sids[i - 1], gpu_blur_sids[i],
        0, 0, gpu_blur_dim_w[i - 1], gpu_blur_dim_h[i - 1],
        0, 0, gpu_blur_dim_w[i], gpu_blur_dim_h[i], 1);
    if (res != 0)
      return 0;
  }

  // 5. Upsample passes (linear filtering 1:2) back to level 0
  for (int i = levels - 1; i >= 1; i--) {
    int res = gfx_device_stretch_blit_3d(
        gpu_blur_sids[i], gpu_blur_sids[i - 1],
        0, 0, gpu_blur_dim_w[i], gpu_blur_dim_h[i],
        0, 0, gpu_blur_dim_w[i - 1], gpu_blur_dim_h[i - 1], 1);
    if (res != 0)
      return 0;
  }

  // 6. Download full-res blurred result from sid[0] to cpu scratch
  gfx_device_download_surface_3d(gpu_blur_sids[0], gpu_blur_result,
                                 bw * 4, bw, bh);

  // 7. Black-output sanity check
  int got_pixels = 0;
  int total_px = bw * bh;
  int step = total_px / 32;
  if (step < 1) step = 1;
  for (int i = 0; i < total_px; i += step) {
    if ((gpu_blur_result[i] & 0x00FFFFFF) != 0) {
      got_pixels = 1;
      break;
    }
  }
  if (!got_pixels) {
    // Surface readback returned near-black, fall back to CPU for this call
    return 0;
  }

  // 8. Compute env_shift via strided average brightness of blurred result
  int env_shift = 0;
  if (r_corner > 0 || tint_color != 0) {
    long long total_brightness = 0;
    int b_samples = 0;
    int b_step = (total_px > 1024) ? (total_px / 256) : 1;
    if (b_step < 1) b_step = 1;
    for (int i = 0; i < total_px; i += b_step) {
      uint32_t c = gpu_blur_result[i];
      uint32_t r = (c >> 16) & 0xFF;
      uint32_t g = (c >> 8) & 0xFF;
      uint32_t b = c & 0xFF;
      total_brightness += (r + g + b) / 3;
      b_samples++;
    }
    int avg_brightness = b_samples > 0 ? (int)(total_brightness / b_samples) : 128;
    env_shift = (128 - avg_brightness) / 10;
  }

  // 9. Finish: apply glass finish loop directly with full-res GPU samples.
  // During benchmark sampling, keep CPU-rendered result in target_buffer so user
  // never experiences an unblurred or corrupted frame while timing is evaluated.
  if (!is_measuring) {
    picom_apply_glass(target_buffer, screen_w, screen_h, bx, by, bw, bh,
                      gpu_blur_result, bw, bh, tint_color, r_corner, env_shift);
  }

  uint64_t t_gpu_end = rdtsc();
  uint64_t t_gpu = (t_blit_start - t_gpu_start) + (t_gpu_end - t_blit_start);

  // 10. Measure-first gate
  if (is_measuring) {
    gpu_blur_gpu_sum += t_gpu;
    gpu_blur_cpu_sum += t_cpu;
    gpu_blur_m_samples++;

    uint64_t tsc_ms = get_tsc_freq_ms();
    uint64_t freq_us = tsc_ms ? (tsc_ms / 1000) : 2000;
    if (freq_us == 0) freq_us = 2000;

    uint32_t gpu_us = (uint32_t)(t_gpu / freq_us);
    uint32_t cpu_us = (uint32_t)(t_cpu / freq_us);

    char log_buf[128];
    snprintf(log_buf, sizeof(log_buf),
             "BLUR: GPU %u us vs CPU %u us (%dx%d, passes %d)\n",
             gpu_us, cpu_us, bw, bh, passes);
    print_serial(log_buf);

    if (gpu_blur_m_samples >= 5) {
      if (gpu_blur_gpu_sum >= 2 * gpu_blur_cpu_sum) {
        g_gpu_blur_enabled = 0;
        print_serial("BLUR: GPU blur is >= 2x slower than CPU, permanently disabled.\n");
      } else {
        print_serial("BLUR: GPU blur benchmark passed, GPU blur enabled.\n");
      }
    }
  }

  return 1;
}

void compositor_picom_liquid_glass(uint32_t *target_buffer, int screen_w,
                                   int screen_h, int bx, int by, int bw, int bh,
                                   int passes, uint32_t tint_color,
                                   int r_corner) {
  if (bw <= 0 || bh <= 0)
    return;
  if (passes > MAX_KAWASE_PASSES)
    passes = MAX_KAWASE_PASSES;
  if (passes < 1)
    passes = 1;

  if (compositor_picom_liquid_glass_gpu(target_buffer, screen_w, screen_h,
                                        bx, by, bw, bh, passes,
                                        tint_color, r_corner)) {
    return;
  }

  compositor_picom_liquid_glass_cpu(target_buffer, screen_w, screen_h,
                                    bx, by, bw, bh, passes,
                                    tint_color, r_corner);
}

void compositor_update_blurred_bg(void) {
  desktop_blur_dirty = 1;
}

int compositor_drag_begin(window_t* win) {
  extern graphics_device_t *current_gfx_device;
  if (!current_gfx_device || !gfx_device_has_hw_2d() || !gfx_device_has_hw_cursor()) return 0;
  
  if (win->opacity != 255 || win->blur_enabled || (win->flags & WINDOW_FLAG_TRANSPARENT)) return 0;
  if (win->is_maximized || win->is_animating || win->scale != 1.0f) return 0;
  
  extern int screen_pitch;
  if (screen_pitch != screen_width * 4) return 0;
  if (magnifier_enabled || mission_control_active || overlay_active || current_should_blur) return 0;

  extern int bga_triple_buffering_enabled;
  int num_pages = bga_triple_buffering_enabled ? 3 : 1;
  uint32_t scanout_size = num_pages * screen_pitch * screen_height;
  
  int drag_sw = 0, drag_sh = 0;
  uint32_t *drag_surf = winmgr_acquire_committed_surface(win, &drag_sw, &drag_sh);
  if (!drag_surf || drag_sw <= 0 || drag_sh <= 0) return 0;

  uint32_t a_size = screen_pitch * screen_height;
  uint32_t b_size = drag_sh * screen_pitch;
  uint32_t scratch_size = screen_pitch * screen_height;
  
  uint32_t offscreen_base = scanout_size;
  if (offscreen_base + a_size + b_size + scratch_size > current_gfx_device->vram_size) {
    winmgr_release_committed_surface(win);
    return 0;
  }
  
  g_gpu_drag_snap_a = offscreen_base;
  g_gpu_drag_snap_b = offscreen_base + a_size;
  g_gpu_drag_scratch = offscreen_base + a_size + b_size;
  
  g_gpu_drag_window = win;
  
  // Render full desktop skipping the window
  rect_t screen_r = {0, 0, screen_width, screen_height};
  compositor_render_rect(screen_r);
  
  // Upload Snapshot A & B using WC streaming stores
  uint8_t *vram = (uint8_t*)current_gfx_device->lfb_base;
  mmio_memcpy_wc_nofence(vram + g_gpu_drag_snap_a, backbuffer, a_size);

  // Upload Snapshot B row by row with screen_pitch stride for SVGA_CMD_RECT_COPY
  for (int y = 0; y < drag_sh; y++) {
      mmio_memcpy_wc_nofence(vram + g_gpu_drag_snap_b + y * screen_pitch,
                             drag_surf + y * drag_sw,
                             (size_t)drag_sw * 4U);
  }
  mmio_wc_fence();
  winmgr_release_committed_surface(win);
  
  return 1;
}

int compositor_drag_move(window_t* win, int old_x, int old_y, int new_x, int new_y) {
  extern graphics_device_t *current_gfx_device;
  if (!current_gfx_device || !gfx_device_has_hw_2d() || !gfx_device_has_hw_cursor()) return 0;
  
  if (win->opacity != 255 || win->blur_enabled || (win->flags & WINDOW_FLAG_TRANSPARENT)) return 0;
  if (win->is_maximized || win->is_animating || win->scale != 1.0f) return 0;
  if (magnifier_enabled || mission_control_active || overlay_active || current_should_blur) return 0;
  if (g_gpu_drag_window != win) return 0;

  extern int screen_pitch;
  
  // If the dragged window itself has live updates (e.g. sysmon widget, video, terminal),
  // render & commit staged frame cleanly before uploading Snapshot B
  if (win->needs_redraw) {
      winmgr_render_window(win);
      int b_sw = 0, b_sh = 0;
      uint32_t *b_surf = winmgr_acquire_committed_surface(win, &b_sw, &b_sh);
      if (b_surf && b_sw > 0 && b_sh > 0) {
          uint8_t *vram_b = (uint8_t*)current_gfx_device->lfb_base;
          for (int y = 0; y < b_sh; y++) {
              mmio_memcpy_wc_nofence(vram_b + g_gpu_drag_snap_b + y * screen_pitch,
                                     b_surf + y * b_sw,
                                     (size_t)b_sw * 4U);
          }
          mmio_wc_fence();
          winmgr_release_committed_surface(win);
      }
  }
  
  int a_y_offset = g_gpu_drag_snap_a / screen_pitch;
  int b_y_offset = g_gpu_drag_snap_b / screen_pitch;
  int scratch_y_offset = g_gpu_drag_scratch / screen_pitch;

  int w = win->width;
  int h = win->height;

  // Union of old and new bounding rects
  int min_x = (old_x < new_x) ? old_x : new_x;
  int min_y = (old_y < new_y) ? old_y : new_y;
  int max_x = (old_x + w > new_x + w) ? old_x + w : new_x + w;
  int max_y = (old_y + h > new_y + h) ? old_y + h : new_y + h;
  
  if (min_x < 0) min_x = 0;
  if (min_y < 0) min_y = 0;
  if (max_x > screen_width) max_x = screen_width;
  if (max_y > screen_height) max_y = screen_height;
  
  int union_w = max_x - min_x;
  int union_h = max_y - min_y;

  if (union_w <= 0 || union_h <= 0) return 1;

  // 1. Offscreen composition: copy desktop background of union area from Snapshot A to scratch at (0, 0)
  gfx_device_copy_rect(min_x, min_y + a_y_offset, 0, scratch_y_offset, union_w, union_h);

  // 2. Offscreen composition: place window from Snapshot B onto scratch at (nx - min_x, ny - min_y)
  int nx = new_x, ny = new_y, nw = w, nh = h;
  int sx = 0, sy = 0;
  
  if (nx < 0) { nw += nx; sx -= nx; nx = 0; }
  if (ny < 0) { nh += ny; sy -= ny; ny = 0; }
  if (nx + nw > screen_width) nw = screen_width - nx;
  if (ny + nh > screen_height) nh = screen_height - ny;

  if (nw > 0 && nh > 0) {
      gfx_device_copy_rect(sx, sy + b_y_offset, nx - min_x, (ny - min_y) + scratch_y_offset, nw, nh);
  }

  // 3. Single visible blit: blit fully composed union from scratch to screen at (min_x, min_y)
  gfx_device_copy_rect(0, scratch_y_offset, min_x, min_y, union_w, union_h);

  // 4. Update display and flip atomically
  gfx_device_update_rect(min_x, min_y, union_w, union_h);
  gfx_device_flip();

  return 1;
}

void compositor_drag_end(window_t* win) {
    if (g_gpu_drag_window == win) {
        g_gpu_drag_window = 0;
        // Trigger a full normal CPU recompose of the final window area
        compositor_invalidate_rect(win->x, win->y, win->width, win->height);
    }
}

