#ifndef COMPOSITOR_H
#define COMPOSITOR_H

#include "window.h"
#include <stdint.h>
#include <stddef.h>

// Typedef rect_t moved to window.h

// Helper: Intersect two rects
int rect_intersect(rect_t a, rect_t b, rect_t *out);

// Linux DRM-inspired half-open damage rectangle [x1, x2) x [y1, y2)
typedef struct {
  int x1, y1, x2, y2;
} damage_rect_t;

damage_rect_t compositor_damage_empty(void);
int compositor_damage_is_valid(damage_rect_t d);
void compositor_damage_merge_rect(damage_rect_t *dst, rect_t add);
rect_t compositor_damage_to_rect(damage_rect_t d);
rect_t compositor_damage_from_fp16(int32_t x1_fp, int32_t y1_fp,
                                   int32_t x2_fp, int32_t y2_fp);
void compositor_invalidate_union_rect(rect_t a, rect_t b, int pad);

// Linux DRM-inspired clip-preserving 16.16 fixed-point scaled geometry
typedef struct {
  int32_t src_x, src_y, src_w, src_h; // 16.16 fixed-point clipped source region
  int dst_x, dst_y, dst_w, dst_h;     // Clipped integer screen destination
  int32_t step_x, step_y;             // Validated 16.16 source step per screen pixel
  int visible;
} comp_scaled_span_t;

int compositor_prepare_scaled_span(int surf_w, int surf_h,
                                   int dst_x, int dst_y, int dst_w, int dst_h,
                                   rect_t clip, int bounds_w, int bounds_h,
                                   comp_scaled_span_t *out);
uint32_t compositor_blend_color(uint32_t src, uint32_t dst,
                                uint8_t global_alpha, uint8_t blend_mode);
uint32_t compositor_bilinear_argb(uint32_t c00, uint32_t c10,
                                  uint32_t c01, uint32_t c11,
                                  int u_frac, int v_frac);

// Initialize Compositor
void compositor_init();

// Mark a region of the screen as dirty (needs redraw)
void compositor_invalidate_rect(int x, int y, int w, int h);

// Mark a window's current area as dirty
void compositor_invalidate_window(window_t *win);

// Main Render Loop (call instead of winmgr_render_all)
void compositor_render();

// Fast Blur
void compositor_blur_rect(uint32_t *buffer, int x, int y, int w, int h, int radius);
void compositor_update_blurred_bg(void);
void compositor_ensure_blurred_desktop(void);
void compositor_update_blurred_region(rect_t rect, int radius);
void compositor_invalidate_blur_cache(void);
void compositor_invalidate_wallpaper_cache(void);
void compositor_prebake_wallpaper(void);

// Debug: Enable/Disable visual dirty rects
void compositor_set_debug(int enabled);

// Check if dirty
int compositor_is_dirty();

// Set global overlay rect (e.g. for snap preview)
// x,y,w,h: rect definition
// enabled: 1 to show, 0 to hide
// Clear both VRAM pages and sync with backbuffer
void compositor_clear_vram();
void mmio_wc_fence(void);
void mmio_memcpy_wc(volatile void *dest, const void *src, size_t bytes);
void mmio_memset_wc(volatile void *dest, uint32_t pixel, size_t pixel_count);

void compositor_set_overlay(int x, int y, int w, int h, int enabled);

// Global toggle for expensive software animations
extern int disable_animations;

extern int magnifier_enabled;
extern float magnifier_scale;

extern int in_cube_mode;
extern float cube_angle;
void compositor_handle_cube_drag(int mx, int my, int dx, int dy, int btns);
void compositor_create_cube_buffers(void);
void compositor_free_cube_buffers(void);

// Full VRAM Drag-Blits Fast Path
int compositor_drag_begin(window_t* win);
int compositor_drag_move(window_t* win, int old_x, int old_y, int new_x, int new_y);
void compositor_drag_end(window_t* win);

#endif
