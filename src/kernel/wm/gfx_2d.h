#ifndef GFX_2D_H
#define GFX_2D_H

#include <stddef.h>
#include <stdint.h>


// 2D Hardware Abstraction Layer (HAL)
// This API provides a central point for accelerated 2D graphics.
// Currently backed by SIMD CPU operations, ready for future hardware GPU
// offloading.

// Pitch values are in pixels (uint32_t counts).

typedef struct {
  int x;
  int y;
} gfx_point_t;

// Core Rectangle & Blit Operations
void gfx_fill_rect(uint32_t *dest, uint32_t color, int width, int height,
                   int dest_pitch);

void gfx_blit_rect(uint32_t *dest, const uint32_t *src, int width, int height,
                   int dest_pitch, int src_pitch);

void gfx_blend_rect(uint32_t *dest, const uint32_t *src, uint8_t global_alpha,
                    int width, int height, int dest_pitch, int src_pitch);

// Exact single-pixel Porter-Duff blend (uint32_t-safe, no unsigned wrap)
uint32_t gfx_blend_pixel_exact(uint32_t dst, uint32_t src, uint8_t alpha);

// Gradient Fills
void gfx_fill_gradient_h(uint32_t *dest, int clip_w, int clip_h, int pitch,
                         int x, int y, int w, int h, uint32_t col_left,
                         uint32_t col_right);

void gfx_fill_gradient_v(uint32_t *dest, int clip_w, int clip_h, int pitch,
                         int x, int y, int w, int h, uint32_t col_top,
                         uint32_t col_bot);

void gfx_fill_gradient_radial(uint32_t *dest, int clip_w, int clip_h, int pitch,
                            int cx, int cy, int radius, uint32_t col_center,
                            uint32_t col_edge);

void gfx_fill_gradient_angle(uint32_t *dest, int clip_w, int clip_h, int pitch,
                           int cx, int cy, int radius, uint32_t col_start,
                           uint32_t col_end);

// Lines (Wu Anti-Aliased and Bresenham)
void gfx_draw_line_aa(uint32_t *dest, int clip_w, int clip_h, int pitch,
                      int x1, int y1, int x2, int y2, uint32_t color);

void gfx_draw_line(uint32_t *dest, int clip_w, int clip_h, int pitch,
                   int x1, int y1, int x2, int y2, uint32_t color);

// Circles & Arcs (Analytical Anti-Aliasing)
void gfx_fill_circle_aa(uint32_t *dest, int clip_w, int clip_h, int pitch,
                        int cx, int cy, int radius, uint32_t color);

void gfx_draw_circle_aa(uint32_t *dest, int clip_w, int clip_h, int pitch,
                        int cx, int cy, int radius, uint32_t color);

// Ellipses (Analytical Anti-Aliasing)
void gfx_fill_ellipse_aa(uint32_t *dest, int clip_w, int clip_h, int pitch,
                         int cx, int cy, int rx, int ry, uint32_t color);

void gfx_draw_ellipse_aa(uint32_t *dest, int clip_w, int clip_h, int pitch,
                         int cx, int cy, int rx, int ry, uint32_t color);

// Rounded Rectangles (Analytical Anti-Aliasing)
void gfx_fill_rounded_rect(uint32_t *dest, int clip_w, int clip_h, int pitch,
                           int x, int y, int w, int h, int radius,
                           uint32_t color);

void gfx_draw_rounded_rect(uint32_t *dest, int clip_w, int clip_h, int pitch,
                           int x, int y, int w, int h, int radius,
                           uint32_t color);

// Polygon & Path Rasterizer (Scanline Sweep + Edge Tables)
void gfx_fill_polygon(uint32_t *dest, int clip_w, int clip_h, int pitch,
                      const gfx_point_t *points, int count, uint32_t color);

void gfx_draw_polygon(uint32_t *dest, int clip_w, int clip_h, int pitch,
                      const gfx_point_t *points, int count, uint32_t color);

void gfx_fill_triangle(uint32_t *dest, int clip_w, int clip_h, int pitch,
                       int x1, int y1, int x2, int y2, int x3, int y3,
                       uint32_t color);

#endif
