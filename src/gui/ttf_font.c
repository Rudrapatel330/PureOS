#include "ttf_font.h"
#include "../kernel/heap.h"
#include "../kernel/string.h"
#include "../kernel/window.h"
#include "../kernel/config.h"
#include <math.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#define STBTT_assert(x)
#define STBTT_ifloor(x) ((int)floor(x))
#define STBTT_iceil(x) ((int)ceil(x))
#define STBTT_sqrt(x) sqrt(x)
#define STBTT_pow(x,y) pow(x,y)
#define STBTT_fmod(x,y) fmod(x,y)
#define STBTT_cos(x) cos(x)
#define STBTT_sin(x) sin(x)
#define STBTT_acos(x) acos(x)
#define STBTT_asin(x) asin(x)
#define STBTT_fabs(x) fabs(x)
#define STBTT_malloc(x,u) kmalloc(x)
#define STBTT_free(x,u) kfree(x)

#include "../lib/stb_truetype.h"

static ttf_font_t fonts[TTF_MAX_FONTS];
static stbtt_fontinfo font_infos[TTF_MAX_FONTS];
static int default_font_slot = -1;

typedef struct {
  int valid;
  float scale;
  int gw, gh, gox, goy;
  int advance_px;
  unsigned char *bitmap;
} ttf_glyph_cache_entry_t;

static ttf_glyph_cache_entry_t g_glyph_cache[TTF_MAX_FONTS][128];

static void ttf_clear_slot_cache(int slot) {
  if (slot < 0 || slot >= TTF_MAX_FONTS) return;
  for (int c = 0; c < 128; c++) {
    if (g_glyph_cache[slot][c].valid) {
      if (g_glyph_cache[slot][c].bitmap) {
        kfree(g_glyph_cache[slot][c].bitmap);
        g_glyph_cache[slot][c].bitmap = 0;
      }
      g_glyph_cache[slot][c].valid = 0;
    }
  }
}

// Symbols from the embedded font in fonts.asm
extern uint8_t _binary_browser_font_otf_start[];
extern uint8_t _binary_browser_font_otf_end[];
extern uint8_t _binary_browser_font_otf_size[];

extern uint8_t _binary_fa_solid_ttf_start[];
extern uint8_t _binary_fa_solid_ttf_end[];
extern uint8_t _binary_fa_solid_ttf_size[];

void ttf_init(void) {
  for (int i = 0; i < TTF_MAX_FONTS; i++) {
    fonts[i].loaded = 0;
    fonts[i].data = 0;
    memset(&font_infos[i], 0, sizeof(stbtt_fontinfo));
    for (int c = 0; c < 128; c++) {
      g_glyph_cache[i][c].valid = 0;
      g_glyph_cache[i][c].bitmap = 0;
    }
  }
}

int ttf_load_font(const uint8_t *data, int data_len, int font_slot) {
  if (font_slot < 0 || font_slot >= TTF_MAX_FONTS) return -1;
  if (!data || data_len < 4) return -1;

  if (fonts[font_slot].loaded && fonts[font_slot].data && fonts[font_slot].data != data) {
    kfree(fonts[font_slot].data);
  }

  fonts[font_slot].data = (uint8_t *)kmalloc(data_len);
  if (!fonts[font_slot].data) {
    // If kmalloc fails, use the linked static binary data directly
    fonts[font_slot].data = (uint8_t *)data;
  } else {
    memcpy(fonts[font_slot].data, data, data_len);
  }
  fonts[font_slot].data_len = data_len;

  int offset = stbtt_GetFontOffsetForIndex(fonts[font_slot].data, 0);
  if (offset < 0) {
    fonts[font_slot].data = 0;
    return -1;
  }

  if (!stbtt_InitFont(&font_infos[font_slot], fonts[font_slot].data, offset)) {
    fonts[font_slot].data = 0;
    return -1;
  }

  fonts[font_slot].loaded = 1;
  fonts[font_slot].font_index = font_slot;
  fonts[font_slot].scale = 1.0f;

  int ascent, descent, line_gap;
  stbtt_GetFontVMetrics(&font_infos[font_slot], &ascent, &descent, &line_gap);
  fonts[font_slot].ascent = ascent;
  fonts[font_slot].descent = descent;
  fonts[font_slot].line_gap = line_gap;

  return 0;
}

int ttf_load_icon_font(void) {
  size_t font_size = (size_t)(_binary_fa_solid_ttf_end - _binary_fa_solid_ttf_start);
  if (font_size == 0) return -1;
  int slot = 1;
  int ret = ttf_load_font(_binary_fa_solid_ttf_start, (int)font_size, slot);
  if (ret == 0) {
    ttf_set_size(slot, 14.0f);
  }
  return ret;
}

int ttf_load_browser_font(void) {
  size_t font_size = (size_t)(_binary_browser_font_otf_end - _binary_browser_font_otf_start);
  if (font_size == 0) return -1;
  int slot = 0;
  int ret = ttf_load_font(_binary_browser_font_otf_start, (int)font_size, slot);
  if (ret == 0) {
    default_font_slot = slot;
    ttf_set_size(slot, 14.0f);
  }
  ttf_load_icon_font();
  return ret;
}

int ttf_get_default_font(void) {
  return default_font_slot;
}

void ttf_set_size(int font_slot, float size) {
  if (font_slot < 0 || font_slot >= TTF_MAX_FONTS || !fonts[font_slot].loaded)
    return;
  float new_scale = stbtt_ScaleForPixelHeight(&font_infos[font_slot], size);
  if (new_scale != fonts[font_slot].scale) {
    fonts[font_slot].scale = new_scale;
    ttf_clear_slot_cache(font_slot);
  }
}

// Helper to decode one UTF-8 codepoint and advance pointer
static inline uint32_t utf8_decode_codepoint(const char **p) {
  const unsigned char *s = (const unsigned char *)*p;
  if (!*s) return 0;

  uint32_t cp = 0;
  if ((*s & 0x80) == 0) {
    cp = *s++;
  } else if ((*s & 0xE0) == 0xC0) {
    if ((s[1] & 0xC0) == 0x80) {
      cp = ((*s & 0x1F) << 6) | (s[1] & 0x3F);
      s += 2;
    } else {
      cp = *s++;
    }
  } else if ((*s & 0xF0) == 0xE0) {
    if ((s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
      cp = ((*s & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
      s += 3;
    } else {
      cp = *s++;
    }
  } else if ((*s & 0xF8) == 0xF0) {
    if ((s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
      cp = ((*s & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
      s += 4;
    } else {
      cp = *s++;
    }
  } else {
    cp = *s++;
  }
  *p = (const char *)s;
  return cp;
}

static ttf_glyph_cache_entry_t *ttf_get_cached_glyph(int font_slot, uint32_t cp) {
  if (font_slot < 0 || font_slot >= TTF_MAX_FONTS || !fonts[font_slot].loaded)
    return 0;
  if (cp >= 128) return 0;

  ttf_glyph_cache_entry_t *entry = &g_glyph_cache[font_slot][cp];
  float cur_scale = fonts[font_slot].scale;

  if (entry->valid && entry->scale == cur_scale) {
    return entry;
  }

  if (entry->valid && entry->bitmap) {
    kfree(entry->bitmap);
    entry->bitmap = 0;
  }
  entry->valid = 0;
  entry->scale = cur_scale;

  if (cp == ' ') {
    entry->gw = 0;
    entry->gh = 0;
    entry->gox = 0;
    entry->goy = 0;
    entry->bitmap = 0;
    int space_px = (int)(fonts[font_slot].ascent * cur_scale * 0.45f + 0.5f);
    if (space_px < 6) space_px = 6;
    entry->advance_px = space_px;
    entry->valid = 1;
    return entry;
  }

  int glyph = stbtt_FindGlyphIndex(&font_infos[font_slot], cp);
  if (glyph == 0) {
    entry->gw = 0;
    entry->gh = 0;
    entry->gox = 0;
    entry->goy = 0;
    entry->bitmap = 0;
    entry->advance_px = (int)(cur_scale * 500.0f + 0.5f);
    entry->valid = 1;
    return entry;
  }

  int advance, lsb;
  stbtt_GetGlyphHMetrics(&font_infos[font_slot], glyph, &advance, &lsb);
  int char_w = (int)(advance * cur_scale + 0.5f);

  int gw = 0, gh = 0, gox = 0, goy = 0;
  unsigned char *bmp = stbtt_GetGlyphBitmap(&font_infos[font_slot],
    cur_scale, cur_scale, glyph, &gw, &gh, &gox, &goy);

  if (bmp && gw > 0 && gh > 0) {
    entry->bitmap = bmp;
    entry->gw = gw;
    entry->gh = gh;
    entry->gox = gox;
    entry->goy = goy;
    int min_adv = gox + gw + 1;
    if (char_w < min_adv) char_w = min_adv;
  } else {
    if (bmp) stbtt_FreeBitmap(bmp, 0);
    entry->bitmap = 0;
    entry->gw = 0;
    entry->gh = 0;
    entry->gox = 0;
    entry->goy = 0;
  }

  if (char_w <= 0 && cp != ' ') char_w = 1;
  entry->advance_px = char_w;

  entry->valid = 1;
  return entry;
}

int ttf_text_width_size_style(int font_slot, float font_size, const char *text, int bold) {
  if (font_slot < 0) font_slot = default_font_slot;
  if (font_slot < 0 || font_slot >= TTF_MAX_FONTS || !fonts[font_slot].loaded || !text)
    return strlen(text ? text : "") * 8;
  if (font_size <= 0.0f) font_size = 14.0f;
  ttf_set_size(font_slot, font_size);

  int is_bold = bold || (global_config.font_style == 1);
  int bold_thick = is_bold ? ((fonts[font_slot].scale * (float)fonts[font_slot].ascent >= 22.0f) ? 2 : 1) : 0;

  int total_w = 0;
  while (*text) {
    uint32_t cp = utf8_decode_codepoint(&text);
    if (cp == 0) break;

    ttf_glyph_cache_entry_t *entry = ttf_get_cached_glyph(font_slot, cp);
    if (entry) {
      total_w += entry->advance_px + (bold_thick > 0 ? bold_thick : 0);
      continue;
    }

    int cur_slot = font_slot;
    int glyph = stbtt_FindGlyphIndex(&font_infos[cur_slot], cp);
    if (glyph == 0 && cur_slot != 1 && fonts[1].loaded) {
      int icon_glyph = stbtt_FindGlyphIndex(&font_infos[1], cp);
      if (icon_glyph != 0) {
        cur_slot = 1;
        glyph = icon_glyph;
        ttf_set_size(1, font_size);
      }
    }
    if (glyph == 0) {
      if (cp == ' ') {
        int space_px = (int)(fonts[font_slot].ascent * fonts[font_slot].scale * 0.45f + 0.5f);
        if (space_px < 6) space_px = 6;
        total_w += space_px;
      } else {
        total_w += (int)(fonts[font_slot].scale * 500.0f + 0.5f);
      }
      continue;
    }

    int advance, lsb;
    stbtt_GetGlyphHMetrics(&font_infos[cur_slot], glyph, &advance, &lsb);
    int char_w = (int)(advance * fonts[cur_slot].scale + 0.5f);
    if (char_w <= 0 && cp != ' ') char_w = 1;
    total_w += char_w + (bold_thick > 0 ? bold_thick : 0);
  }
  return total_w;
}

int ttf_text_width(int font_slot, const char *text) {
  if (font_slot < 0) font_slot = default_font_slot;
  if (font_slot < 0 || font_slot >= TTF_MAX_FONTS || !fonts[font_slot].loaded) return strlen(text ? text : "") * 8;
  return ttf_text_width_size_style(font_slot, 14.0f, text, global_config.font_style);
}

int ttf_text_width_size(int font_slot, float font_size, const char *text) {
  return ttf_text_width_size_style(font_slot, font_size, text, global_config.font_style);
}

int ttf_font_height(int font_slot) {
  if (font_slot < 0 || font_slot >= TTF_MAX_FONTS || !fonts[font_slot].loaded)
    return 0;
  return (int)((fonts[font_slot].ascent - fonts[font_slot].descent) * fonts[font_slot].scale + 0.5f);
}

void ttf_render_text_clipped_style(int font_slot, const char *text, int x, int y,
                                   uint32_t *buffer, int buf_w, int buf_h, int min_y,
                                   uint32_t color, int bold) {
  if (font_slot < 0 || font_slot >= TTF_MAX_FONTS || !fonts[font_slot].loaded || !text || !buffer)
    return;

  int is_bold = bold || (global_config.font_style == 1);
  int bold_thick = is_bold ? ((fonts[font_slot].scale * (float)fonts[font_slot].ascent >= 22.0f) ? 2 : 1) : 0;

  int r = (color >> 16) & 0xFF;
  int g = (color >> 8) & 0xFF;
  int b = color & 0xFF;
  int cur_x = x;
  int ascent_px = (int)(fonts[font_slot].ascent * fonts[font_slot].scale + 0.5f);

  while (*text) {
    uint32_t cp = utf8_decode_codepoint(&text);
    if (cp == 0) break;

    ttf_glyph_cache_entry_t *entry = ttf_get_cached_glyph(font_slot, cp);
    if (entry) {
      if (entry->bitmap) {
        int draw_y = y + ascent_px + entry->goy;
        int gw = entry->gw;
        int gh = entry->gh;
        int gox = entry->gox;
        unsigned char *bitmap = entry->bitmap;

        for (int py = 0; py < gh; py++) {
          int sy = draw_y + py;
          if (sy < min_y || sy >= buf_h) continue;
          int row_dst = sy * buf_w;
          int row_src = py * gw;

          for (int px = 0; px < gw + bold_thick; px++) {
            int sx = cur_x + gox + px;
            if (sx < 0 || sx >= buf_w) continue;

            uint8_t alpha = 0;
            if (bold_thick == 0) {
              alpha = bitmap[row_src + px];
            } else {
              int a = 0;
              for (int d = 0; d <= bold_thick; d++) {
                int col = px - d;
                if (col >= 0 && col < gw) {
                  int s = bitmap[row_src + col];
                  if (s > 0) a = a + s - ((a * s) >> 8);
                }
              }
              alpha = (a > 255) ? 255 : (uint8_t)a;
            }

            if (alpha == 255) {
              buffer[row_dst + sx] = (0xFF << 24) | (r << 16) | (g << 8) | b;
            } else if (alpha > 0) {
              uint32_t dst = buffer[row_dst + sx];
              int dr = (dst >> 16) & 0xFF;
              int dg = (dst >> 8) & 0xFF;
              int db = dst & 0xFF;
              int inv_a = 255 - alpha;
              int nr = (r * alpha + dr * inv_a) / 255;
              int ng = (g * alpha + dg * inv_a) / 255;
              int nb = (b * alpha + db * inv_a) / 255;
              buffer[row_dst + sx] = (0xFF << 24) | (nr << 16) | (ng << 8) | nb;
            }
          }
        }
      }
      cur_x += entry->advance_px + (bold_thick > 0 ? bold_thick : 0);
      continue;
    }

    int cur_slot = font_slot;
    int glyph = stbtt_FindGlyphIndex(&font_infos[cur_slot], cp);
    if (glyph == 0 && cur_slot != 1 && fonts[1].loaded) {
      int icon_glyph = stbtt_FindGlyphIndex(&font_infos[1], cp);
      if (icon_glyph != 0) {
        cur_slot = 1;
        glyph = icon_glyph;
        if (fonts[font_slot].ascent > 0) {
          ttf_set_size(1, (fonts[font_slot].scale * (float)fonts[font_slot].ascent) / 0.85f);
        } else {
          ttf_set_size(1, 14.0f);
        }
      }
    }
    if (glyph == 0) {
      if (cp == ' ') {
        int space_px = (int)(fonts[font_slot].ascent * fonts[font_slot].scale * 0.45f + 0.5f);
        if (space_px < 6) space_px = 6;
        cur_x += space_px;
      } else {
        cur_x += (int)(fonts[font_slot].scale * 500.0f + 0.5f);
      }
      continue;
    }

    int advance, lsb;
    stbtt_GetGlyphHMetrics(&font_infos[cur_slot], glyph, &advance, &lsb);

    int gw, gh, gox, goy;
    unsigned char *bitmap = stbtt_GetGlyphBitmap(&font_infos[cur_slot],
      fonts[cur_slot].scale, fonts[cur_slot].scale, glyph, &gw, &gh, &gox, &goy);

    if (bitmap) {
      int draw_y = y + ascent_px + goy;
      for (int py = 0; py < gh; py++) {
        int sy = draw_y + py;
        if (sy < min_y || sy >= buf_h) continue;
        int row_dst = sy * buf_w;
        int row_src = py * gw;
        for (int px = 0; px < gw + bold_thick; px++) {
          int sx = cur_x + gox + px;
          if (sx >= 0 && sx < buf_w) {
            uint8_t alpha = 0;
            if (bold_thick == 0) {
              alpha = bitmap[row_src + px];
            } else {
              int a = 0;
              for (int d = 0; d <= bold_thick; d++) {
                int col = px - d;
                if (col >= 0 && col < gw) {
                  int s = bitmap[row_src + col];
                  if (s > 0) a = a + s - ((a * s) >> 8);
                }
              }
              alpha = (a > 255) ? 255 : (uint8_t)a;
            }

            if (alpha == 255) {
              buffer[row_dst + sx] = (0xFF << 24) | (r << 16) | (g << 8) | b;
            } else if (alpha > 0) {
              uint32_t dst = buffer[row_dst + sx];
              int dr = (dst >> 16) & 0xFF;
              int dg = (dst >> 8) & 0xFF;
              int db = dst & 0xFF;
              int inv_a = 255 - alpha;
              int nr = (r * alpha + dr * inv_a) / 255;
              int ng = (g * alpha + dg * inv_a) / 255;
              int nb = (b * alpha + db * inv_a) / 255;
              buffer[row_dst + sx] = (0xFF << 24) | (nr << 16) | (ng << 8) | nb;
            }
          }
        }
      }
      stbtt_FreeBitmap(bitmap, 0);
    }

    int char_w = (int)(advance * fonts[font_slot].scale + 0.5f);
    if (char_w <= 0 && cp != ' ') char_w = 1;
    cur_x += char_w + (bold_thick > 0 ? bold_thick : 0);
  }
}

void ttf_render_text_clipped(int font_slot, const char *text, int x, int y,
                             uint32_t *buffer, int buf_w, int buf_h, int min_y, uint32_t color) {
  ttf_render_text_clipped_style(font_slot, text, x, y, buffer, buf_w, buf_h, min_y, color, global_config.font_style);
}

void ttf_render_text(int font_slot, const char *text, int x, int y,
                     uint32_t *buffer, int buf_w, int buf_h, uint32_t color) {
  ttf_render_text_clipped_style(font_slot, text, x, y, buffer, buf_w, buf_h, 0, color, global_config.font_style);
}

void ttf_draw_text(void *win_ptr, int font_slot, int x, int y,
                   const char *text, uint32_t color) {
  if (font_slot < 0 || font_slot >= TTF_MAX_FONTS || !fonts[font_slot].loaded || !text || !win_ptr)
    return;

  window_t *w = (window_t *)win_ptr;

  int buf_w = w->surface_w > 0 ? w->surface_w : w->width;
  int buf_h = w->surface_h > 0 ? w->surface_h : w->height;
  int min_y = (!(w->flags & WINDOW_FLAG_NO_TITLEBAR) && !w->in_frame_render) ? 32 : 0;

  ttf_render_text_clipped_style(font_slot, text, x, y, w->surface, buf_w, buf_h, min_y, color, global_config.font_style);
}

int ttf_measure_text(const char *text, int font_size) {
  if (!text) return 0;
  if (default_font_slot < 0) return strlen(text) * 8;
  return ttf_text_width_size_style(default_font_slot, (float)font_size, text, global_config.font_style);
}

void ttf_draw_text_size_style(void *win_ptr, int font_slot, float font_size, int x, int y,
                              const char *text, uint32_t color, int bold) {
  if (!text || !win_ptr) return;
  if (font_slot < 0) font_slot = default_font_slot;
  if (font_slot < 0 || font_slot >= TTF_MAX_FONTS || !fonts[font_slot].loaded) {
    // Guaranteed fallback: never allow text to be invisible
    winmgr_draw_text((window_t *)win_ptr, x, y, text, color);
    return;
  }
  if (font_size <= 0.0f) font_size = 14.0f;
  ttf_set_size(font_slot, font_size);
  window_t *w = (window_t *)win_ptr;
  int buf_w = w->surface_w > 0 ? w->surface_w : w->width;
  int buf_h = w->surface_h > 0 ? w->surface_h : w->height;
  int min_y = (!(w->flags & WINDOW_FLAG_NO_TITLEBAR) && !w->in_frame_render) ? 32 : 0;
  ttf_render_text_clipped_style(font_slot, text, x, y, w->surface, buf_w, buf_h, min_y, color, bold);
}

void ttf_draw_text_size(void *win_ptr, int font_slot, float font_size, int x, int y,
                        const char *text, uint32_t color) {
  ttf_draw_text_size_style(win_ptr, font_slot, font_size, x, y, text, color, global_config.font_style);
}

int ttf_get_mono_cell_width(int font_slot, float font_size) {
  if (font_size <= 0.0f) font_size = 14.0f;
  int cell_w = (int)((font_size * 8.5f + 4.0f) / 16.0f);
  if (cell_w < 8) cell_w = 8;
  return cell_w;
}

int ttf_text_width_mono(const char *text, float font_size) {
  if (!text) return 0;
  int cell_w = ttf_get_mono_cell_width(default_font_slot, font_size);
  int count = 0;
  while (*text) {
    if (*text == '\t') count += 4;
    else count++;
    text++;
  }
  return count * cell_w;
}

void ttf_render_text_mono_clipped_style(int font_slot, const char *text, int x, int y,
                                        uint32_t *buffer, int buf_w, int buf_h, int min_y,
                                        uint32_t color, int bold) {
  if (font_slot < 0) font_slot = default_font_slot;
  if (font_slot < 0 || font_slot >= TTF_MAX_FONTS || !fonts[font_slot].loaded || !text || !buffer)
    return;

  int is_bold = bold || (global_config.font_style == 1);
  int bold_thick = is_bold ? ((fonts[font_slot].scale * (float)fonts[font_slot].ascent >= 22.0f) ? 2 : 1) : 0;

  float font_size = fonts[font_slot].scale * (float)(fonts[font_slot].ascent - fonts[font_slot].descent);
  int cell_w = ttf_get_mono_cell_width(font_slot, font_size);

  int r = (color >> 16) & 0xFF;
  int g = (color >> 8) & 0xFF;
  int b = color & 0xFF;
  int cur_x = x;
  int ascent_px = (int)(fonts[font_slot].ascent * fonts[font_slot].scale + 0.5f);

  while (*text) {
    uint32_t cp = utf8_decode_codepoint(&text);
    if (cp == 0) break;
    if (cp == '\n') break;

    if (cp == '\t') {
      cur_x += cell_w * 4;
      continue;
    }

    if (cp == ' ') {
      cur_x += cell_w;
      continue;
    }

    ttf_glyph_cache_entry_t *entry = ttf_get_cached_glyph(font_slot, cp);
    if (entry && entry->bitmap) {
      int gw = entry->gw;
      int gh = entry->gh;
      int draw_y = y + ascent_px + entry->goy;

      int total_gw = gw + bold_thick;
      int off_x = (cell_w - total_gw) / 2;
      if (off_x < 0) off_x = 0;

      unsigned char *bitmap = entry->bitmap;
      for (int py = 0; py < gh; py++) {
        int sy = draw_y + py;
        if (sy < min_y || sy >= buf_h) continue;
        int row_dst = sy * buf_w;
        int row_src = py * gw;

        for (int px = 0; px < gw + bold_thick; px++) {
          int sx = cur_x + off_x + px;
          if (sx < 0 || sx >= buf_w) continue;

          uint8_t alpha = 0;
          if (bold_thick == 0) {
            alpha = bitmap[row_src + px];
          } else {
            int a = 0;
            for (int d = 0; d <= bold_thick; d++) {
              int col = px - d;
              if (col >= 0 && col < gw) {
                int s = bitmap[row_src + col];
                if (s > 0) a = a + s - ((a * s) >> 8);
              }
            }
            alpha = (a > 255) ? 255 : (uint8_t)a;
          }

          if (alpha == 255) {
            buffer[row_dst + sx] = (0xFF << 24) | (r << 16) | (g << 8) | b;
          } else if (alpha > 0) {
            uint32_t dst = buffer[row_dst + sx];
            int dr = (dst >> 16) & 0xFF;
            int dg = (dst >> 8) & 0xFF;
            int db = dst & 0xFF;
            int inv_a = 255 - alpha;
            int nr = (r * alpha + dr * inv_a) / 255;
            int ng = (g * alpha + dg * inv_a) / 255;
            int nb = (b * alpha + db * inv_a) / 255;
            buffer[row_dst + sx] = (0xFF << 24) | (nr << 16) | (ng << 8) | nb;
          }
        }
      }
    }
    cur_x += cell_w;
  }
}

void ttf_draw_text_mono_size_style(void *win_ptr, int font_slot, float font_size, int x, int y,
                                   const char *text, uint32_t color, int bold) {
  if (!text || !win_ptr) return;
  if (font_slot < 0) font_slot = default_font_slot;
  if (font_slot < 0 || font_slot >= TTF_MAX_FONTS || !fonts[font_slot].loaded) {
    return;
  }
  if (font_size <= 0.0f) font_size = 14.0f;
  ttf_set_size(font_slot, font_size);
  window_t *w = (window_t *)win_ptr;
  int buf_w = w->surface_w > 0 ? w->surface_w : w->width;
  int buf_h = w->surface_h > 0 ? w->surface_h : w->height;
  int min_y = (!(w->flags & WINDOW_FLAG_NO_TITLEBAR) && !w->in_frame_render) ? 32 : 0;
  ttf_render_text_mono_clipped_style(font_slot, text, x, y, w->surface, buf_w, buf_h, min_y, color, bold);
}
