#include "ui_layout.h"
#include "string.h"

int ui_get_font_scale(void) {
    if (global_config.font_size == 1) return FONT_SCALE_LARGE;
    if (global_config.font_size == 2) return FONT_SCALE_XL;
    return FONT_SCALE_NORMAL;
}

extern int ttf_get_default_font(void);
extern int ttf_measure_text(const char *text, int font_size);
extern int ttf_text_width_size(int font_slot, float font_size, const char *text);
extern void ttf_draw_text_size(void *win_ptr, int font_slot, float font_size, int x, int y, const char *text, uint32_t color);

extern int font_get_width_16(unsigned char c);

int ui_measure_text_width(const char *text, int font_scale) {
    if (!text) return 0;
    int df = ttf_get_default_font();
    if (df >= 0) {
        return ttf_measure_text(text, font_scale);
    }
    int w = 0;
    while (*text) {
        unsigned char c = (unsigned char)*text++;
        if (c == ' ') {
            int space_w = (font_scale >= 10) ? ((7 * font_scale + 8) / 16) : ((font_scale * 3) / 4);
            if (space_w < 4) space_w = 4;
            w += space_w;
        } else {
            int cw = (font_scale >= 10) ? ((font_get_width_16(c) * font_scale + 8) / 16) : font_scale;
            if (cw < 1) cw = 1;
            w += cw + 1;
        }
    }
    return w;
}

int ui_measure_text_height(const char *text, int max_width, int font_scale) {
    if (!text || max_width <= 0) return 0;
    
    int line_height = font_scale + 4;
    int lines = 1;
    int current_w = 0;
    int df = ttf_get_default_font();
    
    const char *p = text;
    const char *last_space = 0;
    
    while (*p) {
        if (*p == '\n') {
            lines++;
            current_w = 0;
            last_space = 0;
        } else {
            if (*p == ' ') last_space = p;
            
            int cw = 0;
            if (df >= 0) {
                char temp[2] = {*p, 0};
                cw = ttf_text_width_size(df, (float)font_scale, temp);
            } else {
                if (font_scale >= 10) cw = (font_get_width_16((unsigned char)*p) * font_scale) / 16; 
                else cw = font_scale;
            }
            
            current_w += cw;
            if (current_w > max_width) {
                lines++;
                if (last_space) {
                    // Wrap at last space
                    p = last_space;
                    last_space = 0;
                }
                current_w = 0;
            }
        }
        p++;
    }
    
    return lines * line_height;
}

extern void winmgr_draw_char_scaled(window_t *win, int x, int y, char c, uint32_t color, int scale);

void ui_draw_text_scaled(window_t *win, int x, int y, const char *text, uint32_t color, int font_scale) {
    if (!win || !text) return;
    int df = ttf_get_default_font();
    if (df >= 0) {
        ttf_draw_text_size((void*)win, df, (float)font_scale, x, y, text, color);
        return;
    }
    int cur_x = x;
    while (*text) {
        if (*text == '\n') break;
        unsigned char c = (unsigned char)*text++;
        if (c == ' ') {
            int space_w = (font_scale >= 10) ? ((7 * font_scale + 8) / 16) : ((font_scale * 3) / 4);
            if (space_w < 4) space_w = 4;
            cur_x += space_w;
        } else {
            winmgr_draw_char_scaled(win, cur_x, y, c, color, font_scale);
            int cw = (font_scale >= 10) ? ((font_get_width_16(c) * font_scale + 8) / 16) : font_scale;
            if (cw < 1) cw = 1;
            cur_x += cw + 1;
        }
    }
}

void ui_draw_text_wrapped(window_t *win, int x, int y, int max_width, const char *text, uint32_t color, int font_scale) {
    if (!win || !text || max_width <= 0) return;
    
    int line_height = font_scale + 4;
    int cur_y = y;
    int df = ttf_get_default_font();
    
    const char *p = text;
    const char *last_space = 0;
    const char *line_start = text;
    
    int current_w = 0;
    
    while (*p) {
        if (*p == '\n') {
            // Draw current line
            char temp[256];
            int len = p - line_start;
            if (len > 255) len = 255;
            strncpy(temp, line_start, len);
            temp[len] = 0;
            ui_draw_text_scaled(win, x, cur_y, temp, color, font_scale);
            
            cur_y += line_height;
            line_start = p + 1;
            current_w = 0;
            last_space = 0;
        } else {
            if (*p == ' ') last_space = p;
            
            int cw = 0;
            if (df >= 0) {
                char temp[2] = {*p, 0};
                cw = ttf_text_width_size(df, (float)font_scale, temp);
            } else {
                if (font_scale >= 10) cw = (font_get_width_16((unsigned char)*p) * font_scale) / 16;
                else cw = font_scale;
            }
            current_w += cw;
            if (current_w > max_width) {
                // Wrap
                const char *wrap_point = last_space ? last_space : p;
                
                char temp[256];
                int len = wrap_point - line_start;
                if (len > 255) len = 255;
                strncpy(temp, line_start, len);
                temp[len] = 0;
                ui_draw_text_scaled(win, x, cur_y, temp, color, font_scale);
                
                cur_y += line_height;
                p = wrap_point;
                if (*p == ' ') p++; // Skip space at wrap
                line_start = p;
                current_w = 0;
                last_space = 0;
                continue; // Re-process p
            }
        }
        p++;
    }
    
    // Draw last line
    if (*line_start) {
        ui_draw_text_scaled(win, x, cur_y, line_start, color, font_scale);
    }
}
