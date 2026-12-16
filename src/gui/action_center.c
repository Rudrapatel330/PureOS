#include "action_center.h"
#include "shellbar_color.h"
#include "../kernel/wm/compositor.h"
#include "../kernel/wm/window.h"
#include "../kernel/wm/anim.h"
#include "../kernel/wm/gfx_2d.h"
#include "../gui/font.h"
#include "../kernel/string.h"
#include "../drivers/sound/mp3.h"
#include "../apps/media/song_player.h"

// ─── Layout Constants ────────────────────────────────────────────────
#define AC_PANEL_W       700
#define AC_TARGET_H      400
#define AC_PANEL_Y       10
#define AC_RADIUS        16
#define AC_OVERSHOOT_H   570

#define AC_TAB_BAR_H     55      // Height of the top tab strip
#define AC_CONTENT_Y     (AC_PANEL_Y + AC_TAB_BAR_H)
#define AC_CONTENT_H     (AC_TARGET_H - AC_TAB_BAR_H)
#define AC_TAB_PILL_H    3       // Underline thickness
#define AC_TAB_PILL_R    2       // Underline corner radius

// ─── Trig Lookup Tables for 36 Radial Bars (scaled by 256) ───────────
static const int ac_cos36[36] = {
    256,  252,  240,  221,  196,  164,  128,   87,   44,
      0,  -44,  -87, -128, -164, -196, -221, -240, -252,
   -256, -252, -240, -221, -196, -164, -128,  -87,  -44,
      0,   44,   87,  128,  164,  196,  221,  240,  252
};
static const int ac_sin36[36] = {
      0,   44,   87,  128,  164,  196,  221,  240,  252,
    256,  252,  240,  221,  196,  164,  128,   87,   44,
      0,  -44,  -87, -128, -164, -196, -221, -240, -252,
   -256, -252, -240, -221, -196, -164, -128,  -87,  -44
};

static int ac_anim_ticks = 0;

// ─── Panel State ─────────────────────────────────────────────────────
int action_center_is_open = 0;
static int ac_last_btn = 0;

// Spring animation driving panel height 0 → target_h (open) or back (close)
static animation_t ac_anim;
static int ac_anim_initialized = 0;
static int is_opening = 0;

// ─── Tab State ───────────────────────────────────────────────────────
static int ac_current_tab = AC_TAB_MEDIA;   // Default to media tab
static int ac_prev_tab    = AC_TAB_MEDIA;

// Spring animation for the tab underline pill X position
static animation_t ac_pill_anim;
static int ac_pill_anim_initialized = 0;

// Spring animation for content horizontal slide
static animation_t ac_slide_anim;
static int ac_slide_anim_initialized = 0;

// ─── Media State ─────────────────────────────────────────────────────
static ac_media_info_t ac_media = {
    "MISSING",
    "Local Audio • PureOS",
    "PureOS Music",
    0,           // elapsed
    0,           // total
    0            // playing
};

// Fractional elapsed accumulator for sub-second precision
static float ac_media_elapsed_frac = 0.0f;

// Media button hover states (reserved for future hover effects)
// static int ac_hover_prev = 0;
// static int ac_hover_play = 0;
// static int ac_hover_next = 0;
// static int ac_hover_tab  = -1;

extern int screen_width;
extern int screen_height;

static int ac_panel_x(void) { return (screen_width - AC_PANEL_W) / 2; }

// ─── Color Helpers ───────────────────────────────────────────────────

static inline uint32_t ac_blend_col(uint32_t src, uint32_t dst, uint8_t alpha) {
    if (alpha >= 255) return src;
    if (alpha <= 0)   return dst;
    uint32_t inv = 255 - alpha;
    uint32_t r = (((src >> 16) & 0xFF) * alpha + ((dst >> 16) & 0xFF) * inv + 128) >> 8;
    uint32_t g = (((src >>  8) & 0xFF) * alpha + ((dst >>  8) & 0xFF) * inv + 128) >> 8;
    uint32_t b = (( src        & 0xFF) * alpha + ( dst        & 0xFF) * inv + 128) >> 8;
    return 0xFF000000 | (r << 16) | (g << 8) | b;
}

static inline uint32_t ac_darken(uint32_t col, int amount) {
    int r = ((col >> 16) & 0xFF) - amount; if (r < 0) r = 0;
    int g = ((col >>  8) & 0xFF) - amount; if (g < 0) g = 0;
    int b = ( col        & 0xFF) - amount; if (b < 0) b = 0;
    return 0xFF000000 | (r << 16) | (g << 8) | b;
}

static inline uint32_t ac_lighten(uint32_t col, int amount) {
    int r = ((col >> 16) & 0xFF) + amount; if (r > 255) r = 255;
    int g = ((col >>  8) & 0xFF) + amount; if (g > 255) g = 255;
    int b = ( col        & 0xFF) + amount; if (b > 255) b = 255;
    return 0xFF000000 | (r << 16) | (g << 8) | b;
}

// ─── Rounded Box (reusable) ─────────────────────────────────────────

static void ac_draw_rounded_box(uint32_t *buf, int rx, int ry, int rw, int rh, int r,
                                 uint32_t fill_col, uint32_t border_col,
                                 int clip_x, int clip_y, int clip_w, int clip_h) {
    if (rw <= 0 || rh <= 0 || !buf) return;
    int r2 = r * r;
    int r_inner = (r > 1) ? (r - 1) : 0;
    int r_inner2 = r_inner * r_inner;

    int x0 = rx < clip_x ? clip_x : rx;
    int y0 = ry < clip_y ? clip_y : ry;
    int x1 = (rx + rw) > (clip_x + clip_w) ? (clip_x + clip_w) : (rx + rw);
    int y1 = (ry + rh) > (clip_y + clip_h) ? (clip_y + clip_h) : (ry + rh);

    for (int y = y0; y < y1; y++) {
        int j = y - ry;
        uint32_t *row = &buf[y * screen_width];

        for (int x = x0; x < x1; x++) {
            int i = x - rx;
            int inside = 1;
            int is_edge = 0;

            if (i < r && j < r) {
                int dx = r - 1 - i, dy = r - 1 - j;
                int d2 = dx * dx + dy * dy;
                if (d2 > r2) inside = 0;
                else if (d2 >= r_inner2) is_edge = 1;
            } else if (i >= rw - r && j < r) {
                int dx = i - (rw - r), dy = r - 1 - j;
                int d2 = dx * dx + dy * dy;
                if (d2 > r2) inside = 0;
                else if (d2 >= r_inner2) is_edge = 1;
            } else if (i < r && j >= rh - r) {
                int dx = r - 1 - i, dy = j - (rh - r);
                int d2 = dx * dx + dy * dy;
                if (d2 > r2) inside = 0;
                else if (d2 >= r_inner2) is_edge = 1;
            } else if (i >= rw - r && j >= rh - r) {
                int dx = i - (rw - r), dy = j - (rh - r);
                int d2 = dx * dx + dy * dy;
                if (d2 > r2) inside = 0;
                else if (d2 >= r_inner2) is_edge = 1;
            } else {
                if (i == 0 || i == rw - 1 || j == 0 || j == rh - 1) is_edge = 1;
            }

            if (!inside) continue;

            if (is_edge && (border_col & 0xFF000000)) {
                row[x] = border_col | 0xFF000000;
            } else {
                row[x] = fill_col;
            }
        }
    }
}

// ─── Vector Icon Drawing ─────────────────────────────────────────────
// Uses the same P() / LINE_H() / LINE_V() macro technique as hudmenu.c

static void ac_draw_tab_icon(uint32_t *buf, int x, int y, int icon_id, uint32_t col,
                              int clip_x, int clip_y, int clip_w, int clip_h) {
    float scale = 1.0f;
    int bold = 1;

    #define P(dx, dy) do { \
        int _px = (x) + (int)((dx) * scale); \
        int _py = (y) + (int)((dy) * scale); \
        int b = bold ? 1 : 0; \
        for (int _sy = 0; _sy <= b; _sy++) { \
            for (int _sx = 0; _sx <= b; _sx++) { \
                int px = _px + _sx, py = _py + _sy; \
                if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h) \
                    buf[py * screen_width + px] = col; \
            } \
        } \
    } while(0)

    #define LINE_H(dx0, dx1, dy) do { \
        int _px0 = (x) + (int)((dx0) * scale); \
        int _px1 = (x) + (int)((dx1) * scale); \
        int _py = (y) + (int)((dy) * scale); \
        int b = bold ? 1 : 0; \
        for (int _px = _px0; _px <= _px1 + b; _px++) { \
            for (int _sy = 0; _sy <= b; _sy++) { \
                int px = _px, py = _py + _sy; \
                if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h) \
                    buf[py * screen_width + px] = col; \
            } \
        } \
    } while(0)

    #define LINE_V(dx, dy0, dy1) do { \
        int _px = (x) + (int)((dx) * scale); \
        int _py0 = (y) + (int)((dy0) * scale); \
        int _py1 = (y) + (int)((dy1) * scale); \
        int b = bold ? 1 : 0; \
        for (int _py = _py0; _py <= _py1 + b; _py++) { \
            for (int _sx = 0; _sx <= b; _sx++) { \
                int px = _px + _sx, py = _py; \
                if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h) \
                    buf[py * screen_width + px] = col; \
            } \
        } \
    } while(0)

    switch (icon_id) {
        case 0: {
            // Dashboard — 2×2 grid (⊞)
            // Top-left square
            LINE_H(0, 7, 0); LINE_H(0, 7, 7);
            LINE_V(0, 0, 7); LINE_V(7, 0, 7);
            // Top-right square
            LINE_H(10, 17, 0); LINE_H(10, 17, 7);
            LINE_V(10, 0, 7); LINE_V(17, 0, 7);
            // Bottom-left square
            LINE_H(0, 7, 10); LINE_H(0, 7, 17);
            LINE_V(0, 10, 17); LINE_V(7, 10, 17);
            // Bottom-right square
            LINE_H(10, 17, 10); LINE_H(10, 17, 17);
            LINE_V(10, 10, 17); LINE_V(17, 10, 17);
            break;
        }
        case 1: {
            // Media — Playlist / equalizer bars (≡♪)
            // Three horizontal bars (playlist icon)
            LINE_H(0, 4, 2);  LINE_H(7, 17, 2);
            LINE_H(0, 4, 8);  LINE_H(7, 17, 8);
            LINE_H(0, 4, 14); LINE_H(7, 17, 14);
            // Small dots on left side
            P(1, 1); P(2, 1); P(1, 3); P(2, 3);
            P(1, 7); P(2, 7); P(1, 9); P(2, 9);
            P(1, 13); P(2, 13); P(1, 15); P(2, 15);
            break;
        }
        case 2: {
            // Performance — circular gauge (↻)
            // Outer ring (approximated)
            LINE_H(5, 12, 0);
            P(3, 1); P(14, 1);
            P(2, 2); P(15, 2);
            P(1, 3); P(16, 3);
            LINE_V(0, 5, 12);
            LINE_V(17, 5, 12);
            P(1, 14); P(16, 14);
            P(2, 15); P(15, 15);
            P(3, 16); P(14, 16);
            LINE_H(5, 12, 17);
            // Needle pointing up-right
            P(9, 8); P(10, 7); P(11, 6); P(12, 5); P(13, 4);
            // Center dot
            P(8, 9); P(9, 9); P(8, 8);
            break;
        }
        case 3: {
            // Workspaces — connected nodes (∘∘)
            // Top-left node circle
            LINE_H(1, 4, 0); P(0, 1); P(5, 1);
            LINE_H(1, 4, 4); P(0, 3); P(5, 3);
            P(0, 2); P(5, 2);
            // Top-right node circle
            LINE_H(13, 16, 0); P(12, 1); P(17, 1);
            LINE_H(13, 16, 4); P(12, 3); P(17, 3);
            P(12, 2); P(17, 2);
            // Bottom-left node circle
            LINE_H(1, 4, 13); P(0, 14); P(5, 14);
            LINE_H(1, 4, 17); P(0, 16); P(5, 16);
            P(0, 15); P(5, 15);
            // Bottom-right node circle
            LINE_H(13, 16, 13); P(12, 14); P(17, 14);
            LINE_H(13, 16, 17); P(12, 16); P(17, 16);
            P(12, 15); P(17, 15);
            // Connecting lines
            LINE_H(6, 11, 2);    // Top horizontal
            LINE_H(6, 11, 15);   // Bottom horizontal
            LINE_V(3, 5, 12);    // Left vertical
            LINE_V(14, 5, 12);   // Right vertical
            break;
        }
        default: break;
    }

    #undef P
    #undef LINE_H
    #undef LINE_V
}

// ─── Media Control Icons ─────────────────────────────────────────────

static void ac_draw_media_icon(uint32_t *buf, int x, int y, int icon_id, uint32_t col,
                                float scale, int clip_x, int clip_y, int clip_w, int clip_h) {
    int bold = 1;

    #define MP(dx, dy) do { \
        int _px = (x) + (int)((dx) * scale); \
        int _py = (y) + (int)((dy) * scale); \
        int b = bold ? 1 : 0; \
        for (int _sy = 0; _sy <= b; _sy++) { \
            for (int _sx = 0; _sx <= b; _sx++) { \
                int px = _px + _sx, py = _py + _sy; \
                if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h) \
                    buf[py * screen_width + px] = col; \
            } \
        } \
    } while(0)

    #define ML_H(dx0, dx1, dy) do { \
        int _px0 = (x) + (int)((dx0) * scale); \
        int _px1 = (x) + (int)((dx1) * scale); \
        int _py = (y) + (int)((dy) * scale); \
        int b = bold ? 1 : 0; \
        for (int _px = _px0; _px <= _px1 + b; _px++) { \
            for (int _sy = 0; _sy <= b; _sy++) { \
                int px = _px, py = _py + _sy; \
                if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h) \
                    buf[py * screen_width + px] = col; \
            } \
        } \
    } while(0)

    #define ML_V(dx, dy0, dy1) do { \
        int _px = (x) + (int)((dx) * scale); \
        int _py0 = (y) + (int)((dy0) * scale); \
        int _py1 = (y) + (int)((dy1) * scale); \
        int b = bold ? 1 : 0; \
        for (int _py = _py0; _py <= _py1 + b; _py++) { \
            for (int _sx = 0; _sx <= b; _sx++) { \
                int px = _px + _sx, py = _py; \
                if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h) \
                    buf[py * screen_width + px] = col; \
            } \
        } \
    } while(0)

    switch (icon_id) {
        case 0: {
            // Previous (⏮) — vertical bar + left-pointing triangle
            ML_V(0, 0, 14);
            // Triangle pointing left
            MP(12, 0); MP(11, 1); MP(10, 2); MP(9, 3); MP(8, 4);
            MP(7, 5); MP(6, 6); MP(5, 7); MP(6, 8); MP(7, 9);
            MP(8, 10); MP(9, 11); MP(10, 12); MP(11, 13); MP(12, 14);
            // Fill the triangle body
            for (int dy = 0; dy <= 14; dy++) {
                int tip_x = 12 - ((dy <= 7) ? dy : (14 - dy));
                int _px0 = x + (int)(tip_x * scale);
                int _px1 = x + (int)(12 * scale);
                int _py  = y + (int)(dy * scale);
                for (int _px = _px0; _px <= _px1 + 1; _px++) {
                    for (int _sy = 0; _sy <= 1; _sy++) {
                        int px = _px, py = _py + _sy;
                        if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h)
                            buf[py * screen_width + px] = col;
                    }
                }
            }
            break;
        }
        case 1: {
            // Pause (⏸) — two vertical bars
            ML_V(2, 0, 16);
            ML_V(3, 0, 16);
            ML_V(9, 0, 16);
            ML_V(10, 0, 16);
            break;
        }
        case 2: {
            // Play (▶) — right-pointing triangle
            for (int dy = 0; dy <= 16; dy++) {
                int end_x = (dy <= 8) ? dy : (16 - dy);
                int _py = y + (int)(dy * scale);
                for (int dx = 0; dx <= end_x; dx++) {
                    int _px = x + (int)(dx * scale);
                    for (int _sy = 0; _sy <= 1; _sy++) {
                        for (int _sx = 0; _sx <= 1; _sx++) {
                            int px = _px + _sx, py = _py + _sy;
                            if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h)
                                buf[py * screen_width + px] = col;
                        }
                    }
                }
            }
            break;
        }
        case 3: {
            // Next (⏭) — right-pointing triangle + vertical bar
            // Triangle pointing right
            for (int dy = 0; dy <= 14; dy++) {
                int end_x = (dy <= 7) ? dy : (14 - dy);
                int _py = y + (int)(dy * scale);
                for (int dx = 0; dx <= end_x; dx++) {
                    int _px = x + (int)(dx * scale);
                    for (int _sy = 0; _sy <= 1; _sy++) {
                        for (int _sx = 0; _sx <= 1; _sx++) {
                            int px = _px + _sx, py = _py + _sy;
                            if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h)
                                buf[py * screen_width + px] = col;
                        }
                    }
                }
            }
            ML_V(12, 0, 14);
            break;
        }
        default: break;
    }

    #undef MP
    #undef ML_H
    #undef ML_V
}

// ─── Public API ──────────────────────────────────────────────────────

void action_center_set_media(const ac_media_info_t *info) {
    if (!info) return;
    // Copy fields
    for (int i = 0; i < 63 && info->title[i]; i++) ac_media.title[i] = info->title[i];
    ac_media.title[63] = 0;
    for (int i = 0; i < 63 && info->artist[i]; i++) ac_media.artist[i] = info->artist[i];
    ac_media.artist[63] = 0;
    for (int i = 0; i < 63 && info->album[i]; i++) ac_media.album[i] = info->album[i];
    ac_media.album[63] = 0;
    ac_media.elapsed_sec = info->elapsed_sec;
    ac_media.total_sec   = info->total_sec;
    ac_media.is_playing  = info->is_playing;
    ac_media_elapsed_frac = (float)info->elapsed_sec;
}

// ─── Toggle / Open / Close ───────────────────────────────────────────

void action_center_toggle(void) {
    extern void compositor_invalidate_rect(int x, int y, int w, int h);
    extern int ui_dirty;
    int px = ac_panel_x();

    if (!ac_anim_initialized) {
        anim_init(&ac_anim);
        ac_anim_initialized = 1;
    }

    if (!ac_pill_anim_initialized) {
        anim_init(&ac_pill_anim);
        ac_pill_anim.current_val = (float)ac_current_tab;
        ac_pill_anim_initialized = 1;
    }

    if (!ac_slide_anim_initialized) {
        anim_init(&ac_slide_anim);
        ac_slide_anim.current_val = 0.0f;
        ac_slide_anim_initialized = 1;
    }

    if (action_center_is_open) {
        // Close
        action_center_is_open = 0;
        is_opening = 0;
        anim_start_spring(&ac_anim, ac_anim.current_val, 0.0f, 900.0f, 45.0f);
    } else {
        // Open
        action_center_is_open = 1;
        is_opening = 1;
        anim_start_spring(&ac_anim, ac_anim.current_val, (float)AC_TARGET_H, 900.0f, 24.0f);
    }

    compositor_invalidate_rect(px - AC_RADIUS, AC_PANEL_Y,
                               AC_PANEL_W + AC_RADIUS * 2, AC_OVERSHOOT_H);
    ui_dirty = 1;
}

// ─── Mouse Handling ──────────────────────────────────────────────────

int action_center_handle_mouse(int mx, int my, int buttons) {
    int down_edge = (buttons & 1) && !(ac_last_btn & 1);
    ac_last_btn = buttons;

    int px = ac_panel_x();

    // Hitbox for toggle: Top edge spanning the full panel width
    int hitbox_x = px - 20;
    int hitbox_w = AC_PANEL_W + 40;
    int in_hitbox = (my < 32 && mx >= hitbox_x && mx < hitbox_x + hitbox_w);

    if (in_hitbox) {
        if (down_edge) {
            action_center_toggle();
            return 1;
        }
        return action_center_is_open;
    }

    if (action_center_is_open) {
        int cur_h = (int)ac_anim.current_val;
        int active_h = (cur_h > AC_TARGET_H) ? cur_h + 16 : AC_TARGET_H;

        if (mx >= px - AC_RADIUS && mx < px + AC_PANEL_W + AC_RADIUS && my >= 0 && my < AC_PANEL_Y + active_h) {
            // Inside the panel — handle tab clicks
            if (down_edge) {
                // Check tab bar area
                int tab_y0 = AC_PANEL_Y + 5;
                int tab_y1 = AC_PANEL_Y + AC_TAB_BAR_H;
                if (my >= tab_y0 && my < tab_y1) {
                    int tab_w = AC_PANEL_W / AC_TAB_COUNT;
                    int rel_x = mx - px;
                    if (rel_x >= 0 && rel_x < AC_PANEL_W) {
                        int clicked_tab = rel_x / tab_w;
                        if (clicked_tab >= 0 && clicked_tab < AC_TAB_COUNT && clicked_tab != ac_current_tab) {
                            ac_prev_tab = ac_current_tab;
                            ac_current_tab = clicked_tab;

                            // Animate pill to new tab
                            if (!ac_pill_anim_initialized) {
                                anim_init(&ac_pill_anim);
                                ac_pill_anim_initialized = 1;
                            }
                            anim_start_spring(&ac_pill_anim, ac_pill_anim.current_val,
                                              (float)ac_current_tab, 900.0f, 24.0f);

                            // Animate content slide
                            if (!ac_slide_anim_initialized) {
                                anim_init(&ac_slide_anim);
                                ac_slide_anim_initialized = 1;
                            }
                            float slide_dir = (ac_current_tab > ac_prev_tab) ? -1.0f : 1.0f;
                            anim_start_spring(&ac_slide_anim, slide_dir * (float)AC_PANEL_W * 0.15f,
                                              0.0f, 900.0f, 28.0f);

                            // Invalidate entire panel for redraw
                            extern void compositor_invalidate_rect(int x, int y, int w, int h);
                            extern int ui_dirty;
                            compositor_invalidate_rect(px - AC_RADIUS, AC_PANEL_Y,
                                                       AC_PANEL_W + AC_RADIUS * 2, AC_OVERSHOOT_H);
                            ui_dirty = 1;
                        }
                    }
                }

                // Check media controls (only in media tab)
                if (ac_current_tab == AC_TAB_MEDIA) {
                    int mid_x = px + 345;
                    int ctrl_y = AC_CONTENT_Y + 122;
                    int btn_cy = ctrl_y + 14;

                    // Play/Pause circular button (center)
                    int pdx = mx - mid_x;
                    int pdy = my - btn_cy;
                    if (pdx * pdx + pdy * pdy <= 22 * 22) {
                        if (song_player_is_active()) {
                            song_player_toggle_playback();
                        } else {
                            ac_media.is_playing = !ac_media.is_playing;
                        }
                        extern void compositor_invalidate_rect(int x, int y, int w, int h);
                        extern int ui_dirty;
                        compositor_invalidate_rect(px, AC_CONTENT_Y, AC_PANEL_W, AC_CONTENT_H);
                        ui_dirty = 1;
                    }
                    // Previous button
                    else if (mx >= mid_x - 70 && mx <= mid_x - 35 && my >= ctrl_y && my <= ctrl_y + 30) {
                        if (song_player_is_active()) {
                            song_player_play_prev();
                        } else {
                            ac_media.elapsed_sec = 0;
                            ac_media_elapsed_frac = 0.0f;
                        }
                        extern void compositor_invalidate_rect(int x, int y, int w, int h);
                        extern int ui_dirty;
                        compositor_invalidate_rect(px, AC_CONTENT_Y, AC_PANEL_W, AC_CONTENT_H);
                        ui_dirty = 1;
                    }
                    // Next button
                    else if (mx >= mid_x + 25 && mx <= mid_x + 65 && my >= ctrl_y && my <= ctrl_y + 30) {
                        if (song_player_is_active()) {
                            song_player_play_next();
                        } else {
                            ac_media.elapsed_sec = 0;
                            ac_media_elapsed_frac = 0.0f;
                        }
                        extern void compositor_invalidate_rect(int x, int y, int w, int h);
                        extern int ui_dirty;
                        compositor_invalidate_rect(px, AC_CONTENT_Y, AC_PANEL_W, AC_CONTENT_H);
                        ui_dirty = 1;
                    }

                    // Progress bar click-to-seek
                    int bar_w = 200;
                    int bar_x = mid_x - bar_w / 2;
                    int bar_y = AC_CONTENT_Y + 172;
                    if (mx >= bar_x && mx < bar_x + bar_w && my >= bar_y - 8 && my < bar_y + 16) {
                        float ratio = (float)(mx - bar_x) / (float)bar_w;
                        if (ratio < 0.0f) ratio = 0.0f;
                        if (ratio > 1.0f) ratio = 1.0f;
                        ac_media.elapsed_sec = (int)(ratio * (float)ac_media.total_sec);
                        ac_media_elapsed_frac = (float)ac_media.elapsed_sec;
                        extern void compositor_invalidate_rect(int x, int y, int w, int h);
                        extern int ui_dirty;
                        compositor_invalidate_rect(px, AC_CONTENT_Y, AC_PANEL_W, AC_CONTENT_H);
                        ui_dirty = 1;
                    }
                }
            }
            return 1;
        } else {
            // Mouse outside panel — close
            action_center_toggle();
            return 0;
        }
    }

    return 0;
}

// ─── State Queries ───────────────────────────────────────────────────

int action_center_is_active(void) {
    return action_center_is_open || ac_anim.active;
}

int action_center_is_animating(void) {
    if (ac_anim.active || ac_pill_anim.active || ac_slide_anim.active) return 1;
    // When Media tab is visible, keep ticking for realtime progress, visualizer pulse & bongo cat!
    if (action_center_is_open && ac_current_tab == AC_TAB_MEDIA) {
        return 1;
    }
    return 0;
}

void action_center_get_rect(int *x, int *y, int *w, int *h) {
    int px = ac_panel_x();
    int cur_h = (int)ac_anim.current_val;
    if (cur_h > AC_OVERSHOOT_H) cur_h = AC_OVERSHOOT_H;
    if (cur_h < 0) cur_h = 0;
    if (x) *x = px - AC_RADIUS;
    if (y) *y = AC_PANEL_Y;
    if (w) *w = AC_PANEL_W + AC_RADIUS * 2;
    if (h) *h = cur_h + 16;
}

// ─── Animation Tick ──────────────────────────────────────────────────

void action_center_tick_animation(float dt) {
    ac_anim_ticks++;
    int panel_x = ac_panel_x();
    int radius = AC_RADIUS;
    extern void compositor_invalidate_rect(int x, int y, int w, int h);
    extern int ui_dirty;

    // 1. Tick panel height animation
    if (ac_anim.active) {
        int old_h = (int)ac_anim.current_val;
        anim_tick(&ac_anim, dt);
        int new_h = (int)ac_anim.current_val;
        ui_dirty = 1;

        int max_h = (old_h > new_h) ? old_h : new_h;
        if (max_h > AC_OVERSHOOT_H) max_h = AC_OVERSHOOT_H;
        if (max_h < 0) max_h = 0;

        compositor_invalidate_rect(panel_x - radius, AC_PANEL_Y,
                                   AC_PANEL_W + radius * 2, max_h + 4);

        if (!ac_anim.active) {
            if (!action_center_is_open) {
                compositor_invalidate_rect(panel_x - radius, AC_PANEL_Y,
                                           AC_PANEL_W + radius * 2, AC_OVERSHOOT_H);
            } else {
                compositor_invalidate_rect(panel_x - radius, AC_PANEL_Y,
                                           AC_PANEL_W + radius * 2, AC_TARGET_H + 4);
            }
        }
    }

    // 2. Tick tab pill animation
    if (ac_pill_anim.active) {
        anim_tick(&ac_pill_anim, dt);
        compositor_invalidate_rect(panel_x, AC_PANEL_Y,
                                   AC_PANEL_W, AC_TAB_BAR_H + 4);
        ui_dirty = 1;
    }

    // 3. Tick content slide animation
    if (ac_slide_anim.active) {
        anim_tick(&ac_slide_anim, dt);
        compositor_invalidate_rect(panel_x, AC_CONTENT_Y,
                                   AC_PANEL_W, AC_CONTENT_H);
        ui_dirty = 1;
    }

    // 4. Real-time media sync & animation
    if (action_center_is_open && ac_current_tab == AC_TAB_MEDIA) {
        if (song_player_is_active()) {
            const char *sp_title = song_player_get_title();
            const char *sp_sub   = song_player_get_subtitle();
            int sp_playing       = song_player_get_is_playing();

            for (int i = 0; i < 63 && sp_title[i]; i++) ac_media.title[i] = sp_title[i];
            ac_media.title[sp_title ? (strlen(sp_title) < 63 ? strlen(sp_title) : 63) : 0] = 0;

            for (int i = 0; i < 63 && sp_sub[i]; i++) ac_media.artist[i] = sp_sub[i];
            ac_media.artist[sp_sub ? (strlen(sp_sub) < 63 ? strlen(sp_sub) : 63) : 0] = 0;

            strcpy(ac_media.album, "PureOS Music");
            ac_media.is_playing = sp_playing;

            uint32_t pos_ms = 0, dur_ms = 0;
            mp3_get_progress(&pos_ms, &dur_ms);
            ac_media.elapsed_sec = (int)(pos_ms / 1000);
            ac_media.total_sec   = (int)(dur_ms / 1000);

            // Invalidate content for buttery-smooth visualizer and bongo cat animations
            compositor_invalidate_rect(panel_x, AC_CONTENT_Y,
                                       AC_PANEL_W, AC_CONTENT_H);
            ui_dirty = 1;
        } else if (ac_media.is_playing) {
            ac_media_elapsed_frac += dt;
            int new_sec = (int)ac_media_elapsed_frac;
            if (new_sec != ac_media.elapsed_sec) {
                ac_media.elapsed_sec = new_sec;
                if (ac_media.total_sec > 0 && ac_media.elapsed_sec >= ac_media.total_sec) {
                    ac_media.elapsed_sec = 0;
                    ac_media_elapsed_frac = 0.0f;
                }
            }
            compositor_invalidate_rect(panel_x, AC_CONTENT_Y,
                                       AC_PANEL_W, AC_CONTENT_H);
            ui_dirty = 1;
        }
    }
}

// ─── Auxiliary Icons for Media Panel ─────────────────────────────────

static void ac_draw_cast_icon(uint32_t *buf, int x, int y, uint32_t col,
                              int clip_x, int clip_y, int clip_w, int clip_h) {
    // Mini screen rectangle with radio waves
    for (int i = 0; i < 14; i++) {
        int px = x + i, py1 = y, py2 = y + 10;
        if (px >= clip_x && px < clip_x + clip_w) {
            if (py1 >= clip_y && py1 < clip_y + clip_h) buf[py1 * screen_width + px] = col;
            if (py2 >= clip_y && py2 < clip_y + clip_h) buf[py2 * screen_width + px] = col;
        }
    }
    for (int j = 0; j < 10; j++) {
        int py = y + j, px = x + 13;
        if (py >= clip_y && py < clip_y + clip_h && px >= clip_x && px < clip_x + clip_w)
            buf[py * screen_width + px] = col;
    }
    // Mini cast arc in bottom-left
    for (int k = 0; k < 3; k++) {
        int px = x + 2 + k, py = y + 8 - k;
        if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h)
            buf[py * screen_width + px] = col;
    }
}

static void ac_draw_options_icon(uint32_t *buf, int x, int y, uint32_t col,
                                int clip_x, int clip_y, int clip_w, int clip_h) {
    // Trash / options icon
    for (int i = 0; i < 12; i++) {
        int px = x + i, py = y;
        if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h)
            buf[py * screen_width + px] = col;
    }
    for (int j = 0; j < 10; j++) {
        int py = y + 2 + j;
        int px1 = x + 2, px2 = x + 9;
        if (py >= clip_y && py < clip_y + clip_h) {
            if (px1 >= clip_x && px1 < clip_x + clip_w) buf[py * screen_width + px1] = col;
            if (px2 >= clip_x && px2 < clip_x + clip_w) buf[py * screen_width + px2] = col;
        }
    }
    for (int i = 2; i <= 9; i++) {
        int px = x + i, py = y + 11;
        if (px >= clip_x && px < clip_x + clip_w && py >= clip_y && py < clip_y + clip_h)
            buf[py * screen_width + px] = col;
    }
}

// ─── Content Drawing: Media Tab ──────────────────────────────────────

#define AC_ART_R 48
#define AC_ART_DIAM (AC_ART_R * 2 + 1)

static uint32_t ac_cover_cache[AC_ART_DIAM * AC_ART_DIAM];
static const uint32_t *ac_cover_cache_src = (const uint32_t *)1; // Force initial bake
static int ac_cover_cache_w = 0;
static int ac_cover_cache_h = 0;

static void ac_update_cover_cache(const uint32_t *cover_pixels, int cover_w, int cover_h) {
    if (cover_pixels == ac_cover_cache_src && cover_w == ac_cover_cache_w && cover_h == ac_cover_cache_h) {
        return; // Cache hit: already pre-rendered
    }
    ac_cover_cache_src = cover_pixels;
    ac_cover_cache_w = cover_w;
    ac_cover_cache_h = cover_h;

    for (int dy = -AC_ART_R; dy <= AC_ART_R; dy++) {
        int row_idx = (dy + AC_ART_R) * AC_ART_DIAM;
        for (int dx = -AC_ART_R; dx <= AC_ART_R; dx++) {
            int col_idx = dx + AC_ART_R;
            int dist2 = dx * dx + dy * dy;
            if (dist2 > AC_ART_R * AC_ART_R) {
                ac_cover_cache[row_idx + col_idx] = 0; // Mask out / transparent
                continue;
            }

            uint32_t col;
            if (cover_pixels && cover_w > 0 && cover_h > 0) {
                int sx = ((dx + AC_ART_R) * cover_w) / (2 * AC_ART_R);
                int sy = ((dy + AC_ART_R) * cover_h) / (2 * AC_ART_R);
                if (sx < 0) sx = 0;
                if (sx >= cover_w) sx = cover_w - 1;
                if (sy < 0) sy = 0;
                if (sy >= cover_h) sy = cover_h - 1;
                col = cover_pixels[sy * cover_w + sx];
            } else {
                if (dist2 < 6 * 6) {
                    col = 0xFFFFFFFF; // spindle hole
                } else if (dist2 < 16 * 16) {
                    col = 0xFF00B4DB; // cyan label
                } else if ((dist2 % 28) < 8) {
                    col = 0xFF282C38; // groove highlight
                } else {
                    col = 0xFF141720; // dark vinyl
                }
            }

            // Antialias outer ring
            if (dist2 >= (AC_ART_R - 1) * (AC_ART_R - 1)) {
                col = ac_blend_col(col, g_shellbar_color, 128);
            }
            ac_cover_cache[row_idx + col_idx] = col;
        }
    }
}

static void ac_draw_media_content(uint32_t *buffer, int px, int py, int pw, int content_h,
                                   int slide_x, int clip_x, int clip_y, int clip_w, int clip_h) {
    (void)pw;
    (void)content_h;

    uint32_t text_primary   = ac_darken(g_shellbar_border, 30);
    uint32_t text_secondary = g_shellbar_border;
    uint32_t accent_col     = ac_darken(g_shellbar_border, 10);
    uint32_t pill_bg_col    = ac_blend_col(g_shellbar_border, g_shellbar_color, 40);

    int base_x = px + slide_x;
    int base_y = py;

    // ── 1. Query real-time media state ──
    const char *title = ac_media.title;
    const char *artist = ac_media.artist;
    const char *album = ac_media.album;
    int is_playing = ac_media.is_playing;
    int elapsed_sec = ac_media.elapsed_sec;
    int total_sec = ac_media.total_sec;
    const uint32_t *cover_pixels = NULL;
    int cover_w = 0, cover_h = 0;

    if (song_player_is_active()) {
        const char *sp_t = song_player_get_title();
        if (sp_t && sp_t[0]) title = sp_t;
        const char *sp_s = song_player_get_subtitle();
        if (sp_s && sp_s[0]) artist = sp_s;
        album = "PureOS Music";
        is_playing = song_player_get_is_playing();
        song_player_get_cover(&cover_pixels, &cover_w, &cover_h);
        elapsed_sec = ac_media.elapsed_sec;
        total_sec   = ac_media.total_sec;
    }

    // ═══════════════════════════════════════════════════════════════════
    // LEFT: Circular Album Art + Radial Equalizer Sunburst
    // ═══════════════════════════════════════════════════════════════════
    int rad_cx = base_x + 120;
    int rad_cy = base_y + 155;
    int inner_r = 54;
    uint32_t bar_col = ac_blend_col(text_primary, accent_col, 180);

    // Radial Equalizer Bars
    for (int i = 0; i < 36; i++) {
        int pulse = 4;
        if (is_playing) {
            int wave = ac_sin36[(i * 3 + ac_anim_ticks * 3) % 36];
            pulse = 5 + (((wave + 256) * 14) >> 9);
        }
        int outer_r = inner_r + pulse;

        for (int r = inner_r; r <= outer_r; r++) {
            int bx = rad_cx + (r * ac_cos36[i]) / 256;
            int by = rad_cy + (r * ac_sin36[i]) / 256;
            if (bx >= clip_x && bx < clip_x + clip_w && by >= clip_y && by < clip_y + clip_h) {
                buffer[by * screen_width + bx] = bar_col;
                int bx2 = rad_cx + (r * ac_cos36[i] - ac_sin36[i] * 2) / 256;
                int by2 = rad_cy + (r * ac_sin36[i] + ac_cos36[i] * 2) / 256;
                if (bx2 >= clip_x && bx2 < clip_x + clip_w && by2 >= clip_y && by2 < clip_y + clip_h) {
                    buffer[by2 * screen_width + bx2] = bar_col;
                }
            }
        }
    }

    // Circular Album Art (Pre-rendered from cache — ultra-fast blit!)
    ac_update_cover_cache(cover_pixels, cover_w, cover_h);

    for (int dy = -AC_ART_R; dy <= AC_ART_R; dy++) {
        int cy = rad_cy + dy;
        if (cy < clip_y || cy >= clip_y + clip_h) continue;
        int row_idx = (dy + AC_ART_R) * AC_ART_DIAM;
        for (int dx = -AC_ART_R; dx <= AC_ART_R; dx++) {
            uint32_t col = ac_cover_cache[row_idx + (dx + AC_ART_R)];
            if (col == 0) continue; // Outside circular boundary
            int cx = rad_cx + dx;
            if (cx >= clip_x && cx < clip_x + clip_w) {
                buffer[cy * screen_width + cx] = col;
            }
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    // CENTER: Title, Subtitle, Category, Controls, Progress, Badge
    // ═══════════════════════════════════════════════════════════════════
    int mid_x = base_x + 345;

    // Track Title (Bold 18px, centered)
    const char *d_title = (title && title[0]) ? title : "No Media Playing";
    int tw = font_get_string_width(d_title, 18);
    int title_x = mid_x - tw / 2;
    font_draw_string_surface_clip(title_x, base_y + 40, d_title, text_primary,
                                  buffer, screen_width, screen_height, 18,
                                  clip_x, clip_y, clip_w, clip_h);
    font_draw_string_surface_clip(title_x + 1, base_y + 40, d_title, text_primary,
                                  buffer, screen_width, screen_height, 18,
                                  clip_x, clip_y, clip_w, clip_h);

    // Artist / Subtitle (14px, centered)
    const char *d_artist = (artist && artist[0]) ? artist : "Local Audio • PureOS";
    int sw = font_get_string_width(d_artist, 14);
    font_draw_string_surface_clip(mid_x - sw / 2, base_y + 68, d_artist, text_secondary,
                                  buffer, screen_width, screen_height, 14,
                                  clip_x, clip_y, clip_w, clip_h);

    // Category / Album (12px, centered)
    const char *d_album = (album && album[0]) ? album : "PureOS Music";
    int aw = font_get_string_width(d_album, 12);
    font_draw_string_surface_clip(mid_x - aw / 2, base_y + 90, d_album, text_secondary,
                                  buffer, screen_width, screen_height, 12,
                                  clip_x, clip_y, clip_w, clip_h);

    // Playback Controls
    int ctrl_y = base_y + 122;

    // Previous Button
    ac_draw_media_icon(buffer, mid_x - 55, ctrl_y + 4, 0, text_primary, 1.4f,
                       clip_x, clip_y, clip_w, clip_h);

    // Play/Pause Circular Button
    int btn_cx = mid_x;
    int btn_cy = ctrl_y + 14;
    int btn_r = 18;
    for (int dy = -btn_r; dy <= btn_r; dy++) {
        for (int dx = -btn_r; dx <= btn_r; dx++) {
            if (dx*dx + dy*dy > btn_r*btn_r) continue;
            int cy = btn_cy + dy;
            int cx = btn_cx + dx;
            if (cx >= clip_x && cx < clip_x + clip_w && cy >= clip_y && cy < clip_y + clip_h) {
                if (dx*dx + dy*dy >= (btn_r-2)*(btn_r-2))
                    buffer[cy * screen_width + cx] = text_primary;
                else
                    buffer[cy * screen_width + cx] = accent_col;
            }
        }
    }
    if (is_playing) {
        ac_draw_media_icon(buffer, btn_cx - 6, btn_cy - 8, 1, 0xFFFFFFFF, 1.0f,
                           clip_x, clip_y, clip_w, clip_h);
    } else {
        ac_draw_media_icon(buffer, btn_cx - 4, btn_cy - 8, 2, 0xFFFFFFFF, 1.0f,
                           clip_x, clip_y, clip_w, clip_h);
    }

    // Next Button
    ac_draw_media_icon(buffer, mid_x + 38, ctrl_y + 4, 3, text_primary, 1.4f,
                       clip_x, clip_y, clip_w, clip_h);

    // Progress Bar
    int bar_w = 200;
    int bar_x = mid_x - bar_w / 2;
    int bar_y = base_y + 172;
    int bar_h = 4;
    int bar_r = 2;

    // Track
    ac_draw_rounded_box(buffer, bar_x, bar_y, bar_w, bar_h, bar_r,
                        pill_bg_col, 0x00000000,
                        clip_x, clip_y, clip_w, clip_h);

    // Filled portion
    float progress = 0.0f;
    if (total_sec > 0) {
        progress = (float)elapsed_sec / (float)total_sec;
    }
    if (progress < 0.0f) progress = 0.0f;
    if (progress > 1.0f) progress = 1.0f;
    int fill_w = (int)(progress * (float)bar_w);
    if (fill_w > 0) {
        if (fill_w < bar_h) fill_w = bar_h;
        if (fill_w > bar_w) fill_w = bar_w;
        ac_draw_rounded_box(buffer, bar_x, bar_y, fill_w, bar_h, bar_r,
                            accent_col, 0x00000000,
                            clip_x, clip_y, clip_w, clip_h);
    }

    // Vertical Pill Scrubber Handle
    int scrub_w = 6;
    int scrub_h = 16;
    int scrub_x = bar_x + fill_w - scrub_w / 2;
    int scrub_y = bar_y - (scrub_h - bar_h) / 2;
    ac_draw_rounded_box(buffer, scrub_x, scrub_y, scrub_w, scrub_h, 3,
                        accent_col, 0x00000000,
                        clip_x, clip_y, clip_w, clip_h);

    // Timestamps
    char elapsed_str[16];
    char total_str[16];
    int e_min = elapsed_sec / 60;
    int e_sec = elapsed_sec % 60;
    int t_min = total_sec / 60;
    int t_sec = total_sec % 60;

    elapsed_str[0] = '0' + (e_min % 10);
    elapsed_str[1] = ':';
    elapsed_str[2] = '0' + (e_sec / 10);
    elapsed_str[3] = '0' + (e_sec % 10);
    elapsed_str[4] = 0;

    total_str[0] = '0' + (t_min % 10);
    total_str[1] = ':';
    total_str[2] = '0' + (t_sec / 10);
    total_str[3] = '0' + (t_sec % 10);
    total_str[4] = 0;

    font_draw_string_surface_clip(bar_x, bar_y + 10, elapsed_str, text_secondary,
                                  buffer, screen_width, screen_height, 11,
                                  clip_x, clip_y, clip_w, clip_h);

    int total_w_px = font_get_string_width(total_str, 11);
    font_draw_string_surface_clip(bar_x + bar_w - total_w_px, bar_y + 10, total_str, text_secondary,
                                  buffer, screen_width, screen_height, 11,
                                  clip_x, clip_y, clip_w, clip_h);

    // Bottom Badge & Mode Icons
    int badge_y = base_y + 215;

    // Cast icon
    ac_draw_cast_icon(buffer, mid_x - 70, badge_y + 4, text_secondary,
                      clip_x, clip_y, clip_w, clip_h);

    // Pill badge: Green dot + "Local Audio"
    int badge_w = 88;
    int badge_h = 24;
    int badge_x = mid_x - badge_w / 2;
    ac_draw_rounded_box(buffer, badge_x, badge_y, badge_w, badge_h, 12,
                        pill_bg_col, 0x00000000,
                        clip_x, clip_y, clip_w, clip_h);

    // Green Spotify / Music dot
    int dot_cx = badge_x + 14;
    int dot_cy = badge_y + 12;
    for (int dy = -4; dy <= 4; dy++) {
        for (int dx = -4; dx <= 4; dx++) {
            if (dx*dx + dy*dy <= 16) {
                int cx = dot_cx + dx, cy = dot_cy + dy;
                if (cx >= clip_x && cx < clip_x + clip_w && cy >= clip_y && cy < clip_y + clip_h)
                    buffer[cy * screen_width + cx] = 0xFF1DB954;
            }
        }
    }
    font_draw_string_surface_clip(badge_x + 23, badge_y + 6, "Local Audio", text_primary,
                                  buffer, screen_width, screen_height, 11,
                                  clip_x, clip_y, clip_w, clip_h);

    // Options icon
    ac_draw_options_icon(buffer, mid_x + 55, badge_y + 4, text_secondary,
                         clip_x, clip_y, clip_w, clip_h);

    // ═══════════════════════════════════════════════════════════════════
    // RIGHT: Animated Bongo Cat
    // ═══════════════════════════════════════════════════════════════════
    int cat_cx = base_x + 550;
    int cat_cy = base_y + 130;
    int table_y = base_y + 215;
    uint32_t cat_outline = ac_darken(text_primary, 40);
    uint32_t cat_white   = 0xFFFFFFFF;
    uint32_t pink_pad    = 0xFFFF9EAA;
    uint32_t red_impact  = 0xFFE04838;

    // Table line
    if (table_y >= clip_y && table_y < clip_y + clip_h) {
        int tx0 = cat_cx - 65 < clip_x ? clip_x : cat_cx - 65;
        int tx1 = cat_cx + 85 > clip_x + clip_w ? clip_x + clip_w : cat_cx + 85;
        uint32_t tbl_col = ac_blend_col(text_secondary, g_shellbar_color, 100);
        for (int tx = tx0; tx < tx1; tx++) {
            buffer[table_y * screen_width + tx] = tbl_col;
            if (table_y + 1 < clip_y + clip_h) buffer[(table_y + 1) * screen_width + tx] = tbl_col;
        }
    }

    // Cat body
    for (int dy = -42; dy <= 45; dy++) {
        int cy = cat_cy + dy;
        if (cy < clip_y || cy >= clip_y + clip_h || cy > table_y) continue;
        for (int dx = -40; dx <= 55; dx++) {
            int cx = cat_cx + dx;
            if (cx < clip_x || cx >= clip_x + clip_w) continue;

            int in_body = ((dx * dx * 100) / (45 * 45) + (dy * dy * 100) / (38 * 38)) <= 100;
            int in_slant = (dx >= -38 && dx <= 0 && dy >= 0 && dy <= 42);
            int in_lear = (dx >= -30 && dx <= -6 && dy >= -40 && dy <= -12 &&
                           (dy - (-40)) >= ((-6 - dx) * 12) / 10);
            int in_rear = (dx >= 20 && dx <= 44 && dy >= -38 && dy <= -8 &&
                           (dy - (-38)) >= ((dx - 20) * 11) / 10);

            if (in_body || in_slant || in_lear || in_rear) {
                int is_edge = 0;
                int d2 = (dx * dx * 100) / (45 * 45) + (dy * dy * 100) / (38 * 38);
                if (d2 >= 85 && d2 <= 100 && !in_lear && !in_rear) is_edge = 1;
                if (in_lear && (dy <= -37 || dx <= -27)) is_edge = 1;
                if (in_rear && (dy <= -35 || dx >= 41)) is_edge = 1;
                if (dx <= -36 && dy >= 20) is_edge = 1;

                buffer[cy * screen_width + cx] = is_edge ? cat_outline : cat_white;
            }
        }
    }

    // Cat Face: Eyes ^ ^ and Mouth :3
    int le_x = cat_cx - 6, le_y = cat_cy + 2;
    for (int t = -4; t <= 4; t++) {
        int ey = le_y - 3 + ((t < 0 ? -t : t) * 3) / 4;
        int ex = le_x + t;
        if (ex >= clip_x && ex < clip_x + clip_w && ey >= clip_y && ey < clip_y + clip_h) {
            buffer[ey * screen_width + ex] = cat_outline;
            buffer[(ey + 1) * screen_width + ex] = cat_outline;
        }
    }
    int re_x = cat_cx + 22, re_y = cat_cy;
    for (int t = -4; t <= 4; t++) {
        int ey = re_y - 3 + ((t < 0 ? -t : t) * 3) / 4;
        int ex = re_x + t;
        if (ex >= clip_x && ex < clip_x + clip_w && ey >= clip_y && ey < clip_y + clip_h) {
            buffer[ey * screen_width + ex] = cat_outline;
            buffer[(ey + 1) * screen_width + ex] = cat_outline;
        }
    }
    int m_x = cat_cx + 8, m_y = cat_cy + 14;
    for (int t = -6; t <= 6; t++) {
        int my_offset = (t == -3 || t == 3) ? 2 : ((t == 0) ? 0 : 1);
        int mx_pos = m_x + t;
        int my_pos = m_y + my_offset;
        if (mx_pos >= clip_x && mx_pos < clip_x + clip_w && my_pos >= clip_y && my_pos < clip_y + clip_h) {
            buffer[my_pos * screen_width + mx_pos] = cat_outline;
        }
    }
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -3; dx <= 3; dx++) {
            int cx1 = cat_cx - 14 + dx, cy1 = cat_cy + 10 + dy;
            int cx2 = cat_cx + 32 + dx, cy2 = cat_cy + 8 + dy;
            if (cx1 >= clip_x && cx1 < clip_x + clip_w && cy1 >= clip_y && cy1 < clip_y + clip_h)
                buffer[cy1 * screen_width + cx1] = ac_blend_col(0xFFFFB5B5, cat_white, 160);
            if (cx2 >= clip_x && cx2 < clip_x + clip_w && cy2 >= clip_y && cy2 < clip_y + clip_h)
                buffer[cy2 * screen_width + cx2] = ac_blend_col(0xFFFFB5B5, cat_white, 160);
        }
    }

    // Paws & Bongo Animation
    int tap_state = is_playing ? ((ac_anim_ticks / 10) % 2) : 0;
    int lpaw_down = (!is_playing) || (tap_state == 0);
    int rpaw_down = (!is_playing) || (tap_state == 1);

    // Left Paw
    int lpx = cat_cx - 22;
    int lpy = lpaw_down ? (table_y - 7) : (table_y - 20);
    for (int dy = -7; dy <= 7; dy++) {
        for (int dx = -12; dx <= 12; dx++) {
            if (dx*dx * 49 + dy*dy * 144 <= 49 * 144) {
                int cx = lpx + dx, cy = lpy + dy;
                if (cx >= clip_x && cx < clip_x + clip_w && cy >= clip_y && cy < clip_y + clip_h) {
                    int is_edge = (dx*dx * 49 + dy*dy * 144 >= 36 * 144);
                    buffer[cy * screen_width + cx] = is_edge ? cat_outline : cat_white;
                }
            }
        }
    }
    for (int dy = -3; dy <= 3; dy++) {
        for (int dx = -5; dx <= 5; dx++) {
            if (dx*dx * 9 + dy*dy * 25 <= 225) {
                int cx = lpx + dx, cy = lpy + dy;
                if (cx >= clip_x && cx < clip_x + clip_w && cy >= clip_y && cy < clip_y + clip_h)
                    buffer[cy * screen_width + cx] = pink_pad;
            }
        }
    }
    if (is_playing && tap_state == 0) {
        for (int k = 0; k < 3; k++) {
            int sx = lpx - 14 - k * 4;
            int sy = table_y - 2 - k * 6;
            for (int len = 0; len < 5; len++) {
                int cx = sx - len, cy = sy - len / 2;
                if (cx >= clip_x && cx < clip_x + clip_w && cy >= clip_y && cy < clip_y + clip_h)
                    buffer[cy * screen_width + cx] = red_impact;
            }
        }
    }

    // Right Paw
    int rpx = cat_cx + 26;
    int rpy = rpaw_down ? (table_y - 7) : (table_y - 20);
    for (int dy = -7; dy <= 7; dy++) {
        for (int dx = -12; dx <= 12; dx++) {
            if (dx*dx * 49 + dy*dy * 144 <= 49 * 144) {
                int cx = rpx + dx, cy = rpy + dy;
                if (cx >= clip_x && cx < clip_x + clip_w && cy >= clip_y && cy < clip_y + clip_h) {
                    int is_edge = (dx*dx * 49 + dy*dy * 144 >= 36 * 144);
                    buffer[cy * screen_width + cx] = is_edge ? cat_outline : cat_white;
                }
            }
        }
    }
    for (int dy = -3; dy <= 3; dy++) {
        for (int dx = -5; dx <= 5; dx++) {
            if (dx*dx * 9 + dy*dy * 25 <= 225) {
                int cx = rpx + dx, cy = rpy + dy;
                if (cx >= clip_x && cx < clip_x + clip_w && cy >= clip_y && cy < clip_y + clip_h)
                    buffer[cy * screen_width + cx] = pink_pad;
            }
        }
    }
    if (is_playing && tap_state == 1) {
        for (int k = 0; k < 3; k++) {
            int sx = rpx + 14 + k * 4;
            int sy = table_y - 2 - k * 6;
            for (int len = 0; len < 5; len++) {
                int cx = sx + len, cy = sy - len / 2;
                if (cx >= clip_x && cx < clip_x + clip_w && cy >= clip_y && cy < clip_y + clip_h)
                    buffer[cy * screen_width + cx] = red_impact;
            }
        }
    }
}

// ─── Content Drawing: Stub Tabs ──────────────────────────────────────

static void ac_draw_stub_content(uint32_t *buffer, int px, int py, int pw, int content_h,
                                  int slide_x, const char *label,
                                  int clip_x, int clip_y, int clip_w, int clip_h) {
    uint32_t text_col = g_shellbar_border;
    int tw = font_get_string_width(label, 20);
    int tx = px + slide_x + (pw - tw) / 2;
    int ty = py + content_h / 2 - 10;
    font_draw_string_surface_clip(tx, ty, label, text_col,
                                  buffer, screen_width, screen_height, 20,
                                  clip_x, clip_y, clip_w, clip_h);
}

// ─── Main Draw ───────────────────────────────────────────────────────

void action_center_draw(uint32_t *buffer, int clip_x, int clip_y, int clip_w, int clip_h) {
    if (!action_center_is_open && !ac_anim.active) return;

    int current_h = (int)ac_anim.current_val;
    if (current_h <= 0) return;

    int panel_x = ac_panel_x();
    int radius = AC_RADIUS;
    uint32_t bg_col = g_shellbar_color;

    int draw_h = current_h;
    if (draw_h > AC_OVERSHOOT_H) draw_h = AC_OVERSHOOT_H;
    int actual_y = AC_PANEL_Y;

    extern int fast_sqrt(int val);
    extern void simd_fill_32(uint32_t *dest, uint32_t value, size_t count);

    int clip_x2 = clip_x + clip_w;
    int clip_y2 = clip_y + clip_h;

    int start_y = actual_y;
    if (start_y < clip_y) start_y = clip_y;
    int end_y = actual_y + draw_h;
    if (end_y > clip_y2) end_y = clip_y2;

    int corner_thresh_y = actual_y + draw_h - 1 - radius;

    // ── Draw Panel Background ──
    for (int y = start_y; y < end_y; y++) {
        if (y < AC_PANEL_Y) continue;

        if (y <= corner_thresh_y) {
            // Straight body rows
            if (panel_x >= clip_x && panel_x < clip_x2) {
                uint32_t c = (y >= AC_PANEL_Y + radius) ? g_shellbar_border : bg_col;
                buffer[y * screen_width + panel_x] = c;
            }

            int mid_x0 = panel_x + 1;
            int mid_x1 = panel_x + AC_PANEL_W - 1;
            if (mid_x0 < clip_x) mid_x0 = clip_x;
            if (mid_x1 > clip_x2) mid_x1 = clip_x2;
            if (mid_x1 > mid_x0) {
                simd_fill_32(&buffer[y * screen_width + mid_x0], bg_col, mid_x1 - mid_x0);
            }

            int rx = panel_x + AC_PANEL_W - 1;
            if (rx >= clip_x && rx < clip_x2) {
                uint32_t c = (y >= AC_PANEL_Y + radius) ? g_shellbar_border : bg_col;
                buffer[y * screen_width + rx] = c;
            }
        } else {
            // Bottom rounded corner rows
            int dy = y - (actual_y + draw_h - 1 - radius);

            int lx_start = panel_x;
            int lx_end = panel_x + radius;
            if (lx_start < clip_x) lx_start = clip_x;
            if (lx_end > clip_x2) lx_end = clip_x2;
            for (int x = lx_start; x < lx_end; x++) {
                int dx = (panel_x + radius) - x;
                int dist = fast_sqrt(dx * dx + dy * dy);
                if (dist > radius) continue;
                buffer[y * screen_width + x] = (dist == radius) ? g_shellbar_border : bg_col;
            }

            int mid_x0 = panel_x + radius;
            int mid_x1 = panel_x + AC_PANEL_W - 1 - radius;
            if (mid_x0 < clip_x) mid_x0 = clip_x;
            if (mid_x1 > clip_x2) mid_x1 = clip_x2;
            if (mid_x1 > mid_x0) {
                uint32_t c = (y == actual_y + draw_h - 1) ? g_shellbar_border : bg_col;
                simd_fill_32(&buffer[y * screen_width + mid_x0], c, mid_x1 - mid_x0);
            }

            int rx_start = panel_x + AC_PANEL_W - 1 - radius;
            int rx_end = panel_x + AC_PANEL_W;
            if (rx_start < clip_x) rx_start = clip_x;
            if (rx_end > clip_x2) rx_end = clip_x2;
            for (int x = rx_start; x < rx_end; x++) {
                int dx = x - (panel_x + AC_PANEL_W - 1 - radius);
                int dist = fast_sqrt(dx * dx + dy * dy);
                if (dist > radius) continue;
                buffer[y * screen_width + x] = (dist == radius) ? g_shellbar_border : bg_col;
            }
        }
    }

    // ── Draw Inverted Corners at Top ──
    for (int y = AC_PANEL_Y; y < AC_PANEL_Y + radius; y++) {
        if (y >= AC_PANEL_Y + current_h) continue;
        if (y < clip_y || y >= clip_y + clip_h) continue;

        // Left inverted corner
        for (int x = panel_x - radius; x < panel_x; x++) {
            if (x < clip_x || x >= clip_x + clip_w) continue;
            int dx = x - (panel_x - radius);
            int dy_inv = y - (AC_PANEL_Y + radius);
            int dist = fast_sqrt(dx*dx + dy_inv*dy_inv);
            if (dist > radius) {
                buffer[y * screen_width + x] = bg_col;
            } else if (dist == radius) {
                buffer[y * screen_width + x] = g_shellbar_border;
            }
        }

        // Right inverted corner
        for (int x = panel_x + AC_PANEL_W; x < panel_x + AC_PANEL_W + radius; x++) {
            if (x < clip_x || x >= clip_x + clip_w) continue;
            int dx = x - (panel_x + AC_PANEL_W + radius);
            int dy_inv = y - (AC_PANEL_Y + radius);
            int dist = fast_sqrt(dx*dx + dy_inv*dy_inv);
            if (dist > radius) {
                buffer[y * screen_width + x] = bg_col;
            } else if (dist == radius) {
                buffer[y * screen_width + x] = g_shellbar_border;
            }
        }
    }

    // ── Only draw tab bar + content if panel is tall enough ──
    if (current_h < AC_TAB_BAR_H) return;

    // ═══════════════════════════════════════════════════════════════════
    // TAB BAR
    // ═══════════════════════════════════════════════════════════════════
    static const char *tab_labels[AC_TAB_COUNT] = {
        "Dashboard", "Media", "Performance", "Workspaces"
    };

    int tab_w = AC_PANEL_W / AC_TAB_COUNT;
    uint32_t text_inactive = ac_blend_col(g_shellbar_border, g_shellbar_color, 160);
    uint32_t text_active   = ac_darken(g_shellbar_border, 30);

    for (int i = 0; i < AC_TAB_COUNT; i++) {
        int tx = panel_x + i * tab_w;
        int ty = AC_PANEL_Y + 6;

        // Icon centered in tab slot
        int icon_x = tx + (tab_w - 18) / 2;
        int icon_y = ty + 2;
        uint32_t icon_col = (i == ac_current_tab) ? text_active : text_inactive;

        ac_draw_tab_icon(buffer, icon_x, icon_y, i, icon_col,
                         clip_x, clip_y, clip_w, clip_h);

        // Label centered below icon
        uint32_t label_col = (i == ac_current_tab) ? text_active : text_inactive;
        int lw = font_get_string_width(tab_labels[i], 11);
        int lx = tx + (tab_w - lw) / 2;
        int ly = ty + 26;
        font_draw_string_surface_clip(lx, ly, tab_labels[i], label_col,
                                      buffer, screen_width, screen_height, 11,
                                      clip_x, clip_y, clip_w, clip_h);
    }

    // ── Animated Underline Pill ──
    float pill_pos = ac_pill_anim_initialized ? ac_pill_anim.current_val : (float)ac_current_tab;
    int pill_x = panel_x + (int)(pill_pos * (float)tab_w) + tab_w / 4;
    int pill_w = tab_w / 2;
    int pill_y = AC_PANEL_Y + AC_TAB_BAR_H - AC_TAB_PILL_H - 2;

    ac_draw_rounded_box(buffer, pill_x, pill_y, pill_w, AC_TAB_PILL_H, AC_TAB_PILL_R,
                        text_active, 0x00000000,
                        clip_x, clip_y, clip_w, clip_h);

    // ── Separator line below tab bar ──
    {
        uint32_t sep_col = ac_blend_col(g_shellbar_border, g_shellbar_color, 50);
        int sep_y = AC_PANEL_Y + AC_TAB_BAR_H - 1;
        if (sep_y >= clip_y && sep_y < clip_y + clip_h) {
            int sx0 = panel_x + 16;
            int sx1 = panel_x + AC_PANEL_W - 16;
            if (sx0 < clip_x) sx0 = clip_x;
            if (sx1 > clip_x + clip_w) sx1 = clip_x + clip_w;
            for (int sx = sx0; sx < sx1; sx++) {
                buffer[sep_y * screen_width + sx] = sep_col;
            }
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    // CONTENT AREA
    // ═══════════════════════════════════════════════════════════════════
    if (current_h < AC_TAB_BAR_H + 20) return;

    int content_y = AC_CONTENT_Y;
    int content_h = draw_h - AC_TAB_BAR_H;
    if (content_h <= 0) return;

    int slide_x = ac_slide_anim_initialized ? (int)ac_slide_anim.current_val : 0;

    switch (ac_current_tab) {
        case AC_TAB_DASHBOARD:
            ac_draw_stub_content(buffer, panel_x, content_y, AC_PANEL_W, content_h,
                                 slide_x, "Dashboard",
                                 clip_x, clip_y, clip_w, clip_h);
            break;
        case AC_TAB_MEDIA:
            ac_draw_media_content(buffer, panel_x, content_y, AC_PANEL_W, content_h,
                                  slide_x, clip_x, clip_y, clip_w, clip_h);
            break;
        case AC_TAB_PERFORMANCE:
            ac_draw_stub_content(buffer, panel_x, content_y, AC_PANEL_W, content_h,
                                 slide_x, "Performance",
                                 clip_x, clip_y, clip_w, clip_h);
            break;
        case AC_TAB_WORKSPACES:
            ac_draw_stub_content(buffer, panel_x, content_y, AC_PANEL_W, content_h,
                                 slide_x, "Workspaces",
                                 clip_x, clip_y, clip_w, clip_h);
            break;
        default: break;
    }
}
