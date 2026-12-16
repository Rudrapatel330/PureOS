#include "notification.h"
#include "../kernel/string.h"
#include "../kernel/wm/gfx_2d.h"
#include "font.h"
#include "../drivers/sound/speaker.h"

extern int screen_width, screen_height;
extern int ui_dirty;
extern void compositor_invalidate_rect(int x, int y, int w, int h);
extern uint64_t get_timer_ms_hires(void);
extern void explorer_open_phone(void);

typedef struct {
    int active;
    int anim_x;
    int target_x;
    int y;
    int w;
    int h;
    uint64_t show_time_ms;
    uint64_t duration_ms;
    int is_hovered;
    int is_dismissing;
    int chime_ticks;
    int action_type; // 1 = open phone in explorer
    char title[48];
    char subtitle[64];
    char action_hint[48];
} notification_state_t;

static notification_state_t g_notify;

void notification_init(void) {
    memset(&g_notify, 0, sizeof(g_notify));
}

int notification_is_active(void) {
    return g_notify.active;
}

void notification_show(const char *title, const char *subtitle, const char *action_hint, int action_type) {
    g_notify.active = 1;
    g_notify.w = 330;
    g_notify.h = 84;
    g_notify.target_x = screen_width - g_notify.w - 18;
    g_notify.anim_x = screen_width + 10;
    g_notify.y = screen_height - 52 - g_notify.h - 12;
    g_notify.show_time_ms = get_timer_ms_hires();
    g_notify.duration_ms = 6000;
    g_notify.is_hovered = 0;
    g_notify.is_dismissing = 0;
    g_notify.action_type = action_type;

    strncpy(g_notify.title, title ? title : "Notification", sizeof(g_notify.title) - 1);
    g_notify.title[sizeof(g_notify.title) - 1] = 0;

    strncpy(g_notify.subtitle, subtitle ? subtitle : "", sizeof(g_notify.subtitle) - 1);
    g_notify.subtitle[sizeof(g_notify.subtitle) - 1] = 0;

    strncpy(g_notify.action_hint, action_hint ? action_hint : "", sizeof(g_notify.action_hint) - 1);
    g_notify.action_hint[sizeof(g_notify.action_hint) - 1] = 0;

    // Start subtle non-blocking notification chime (G5 -> C6)
    play_sound(784); // G5
    g_notify.chime_ticks = 8;

    compositor_invalidate_rect(g_notify.target_x - 20, g_notify.y - 10, g_notify.w + 40, g_notify.h + 20);
    ui_dirty = 1;
}

void notification_dismiss(void) {
    if (!g_notify.active) return;
    g_notify.is_dismissing = 1;
    g_notify.target_x = screen_width + 20;
    ui_dirty = 1;
}

static void draw_phone_icon(uint32_t *buffer, int bx, int by, int connected, rect_t clip) {
    int px = bx + 13;
    int py = by + 7;
    int pw = 22;
    int ph = 38;
    int r = 5;

    // Outer phone border (cyan if connected, gray if disconnected)
    uint32_t body_col = connected ? 0xFF00D2FF : 0xFF9E9E9E;
    gfx_fill_rounded_rect(buffer, screen_width, screen_height, screen_width, px, py, pw, ph, r, body_col);
    
    // Screen area (dark glass inside)
    gfx_fill_rounded_rect(buffer, screen_width, screen_height, screen_width, px + 2, py + 3, pw - 4, ph - 6, 3, 0xFF0B1320);

    // Front camera dot (top center)
    int cam_x = px + pw / 2;
    int cam_y = py + 5;
    if (cam_x >= clip.x && cam_x < clip.x + clip.w && cam_y >= clip.y && cam_y < clip.y + clip.h) {
        buffer[cam_y * screen_width + cam_x] = 0xFF4FC3F7;
    }

    // Home indicator bar at bottom of phone screen
    int bar_y = py + ph - 6;
    for (int x = px + 6; x <= px + pw - 7; x++) {
        if (x >= clip.x && x < clip.x + clip.w && bar_y >= clip.y && bar_y < clip.y + clip.h) {
            buffer[bar_y * screen_width + x] = 0xFF80D8FF;
        }
    }

    // Status symbol in screen: lightning bolt in glowing green if connected
    if (connected) {
        int cx = px + pw / 2;
        int cy = py + ph / 2 - 2;
        uint32_t green = 0xFF00E676;
        for (int dy = -4; dy <= 4; dy++) {
            int dx = (dy < 0) ? (-dy / 2) : (dy / 2);
            int sx = cx + dx;
            int sy = cy + dy;
            if (sx >= clip.x && sx < clip.x + clip.w && sy >= clip.y && sy < clip.y + clip.h) {
                buffer[sy * screen_width + sx] = green;
                buffer[sy * screen_width + sx - 1] = green;
            }
        }
    }
}

static void draw_close_button(uint32_t *buffer, int x, int y, int hovered, rect_t clip) {
    if (hovered) {
        gfx_fill_circle_aa(buffer, screen_width, screen_height, screen_width, x + 8, y + 8, 9, 0x4DFF5252);
    }
    uint32_t col = hovered ? 0xFFFF5252 : 0xFF8A99A8;
    for (int i = 0; i < 8; i++) {
        int x1 = x + 4 + i;
        int y1 = y + 4 + i;
        int x2 = x + 11 - i;
        int y2 = y + 4 + i;
        if (x1 >= clip.x && x1 < clip.x + clip.w && y1 >= clip.y && y1 < clip.y + clip.h) {
            buffer[y1 * screen_width + x1] = col;
        }
        if (x2 >= clip.x && x2 < clip.x + clip.w && y2 >= clip.y && y2 < clip.y + clip.h) {
            buffer[y2 * screen_width + x2] = col;
        }
    }
}

void notification_draw(uint32_t *buffer, rect_t clip) {
    if (!g_notify.active || !buffer) return;

    // Handle non-blocking audio chime notes
    if (g_notify.chime_ticks > 0) {
        g_notify.chime_ticks--;
        if (g_notify.chime_ticks == 4) {
            play_sound(1046); // Second note: C6
        } else if (g_notify.chime_ticks == 0) {
            nosound();
        }
    }

    // Auto-dismiss check (pauses while mouse hovers over notification)
    if (!g_notify.is_dismissing) {
        uint64_t now = get_timer_ms_hires();
        if (!g_notify.is_hovered && (now - g_notify.show_time_ms >= g_notify.duration_ms)) {
            g_notify.is_dismissing = 1;
            g_notify.target_x = screen_width + 20;
        }
    }

    // Spring slide animation
    int dx = g_notify.target_x - g_notify.anim_x;
    if (dx != 0) {
        int step = dx / 3;
        if (step == 0) step = (dx > 0) ? 1 : -1;
        int prev_x = g_notify.anim_x;
        g_notify.anim_x += step;
        compositor_invalidate_rect(prev_x - 10, g_notify.y - 10, g_notify.w + 30, g_notify.h + 20);
        compositor_invalidate_rect(g_notify.anim_x - 10, g_notify.y - 10, g_notify.w + 30, g_notify.h + 20);
        ui_dirty = 1;
    }

    // Finished sliding out: deactivate
    if (g_notify.is_dismissing && g_notify.anim_x >= screen_width) {
        g_notify.active = 0;
        return;
    }

    int nx = g_notify.anim_x;
    int ny = g_notify.y;
    int nw = g_notify.w;
    int nh = g_notify.h;

    // 1. Acrylic dark card background with rounded corners
    uint32_t bg_col = g_notify.is_hovered ? 0xF51E222E : 0xF0181A24;
    gfx_fill_rounded_rect(buffer, screen_width, screen_height, screen_width, nx, ny, nw, nh, 12, bg_col);

    // 2. Subtle cyan/blue outer border
    gfx_draw_rounded_rect(buffer, screen_width, screen_height, screen_width, nx, ny, nw, nh, 12, 0x4D00D2FF);

    // 3. Left vertical accent strip
    gfx_fill_rounded_rect(buffer, screen_width, screen_height, screen_width, nx + 4, ny + 12, 4, nh - 24, 2, 0xFF00D2FF);

    // 4. Smartphone Icon Badge
    int badge_x = nx + 16;
    int badge_y = ny + 16;
    gfx_fill_rounded_rect(buffer, screen_width, screen_height, screen_width, badge_x, badge_y, 48, 52, 10, 0xFF101B28);
    gfx_draw_rounded_rect(buffer, screen_width, screen_height, screen_width, badge_x, badge_y, 48, 52, 10, 0x3300D2FF);
    draw_phone_icon(buffer, badge_x, badge_y, (g_notify.action_type == 1), clip);

    // 5. Typography
    int text_x = nx + 74;
    int text_y = ny + 15;

    // Title (Bold white)
    font_draw_string_surface_clip(text_x, text_y, g_notify.title, 0xFFFFFFFF,
                                  buffer, screen_width, screen_height, 16,
                                  clip.x, clip.y, clip.w, clip.h);
    font_draw_string_surface_clip(text_x + 1, text_y, g_notify.title, 0xFFFFFFFF,
                                  buffer, screen_width, screen_height, 16,
                                  clip.x, clip.y, clip.w, clip.h);

    // Subtitle (High contrast muted slate)
    font_draw_string_surface_clip(text_x, text_y + 22, g_notify.subtitle, 0xFFB0BEC5,
                                  buffer, screen_width, screen_height, 14,
                                  clip.x, clip.y, clip.w, clip.h);

    // Action Hint (Sky Blue)
    if (g_notify.action_hint[0]) {
        font_draw_string_surface_clip(text_x, text_y + 43, g_notify.action_hint, 0xFF29B6F6,
                                      buffer, screen_width, screen_height, 12,
                                      clip.x, clip.y, clip.w, clip.h);
    }

    // 6. Close '×' button
    int close_x = nx + nw - 26;
    int close_y = ny + 10;
    int close_hovered = 0;
    extern int mouse_x, mouse_y;
    if (mouse_x >= close_x && mouse_x < close_x + 18 && mouse_y >= close_y && mouse_y < close_y + 18) {
        close_hovered = 1;
    }
    draw_close_button(buffer, close_x, close_y, close_hovered, clip);
}

int notification_handle_mouse(int mx, int my, int buttons) {
    if (!g_notify.active) return 0;

    static int prev_notif_btn = 0;
    int is_click = (buttons & 1) && !(prev_notif_btn & 1);
    prev_notif_btn = buttons;

    int nx = g_notify.anim_x;
    int ny = g_notify.y;
    int nw = g_notify.w;
    int nh = g_notify.h;

    // Check hit test
    if (mx >= nx && mx < nx + nw && my >= ny && my < ny + nh) {
        g_notify.is_hovered = 1;

        // Close button hit test
        int close_x = nx + nw - 26;
        int close_y = ny + 10;
        int on_close = (mx >= close_x && mx < close_x + 18 && my >= close_y && my < close_y + 18);

        if (is_click) { // Left click edge
            if (on_close) {
                notification_dismiss();
            } else {
                // Clicked toast body: open Explorer directly to phone!
                if (g_notify.action_type == 1) {
                    explorer_open_phone();
                }
                notification_dismiss();
            }
        }
        return 1; // Handled / consumed
    } else {
        if (g_notify.is_hovered) {
            g_notify.is_hovered = 0;
            compositor_invalidate_rect(nx, ny, nw, nh);
            ui_dirty = 1;
        }
        return 0;
    }
}
