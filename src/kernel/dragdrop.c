#include "dragdrop.h"
#include "screen.h"
#include "../gui/explorer_icons.h"
#include <string.h>

extern const uint8_t font8x8_basic[256][8];
extern void compositor_invalidate_rect(int x, int y, int w, int h);

file_drag_state_t g_file_drag;

static float s_anim_x = 0.0f;
static float s_anim_y = 0.0f;
static float s_anim_scale = 0.72f;
static int s_prev_card_x = 0;
static int s_prev_card_y = 0;
static int s_prev_card_w = 0;
static int s_prev_card_h = 0;

static void drag_blend_px(uint32_t *bb, int sw, int sh, int px, int py,
                          uint8_t r, uint8_t g, uint8_t b, uint8_t alpha) {
    if (px < 0 || px >= sw || py < 0 || py >= sh || alpha == 0)
        return;
    uint32_t bg = bb[py * sw + px];
    uint8_t br = (bg >> 16) & 0xFF;
    uint8_t bg_g = (bg >> 8) & 0xFF;
    uint8_t bb_c = bg & 0xFF;
    uint8_t nr = (uint8_t)(((uint32_t)r * alpha + (uint32_t)br * (255U - alpha)) / 255U);
    uint8_t ng = (uint8_t)(((uint32_t)g * alpha + (uint32_t)bg_g * (255U - alpha)) / 255U);
    uint8_t nb = (uint8_t)(((uint32_t)b * alpha + (uint32_t)bb_c * (255U - alpha)) / 255U);
    bb[py * sw + px] = 0xFF000000U | ((uint32_t)nr << 16) | ((uint32_t)ng << 8) | nb;
}

static void drag_fill_round_rect(uint32_t *bb, int sw, int sh,
                                 int x, int y, int w, int h, int rad,
                                 uint8_t r, uint8_t g, uint8_t b, uint8_t alpha) {
    for (int j = 0; j < h; j++) {
        int dy = 0;
        if (j < rad) dy = rad - 1 - j;
        else if (j >= h - rad) dy = j - (h - rad);
        for (int i = 0; i < w; i++) {
            int dx = 0;
            if (i < rad) dx = rad - 1 - i;
            else if (i >= w - rad) dx = i - (w - rad);
            if (dx * dx + dy * dy <= rad * rad) {
                drag_blend_px(bb, sw, sh, x + i, y + j, r, g, b, alpha);
            }
        }
    }
}

static void drag_draw_char(uint32_t *bb, int sw, int sh, int x, int y,
                           char c, uint8_t r, uint8_t g, uint8_t b, uint8_t alpha) {
    const uint8_t *glyph = font8x8_basic[(uint8_t)c];
    for (int j = 0; j < 8; j++) {
        for (int i = 0; i < 8; i++) {
            if (glyph[j] & (1 << (7 - i))) {
                drag_blend_px(bb, sw, sh, x + i, y + j, r, g, b, alpha);
            }
        }
    }
}

void file_drag_start(window_t *win, const char *path, const char *filename, int is_dir, int is_cut, int mx, int my) {
    g_file_drag.active = 1;
    strncpy(g_file_drag.source_path, path, sizeof(g_file_drag.source_path) - 1);
    g_file_drag.source_path[sizeof(g_file_drag.source_path) - 1] = 0;
    strncpy(g_file_drag.filename, filename, sizeof(g_file_drag.filename) - 1);
    g_file_drag.filename[sizeof(g_file_drag.filename) - 1] = 0;
    g_file_drag.phone_handle = 0;
    g_file_drag.is_dir = is_dir;
    g_file_drag.is_cut = is_cut;
    g_file_drag.source_win = win;
    g_file_drag.last_mx = mx;
    g_file_drag.last_my = my;
    s_anim_x = (float)mx;
    s_anim_y = (float)my;
    s_anim_scale = 0.72f;
    s_prev_card_x = mx - 12;
    s_prev_card_y = my - 12;
    s_prev_card_w = 210;
    s_prev_card_h = 56;
    compositor_invalidate_rect(s_prev_card_x, s_prev_card_y, s_prev_card_w, s_prev_card_h);
}

void file_drag_set_phone_handle(uint32_t handle) {
    g_file_drag.phone_handle = handle;
}

uint32_t file_drag_get_phone_handle(void) {
    return g_file_drag.phone_handle;
}

void file_drag_end(void) {
    if (g_file_drag.active) {
        if (s_prev_card_w > 0 && s_prev_card_h > 0) {
            compositor_invalidate_rect(s_prev_card_x - 4, s_prev_card_y - 4,
                                       s_prev_card_w + 12, s_prev_card_h + 12);
        }
    }
    g_file_drag.active = 0;
    g_file_drag.source_path[0] = 0;
    g_file_drag.filename[0] = 0;
    g_file_drag.phone_handle = 0;
    g_file_drag.source_win = 0;
}

int file_drag_is_active(void) {
    return g_file_drag.active;
}

void file_draw_drag_ghost(void) {
    if (!g_file_drag.active) return;

    extern int screen_width, screen_height;
    extern uint32_t *backbuffer;
    extern int mouse_x, mouse_y;

    /* Smooth spring-like follow and pop-in scale */
    s_anim_x += ((float)mouse_x - s_anim_x) * 0.48f;
    s_anim_y += ((float)mouse_y - s_anim_y) * 0.48f;
    s_anim_scale += (1.0f - s_anim_scale) * 0.35f;
    if (s_anim_scale > 0.995f) s_anim_scale = 1.0f;

    int cx = (int)(s_anim_x + 0.5f);
    int cy = (int)(s_anim_y + 0.5f);
    g_file_drag.last_mx = mouse_x;
    g_file_drag.last_my = mouse_y;

    char label[20];
    int fn_len = (int)strlen(g_file_drag.filename);
    if (fn_len <= 16) {
        strcpy(label, g_file_drag.filename);
    } else {
        memcpy(label, g_file_drag.filename, 13);
        label[13] = '.';
        label[14] = '.';
        label[15] = '.';
        label[16] = '\0';
        fn_len = 16;
    }

    int base_w = 54 + fn_len * 8;
    if (base_w < 120) base_w = 120;
    int card_w = (int)((float)base_w * s_anim_scale);
    int card_h = (int)(36.0f * s_anim_scale);
    if (card_w < 64) card_w = 64;
    if (card_h < 24) card_h = 24;

    int card_x = cx + 10;
    int card_y = cy + 8;
    if (card_x + card_w + 8 >= screen_width) card_x = cx - card_w - 8;
    if (card_y + card_h + 8 >= screen_height) card_y = cy - card_h - 8;
    if (card_x < 2) card_x = 2;
    if (card_y < 2) card_y = 2;

    /* Invalidate previous card area so smooth follow leaves zero trails */
    if (s_prev_card_w > 0 && s_prev_card_h > 0) {
        compositor_invalidate_rect(s_prev_card_x - 2, s_prev_card_y - 2,
                                   s_prev_card_w + 10, s_prev_card_h + 10);
    }

    /* Soft drop shadow + translucent rounded card */
    drag_fill_round_rect(backbuffer, screen_width, screen_height,
                         card_x + 3, card_y + 4, card_w, card_h, 9,
                         0, 0, 0, 72);
    drag_fill_round_rect(backbuffer, screen_width, screen_height,
                         card_x, card_y, card_w, card_h, 9,
                         28, 34, 46, 224);
    /* Crisp subtle highlight border on top edge */
    for (int i = 8; i < card_w - 8; i++) {
        drag_blend_px(backbuffer, screen_width, screen_height,
                      card_x + i, card_y, 255, 255, 255, 70);
    }

    /* Bilinear-sampled icon */
    int icon_size = (int)(22.0f * s_anim_scale);
    if (icon_size < 14) icon_size = 14;
    int icon_x = card_x + 8;
    int icon_y = card_y + (card_h - icon_size) / 2;
    const uint32_t *icon_data = g_file_drag.is_dir ? (const uint32_t *)icon_folder_48 : (const uint32_t *)icon_file_48;
    int src_size = 48;

    for (int j = 0; j < icon_size; j++) {
        int py = icon_y + j;
        if (py < 0 || py >= screen_height) continue;
        float fy = ((float)j + 0.5f) * (float)src_size / (float)icon_size - 0.5f;
        if (fy < 0.0f) fy = 0.0f;
        int y0 = (int)fy;
        int y1 = (y0 + 1 < src_size) ? (y0 + 1) : y0;
        float wy = fy - (float)y0;
        for (int i = 0; i < icon_size; i++) {
            int px = icon_x + i;
            if (px < 0 || px >= screen_width) continue;
            float fx = ((float)i + 0.5f) * (float)src_size / (float)icon_size - 0.5f;
            if (fx < 0.0f) fx = 0.0f;
            int x0 = (int)fx;
            int x1 = (x0 + 1 < src_size) ? (x0 + 1) : x0;
            float wx = fx - (float)x0;

            uint32_t p00 = icon_data[y0 * src_size + x0];
            uint32_t p10 = icon_data[y0 * src_size + x1];
            uint32_t p01 = icon_data[y1 * src_size + x0];
            uint32_t p11 = icon_data[y1 * src_size + x1];

            float a = ((1.0f - wx) * (1.0f - wy) * ((p00 >> 24) & 0xFF) +
                       wx * (1.0f - wy) * ((p10 >> 24) & 0xFF) +
                       (1.0f - wx) * wy * ((p01 >> 24) & 0xFF) +
                       wx * wy * ((p11 >> 24) & 0xFF));
            uint8_t fa = (uint8_t)(a * 0.92f);
            if (fa < 8) continue;

            float r = ((1.0f - wx) * (1.0f - wy) * ((p00 >> 16) & 0xFF) +
                       wx * (1.0f - wy) * ((p10 >> 16) & 0xFF) +
                       (1.0f - wx) * wy * ((p01 >> 16) & 0xFF) +
                       wx * wy * ((p11 >> 16) & 0xFF));
            float g = ((1.0f - wx) * (1.0f - wy) * ((p00 >> 8) & 0xFF) +
                       wx * (1.0f - wy) * ((p10 >> 8) & 0xFF) +
                       (1.0f - wx) * wy * ((p01 >> 8) & 0xFF) +
                       wx * wy * ((p11 >> 8) & 0xFF));
            float b = ((1.0f - wx) * (1.0f - wy) * (p00 & 0xFF) +
                       wx * (1.0f - wy) * (p10 & 0xFF) +
                       (1.0f - wx) * wy * (p01 & 0xFF) +
                       wx * wy * (p11 & 0xFF));
            drag_blend_px(backbuffer, screen_width, screen_height, px, py,
                          (uint8_t)r, (uint8_t)g, (uint8_t)b, fa);
        }
    }

    /* Filename text */
    int tx = icon_x + icon_size + 7;
    int ty = card_y + (card_h - 8) / 2;
    for (int k = 0; label[k]; k++) {
        drag_draw_char(backbuffer, screen_width, screen_height, tx + k * 8, ty,
                       label[k], 242, 246, 252, 245);
    }

    /* Small Copy (+) / Move (>) badge */
    int bx = card_x + card_w - 15;
    int by = card_y + (card_h - 12) / 2;
    if (g_file_drag.is_cut) {
        drag_fill_round_rect(backbuffer, screen_width, screen_height, bx, by, 11, 12, 3,
                             245, 158, 11, 235);
        drag_draw_char(backbuffer, screen_width, screen_height, bx + 2, by + 2,
                       '>', 255, 255, 255, 255);
    } else {
        drag_fill_round_rect(backbuffer, screen_width, screen_height, bx, by, 11, 12, 3,
                             59, 130, 246, 235);
        drag_draw_char(backbuffer, screen_width, screen_height, bx + 2, by + 2,
                       '+', 255, 255, 255, 255);
    }

    s_prev_card_x = card_x;
    s_prev_card_y = card_y;
    s_prev_card_w = card_w;
    s_prev_card_h = card_h;
    compositor_invalidate_rect(card_x - 2, card_y - 2, card_w + 10, card_h + 10);
}
