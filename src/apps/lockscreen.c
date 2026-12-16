#include "../kernel/ui_layout.h"
/*
 * lockscreen.c - PureOS Lock Screen (32-bit ARGB optimized)
 * Password: 123456
 */
#include "../kernel/hal/gfx_device.h"
#include "../drivers/keyboard.h"
#include "../fs/fs.h"
#include "../kernel/config.h"
#include "../kernel/heap.h"
#include "../kernel/string.h"
#define STBI_NO_STDIO
#include "../kernel/image.h"
#include "../kernel/theme.h"
#include "../kernel/bootlog.h"
#include "../kernel/acpi.h"
#include <stdint.h>

/* External globals from kernel.c */
extern uint32_t *real_lfb;
extern uint32_t *backbuffer;
extern int screen_width;
extern int screen_height;
int lockscreen_active = 0;

extern os_config_t global_config;

extern const unsigned char wallpaper_bmp_data[];
extern const unsigned int wallpaper_bmp_size;
extern const unsigned char wallpaper_png_data[];
extern const unsigned int wallpaper_png_size;

/* Serial debug */
extern void print_serial(const char *s);
extern void sleep(int ticks);
extern void compositor_blur_rect(uint32_t *buffer, int x, int y, int w, int h, int radius);
extern void mmio_wc_fence(void);
extern void mmio_memcpy_wc(volatile void *dest, const void *src, size_t bytes);

// MMIO-optimized row copy without trailing sfence so callers can batch dirty
// rectangles and issue a single mmio_wc_fence() before gfx_device_flip().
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

static void ls_blit_rect_wc_nofence(uint32_t *dst_vram, const uint32_t *src_ram,
                                    int pitch_words, int x, int y, int w, int h) {
  if (!dst_vram || !src_ram || w <= 0 || h <= 0 || pitch_words <= 0)
    return;
  int x0 = (x < 0) ? 0 : x;
  int y0 = (y < 0) ? 0 : y;
  int x1 = x + w;
  int y1 = y + h;
  if (x1 > screen_width) x1 = screen_width;
  if (y1 > screen_height) y1 = screen_height;
  if (x1 <= x0 || y1 <= y0)
    return;
  size_t row_bytes = (size_t)(x1 - x0) * 4U;
  for (int py = y0; py < y1; py++) {
    mmio_memcpy_wc_nofence(&dst_vram[py * pitch_words + x0],
                           &src_ram[py * screen_width + x0], row_bytes);
  }
}

/* ======================== COLOR HELPERS ======================== */

static uint32_t ls_argb(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
  return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) |
         (uint32_t)b;
}

static void ls_from_argb(uint32_t c, uint8_t *a, uint8_t *r, uint8_t *g,
                         uint8_t *b) {
  *a = (c >> 24) & 0xFF;
  *r = (c >> 16) & 0xFF;
  *g = (c >> 8) & 0xFF;
  *b = c & 0xFF;
}

/* ======================== DRAWING HELPERS ======================== */

static void ls_fill_rect(uint32_t *buf, int x, int y, int w, int h,
                         uint32_t color) {
  if (!buf)
    return;
  for (int j = 0; j < h; j++) {
    int py = y + j;
    if (py < 0 || py >= screen_height)
      continue;
    for (int i = 0; i < w; i++) {
      int px = x + i;
      if (px < 0 || px >= screen_width)
        continue;
      buf[py * screen_width + px] = color;
    }
  }
}

static void ls_draw_rect(uint32_t *buf, int x, int y, int w, int h,
                         uint32_t color) {
  if (!buf)
    return;
  for (int i = 0; i < w; i++) {
    if (x + i >= 0 && x + i < screen_width) {
      if (y >= 0 && y < screen_height)
        buf[y * screen_width + x + i] = color;
      if (y + h - 1 >= 0 && y + h - 1 < screen_height)
        buf[(y + h - 1) * screen_width + x + i] = color;
    }
  }
  for (int j = 0; j < h; j++) {
    if (y + j >= 0 && y + j < screen_height) {
      if (x >= 0 && x < screen_width)
        buf[(y + j) * screen_width + x] = color;
      if (x + w - 1 >= 0 && x + w - 1 < screen_width)
        buf[(y + j) * screen_width + x + w - 1] = color;
    }
  }
}

static void ls_frosted_rect(uint32_t *buf, int x, int y, int w, int h,
                            uint8_t tr, uint8_t tg, uint8_t tb, int alpha) {
  if (!buf)
    return;
  for (int j = 0; j < h; j++) {
    int py = y + j;
    if (py < 0 || py >= screen_height)
      continue;
    for (int i = 0; i < w; i++) {
      int px = x + i;
      if (px < 0 || px >= screen_width)
        continue;
      uint32_t bg = buf[py * screen_width + px];
      uint8_t ba, br, bgg, bb;
      ls_from_argb(bg, &ba, &br, &bgg, &bb);

      uint32_t nr = (tr * alpha + br * (255 - alpha)) >> 8;
      uint32_t ng = (tg * alpha + bgg * (255 - alpha)) >> 8;
      uint32_t nb = (tb * alpha + bb * (255 - alpha)) >> 8;

      buf[py * screen_width + px] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
    }
  }
}

static void ls_draw_text(uint32_t *buf, int x, int y, const char *text,
                         uint32_t color, int scale) {
  if (!buf)
    return;
  extern const uint8_t font8x8_basic[256][8];
  while (*text) {
    uint8_t c = (uint8_t)*text;
    for (int row = 0; row < 8; row++) {
      uint8_t bits = font8x8_basic[c][row];
      for (int col = 0; col < 8; col++) {
        if (bits & (0x80 >> col)) {
          for (int sy = 0; sy < scale; sy++) {
            for (int sx = 0; sx < scale; sx++) {
              int px = x + col * scale + sx;
              int py = y + row * scale + sy;
              if (px >= 0 && px < screen_width && py >= 0 && py < screen_height)
                buf[py * screen_width + px] = color;
            }
          }
        }
      }
    }
    x += 8 * scale;
    text++;
  }
}

static void ls_fill_circle(uint32_t *buf, int cx, int cy, int r,
                           uint32_t color) {
  if (!buf)
    return;
  for (int dy = -r; dy <= r; dy++) {
    for (int dx = -r; dx <= r; dx++) {
      int d2 = dx * dx + dy * dy;
      if (d2 <= r * r) {
        int px = cx + dx;
        int py = cy + dy;
        if (px >= 0 && px < screen_width && py >= 0 && py < screen_height) {
          uint32_t final_col = color;
          // Simple AA for the circle edge
          if (d2 > (r - 1) * (r - 1)) {
            uint32_t bg = buf[py * screen_width + px];
            uint8_t ba, br, bgg, bb;
            ls_from_argb(bg, &ba, &br, &bgg, &bb);
            uint8_t tr = (color >> 16) & 0xFF;
            uint8_t tg = (color >> 8) & 0xFF;
            uint8_t tb = color & 0xFF;
            int alpha = (r * r - d2) * 255 / (2 * r - 1);
            if (alpha < 0) alpha = 0;
            if (alpha > 255) alpha = 255;
            uint32_t nr = (tr * alpha + br * (255 - alpha)) >> 8;
            uint32_t ng = (tg * alpha + bgg * (255 - alpha)) >> 8;
            uint32_t nb = (tb * alpha + bb * (255 - alpha)) >> 8;
            final_col = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
          }
          buf[py * screen_width + px] = final_col;
        }
      }
    }
  }
}

static void ls_draw_rounded_frosted_rect(uint32_t *buf, int x, int y, int w, int h, int r, uint8_t tr, uint8_t tg, uint8_t tb, int alpha) {
  if (!buf || w <= 0 || h <= 0) return;
  int r2 = r * r;

  for (int j = 0; j < h; j++) {
    int py = y + j;
    if (py < 0 || py >= screen_height) continue;
    uint32_t *row = &buf[py * screen_width];

    for (int i = 0; i < w; i++) {
      int px = x + i;
      if (px < 0 || px >= screen_width) continue;

      // Corner checks (only near the 4 corners)
      if (i < r && j < r) { // TL
        int dx = r - 1 - i, dy = r - 1 - j;
        if (dx * dx + dy * dy > r2) continue;
      } else if (i >= w - r && j < r) { // TR
        int dx = i - (w - r), dy = r - 1 - j;
        if (dx * dx + dy * dy > r2) continue;
      } else if (i < r && j >= h - r) { // BL
        int dx = r - 1 - i, dy = j - (h - r);
        if (dx * dx + dy * dy > r2) continue;
      } else if (i >= w - r && j >= h - r) { // BR
        int dx = i - (w - r), dy = j - (h - r);
        if (dx * dx + dy * dy > r2) continue;
      }

      uint32_t bg = row[px];
      uint8_t ba, br, bgg, bb;
      ls_from_argb(bg, &ba, &br, &bgg, &bb);

      uint32_t nr = (tr * alpha + br * (255 - alpha)) >> 8;
      uint32_t ng = (tg * alpha + bgg * (255 - alpha)) >> 8;
      uint32_t nb = (tb * alpha + bb * (255 - alpha)) >> 8;

      row[px] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
    }
  }
}

static void ls_draw_rounded_rect_outline(uint32_t *buf, int x, int y, int w, int h, int r, uint32_t color) {
  if (!buf || w <= 0 || h <= 0) return;
  uint8_t tr = (color >> 16) & 0xFF;
  uint8_t tg = (color >> 8) & 0xFF;
  uint8_t tb = color & 0xFF;
  uint8_t alpha = (color >> 24) & 0xFF;
  if (alpha == 0) alpha = 255;

  int r_outer2 = r * r;
  int r_inner2 = (r > 1) ? (r - 1) * (r - 1) : 0;

  for (int j = 0; j < h; j++) {
    int py = y + j;
    if (py < 0 || py >= screen_height) continue;
    uint32_t *row = &buf[py * screen_width];

    for (int i = 0; i < w; i++) {
      int px = x + i;
      if (px < 0 || px >= screen_width) continue;

      int is_edge = 0;
      if (i < r && j < r) { // TL
        int dx = r - 1 - i, dy = r - 1 - j;
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (i >= w - r && j < r) { // TR
        int dx = i - (w - r), dy = r - 1 - j;
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (i < r && j >= h - r) { // BL
        int dx = r - 1 - i, dy = j - (h - r);
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else if (i >= w - r && j >= h - r) { // BR
        int dx = i - (w - r), dy = j - (h - r);
        int d2 = dx * dx + dy * dy;
        if (d2 <= r_outer2 && d2 >= r_inner2) is_edge = 1;
      } else {
        if (i == 0 || i == w - 1 || j == 0 || j == h - 1) is_edge = 1;
      }

      if (is_edge) {
        uint32_t bg = row[px];
        uint8_t ba, br, bgg, bb;
        ls_from_argb(bg, &ba, &br, &bgg, &bb);

        uint32_t nr = (tr * alpha + br * (255 - alpha)) >> 8;
        uint32_t ng = (tg * alpha + bgg * (255 - alpha)) >> 8;
        uint32_t nb = (tb * alpha + bb * (255 - alpha)) >> 8;
        row[px] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
      }
    }
  }
}

/* ======================== LIQUID GLASS CARD ======================== */

static void ls_draw_liquid_glass_card(uint32_t *buf, int x, int y, int w, int h, int r) {
  if (!buf) return;
  extern void compositor_picom_liquid_glass(uint32_t *target_buffer, int screen_w, int screen_h, int bx, int by, int bw, int bh, int passes, uint32_t tint_color, int r_corner);
  // Apply a bright frosted tint (0x33FFFFFF) and 4 kawase passes to the card itself
  compositor_picom_liquid_glass(buf, screen_width, screen_height, x, y, w, h, 4, 0x44FFFFFF, r);
}

/* ======================== BLUR & RENDER ======================== */

static void ls_fast_blur(uint32_t *buf) {
  if (!buf)
    return;
  // Simple darkening to simulate blur/focus shift
  for (int i = 0; i < screen_width * screen_height; i++) {
    uint8_t a, r, g, b;
    ls_from_argb(buf[i], &a, &r, &g, &b);
    buf[i] = (a << 24) | ((r >> 1) << 16) | ((g >> 1) << 8) | (b >> 1);
  }
}

static void ls_render_wallpaper(uint32_t *buf) {
  if (!buf)
    return;

  extern uint32_t *desktop_buffer;
  if (desktop_buffer) {
    print_serial("LS: Using pre-rendered desktop_buffer wallpaper.\n");
    memcpy(buf, desktop_buffer, screen_width * screen_height * 4);
    return;
  }

  print_serial("LS: Attempting to load wallpaper...\n");

  char wp_path[32] = "/WALL1.JPG";
  char idx_str[4];
  extern void k_itoa(int num, char *str);
  k_itoa(global_config.wallpaper_index + 1, idx_str);
  wp_path[5] = idx_str[0]; // /WALLX.JPG

  file_entry_t *fe = fs_find(wp_path);
  if (fe) {
    print_serial("LS: Found wallpaper at ");
    print_serial(wp_path);
    print_serial("\n");
  } else {
    fe = fs_find(wp_path + 1);
    if (fe) {
      print_serial("LS: Found wallpaper at ");
      print_serial(wp_path + 1);
      print_serial("\n");
    }
  }
  
  if (fe) {
    print_serial("LS: Allocating buffer for raw data...\n");
    uint8_t *raw = (uint8_t *)kmalloc(fe->size + 16);
    if (raw) {
      memset(raw, 0, fe->size + 16);
      int bytes_read = fs_read(fe->name, raw);
      if (bytes_read > 0) {
        print_serial("LS: Decoding image data...\n");
        int bw, bh, channels;
        unsigned char *pixels = stbi_load_from_memory(raw, bytes_read, &bw, &bh, &channels, 4);
        if (pixels) {
          print_serial("LS: Image decoded successfully. Rendering...\n");
          
          for (int sy = 0; sy < screen_height; sy++) {
            for (int sx = 0; sx < screen_width; sx++) {
              int gx = (int)(((uint64_t)sx * (uint64_t)bw << 8) / screen_width);
              int gy = (int)(((uint64_t)sy * (uint64_t)bh << 8) / screen_height);

              int bx = gx >> 8;
              int by = gy >> 8;

              if (bx >= bw - 1) bx = bw - 2;
              if (by >= bh - 1) by = bh - 2;
              if (bx < 0) bx = 0;
              if (by < 0) by = 0;

              int dx = gx & 0xFF;
              int dy = gy & 0xFF;

              const uint8_t *p00 = pixels + (by * bw + bx) * 4;
              const uint8_t *p10 = p00 + 4;
              const uint8_t *p01 = pixels + ((by + 1) * bw + bx) * 4;
              const uint8_t *p11 = p01 + 4;

              int w00 = (256 - dx) * (256 - dy);
              int w10 = dx * (256 - dy);
              int w01 = (256 - dx) * dy;
              int w11 = dx * dy;

              uint8_t r = (p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11) >> 16;
              uint8_t g = (p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11) >> 16;
              uint8_t b = (p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11) >> 16;

              buf[sy * screen_width + sx] = 0xFF000000 | (r << 16) | (g << 8) | b;
            }
          }
          stbi_image_free(pixels);
          kfree(raw);
          print_serial("LS: Wallpaper rendering complete.\n");
          return;
        } else {
          print_serial("LS: stbi_load_from_memory failed.\n");
        }
      } else {
        print_serial("LS: fs_read failed.\n");
      }
      kfree(raw);
    } else {
      print_serial("LS: kmalloc failed for raw data.\n");
    }
  } else {
    print_serial("LS: No custom wallpaper file found.\n");
  }

  if (global_config.wallpaper_type == 3) {
    print_serial("LS: PNG Wallpaper loading...\n");
    int bw, bh, channels;
    unsigned char *pixels = stbi_load_from_memory(
        wallpaper_png_data, wallpaper_png_size, &bw, &bh, &channels, 4);

    if (pixels) {
      print_serial("LS: PNG Decoded. Rendering to backbuffer...\n");
      for (int sy = 0; sy < screen_height; sy++) {
        for (int sx = 0; sx < screen_width; sx++) {
          int gx = (int)(((uint64_t)sx * (uint64_t)bw << 8) / screen_width);
          int gy = (int)(((uint64_t)sy * (uint64_t)bh << 8) / screen_height);

          int bx = gx >> 8;
          int by = gy >> 8;

          if (bx >= bw - 1)
            bx = bw - 2;
          if (by >= bh - 1)
            by = bh - 2;
          if (bx < 0)
            bx = 0;
          if (by < 0)
            by = 0;

          int dx = gx & 0xFF;
          int dy = gy & 0xFF;

          const uint8_t *p00 = pixels + (by * bw + bx) * 4;
          const uint8_t *p10 = p00 + 4;
          const uint8_t *p01 = pixels + ((by + 1) * bw + bx) * 4;
          const uint8_t *p11 = p01 + 4;

          int w00 = (256 - dx) * (256 - dy);
          int w10 = dx * (256 - dy);
          int w01 = (256 - dx) * dy;
          int w11 = dx * dy;

          uint8_t r =
              (p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11) >> 16;
          uint8_t g =
              (p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11) >> 16;
          uint8_t b =
              (p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11) >> 16;

          buf[sy * screen_width + sx] = 0xFF000000 | (r << 16) | (g << 8) | b;
        }
      }
      stbi_image_free(pixels);
      return;
    }
  }

  const uint8_t *bmp = wallpaper_bmp_data;
  if (bmp && bmp[0] == 'B' && bmp[1] == 'M') {
    uint32_t poff =
        bmp[10] | (bmp[11] << 8) | (bmp[12] << 16) | (bmp[13] << 24);
    int bw = bmp[18] | (bmp[19] << 8) | (bmp[20] << 16) | (bmp[21] << 24);
    int bh = bmp[22] | (bmp[23] << 8) | (bmp[24] << 16) | (bmp[25] << 24);
    int bpp = bmp[28] | (bmp[29] << 8);

    if (bpp == 24 && bw > 0 && bh > 0) {
      int row_stride = ((bw * 3 + 3) & ~3);
      const uint8_t *pixels = bmp + poff;
      for (int sy = 0; sy < screen_height; sy++) {
        for (int sx = 0; sx < screen_width; sx++) {
          int gx = (int)(((uint64_t)sx * (uint64_t)bw << 8) / screen_width);
          int gy = (int)(((uint64_t)sy * (uint64_t)bh << 8) / screen_height);

          int bx = gx >> 8;
          int by = bh - 1 - (gy >> 8);

          if (bx >= bw - 1)
            bx = bw - 2;
          if (by <= 0)
            by = 1;

          int dx = gx & 0xFF;
          int dy = gy & 0xFF;

          const uint8_t *p00 = pixels + by * row_stride + bx * 3;
          const uint8_t *p10 = p00 + 3;
          const uint8_t *p01 = pixels + (by - 1) * row_stride + bx * 3;
          const uint8_t *p11 = p01 + 3;

          int w00 = (256 - dx) * (256 - dy);
          int w10 = dx * (256 - dy);
          int w01 = (256 - dx) * dy;
          int w11 = dx * dy;

          uint8_t b =
              (p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11) >> 16;
          uint8_t g =
              (p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11) >> 16;
          uint8_t r =
              (p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11) >> 16;

          buf[sy * screen_width + sx] = 0xFF000000 | (r << 16) | (g << 8) | b;
        }
      }
      return;
    }
  }

  /* Fallback gradient */
  for (int y = 0; y < screen_height; y++) {
    uint32_t c = ls_argb(255, 0, (uint8_t)(120 - y * 80 / screen_height),
                         (uint8_t)(215 - y * 80 / screen_height));
    for (int x = 0; x < screen_width; x++)
      buf[y * screen_width + x] = c;
  }
}

/* ======================== MAIN LOCK SCREEN ======================== */

/* PS/2 keyboard port helpers */
static inline uint8_t ls_inb(uint16_t port) {
  uint8_t ret;
  __asm__ volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
  return ret;
}

/* Scancode tables (US QWERTY) */
static const char ls_scancode_lower[] = {
    0,   27,   '1',  '2', '3',  '4', '5', '6', '7', '8', '9', '0', '-',
    '=', '\b', '\t', 'q', 'w',  'e', 'r', 't', 'y', 'u', 'i', 'o', 'p',
    '[', ']',  '\n', 0,   'a',  's', 'd', 'f', 'g', 'h', 'j', 'k', 'l',
    ';', '\'', '`',  0,   '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',',
    '.', '/',  0,    '*', 0,    ' ', 0,   0,   0,   0,   0,   0,   0,
    0,   0,    0,    0,   0,    0,   0,   0,   0,   '-', 0,   0,   0,
    '+', 0,    0,    0,   0,    0,   0,   0,   0,   0,   0,   0};

static const char ls_scancode_upper[] = {
    0,   27,   '!',  '@', '#', '$', '%', '^', '&', '*', '(', ')', '_',
    '+', '\b', '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P',
    '{', '}',  '\n', 0,   'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L',
    ':', '"',  '~',  0,   '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<',
    '>', '?',  0,    '*', 0,   ' ', 0,   0,   0,   0,   0,   0,   0,
    0,   0,    0,    0,   0,   0,   0,   0,   0,   '-', 0,   0,   0,
    '+', 0,    0,    0,   0,   0,   0,   0,   0,   0,   0,   0};

void lockscreen_show(void) {
  lockscreen_active = 1;

  if (!backbuffer || !real_lfb) {
    return;
  }

  ls_render_wallpaper(backbuffer);
  print_serial("LS: Wallpaper prepared in backbuffer.\n");

  // Apply background blur (Picom Liquid Glass)
  print_serial("LS: Applying background blur...\n");
  extern void compositor_picom_liquid_glass(uint32_t *target_buffer, int screen_w, int screen_h, int bx, int by, int bw, int bh, int passes, uint32_t tint_color, int r_corner);
  compositor_picom_liquid_glass(backbuffer, screen_width, screen_height, 0, 0, screen_width, screen_height, 5, 0x44000000, 0);

  // PRE-COPY background to all unique VRAM pages (up to 3 for triple buffering)
  uint32_t *pre_first_vram = NULL;
  for (int i = 0; i < 3; i++) {
    uint32_t *vram = gfx_device_get_render_buffer();
    if (vram) {
      if (i > 0 && vram == pre_first_vram) {
        break;
      }
      if (i == 0) pre_first_vram = vram;
      print_serial("LS: Pre-copying background to VRAM page...\n");
      extern int screen_pitch;
      int pitch_words = screen_pitch / 4;
      if (pitch_words <= 0) pitch_words = screen_width;
      if (pitch_words == screen_width) {
          mmio_memcpy_wc_nofence(vram, backbuffer, (size_t)screen_width * screen_height * 4U);
      } else {
          for (int y = 0; y < screen_height; y++) {
              mmio_memcpy_wc_nofence(&vram[y * pitch_words], &backbuffer[y * screen_width], (size_t)screen_width * 4U);
          }
      }
      mmio_wc_fence();
      gfx_device_flip();
    }
  }

  char password[32] = {0};
  int pw_len = 0, wrong = 0;
  
  int center_x = screen_width / 2;
  int center_y = screen_height / 2;
  int log_panel_w = 470;
  int log_panel_h = 24 + 12 * 11 + 34;
  int log_panel_x = 16;
  int log_panel_y = 16;

  extern int mouse_x, mouse_y;
  float card_morph_w = 360.0f;
  float card_morph_h = 300.0f;
  float input_morph_w = 270.0f;
  float input_morph_h = 50.0f;

  /* Local shift state for direct polling */
  int ls_shift = 0;

  /* Flush any pending scancodes from the PS/2 controller */
  int ps2_flush_guard = 32;
  while (ps2_flush_guard-- > 0) {
    uint8_t st = ls_inb(0x64);
    if (st == 0xFF || !(st & 0x01)) break;
    ls_inb(0x60);
  }

  keyboard_reset_buffer();
  print_serial("LS: Entering input loop...\n");

  /* Load logo with multiple path attempts */
  uint32_t *logo_pixels = NULL;
  int lw = 0, lh = 0;
  const char *lpaths[] = {"/LOGO.PNG", "LOGO.PNG", "/ICONS/LOGO.PNG", "/icons/logo.png", "logo.png"};
  file_entry_t *lfe = NULL;
  const char *matched_path = NULL;
  for (int i = 0; i < 5; i++) {
    lfe = fs_find(lpaths[i]);
    if (lfe) {
      matched_path = lpaths[i];
      break;
    }
  }
  
  if (lfe) {
    uint8_t *lraw = (uint8_t *)kmalloc(lfe->size + 16);
    if (lraw) {
      int bytes_read = fs_read(lfe->name, lraw);
      if (bytes_read <= 0 && matched_path) {
        bytes_read = fs_read(matched_path, lraw);
      }
      if (bytes_read <= 0) {
        bytes_read = fs_read("/LOGO.PNG", lraw);
      }
      if (bytes_read <= 0) {
        bytes_read = fs_read("LOGO.PNG", lraw);
      }
      if (bytes_read > 0) {
        print_serial("LS: Loading logo: ");
        print_serial(lfe->name);
        print_serial("\n");
        int lc;
        logo_pixels = (uint32_t *)stbi_load_from_memory(lraw, bytes_read, &lw, &lh, &lc, 4);
        if (logo_pixels) {
          print_serial("LS: Logo successfully decoded!\n");
        } else {
          print_serial("LS: Logo decode failed!\n");
        }
      }
      kfree(lraw);
    }
  }

  uint32_t *ls_frontbuffer = (uint32_t *)kmalloc(screen_width * screen_height * 4);
  if (ls_frontbuffer) {
      memcpy(ls_frontbuffer, backbuffer, screen_width * screen_height * 4);
  }

  extern uint64_t get_timer_ms_hires(void);
  uint64_t last_frame_ms = 0;
  // Track up to 3 distinct VRAM pages (single-buffered UEFI LFB uses 1; BGA triple-buffer uses 3)
  // so each page gets one initial sync plus per-page dirty/cursor restoration without 500ms 8MB re-syncs.
  uint32_t *page_ptrs[3] = {NULL, NULL, NULL};
  uint8_t   page_synced[3] = {0, 0, 0};
  int       page_last_mx[3] = {-1, -1, -1};
  int       page_last_my[3] = {-1, -1, -1};
  int       page_last_ex[3] = {0, 0, 0};
  int       page_last_ey[3] = {0, 0, 0};
  int       page_last_ew[3] = {0, 0, 0};
  int       page_last_eh[3] = {0, 0, 0};
  int       page_last_lh[3] = {0, 0, 0};
  int       page_count = 0;

  while (1) {
    uint64_t ms = get_timer_ms_hires();
    uint32_t dt_ms = (uint32_t)(ms - last_frame_ms);
    int draw_now = (dt_ms >= 16) || (last_frame_ms == 0);

    if (draw_now) {
    last_frame_ms = ms;

    /* Use Hardware acceleration: Get the inactive VRAM page */
    uint32_t *ls_buffer = gfx_device_get_render_buffer();
    if (!ls_buffer)
      ls_buffer = real_lfb;
      
    uint32_t *draw_buf = ls_frontbuffer ? ls_frontbuffer : ls_buffer;

    center_x = screen_width / 2;
    center_y = screen_height / 2;
    
    // Gel-like Responsiveness: Continuous Breathing Animation
    float breath_offset = (float)((ms % 2000) > 1000 ? (2000 - (ms % 2000)) : (ms % 2000)) / 1000.0f; 
    // Smooth triangle wave breathing: 0.0 to 1.0 back to 0.0
    int base_w = 360 + (int)(breath_offset * 15.0f);
    int base_h = 300 + (int)(breath_offset * 10.0f);

    int target_w = base_w;
    int target_h = base_h;
    
    if (mouse_x >= center_x - target_w/2 && mouse_x <= center_x + target_w/2 &&
        mouse_y >= center_y - target_h/2 - 20 && mouse_y <= center_y + target_h/2 - 20) {
        // Massive swell on hover so it's impossible to miss
        target_w = 420;
        target_h = 360;
    }
    
    // Smooth interpolation (Morph) - frame-rate independent (same feel as 0.10/frame @250Hz)
    extern float expf(float x);
    float morph_alpha = 1.0f - expf(-(float)((dt_ms > 100) ? 100 : dt_ms) / 38.0f);
    card_morph_w += (target_w - card_morph_w) * morph_alpha;
    card_morph_h += (target_h - card_morph_h) * morph_alpha;

    /* Card Layout - Liquid Glass Card containing avatar, name, and password */
    int card_w = (int)card_morph_w;
    int card_h = (int)card_morph_h;
    int card_r = 24;
    int card_x = center_x - card_w / 2;
    int card_y = center_y - card_h / 2 - 20;

    int erase_x = card_x - 30;
    int erase_y = card_y - 30;
    int erase_w = card_w + 60;
    int erase_h = card_h + 60;
    for (int j = 0; j < erase_h; j++) {
      int py = erase_y + j;
      if (py >= 0 && py < screen_height) {
        memcpy(&draw_buf[py * screen_width + erase_x],
               &backbuffer[py * screen_width + erase_x], erase_w * 4);
      }
    }

    ls_draw_liquid_glass_card(draw_buf, card_x, card_y, card_w, card_h, card_r);

    int avatar_radius = 56;
    int avatar_center_y = card_y + 50 + avatar_radius;

    if (logo_pixels) {
      ls_fill_circle(draw_buf, center_x, avatar_center_y, avatar_radius, 0xFF0A0A0C);
      for (int dy = -avatar_radius; dy <= avatar_radius; dy++) {
        for (int dx = -avatar_radius; dx <= avatar_radius; dx++) {
          int d2 = dx * dx + dy * dy;
          if (d2 <= avatar_radius * avatar_radius) {
            int px = center_x + dx;
            int py = avatar_center_y + dy;
            if (px >= 0 && px < screen_width && py >= 0 && py < screen_height) {
              int sx = (dx + avatar_radius) * (lw - 1) / (2 * avatar_radius);
              int sy = (dy + avatar_radius) * (lh - 1) / (2 * avatar_radius);
              if (sx >= 0 && sx < lw && sy >= 0 && sy < lh) {
                uint32_t c = logo_pixels[sy * lw + sx];
                uint8_t lr = c & 0xFF;
                uint8_t lg = (c >> 8) & 0xFF;
                uint8_t lb = (c >> 16) & 0xFF;
                uint8_t la = (c >> 24) & 0xFF;

                if (d2 > (avatar_radius - 1) * (avatar_radius - 1)) {
                  la = (la * (avatar_radius * avatar_radius - d2)) / (2 * avatar_radius - 1);
                }

                if (la == 255) {
                  draw_buf[py * screen_width + px] = 0xFF000000 | (lr << 16) | (lg << 8) | lb;
                } else if (la > 0) {
                  uint32_t bg = draw_buf[py * screen_width + px];
                  uint8_t ba, br, bgg, bb;
                  ls_from_argb(bg, &ba, &br, &bgg, &bb);
                  uint8_t nr = (lr * la + br * (255 - la)) >> 8;
                  uint8_t ng = (lg * la + bgg * (255 - la)) >> 8;
                  uint8_t nb = (lb * la + bb * (255 - la)) >> 8;
                  draw_buf[py * screen_width + px] = 0xFF000000 | (nr << 16) | (ng << 8) | nb;
                }
              }
            }
          }
        }
      }
    } else {
      ls_fill_circle(draw_buf, center_x, avatar_center_y, avatar_radius, 0xFFE06C75);
      ls_draw_text(draw_buf, center_x - 12, avatar_center_y - 16, "R", 0xFF1E2228, 4);
    }

    int name_scale = 2;
    int name_y = avatar_center_y + avatar_radius + 18;
    int name_width = 5 * 8 * name_scale;
    ls_draw_text(draw_buf, center_x - (name_width / 2), name_y, "rudra", theme_get()->fg, name_scale);

    int base_input_w = 270;
    int base_input_h = 50;
    int target_input_w = base_input_w;
    int target_input_h = base_input_h;

    if (mouse_x >= center_x - base_input_w / 2 && mouse_x <= center_x + base_input_w / 2 &&
        mouse_y >= name_y + 32 && mouse_y <= name_y + 32 + base_input_h) {
        // Gel-like swell on hover
        target_input_w = 290;
        target_input_h = 60;
    }

    float input_alpha = 1.0f - expf(-(float)((dt_ms > 100) ? 100 : dt_ms) / 24.6f);
    input_morph_w += (target_input_w - input_morph_w) * input_alpha;
    input_morph_h += (target_input_h - input_morph_h) * input_alpha;

    int input_w = (int)input_morph_w;
    int input_h = (int)input_morph_h;
    int input_r = 16;
    int input_x = center_x - input_w / 2;
    // Lift to provide immediate tactile and spatial feedback
    int input_y = name_y + 32 - (input_h - base_input_h) / 2;

    // Apply real-time lensing and dynamic environment shifting to create functional hierarchy
    extern void compositor_picom_liquid_glass(uint32_t *target_buffer, int screen_w, int screen_h, int bx, int by, int bw, int bh, int passes, uint32_t tint_color, int r_corner);
    compositor_picom_liquid_glass(draw_buf, screen_width, screen_height, input_x, input_y, input_w, input_h, 3, 0x55000000, input_r);
    ls_draw_rounded_rect_outline(draw_buf, input_x, input_y, input_w, input_h, input_r, wrong ? 0xFFFF6464 : 0xAAFFFFFF);

    for (int i = 0; i < pw_len; i++) {
      ls_fill_circle(draw_buf, input_x + 24 + i * 18, input_y + input_h / 2, 6, theme_get()->fg);
    }

    if ((ms / 80) % 2 == 0) {
      ls_fill_rect(draw_buf, input_x + 24 + pw_len * 18, input_y + input_h / 2 - 12, 2, 24, theme_get()->accent);
    }

    if (pw_len == 0)
      ls_draw_text(draw_buf, input_x + 20, input_y + input_h / 2 - 8, "Enter password...", 0xFF969696, 1);
    if (wrong)
      ls_draw_text(draw_buf, center_x - 80, input_y + input_h + 12, "Wrong password!", 0xFFFF6464, 1);

    ls_draw_text(draw_buf, center_x - 32, screen_height - 40, "PureOS", 0xFFB4B4B4, 1);

    /* ===== BOOT LOG DEBUG PANEL (always visible) ===== */
    int log_total = bootlog_count();
    int log_show = log_total > 12 ? 12 : log_total;
    log_panel_w = 540;
    log_panel_h = 24 + log_show * 11 + 44;
    log_panel_x = 16;
    log_panel_y = 16;

    for (int j = 0; j < log_panel_h; j++) {
      int py = log_panel_y + j;
      if (py >= 0 && py < screen_height) {
        memcpy(&draw_buf[py * screen_width + log_panel_x],
               &backbuffer[py * screen_width + log_panel_x],
               log_panel_w * 4);
      }
    }

    ls_draw_rounded_frosted_rect(draw_buf, log_panel_x, log_panel_y,
                                 log_panel_w, log_panel_h, 10, 8, 10, 14, 215);
    ls_draw_rounded_rect_outline(draw_buf, log_panel_x, log_panel_y,
                                 log_panel_w, log_panel_h, 10, 0x50FFFFFF);

    ls_draw_text(draw_buf, log_panel_x + 12, log_panel_y + 8,
                 "== PUREOS BOOT LOG ==", 0xFF7EE787, 1);

    char clipped[56];
    for (int i = 0; i < log_show; i++) {
      const char *line = bootlog_line(log_total - log_show + i);
      int k = 0;
      while (line && line[k] != '\0' && k < 54) {
        clipped[k] = line[k];
        k++;
      }
      clipped[k] = '\0';
      ls_draw_text(draw_buf, log_panel_x + 12, log_panel_y + 24 + i * 11,
                   clipped, (i == log_show - 1) ? 0xFFFFFFFF : 0xFFB8C4CC, 1);
    }

    g_ps2_status_snapshot = ls_inb(0x64);
    extern volatile uint32_t tick;
    extern volatile int g_i2c_touchpad_active;
    extern volatile uint8_t g_i2c_touchpad_addr;
    extern volatile uint16_t g_i2c_touchpad_vid;
    extern volatile uint32_t g_i2c_packet_count;
    extern volatile int g_pci_i2c_host_count;
    extern volatile int g_i2c_controllers_found;
    extern volatile uint32_t g_i2c_comp_ver;
    extern volatile uint32_t g_i2c_last_bar0;
    extern volatile uint32_t g_i2c_last_pci_bdf;
    extern volatile uint32_t g_i2c_last_pci_id;
    extern volatile uint8_t g_i2c_probe_ack;
    extern volatile uint32_t g_i2c_last_abrt;
    extern volatile uint32_t g_i2c_h0_bar;
    extern volatile uint32_t g_i2c_h1_bar;
    extern volatile uint8_t g_i2c_h0_ack;
    extern volatile uint8_t g_i2c_h1_ack;
    extern volatile uint32_t g_i2c_h0_abrt;
    extern volatile uint32_t g_i2c_h1_abrt;
    extern volatile int g_acpi_tpad_count;
    extern volatile uint8_t g_acpi_tpad_addr;
    extern volatile uint16_t g_d21_vid;
    extern volatile uint16_t g_d21_did;
    extern volatile uint16_t g_d21_cls;
    extern volatile uint32_t g_d21_bar;

    extern volatile uint8_t g_i2c_poll_ok;
    extern volatile uint16_t g_i2c_poll_len;
    extern volatile uint16_t g_i2c_input_reg;

    char st[160];
    if (g_i2c_touchpad_active) {
      snprintf(st, sizeof(st), "TICK:%u KBI:%u MI:%u I2C:1:0x%02x (VID:0x%04x In:0x%x) PKT:%u L:%u OK:%u",
               tick, g_kb_irq_count, g_mouse_irq_count,
               (unsigned)g_i2c_touchpad_addr, (unsigned)g_i2c_touchpad_vid,
               (unsigned)g_i2c_input_reg,
               (unsigned)g_i2c_packet_count, (unsigned)g_i2c_poll_len,
               (unsigned)g_i2c_poll_ok);
    } else {
      snprintf(st, sizeof(st), "TICK:%u KBI:%u MI:%u I2C:0 H:%u H0:0x%x(A:0x%x,AB:0x%x) D21:%04x:%04x C:%04x B:0x%x",
               tick, g_kb_irq_count, g_mouse_irq_count, (unsigned)g_pci_i2c_host_count,
               (unsigned)g_i2c_h0_bar, (unsigned)g_i2c_h0_ack, (unsigned)g_i2c_h0_abrt,
               (unsigned)g_d21_vid, (unsigned)g_d21_did, (unsigned)g_d21_cls, (unsigned)g_d21_bar);
    }
    ls_draw_text(draw_buf, log_panel_x + 12, log_panel_y + 24 + log_show * 11 + 4,
                 st, 0xFFFFD866, 1);

    char st_tp[160];
    int tp_pos = 0;
    if (g_acpi_tpad_count == 0) {
      snprintf(st_tp, sizeof(st_tp), "ACPI Touchpads: none detected");
    } else {
      tp_pos += snprintf(st_tp + tp_pos, sizeof(st_tp) - tp_pos, "TP: ");
      for (int i = 0; i < g_acpi_tpad_count && i < MAX_ACPI_I2C_TPADS; i++) {
        tp_pos += snprintf(st_tp + tp_pos, sizeof(st_tp) - tp_pos,
                           "[%d]%s:0x%02x:r%x:s%x:%s:p%x ", i,
                           g_acpi_tpads_all[i].name[0] ? g_acpi_tpads_all[i].name : "?",
                           (unsigned)g_acpi_tpads_all[i].slave_addr,
                           (unsigned)g_acpi_tpads_all[i].desc_reg,
                           (unsigned)g_acpi_tpads_all[i].sta,
                           g_acpi_tpads_all[i].parent_name[0] ? g_acpi_tpads_all[i].parent_name : "-",
                           (unsigned)g_acpi_tpads_all[i].parent_adr);
        if (tp_pos >= (int)sizeof(st_tp) - 1) break;
      }
    }
    ls_draw_text(draw_buf, log_panel_x + 12, log_panel_y + 24 + log_show * 11 + 16,
                 st_tp, 0xFF7EE787, 1);

    ps2_sample_t tap_samples[PS2_TAP_RING];
    int tap_n = ps2_tap_snapshot(tap_samples, PS2_TAP_RING);
    extern uint32_t rust_xhci_diag(void);
    extern uint32_t rust_xhci_diag2(void);
    extern uint32_t rust_xhci_diag3(void);
    unsigned xd = (unsigned)rust_xhci_diag();
    unsigned pd = (unsigned)rust_xhci_diag2();
    unsigned cd = (unsigned)rust_xhci_diag3();
    char st2[160];
    int st2_pos = snprintf(st2, sizeof(st2), "OBF:%u AUX:%u XHC:%u:%u",
                           g_obf_events, g_aux_flagged, xd & 0xFFFFU, xd >> 16);
    static const char ls_hexd[] = "0123456789abcdef";
    if (st2_pos > 0 && st2_pos < (int)sizeof(st2) - 64) {
      /* Round-2 xHCI diagnostics: last scanned port + raw PORTSC value,
       * last command-completion code + slot id. Lets a single photo of the
       * lockscreen decide the triage branch on hardware (no serial there). */
      unsigned xp = pd >> 24;
      unsigned xv = pd & 0xFFFFFFU;
      unsigned xc = (cd >> 8) & 0xFFU;
      unsigned xs = cd & 0xFFU;
      char tb[12];
      int tn;
      st2[st2_pos++] = ' ';
      st2[st2_pos++] = 'P';
      tn = 0;
      if (xp == 0) tb[tn++] = '0';
      while (xp && tn < 11) { tb[tn++] = (char)('0' + xp % 10); xp /= 10; }
      while (tn > 0) st2[st2_pos++] = tb[--tn];
      st2[st2_pos++] = ':';
      st2[st2_pos++] = ls_hexd[(xv >> 20) & 0xF];
      st2[st2_pos++] = ls_hexd[(xv >> 16) & 0xF];
      st2[st2_pos++] = ls_hexd[(xv >> 12) & 0xF];
      st2[st2_pos++] = ls_hexd[(xv >> 8) & 0xF];
      st2[st2_pos++] = ls_hexd[(xv >> 4) & 0xF];
      st2[st2_pos++] = ls_hexd[xv & 0xF];
      st2[st2_pos++] = ' ';
      st2[st2_pos++] = 'C';
      tn = 0;
      if (xc == 0) tb[tn++] = '0';
      while (xc && tn < 11) { tb[tn++] = (char)('0' + xc % 10); xc /= 10; }
      while (tn > 0) st2[st2_pos++] = tb[--tn];
      st2[st2_pos++] = ':';
      st2[st2_pos++] = 'S';
      tn = 0;
      if (xs == 0) tb[tn++] = '0';
      while (xs && tn < 11) { tb[tn++] = (char)('0' + xs % 10); xs /= 10; }
      while (tn > 0) st2[st2_pos++] = tb[--tn];
    }
    int tap_from = tap_n > 4 ? tap_n - 4 : 0;
    for (int i = tap_from; i < tap_n && st2_pos > 0 && st2_pos < (int)sizeof(st2) - 8; i++) {
      st2[st2_pos++] = ' ';
      st2[st2_pos++] = ls_hexd[(tap_samples[i].status >> 4) & 0xF];
      st2[st2_pos++] = ls_hexd[tap_samples[i].status & 0xF];
      st2[st2_pos++] = ':';
      st2[st2_pos++] = ls_hexd[(tap_samples[i].data >> 4) & 0xF];
      st2[st2_pos++] = ls_hexd[tap_samples[i].data & 0xF];
    }
    if (st2_pos >= (int)sizeof(st2)) st2_pos = (int)sizeof(st2) - 1;
    st2[st2_pos] = '\0';
    ls_draw_text(draw_buf, log_panel_x + 12, log_panel_y + 24 + log_show * 11 + 28,
                 st2, 0xFF79C6DC, 1);

    if (ls_frontbuffer && ls_buffer) {
      extern int screen_pitch;
      int pitch_words = screen_pitch / 4;
      if (pitch_words <= 0) pitch_words = screen_width;

      int page_idx = -1;
      for (int p = 0; p < page_count; p++) {
        if (page_ptrs[p] == ls_buffer) {
          page_idx = p;
          break;
        }
      }
      if (page_idx < 0 && page_count < 3) {
        page_idx = page_count++;
        page_ptrs[page_idx] = ls_buffer;
      }

      if (page_idx < 0 || !page_synced[page_idx]) {
        // One-time full WC sync for this VRAM page; never repeated every 500ms.
        if (pitch_words == screen_width) {
          mmio_memcpy_wc_nofence(ls_buffer, ls_frontbuffer,
                                 (size_t)screen_width * (size_t)screen_height * 4U);
        } else {
          for (int y = 0; y < screen_height; y++) {
            mmio_memcpy_wc_nofence(&ls_buffer[y * pitch_words],
                                   &ls_frontbuffer[y * screen_width],
                                   (size_t)screen_width * 4U);
          }
        }
        if (page_idx >= 0) {
          page_synced[page_idx] = 1;
          page_last_ex[page_idx] = erase_x;
          page_last_ey[page_idx] = erase_y;
          page_last_ew[page_idx] = erase_w;
          page_last_eh[page_idx] = erase_h;
          page_last_lh[page_idx] = log_panel_h;
        }
      } else {
        // Sync only dirty regions: card/avatar/input (unioned with previous card rect on this page),
        // "PureOS" footer, boot log panel, and previous cursor on this specific page.
        int ux0 = erase_x, uy0 = erase_y;
        int ux1 = erase_x + erase_w, uy1 = erase_y + erase_h;
        if (page_last_ew[page_idx] > 0 && page_last_eh[page_idx] > 0) {
          if (page_last_ex[page_idx] < ux0) ux0 = page_last_ex[page_idx];
          if (page_last_ey[page_idx] < uy0) uy0 = page_last_ey[page_idx];
          if (page_last_ex[page_idx] + page_last_ew[page_idx] > ux1)
            ux1 = page_last_ex[page_idx] + page_last_ew[page_idx];
          if (page_last_ey[page_idx] + page_last_eh[page_idx] > uy1)
            uy1 = page_last_ey[page_idx] + page_last_eh[page_idx];
        }
        ls_blit_rect_wc_nofence(ls_buffer, ls_frontbuffer, pitch_words,
                                ux0, uy0, ux1 - ux0, uy1 - uy0);
        page_last_ex[page_idx] = erase_x;
        page_last_ey[page_idx] = erase_y;
        page_last_ew[page_idx] = erase_w;
        page_last_eh[page_idx] = erase_h;

        int foot_w = 64, foot_h = 16;
        int foot_x = center_x - 32, foot_y = screen_height - 40;
        ls_blit_rect_wc_nofence(ls_buffer, ls_frontbuffer, pitch_words,
                                foot_x, foot_y, foot_w, foot_h);

        int sync_log_h = (page_last_lh[page_idx] > log_panel_h) ? page_last_lh[page_idx] : log_panel_h;
        ls_blit_rect_wc_nofence(ls_buffer, ls_frontbuffer, pitch_words,
                                log_panel_x, log_panel_y, log_panel_w, sync_log_h);
        page_last_lh[page_idx] = log_panel_h;

        if (page_last_mx[page_idx] >= 0) {
          ls_blit_rect_wc_nofence(ls_buffer, ls_frontbuffer, pitch_words,
                                  page_last_mx[page_idx] - 10,
                                  page_last_my[page_idx] - 10,
                                  34, 34);
        }
      }
      if (page_idx >= 0) {
        page_last_mx[page_idx] = mouse_x;
        page_last_my[page_idx] = mouse_y;
      }
      mmio_wc_fence();
      extern void kernel_draw_mouse_to_buffer(uint32_t *target, int mx, int my);
      kernel_draw_mouse_to_buffer(ls_buffer, mouse_x, mouse_y);
    }

    /* Hardware Flip: Instant switch */
    gfx_device_flip();
    }


    /* Ensure interrupts are enabled so keyboard IRQ fires */
    __asm__ volatile("sti");

    /* Read from keyboard buffer (filled by interrupt handler directly) */
    char c;
    while ((c = keyboard_getc()) != 0) {
      /* Debug */
      char debug_buf[2] = {c, 0};
      print_serial("LS KEY: ");
      print_serial(debug_buf);
      print_serial("\n");

      /* Process the character */
      if (c == '\n' || c == '\r') {
        print_serial("LS: Checking password...\n");
        if (strcmp(password, global_config.lock_password) == 0) {
          print_serial("LS: SUCCESS!\n");

          lockscreen_active = 0;
          if (ls_frontbuffer) {
            kfree(ls_frontbuffer);
            ls_frontbuffer = 0;
          }

          extern void desktop_draw(void);
          desktop_draw(); // Loads clean wallpaper into desktop_buffer and backbuffer

          // Synchronize all 3 hardware VRAM pages with the clean desktop wallpaper
          // to immediately eliminate any stale blurred frames, old lockscreen UI, or ghost blocks
          extern int screen_pitch;
          int pitch_words = screen_pitch / 4;
          for (int page = 0; page < 3; page++) {
            uint32_t *vram = gfx_device_get_render_buffer();
            if (vram) {
              if (pitch_words == screen_width) {
                mmio_memcpy_wc(vram, backbuffer, (size_t)screen_width * screen_height * 4U);
              } else {
                for (int y = 0; y < screen_height; y++) {
                  mmio_memcpy_wc(&vram[y * pitch_words], &backbuffer[y * screen_width], (size_t)screen_width * 4U);
                }
              }
              gfx_device_flip();
            }
          }

          // All 3 VRAM pages are already synchronized with wallpaper. Clear force_full_redraw
          // so unlock icon zoom can use fast dirty-rect compositing at 60 FPS
          extern volatile int force_full_redraw;
          force_full_redraw = 0;

          extern void desktop_start_unlock_animation(void);
          desktop_start_unlock_animation();

          return;
        } else {
          wrong = 1;
          pw_len = 0;
          password[0] = 0;
        }
      } else if (c == '\b') {
        if (pw_len > 0)
          password[--pw_len] = 0;
        wrong = 0;
      } else if (c >= ' ' && c <= '~' && pw_len < 31) {
        password[pw_len++] = c;
        password[pw_len] = 0;
        wrong = 0;
      }
    }

    // Service USB xHCI event ring directly every frame so USB keyboards/mice work with zero latency
    extern uint64_t rust_xhci_handle_irq(const void *regs);
    rust_xhci_handle_irq(NULL);

    extern void usb_poll(void);
    usb_poll();

    extern void i2c_hid_poll(void);
    i2c_hid_poll();

    // PS/2 fallback: poll port 0x60/0x64 if hardware IRQ was masked/dropped
    uint8_t ps2_st = ls_inb(0x64);
    if (ps2_st & 0x01) {
      uint8_t b = ls_inb(0x60);
      if (ps2_st & 0x20) {
        extern void receive_mouse_byte(uint8_t byte);
        receive_mouse_byte(b);
      } else {
        extern void receive_keyboard_byte(uint8_t scancode);
        receive_keyboard_byte(b);
      }
    }

    // Process desktop messages (mouse movement, etc.)
    extern void desktop_process_messages(void);
    desktop_process_messages();

    // Yield CPU pipeline briefly instead of hard halting, keeping animations and polling active
    __asm__ volatile("sti; pause");
  }
}
