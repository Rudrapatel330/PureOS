#include "gfx_2d.h"
#include "../simd.h"
#include "../string.h"
#include "../hal/gfx_device.h"

// --- Fast Math & Blending Helpers ---

static inline int gfx_fast_sqrt(int n) {
  if (n <= 0) return 0;
  int x = n;
  int y = (x + 1) / 2;
  while (y < x) {
    x = y;
    y = (x + n / x) / 2;
  }
  return x;
}

uint32_t gfx_blend_pixel_exact(uint32_t dst, uint32_t src, uint8_t alpha) {
  if (alpha == 0) return dst;
  if (alpha == 255) return (src | 0xFF000000U);

  uint32_t a = (uint32_t)alpha;
  uint32_t inv_a = 255U - a;

  uint32_t sr = (src >> 16) & 0xFFU;
  uint32_t sg = (src >> 8) & 0xFFU;
  uint32_t sb = src & 0xFFU;

  uint32_t dr = (dst >> 16) & 0xFFU;
  uint32_t dg = (dst >> 8) & 0xFFU;
  uint32_t db = dst & 0xFFU;

  uint32_t sum_r = sr * a + dr * inv_a;
  uint32_t sum_g = sg * a + dg * inv_a;
  uint32_t sum_b = sb * a + db * inv_a;

  uint32_t r = (sum_r + (sum_r >> 8) + 1U) >> 8;
  uint32_t g = (sum_g + (sum_g >> 8) + 1U) >> 8;
  uint32_t b = (sum_b + (sum_b >> 8) + 1U) >> 8;

  return 0xFF000000U | (r << 16) | (g << 8) | b;
}

static inline uint32_t gfx_blend_pixel(uint32_t dst, uint32_t src, uint8_t alpha) {
  return gfx_blend_pixel_exact(dst, src, alpha);
}

static inline void gfx_put_pixel_safe(uint32_t *dest, int clip_w, int clip_h, int pitch,
                                      int x, int y, uint32_t color, uint8_t alpha) {
  if (x >= 0 && x < clip_w && y >= 0 && y < clip_h) {
    uint32_t *p = dest + y * pitch + x;
    *p = gfx_blend_pixel(*p, color, alpha);
  }
}

// --- Core Rectangle & Blit Operations ---

void gfx_fill_rect(uint32_t *dest, uint32_t color, int width, int height,
                   int dest_pitch) {
  if (width <= 0 || height <= 0 || !dest)
    return;
    
  uint32_t *fb = current_gfx_device ? current_gfx_device->lfb_base : gfx_device_get_render_buffer();
  uint32_t vram_bytes = (current_gfx_device && current_gfx_device->vram_size > 0) ? current_gfx_device->vram_size : (current_gfx_device ? current_gfx_device->pitch * current_gfx_device->height * 4 : 0);
  if (current_gfx_device && current_gfx_device->fill_rect && dest >= fb && dest < (uint32_t*)((uint8_t*)fb + vram_bytes)) {
      int offset = dest - fb;
      int y = offset / current_gfx_device->pitch;
      int x = offset % current_gfx_device->pitch;
      gfx_device_fill_rect(x, y, width, height, color);
      gfx_device_update_rect(x, y, width, height);
      return;
  }
  
  for (int row = 0; row < height; row++) {
    simd_fill_32(dest + row * dest_pitch, color, width);
  }
}

void gfx_blit_rect(uint32_t *dest, const uint32_t *src, int width, int height,
                   int dest_pitch, int src_pitch) {
  if (width <= 0 || height <= 0 || !dest || !src)
    return;
  if (width > src_pitch) width = src_pitch;
  
  uint32_t *fb = current_gfx_device ? current_gfx_device->lfb_base : gfx_device_get_render_buffer();
  uint32_t vram_bytes = (current_gfx_device && current_gfx_device->vram_size > 0) ? current_gfx_device->vram_size : (current_gfx_device ? current_gfx_device->pitch * current_gfx_device->height * 4 : 0);
  if (current_gfx_device && current_gfx_device->copy_rect) {
      if (dest >= fb && dest < (uint32_t*)((uint8_t*)fb + vram_bytes) &&
          src >= fb && src < (uint32_t*)((uint8_t*)fb + vram_bytes)) {
          
          int dest_offset = dest - fb;
          int dest_y = dest_offset / current_gfx_device->pitch;
          int dest_x = dest_offset % current_gfx_device->pitch;
          
          int src_offset = src - fb;
          int src_y = src_offset / current_gfx_device->pitch;
          int src_x = src_offset % current_gfx_device->pitch;
          
          gfx_device_copy_rect(src_x, src_y, dest_x, dest_y, width, height);
          gfx_device_update_rect(dest_x, dest_y, width, height);
          return;
      }
  }
  
  for (int row = 0; row < height; row++) {
    simd_memcpy_32(dest + row * dest_pitch, src + row * src_pitch, width);
  }
}

void gfx_blend_rect(uint32_t *dest, const uint32_t *src, uint8_t global_alpha,
                    int width, int height, int dest_pitch, int src_pitch) {
  if (width <= 0 || height <= 0 || !dest || !src)
    return;
  if (width > src_pitch) width = src_pitch;
  
  if (global_alpha == 255) {
    for (int row = 0; row < height; row++) {
      simd_blend_32(dest + row * dest_pitch, src + row * src_pitch, 255, width);
    }
    return;
  }

  for (int row = 0; row < height; row++) {
    simd_blend_32(dest + row * dest_pitch, src + row * src_pitch, global_alpha,
                  width);
  }
}

// --- 4x4 Bayer Dithering & Gradient Helpers ---

static const int8_t g_bayer_4x4[4][4] = {
    {-8,  0, -6,  2},
    { 4, -4,  6, -2},
    {-7,  1, -5,  3},
    { 5, -3,  7, -1}
};

static inline int gfx_fast_atan2(int y, int x) {
  if (x == 0 && y == 0) return 0;
  int abs_y = y < 0 ? -y : y;
  int angle;
  if (x >= 0) {
    int r = (x - abs_y) * 256 / (x + abs_y + 1);
    angle = 32 - r * 32 / 256;
  } else {
    int r = (x + abs_y) * 256 / (abs_y - x + 1);
    angle = 96 - r * 32 / 256;
  }
  if (y < 0) return 256 - angle;
  return angle; // 0..255
}

static inline uint8_t gfx_dither_channel(int val_fp, int dither_val) {
  int v = (val_fp + (dither_val << 12)) >> 16;
  if (v < 0) return 0;
  if (v > 255) return 255;
  return (uint8_t)v;
}

// --- Gradient Fills ---

void gfx_fill_gradient_h(uint32_t *dest, int clip_w, int clip_h, int pitch,
                         int x, int y, int w, int h, uint32_t col_left,
                         uint32_t col_right) {
  if (!dest || w <= 0 || h <= 0 || clip_w <= 0 || clip_h <= 0)
    return;

  int orig_w = w;
  int x0 = x, y0 = y;
  int x1 = x + w, y1 = y + h;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > clip_w) x1 = clip_w;
  if (y1 > clip_h) y1 = clip_h;
  if (x0 >= x1 || y0 >= y1)
    return;

  int sr = (col_left >> 16) & 0xFF, sg = (col_left >> 8) & 0xFF, sb = col_left & 0xFF, sa = (col_left >> 24) & 0xFF;
  int er = (col_right >> 16) & 0xFF, eg = (col_right >> 8) & 0xFF, eb = col_right & 0xFF, ea = (col_right >> 24) & 0xFF;

  for (int cx = x0; cx < x1; cx++) {
    int rel_x = cx - x;
    int t_fp = ((int64_t)rel_x << 16) / orig_w;
    int r_fp = (sr << 16) + (er - sr) * t_fp;
    int g_fp = (sg << 16) + (eg - sg) * t_fp;
    int b_fp = (sb << 16) + (eb - sb) * t_fp;
    int a_fp = (sa << 16) + (ea - sa) * t_fp;

    for (int cy = y0; cy < y1; cy++) {
      int dither = g_bayer_4x4[cy & 3][cx & 3];
      uint8_t r = gfx_dither_channel(r_fp, dither);
      uint8_t g = gfx_dither_channel(g_fp, dither);
      uint8_t b = gfx_dither_channel(b_fp, dither);
      uint8_t a = gfx_dither_channel(a_fp, dither);
      dest[cy * pitch + cx] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
}

void gfx_fill_gradient_v(uint32_t *dest, int clip_w, int clip_h, int pitch,
                         int x, int y, int w, int h, uint32_t col_top,
                         uint32_t col_bot) {
  if (!dest || w <= 0 || h <= 0 || clip_w <= 0 || clip_h <= 0)
    return;

  int orig_h = h;
  int x0 = x, y0 = y;
  int x1 = x + w, y1 = y + h;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > clip_w) x1 = clip_w;
  if (y1 > clip_h) y1 = clip_h;
  if (x0 >= x1 || y0 >= y1)
    return;

  int sr = (col_top >> 16) & 0xFF, sg = (col_top >> 8) & 0xFF, sb = col_top & 0xFF, sa = (col_top >> 24) & 0xFF;
  int er = (col_bot >> 16) & 0xFF, eg = (col_bot >> 8) & 0xFF, eb = col_bot & 0xFF, ea = (col_bot >> 24) & 0xFF;

  for (int cy = y0; cy < y1; cy++) {
    int rel_y = cy - y;
    int t_fp = ((int64_t)rel_y << 16) / orig_h;
    int r_fp = (sr << 16) + (er - sr) * t_fp;
    int g_fp = (sg << 16) + (eg - sg) * t_fp;
    int b_fp = (sb << 16) + (eb - sb) * t_fp;
    int a_fp = (sa << 16) + (ea - sa) * t_fp;

    for (int cx = x0; cx < x1; cx++) {
      int dither = g_bayer_4x4[cy & 3][cx & 3];
      uint8_t r = gfx_dither_channel(r_fp, dither);
      uint8_t g = gfx_dither_channel(g_fp, dither);
      uint8_t b = gfx_dither_channel(b_fp, dither);
      uint8_t a = gfx_dither_channel(a_fp, dither);
      dest[cy * pitch + cx] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
}

void gfx_fill_gradient_radial(uint32_t *dest, int clip_w, int clip_h, int pitch,
                            int cx, int cy, int radius, uint32_t col_center,
                            uint32_t col_edge) {
  if (!dest || radius <= 0 || clip_w <= 0 || clip_h <= 0)
    return;

  int x0 = cx - radius;
  int y0 = cy - radius;
  int x1 = cx + radius + 1;
  int y1 = cy + radius + 1;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > clip_w) x1 = clip_w;
  if (y1 > clip_h) y1 = clip_h;
  if (x0 >= x1 || y0 >= y1)
    return;

  int sr = (col_center >> 16) & 0xFF, sg = (col_center >> 8) & 0xFF, sb = col_center & 0xFF, sa = (col_center >> 24) & 0xFF;
  int er = (col_edge >> 16) & 0xFF, eg = (col_edge >> 8) & 0xFF, eb = col_edge & 0xFF, ea = (col_edge >> 24) & 0xFF;

  for (int py = y0; py < y1; py++) {
    int dy = py - cy;
    int dy2 = dy * dy;
    for (int px = x0; px < x1; px++) {
      int dx = px - cx;
      int dist = gfx_fast_sqrt(dx * dx + dy2);
      if (dist > radius)
        continue;
      int t_fp = ((int64_t)dist << 16) / radius;
      if (t_fp > 65536) t_fp = 65536;

      int r_fp = (sr << 16) + (er - sr) * t_fp;
      int g_fp = (sg << 16) + (eg - sg) * t_fp;
      int b_fp = (sb << 16) + (eb - sb) * t_fp;
      int a_fp = (sa << 16) + (ea - sa) * t_fp;

      int dither = g_bayer_4x4[py & 3][px & 3];
      uint8_t r = gfx_dither_channel(r_fp, dither);
      uint8_t g = gfx_dither_channel(g_fp, dither);
      uint8_t b = gfx_dither_channel(b_fp, dither);
      uint8_t a = gfx_dither_channel(a_fp, dither);
      dest[py * pitch + px] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
}

void gfx_fill_gradient_angle(uint32_t *dest, int clip_w, int clip_h, int pitch,
                           int cx, int cy, int radius, uint32_t col_start,
                           uint32_t col_end) {
  if (!dest || radius <= 0 || clip_w <= 0 || clip_h <= 0)
    return;

  int x0 = cx - radius;
  int y0 = cy - radius;
  int x1 = cx + radius + 1;
  int y1 = cy + radius + 1;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > clip_w) x1 = clip_w;
  if (y1 > clip_h) y1 = clip_h;
  if (x0 >= x1 || y0 >= y1)
    return;

  int sr = (col_start >> 16) & 0xFF, sg = (col_start >> 8) & 0xFF, sb = col_start & 0xFF, sa = (col_start >> 24) & 0xFF;
  int er = (col_end >> 16) & 0xFF, eg = (col_end >> 8) & 0xFF, eb = col_end & 0xFF, ea = (col_end >> 24) & 0xFF;

  for (int py = y0; py < y1; py++) {
    int dy = py - cy;
    int dy2 = dy * dy;
    for (int px = x0; px < x1; px++) {
      int dx = px - cx;
      if (dx * dx + dy2 > radius * radius)
        continue;
      int angle = gfx_fast_atan2(dy, dx); // 0..255
      int t_fp = ((int64_t)angle << 16) / 255;

      int r_fp = (sr << 16) + (er - sr) * t_fp;
      int g_fp = (sg << 16) + (eg - sg) * t_fp;
      int b_fp = (sb << 16) + (eb - sb) * t_fp;
      int a_fp = (sa << 16) + (ea - sa) * t_fp;

      int dither = g_bayer_4x4[py & 3][px & 3];
      uint8_t r = gfx_dither_channel(r_fp, dither);
      uint8_t g = gfx_dither_channel(g_fp, dither);
      uint8_t b = gfx_dither_channel(b_fp, dither);
      uint8_t a = gfx_dither_channel(a_fp, dither);
      dest[py * pitch + px] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
}

// --- Lines ---

#define FX_SHIFT 8
#define FX_ONE (1 << FX_SHIFT)
#define FX_PART(x) ((x) & (FX_ONE - 1))
#define FX_INV_PART(x) (FX_ONE - FX_PART(x))

void gfx_draw_line_aa(uint32_t *dest, int clip_w, int clip_h, int pitch,
                      int x1, int y1, int x2, int y2, uint32_t color) {
  if (!dest || clip_w <= 0 || clip_h <= 0 || pitch <= 0)
    return;

  int steep = abs(y2 - y1) > abs(x2 - x1);
  if (steep) {
    int t;
    t = x1; x1 = y1; y1 = t;
    t = x2; x2 = y2; y2 = t;
  }
  if (x1 > x2) {
    int t;
    t = x1; x1 = x2; x2 = t;
    t = y1; y1 = y2; y2 = t;
  }

  int dx = x2 - x1;
  int dy = y2 - y1;
  int gradient = (dx == 0) ? FX_ONE : (dy << FX_SHIFT) / dx;

  int intery = y1 << FX_SHIFT;
  if (steep) {
    gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, y1, x1, color, 255);
  } else {
    gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x1, y1, color, 255);
  }
  intery += gradient;

  for (int x = x1 + 1; x < x2; x++) {
    int y_int = intery >> FX_SHIFT;
    uint8_t a1 = (uint8_t)FX_INV_PART(intery);
    uint8_t a2 = (uint8_t)FX_PART(intery);
    if (steep) {
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, y_int, x, color, a1);
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, y_int + 1, x, color, a2);
    } else {
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x, y_int, color, a1);
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x, y_int + 1, color, a2);
    }
    intery += gradient;
  }

  if (steep) {
    gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, y2, x2, color, 255);
  } else {
    gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x2, y2, color, 255);
  }
}

void gfx_draw_line(uint32_t *dest, int clip_w, int clip_h, int pitch,
                   int x1, int y1, int x2, int y2, uint32_t color) {
  if (!dest || clip_w <= 0 || clip_h <= 0 || pitch <= 0)
    return;

  int dx = abs(x2 - x1);
  int dy = abs(y2 - y1);
  int sx = (x1 < x2) ? 1 : -1;
  int sy = (y1 < y2) ? 1 : -1;
  int err = dx - dy;

  while (1) {
    gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x1, y1, color, 255);
    if (x1 == x2 && y1 == y2)
      break;
    int e2 = 2 * err;
    if (e2 > -dy) {
      err -= dy;
      x1 += sx;
    }
    if (e2 < dx) {
      err += dx;
      y1 += sy;
    }
  }
}

// --- Circles & Arcs ---

void gfx_fill_circle_aa(uint32_t *dest, int clip_w, int clip_h, int pitch,
                        int cx, int cy, int radius, uint32_t color) {
  if (!dest || radius <= 0 || clip_w <= 0 || clip_h <= 0)
    return;

  int r_outer2 = (radius + 1) * (radius + 1);
  int r_inner2 = (radius > 1) ? (radius - 1) * (radius - 1) : 0;

  for (int y = cy - radius - 1; y <= cy + radius + 1; y++) {
    if (y < 0 || y >= clip_h)
      continue;
    int dy = y - cy;
    int dy2 = dy * dy;
    if (dy2 > r_outer2)
      continue;

    int dx_outer = gfx_fast_sqrt(r_outer2 - dy2);
    int dx_inner = (radius > 1 && dy2 < r_inner2) ? gfx_fast_sqrt(r_inner2 - dy2) : 0;

    // Fast solid fill for interior pixels
    int solid_x0 = cx - dx_inner;
    int solid_x1 = cx + dx_inner + 1;
    if (solid_x0 < 0) solid_x0 = 0;
    if (solid_x1 > clip_w) solid_x1 = clip_w;
    if (solid_x0 < solid_x1) {
      simd_fill_32(dest + y * pitch + solid_x0, color | 0xFF000000, solid_x1 - solid_x0);
    }

    // Anti-aliased left boundary
    for (int x = cx - dx_outer; x < cx - dx_inner; x++) {
      int dist = gfx_fast_sqrt((x - cx) * (x - cx) + dy2);
      if (dist > radius + 1) continue;
      uint8_t alpha = (dist <= radius - 1) ? 255 : (uint8_t)((radius + 1 - dist) * 128);
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x, y, color, alpha);
    }

    // Anti-aliased right boundary
    for (int x = cx + dx_inner + 1; x <= cx + dx_outer; x++) {
      int dist = gfx_fast_sqrt((x - cx) * (x - cx) + dy2);
      if (dist > radius + 1) continue;
      uint8_t alpha = (dist <= radius - 1) ? 255 : (uint8_t)((radius + 1 - dist) * 128);
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x, y, color, alpha);
    }
  }
}

void gfx_draw_circle_aa(uint32_t *dest, int clip_w, int clip_h, int pitch,
                        int cx, int cy, int radius, uint32_t color) {
  if (!dest || radius <= 0 || clip_w <= 0 || clip_h <= 0)
    return;

  int r_max = radius + 2;
  int r_min = (radius > 2) ? radius - 2 : 0;

  for (int y = cy - r_max; y <= cy + r_max; y++) {
    if (y < 0 || y >= clip_h)
      continue;
    int dy = y - cy;
    int dy2 = dy * dy;
    if (dy2 > r_max * r_max)
      continue;

    int dx_outer = gfx_fast_sqrt(r_max * r_max - dy2);
    int dx_inner = (dy2 < r_min * r_min) ? gfx_fast_sqrt(r_min * r_min - dy2) : 0;

    for (int x = cx - dx_outer; x <= cx - dx_inner; x++) {
      int dist = gfx_fast_sqrt((x - cx) * (x - cx) + dy2);
      int diff = abs(dist - radius);
      if (diff <= 1) {
        uint8_t alpha = (diff == 0) ? 255 : 128;
        gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x, y, color, alpha);
      }
    }

    if (dx_inner > 0) {
      for (int x = cx + dx_inner; x <= cx + dx_outer; x++) {
        int dist = gfx_fast_sqrt((x - cx) * (x - cx) + dy2);
        int diff = abs(dist - radius);
        if (diff <= 1) {
          uint8_t alpha = (diff == 0) ? 255 : 128;
          gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x, y, color, alpha);
        }
      }
    }
  }
}

// --- Ellipses ---

void gfx_fill_ellipse_aa(uint32_t *dest, int clip_w, int clip_h, int pitch,
                         int cx, int cy, int rx, int ry, uint32_t color) {
  if (!dest || rx <= 0 || ry <= 0 || clip_w <= 0 || clip_h <= 0)
    return;

  int64_t rx2 = (int64_t)rx * rx;
  int64_t ry2 = (int64_t)ry * ry;

  for (int y = cy - ry - 1; y <= cy + ry + 1; y++) {
    if (y < 0 || y >= clip_h)
      continue;
    int64_t dy = y - cy;
    int64_t dy2 = dy * dy;
    if (dy2 > (int64_t)(ry + 1) * (ry + 1))
      continue;

    int dx_outer = (int)gfx_fast_sqrt((int)(rx2 * ((ry + 1) * (ry + 1) - dy2) / ry2));
    int dx_inner = (ry > 1 && dy2 < (int64_t)(ry - 1) * (ry - 1)) ?
                   (int)gfx_fast_sqrt((int)(rx2 * ((ry - 1) * (ry - 1) - dy2) / ry2)) : 0;

    int x0 = cx - dx_inner;
    int x1 = cx + dx_inner + 1;
    if (x0 < 0) x0 = 0;
    if (x1 > clip_w) x1 = clip_w;
    if (x0 < x1) {
      simd_fill_32(dest + y * pitch + x0, color | 0xFF000000, x1 - x0);
    }

    for (int x = cx - dx_outer; x < cx - dx_inner; x++) {
      int64_t dx = x - cx;
      int64_t q = (dx * dx * 1000) / rx2 + (dy2 * 1000) / ry2;
      if (q > 1200) continue;
      uint8_t alpha = (q <= 800) ? 255 : (uint8_t)((1200 - q) * 255 / 400);
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x, y, color, alpha);
    }

    for (int x = cx + dx_inner + 1; x <= cx + dx_outer; x++) {
      int64_t dx = x - cx;
      int64_t q = (dx * dx * 1000) / rx2 + (dy2 * 1000) / ry2;
      if (q > 1200) continue;
      uint8_t alpha = (q <= 800) ? 255 : (uint8_t)((1200 - q) * 255 / 400);
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x, y, color, alpha);
    }
  }
}

void gfx_draw_ellipse_aa(uint32_t *dest, int clip_w, int clip_h, int pitch,
                         int cx, int cy, int rx, int ry, uint32_t color) {
  if (!dest || rx <= 0 || ry <= 0 || clip_w <= 0 || clip_h <= 0)
    return;

  int64_t rx2 = (int64_t)rx * rx;
  int64_t ry2 = (int64_t)ry * ry;

  for (int y = cy - ry - 2; y <= cy + ry + 2; y++) {
    if (y < 0 || y >= clip_h)
      continue;
    int64_t dy = y - cy;
    int64_t dy2 = dy * dy;
    if (dy2 > (int64_t)(ry + 2) * (ry + 2))
      continue;

    int dx_outer = (int)gfx_fast_sqrt((int)(rx2 * ((ry + 2) * (ry + 2) - dy2) / ry2));

    for (int x = cx - dx_outer; x <= cx + dx_outer; x++) {
      int64_t dx = x - cx;
      int64_t q = (dx * dx * 1000) / rx2 + (dy2 * 1000) / ry2;
      int diff = abs((int)q - 1000);
      if (diff <= 150) {
        uint8_t alpha = (uint8_t)((150 - diff) * 255 / 150);
        gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x, y, color, alpha);
      }
    }
  }
}

// --- Rounded Rectangles ---

void gfx_fill_rounded_rect(uint32_t *dest, int clip_w, int clip_h, int pitch,
                           int x, int y, int w, int h, int radius,
                           uint32_t color) {
  if (!dest || w <= 0 || h <= 0 || clip_w <= 0 || clip_h <= 0)
    return;

  if (radius <= 0) {
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > clip_w ? clip_w : x + w;
    int y1 = y + h > clip_h ? clip_h : y + h;
    if (x0 < x1 && y0 < y1) {
      for (int r = y0; r < y1; r++) {
        simd_fill_32(dest + r * pitch + x0, color | 0xFF000000, x1 - x0);
      }
    }
    return;
  }

  if (radius * 2 > w) radius = w / 2;
  if (radius * 2 > h) radius = h / 2;

  // 1. Central Body: [x, y + radius] to [x + w, y + h - radius]
  int mid_y0 = y + radius;
  int mid_y1 = y + h - radius;
  int bx0 = x < 0 ? 0 : x;
  int bx1 = (x + w > clip_w) ? clip_w : (x + w);
  if (bx0 < bx1) {
    for (int cy = mid_y0; cy < mid_y1; cy++) {
      if (cy >= 0 && cy < clip_h) {
        simd_fill_32(dest + cy * pitch + bx0, color | 0xFF000000, bx1 - bx0);
      }
    }
  }

  // 2. Top and Bottom central spans
  int top_x0 = x + radius < 0 ? 0 : x + radius;
  int top_x1 = (x + w - radius > clip_w) ? clip_w : (x + w - radius);
  if (top_x0 < top_x1) {
    for (int cy = y; cy < y + radius; cy++) {
      if (cy >= 0 && cy < clip_h) {
        simd_fill_32(dest + cy * pitch + top_x0, color | 0xFF000000, top_x1 - top_x0);
      }
    }
    for (int cy = y + h - radius; cy < y + h; cy++) {
      if (cy >= 0 && cy < clip_h) {
        simd_fill_32(dest + cy * pitch + top_x0, color | 0xFF000000, top_x1 - top_x0);
      }
    }
  }

  // 3. Four Corners (Analytical Anti-Aliasing)
  for (int dy = 0; dy < radius; dy++) {
    int dy_sq = (radius - 1 - dy) * (radius - 1 - dy);
    for (int dx = 0; dx < radius; dx++) {
      int dx_sq = (radius - 1 - dx) * (radius - 1 - dx);
      int dist = gfx_fast_sqrt(dx_sq + dy_sq);
      if (dist > radius + 1)
        continue;
      uint8_t alpha = (dist <= radius - 1) ? 255 : (uint8_t)((radius + 1 - dist) * 128);

      // Top-Left
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x + dx, y + dy, color, alpha);
      // Top-Right
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x + w - 1 - dx, y + dy, color, alpha);
      // Bottom-Left
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x + dx, y + h - 1 - dy, color, alpha);
      // Bottom-Right
      gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x + w - 1 - dx, y + h - 1 - dy, color, alpha);
    }
  }
}

void gfx_draw_rounded_rect(uint32_t *dest, int clip_w, int clip_h, int pitch,
                           int x, int y, int w, int h, int radius,
                           uint32_t color) {
  if (!dest || w <= 0 || h <= 0 || clip_w <= 0 || clip_h <= 0)
    return;

  if (radius <= 0) {
    gfx_draw_line(dest, clip_w, clip_h, pitch, x, y, x + w - 1, y, color);
    gfx_draw_line(dest, clip_w, clip_h, pitch, x, y + h - 1, x + w - 1, y + h - 1, color);
    gfx_draw_line(dest, clip_w, clip_h, pitch, x, y, x, y + h - 1, color);
    gfx_draw_line(dest, clip_w, clip_h, pitch, x + w - 1, y, x + w - 1, y + h - 1, color);
    return;
  }

  if (radius * 2 > w) radius = w / 2;
  if (radius * 2 > h) radius = h / 2;

  // Straight line segments
  gfx_draw_line(dest, clip_w, clip_h, pitch, x + radius, y, x + w - 1 - radius, y, color);
  gfx_draw_line(dest, clip_w, clip_h, pitch, x + radius, y + h - 1, x + w - 1 - radius, y + h - 1, color);
  gfx_draw_line(dest, clip_w, clip_h, pitch, x, y + radius, x, y + h - 1 - radius, color);
  gfx_draw_line(dest, clip_w, clip_h, pitch, x + w - 1, y + radius, x + w - 1, y + h - 1 - radius, color);

  // 4 Corner Arcs
  for (int dy = 0; dy < radius; dy++) {
    int dy_sq = (radius - 1 - dy) * (radius - 1 - dy);
    for (int dx = 0; dx < radius; dx++) {
      int dx_sq = (radius - 1 - dx) * (radius - 1 - dx);
      int dist = gfx_fast_sqrt(dx_sq + dy_sq);
      int diff = abs(dist - (radius - 1));
      if (diff <= 1) {
        uint8_t alpha = (diff == 0) ? 255 : 128;
        // Top-Left
        gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x + dx, y + dy, color, alpha);
        // Top-Right
        gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x + w - 1 - dx, y + dy, color, alpha);
        // Bottom-Left
        gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x + dx, y + h - 1 - dy, color, alpha);
        // Bottom-Right
        gfx_put_pixel_safe(dest, clip_w, clip_h, pitch, x + w - 1 - dx, y + h - 1 - dy, color, alpha);
      }
    }
  }
}

// --- Polygon & Path Rasterizer ---

#define MAX_POLY_EDGES 128

typedef struct {
  int y_start;
  int y_end;
  int x_start;
  int dx;
  int dy;
} poly_edge_t;

void gfx_fill_polygon(uint32_t *dest, int clip_w, int clip_h, int pitch,
                      const gfx_point_t *points, int count, uint32_t color) {
  if (!dest || !points || count < 3 || clip_w <= 0 || clip_h <= 0)
    return;

  if (count > MAX_POLY_EDGES) count = MAX_POLY_EDGES;

  int min_y = points[0].y;
  int max_y = points[0].y;
  for (int i = 1; i < count; i++) {
    if (points[i].y < min_y) min_y = points[i].y;
    if (points[i].y > max_y) max_y = points[i].y;
  }

  if (min_y >= clip_h || max_y < 0)
    return;

  int scan_start = min_y < 0 ? 0 : min_y;
  int scan_end = max_y >= clip_h ? clip_h - 1 : max_y;

  poly_edge_t edges[MAX_POLY_EDGES];
  int edge_count = 0;

  for (int i = 0; i < count; i++) {
    int j = (i + 1) % count;
    int x0 = points[i].x, y0 = points[i].y;
    int x1 = points[j].x, y1 = points[j].y;
    if (y0 == y1) continue; // Skip horizontal edges

    edges[edge_count].y_start = (y0 < y1) ? y0 : y1;
    edges[edge_count].y_end   = (y0 < y1) ? y1 : y0;
    edges[edge_count].x_start = (y0 < y1) ? x0 : x1;
    edges[edge_count].dx      = (y0 < y1) ? (x1 - x0) : (x0 - x1);
    edges[edge_count].dy      = edges[edge_count].y_end - edges[edge_count].y_start;
    edge_count++;
  }

  int x_intersects[MAX_POLY_EDGES];

  for (int scan_y = scan_start; scan_y <= scan_end; scan_y++) {
    int num_inter = 0;
    for (int e = 0; e < edge_count; e++) {
      if (scan_y >= edges[e].y_start && scan_y < edges[e].y_end) {
        int x_inter = edges[e].x_start + (int)(((int64_t)(scan_y - edges[e].y_start) * edges[e].dx) / edges[e].dy);
        x_intersects[num_inter++] = x_inter;
      }
    }

    // Insertion sort x intersections in ascending order
    for (int a = 1; a < num_inter; a++) {
      int key = x_intersects[a];
      int b = a - 1;
      while (b >= 0 && x_intersects[b] > key) {
        x_intersects[b + 1] = x_intersects[b];
        b--;
      }
      x_intersects[b + 1] = key;
    }

    // Fill spans between pairs (even-odd rule)
    for (int p = 0; p < num_inter - 1; p += 2) {
      int xa = x_intersects[p];
      int xb = x_intersects[p + 1];
      if (xa < 0) xa = 0;
      if (xb > clip_w) xb = clip_w;
      if (xa < xb) {
        simd_fill_32(dest + scan_y * pitch + xa, color | 0xFF000000, xb - xa);
      }
    }
  }
}

void gfx_draw_polygon(uint32_t *dest, int clip_w, int clip_h, int pitch,
                      const gfx_point_t *points, int count, uint32_t color) {
  if (!dest || !points || count < 2 || clip_w <= 0 || clip_h <= 0)
    return;

  for (int i = 0; i < count; i++) {
    int j = (i + 1) % count;
    gfx_draw_line_aa(dest, clip_w, clip_h, pitch, points[i].x, points[i].y,
                     points[j].x, points[j].y, color);
  }
}

void gfx_fill_triangle(uint32_t *dest, int clip_w, int clip_h, int pitch,
                       int x1, int y1, int x2, int y2, int x3, int y3,
                       uint32_t color) {
  gfx_point_t pts[3];
  pts[0].x = x1; pts[0].y = y1;
  pts[1].x = x2; pts[1].y = y2;
  pts[2].x = x3; pts[2].y = y3;
  gfx_fill_polygon(dest, clip_w, clip_h, pitch, pts, 3, color);
}
