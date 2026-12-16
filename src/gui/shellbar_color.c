#include "shellbar_color.h"
#include "../kernel/config.h"

extern void print_serial(const char *str);

// ---- Default fallback: warm beige (original hardcoded color) ----
uint32_t g_shellbar_color  = 0xFFE8E4E0;
uint32_t g_shellbar_border = 0xFF80756C;
uint32_t g_shellbar_pill   = 0xFFF5E6E6;

// Carefully curated, designer-matched palettes for the 4 built-in wallpapers:
// Each palette is hand-crafted to blend seamlessly with the artwork's canvas/theme,
// maintaining the premium, elegant look of PureOS while keeping >10:1 contrast for black icons.
typedef struct {
    uint32_t bg;
    uint32_t border;
    uint32_t pill;
} shellbar_palette_t;

static const shellbar_palette_t g_curated_palettes[4] = {
    // 0: "room" (Anime Girl / Ink Wash) - The user's exact default color!
    { 0xFFE8E4E0, 0xFF80756C, 0xFFF5E6E6 },

    // 1: "showdown" (Luffy Anime / Wanted Posters & Crimson Fire)
    // Warm vintage wanted-poster parchment with subtle crimson-charcoal ink border
    { 0xFFD8CFC8, 0xFF75625B, 0xFFEAE3DC },

    // 2: "violet" (Dandelion Sunset / Dusk Sky)
    // Soft twilight lavender mist with deep dusk-hill purple border
    { 0xFFD8D0DE, 0xFF706278, 0xFFE8E2EC },

    // 3: "city-horizon" (Tropical Island / Ocean Horizon)
    // Fresh coastal sky-blue with deep ocean-navy border
    { 0xFFC8DAE8, 0xFF5A758C, 0xFFDCEAF4 }
};

void shellbar_color_update(const uint32_t *wallpaper, int w, int h) {
    extern os_config_t global_config;
    int wp_idx = global_config.wallpaper_index;

    // For the 4 standard built-in wallpapers, use the hand-curated palette
    // that perfectly matches the artwork's specific canvas and atmosphere
    if (wp_idx >= 0 && wp_idx < 4) {
        g_shellbar_color  = g_curated_palettes[wp_idx].bg;
        g_shellbar_border = g_curated_palettes[wp_idx].border;
        g_shellbar_pill   = g_curated_palettes[wp_idx].pill;
        return;
    }

    if (!wallpaper || w <= 0 || h <= 0) return;

    // Fallback for custom wallpapers:
    // Sample wallpaper edges and produce a gentle, tasteful muted tone
    int step_x = w / 32;
    int step_y = h / 32;
    if (step_x < 1) step_x = 1;
    if (step_y < 1) step_y = 1;

    uint32_t sum_r = 0, sum_g = 0, sum_b = 0;
    int count = 0;

    for (int sy = step_y / 2; sy < h; sy += step_y) {
        for (int sx = step_x / 2; sx < w; sx += step_x) {
            uint32_t px = wallpaper[sy * w + sx];
            sum_r += (px >> 16) & 0xFF;
            sum_g += (px >>  8) & 0xFF;
            sum_b +=  px        & 0xFF;
            count++;
        }
    }

    if (count == 0) return;

    int avg_r = (int)(sum_r / count);
    int avg_g = (int)(sum_g / count);
    int avg_b = (int)(sum_b / count);

    int mean = (avg_r + avg_g + avg_b) / 3;
    if (mean < 1) mean = 1;

    int dr = avg_r - mean;
    int dg = avg_g - mean;
    int db = avg_b - mean;

    int max_dev = dr;
    if (dg > max_dev) max_dev = dg;
    if (db > max_dev) max_dev = db;
    if (-dr > max_dev) max_dev = -dr;
    if (-dg > max_dev) max_dev = -dg;
    if (-db > max_dev) max_dev = -db;
    if (max_dev < 1) max_dev = 1;

    // Tasteful, muted tint for custom wallpapers
    int base = 215;
    int tint = 20;

    int eff_tint = tint;
    if (max_dev < 10) {
        eff_tint = (tint * max_dev) / 10;
    }

    int out_r = base + (dr * eff_tint) / max_dev;
    int out_g = base + (dg * eff_tint) / max_dev;
    int out_b = base + (db * eff_tint) / max_dev;

    if (out_r > 245) out_r = 245;
    if (out_r < 180) out_r = 180;
    if (out_g > 245) out_g = 245;
    if (out_g < 180) out_g = 180;
    if (out_b > 245) out_b = 245;
    if (out_b < 180) out_b = 180;

    g_shellbar_color = 0xFF000000 | ((uint32_t)out_r << 16) | ((uint32_t)out_g << 8) | (uint32_t)out_b;

    int bdr = out_r - 50;
    if (bdr < 60) bdr = 60;
    int bdg = out_g - 50;
    if (bdg < 60) bdg = 60;
    int bdb = out_b - 50;
    if (bdb < 60) bdb = 60;

    g_shellbar_border = 0xFF000000 | ((uint32_t)bdr << 16) | ((uint32_t)bdg << 8) | (uint32_t)bdb;

    int pr = out_r + 15;
    if (pr > 255) pr = 255;
    int pg = out_g + 15;
    if (pg > 255) pg = 255;
    int pb = out_b + 15;
    if (pb > 255) pb = 255;

    g_shellbar_pill = 0xFF000000 | ((uint32_t)pr << 16) | ((uint32_t)pg << 8) | (uint32_t)pb;
}
