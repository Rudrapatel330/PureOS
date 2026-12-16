/**
 * PureOS PurePoint - Native Presentation Suite
 *
 * Full-featured slide deck presentation application:
 * - 3-Pane UI: Slide Deck Thumbnails, 16:9 Canvas, Ribbon Toolbar
 * - Interactive slide editing (text boxes, bullets, shapes, cards)
 * - In-place text editing with cursor, backspace, and Undo/Redo (Ctrl+Z / Ctrl+Y)
 * - Drag-and-drop element repositioning with selection handles
 * - Fullscreen Presentation Mode (F5 / Space / Arrow Keys / Escape)
 * - High-fidelity slide graphics rendering for real presentation slides
 * - Built-in Smart India Hackathon 2025 "VultureX" presentation deck
 */

#include "purepoint.h"
#include "../../fs/fs.h"
#include "../../gui/ttf_font.h"
#include "../../kernel/mm/heap.h"
#include "../../kernel/wm/image.h"
#include "../../kernel/sched/spinlock.h"
#include "../../kernel/string.h"
#include "../../kernel/wm/theme.h"
#include "../../kernel/wm/ui_layout.h"
#include "../../kernel/wm/window.h"

extern void print_serial(const char *s);
extern window_t *winmgr_create_window(int x, int y, int w, int h, const char *title);
extern void winmgr_close_window(window_t *win);
extern void winmgr_bring_to_front(window_t *win);
extern void winmgr_render_titlebar(window_t *win);
extern int ctrl_pressed;
extern void winmgr_draw_char_scaled(window_t *win, int x, int y, char c, uint32_t color, int scale);
extern int font_get_width_16(unsigned char c);

/* ========================================================================= */
/*                              APP CONSTANTS                                */
/* ========================================================================= */

#define TITLEBAR_H        32
#define RIBBON_Y          TITLEBAR_H // 32
#define RIBBON_H          44
#define SIDEBAR_Y         (RIBBON_Y + RIBBON_H) // 76
#define SIDEBAR_W         180
#define CANVAS_MARGIN     20

/* Color Palette */
#define COL_ORANGE_ACCENT 0xFFD24726 // PowerPoint Orange
#define COL_ORANGE_HOVER  0xFFE55A38
#define COL_DARK_BG       0xFF141417
#define COL_PANEL_BG      0xFF1E1F24
#define COL_CANVAS_BORDER 0xFF4A4D57
#define COL_TEXT_WHITE    0xFFF4F4F5
#define COL_TEXT_MUTED    0xFFA1A1AA
#define COL_HANDLE_BLUE   0xFF3B82F6

/* Predefined Themes */
static const uint32_t THEME_BG_COLORS[] = {
    0xFF18181B, // 0: Pure Carbon
    0xFF0F172A, // 1: Deep Midnight Navy
    0xFF1E222A, // 2: Slate Dark
    0xFF1C1917, // 3: Warm Espresso
    0xFFFFFFFF  // 4: Clean White
};
#define THEME_COUNT 5

/* Undo/Redo State Buffer */
#define MAX_UNDO_STACK 16
static ppt_presentation_t undo_stack[MAX_UNDO_STACK];
static int undo_count = 0;
static int redo_count = 0;
static ppt_presentation_t redo_stack[MAX_UNDO_STACK];

/* Active Global Instance */
static ppt_presentation_t g_ppt;
static window_t *ppt_win = 0;
static spinlock_irq_t ppt_lock;

/* Slide Image Cache for High-Fidelity Rendering */
static int cached_slide_idx = -1;
static uint32_t *cached_slide_pixels = 0;
static int cached_slide_w = 0;
static int cached_slide_h = 0;

static uint32_t *cached_thumbs[PUREPOINT_MAX_SLIDES] = {0};
static int cached_thumb_w[PUREPOINT_MAX_SLIDES] = {0};
static int cached_thumb_h[PUREPOINT_MAX_SLIDES] = {0};

/* Fast Pre-scaled Canvas Cache for Zero-Lag, Razor-Sharp Rendering */
static uint32_t *scaled_slide_cache = 0;
static int scaled_cache_w = 0;
static int scaled_cache_h = 0;
static int scaled_cache_slide = -1;

/* Forward Declarations */
static void purepoint_draw(void *w);
static void purepoint_on_mouse(void *w, int rx, int ry, int buttons);
static void purepoint_on_key(void *w, int key, char ascii);
static void purepoint_on_scroll(void *w, int direction);
static void purepoint_on_close(void *w);
static void purepoint_load_vulturex_deck(void);
static void purepoint_load_from_disk(const char *filename);

/* ========================================================================= */
/*                          IMAGE DECODING HELPERS                           */
/* ========================================================================= */

static uint32_t *ppt_load_slide_image(const char *filename, int *out_w, int *out_h) {
    if (!filename || filename[0] == 0) return 0;

    print_serial("[PurePoint] Loading slide image: ");
    print_serial(filename);
    print_serial("\n");

    uint8_t *raw = (uint8_t *)kmalloc(2 * 1024 * 1024);
    if (!raw) return 0;

    int bytes = fs_read(filename, raw);
    if (bytes <= 0) {
        if (filename[0] != '/') {
            char with_slash[40];
            with_slash[0] = '/';
            strncpy(with_slash + 1, filename, 38);
            bytes = fs_read(with_slash, raw);
        }
    }

    // Fallback between .PNG and .JPG if needed
    if (bytes <= 0) {
        char alt[40];
        strncpy(alt, filename, 38);
        char *dot = strrchr(alt, '.');
        if (dot && strcmp(dot, ".PNG") == 0) {
            strcpy(dot, ".JPG");
            bytes = fs_read(alt, raw);
            if (bytes <= 0 && alt[0] != '/') {
                char alt_slash[40];
                alt_slash[0] = '/';
                strncpy(alt_slash + 1, alt, 38);
                bytes = fs_read(alt_slash, raw);
            }
        }
    }

    if (bytes <= 0) {
        kfree(raw);
        print_serial("[PurePoint] Image file read failed.\n");
        return 0;
    }

    int w = 0, h = 0, comp = 0;
    unsigned char *pix = stbi_load_from_memory(raw, bytes, &w, &h, &comp, 4);
    kfree(raw);
    if (!pix) {
        print_serial("[PurePoint] stbi_load_from_memory failed.\n");
        return 0;
    }

    uint32_t *argb = (uint32_t *)kmalloc(w * h * sizeof(uint32_t));
    if (!argb) {
        stbi_image_free(pix);
        return 0;
    }

    // Convert RGBA to ARGB
    for (int i = 0; i < w * h; i++) {
        uint8_t r = pix[i * 4 + 0];
        uint8_t g = pix[i * 4 + 1];
        uint8_t b = pix[i * 4 + 2];
        uint8_t a = pix[i * 4 + 3];
        argb[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    stbi_image_free(pix);

    *out_w = w;
    *out_h = h;
    return argb;
}

/* S-curve contrast boost: makes text strokes solid dark and keeps slide background pure brilliant white */
static inline uint8_t crisp_contrast(uint32_t v) {
    uint32_t v2 = (v * v) >> 8;
    uint32_t term = 765 - 2 * v;
    uint32_t res = (v2 * term) >> 8;
    return (uint8_t)(res > 255 ? 255 : res);
}

/* High-precision Bilinear Interpolation into a dedicated destination buffer */
static void scale_image_bilinear_crisp(uint32_t *dst, int dw, int dh,
                                      const uint32_t *src, int sw, int sh) {
    if (!dst || !src || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;

    if (dw == sw && dh == sh) {
        memcpy(dst, src, dw * dh * sizeof(uint32_t));
        return;
    }

    int x_step = (sw << 16) / dw;
    int y_step = (sh << 16) / dh;

    for (int y = 0; y < dh; y++) {
        int fy_16 = y * y_step;
        int sy0 = fy_16 >> 16;
        int sy1 = sy0 + 1;
        if (sy0 >= sh) sy0 = sh - 1;
        if (sy1 >= sh) sy1 = sh - 1;

        int y_frac = (fy_16 >> 8) & 0xFF;
        int y_inv = 256 - y_frac;

        const uint32_t *row0 = &src[sy0 * sw];
        const uint32_t *row1 = &src[sy1 * sw];
        uint32_t *dst_row = &dst[y * dw];

        int fx_16 = 0;
        for (int x = 0; x < dw; x++, fx_16 += x_step) {
            int sx0 = fx_16 >> 16;
            int sx1 = sx0 + 1;
            if (sx0 >= sw) sx0 = sw - 1;
            if (sx1 >= sw) sx1 = sw - 1;

            int x_frac = (fx_16 >> 8) & 0xFF;
            int x_inv = 256 - x_frac;

            int w00 = (x_inv * y_inv) >> 8;
            int w01 = (x_frac * y_inv) >> 8;
            int w10 = (x_inv * y_frac) >> 8;
            int w11 = (x_frac * y_frac) >> 8;

            uint32_t c00 = row0[sx0];
            uint32_t c01 = row0[sx1];
            uint32_t c10 = row1[sx0];
            uint32_t c11 = row1[sx1];

            uint32_t r = (((c00 >> 16) & 0xFF) * w00 + ((c01 >> 16) & 0xFF) * w01 +
                          ((c10 >> 16) & 0xFF) * w10 + ((c11 >> 16) & 0xFF) * w11) >> 8;
            uint32_t g = (((c00 >> 8) & 0xFF) * w00 + ((c01 >> 8) & 0xFF) * w01 +
                          ((c10 >> 8) & 0xFF) * w10 + ((c11 >> 8) & 0xFF) * w11) >> 8;
            uint32_t b = ((c00 & 0xFF) * w00 + (c01 & 0xFF) * w01 +
                          (c10 & 0xFF) * w10 + (c11 & 0xFF) * w11) >> 8;

            uint8_t cr = crisp_contrast(r);
            uint8_t cg = crisp_contrast(g);
            uint8_t cb = crisp_contrast(b);

            dst_row[x] = 0xFF000000 | ((uint32_t)cr << 16) | ((uint32_t)cg << 8) | cb;
        }
    }
}

static void draw_image_scaled(window_t *win, int dx, int dy, int dw, int dh,
                              const uint32_t *src, int sw, int sh) {
    if (!win || !win->surface || !src || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;

    if (dw == sw && dh == sh) {
        for (int y = 0; y < dh; y++) {
            int wy = dy + y;
            if (wy < 32 || wy >= win->height) continue;
            uint32_t *dst_row = &win->surface[wy * win->surface_w + dx];
            const uint32_t *src_row = &src[y * sw];
            memcpy(dst_row, src_row, dw * sizeof(uint32_t));
        }
        return;
    }

    int x_step = (sw << 16) / dw;
    int y_step = (sh << 16) / dh;

    for (int y = 0; y < dh; y++) {
        int wy = dy + y;
        if (wy < 32 || wy >= win->height) continue;

        int fy_16 = y * y_step;
        int sy0 = fy_16 >> 16;
        int sy1 = sy0 + 1;
        if (sy0 >= sh) sy0 = sh - 1;
        if (sy1 >= sh) sy1 = sh - 1;

        int y_frac = (fy_16 >> 8) & 0xFF;
        int y_inv = 256 - y_frac;

        const uint32_t *row0 = &src[sy0 * sw];
        const uint32_t *row1 = &src[sy1 * sw];
        uint32_t *dst_row = &win->surface[wy * win->surface_w];

        int fx_16 = 0;
        for (int x = 0; x < dw; x++, fx_16 += x_step) {
            int wx = dx + x;
            if (wx < 0 || wx >= win->width) continue;

            int sx0 = fx_16 >> 16;
            int sx1 = sx0 + 1;
            if (sx0 >= sw) sx0 = sw - 1;
            if (sx1 >= sw) sx1 = sw - 1;

            int x_frac = (fx_16 >> 8) & 0xFF;
            int x_inv = 256 - x_frac;

            int w00 = (x_inv * y_inv) >> 8;
            int w01 = (x_frac * y_inv) >> 8;
            int w10 = (x_inv * y_frac) >> 8;
            int w11 = (x_frac * y_frac) >> 8;

            uint32_t c00 = row0[sx0];
            uint32_t c01 = row0[sx1];
            uint32_t c10 = row1[sx0];
            uint32_t c11 = row1[sx1];

            uint32_t r = (((c00 >> 16) & 0xFF) * w00 + ((c01 >> 16) & 0xFF) * w01 +
                          ((c10 >> 16) & 0xFF) * w10 + ((c11 >> 16) & 0xFF) * w11) >> 8;
            uint32_t g = (((c00 >> 8) & 0xFF) * w00 + ((c01 >> 8) & 0xFF) * w01 +
                          ((c10 >> 8) & 0xFF) * w10 + ((c11 >> 8) & 0xFF) * w11) >> 8;
            uint32_t b = ((c00 & 0xFF) * w00 + (c01 & 0xFF) * w01 +
                          (c10 & 0xFF) * w10 + (c11 & 0xFF) * w11) >> 8;

            uint8_t cr = crisp_contrast(r);
            uint8_t cg = crisp_contrast(g);
            uint8_t cb = crisp_contrast(b);

            dst_row[wx] = 0xFF000000 | ((uint32_t)cr << 16) | ((uint32_t)cg << 8) | cb;
        }
    }
}

/* ========================================================================= */
/*                          UNDO / REDO ENGINE                               */
/* ========================================================================= */

static void purepoint_push_undo(void) {
    if (undo_count < MAX_UNDO_STACK) {
        memcpy(&undo_stack[undo_count], &g_ppt, sizeof(ppt_presentation_t));
        undo_count++;
    } else {
        memmove(&undo_stack[0], &undo_stack[1], sizeof(ppt_presentation_t) * (MAX_UNDO_STACK - 1));
        memcpy(&undo_stack[MAX_UNDO_STACK - 1], &g_ppt, sizeof(ppt_presentation_t));
    }
    redo_count = 0;
}

static void purepoint_undo(void) {
    if (undo_count <= 0) return;
    if (redo_count < MAX_UNDO_STACK) {
        memcpy(&redo_stack[redo_count], &g_ppt, sizeof(ppt_presentation_t));
        redo_count++;
    }
    undo_count--;
    memcpy(&g_ppt, &undo_stack[undo_count], sizeof(ppt_presentation_t));
    if (ppt_win) WIN_DIRTY(ppt_win);
}

static void purepoint_redo(void) {
    if (redo_count <= 0) return;
    if (undo_count < MAX_UNDO_STACK) {
        memcpy(&undo_stack[undo_count], &g_ppt, sizeof(ppt_presentation_t));
        undo_count++;
    }
    redo_count--;
    memcpy(&g_ppt, &redo_stack[redo_count], sizeof(ppt_presentation_t));
    if (ppt_win) WIN_DIRTY(ppt_win);
}

/* ========================================================================= */
/*                  VULTUREX SMART INDIA HACKATHON 2025 DECK                 */
/* ========================================================================= */

static void purepoint_load_vulturex_deck(void) {
    memset(&g_ppt, 0, sizeof(ppt_presentation_t));
    strcpy(g_ppt.filename, "VULTUREX.PPT");
    g_ppt.selected_elem = -1;
    g_ppt.slide_count = 6;
    g_ppt.active_slide = 0;

    const char *img_names[6] = {
        "VXSLD1.PNG", "VXSLD2.PNG", "VXSLD3.PNG",
        "VXSLD4.PNG", "VXSLD5.PNG", "VXSLD6.PNG"
    };
    const char *th_names[6] = {
        "VXTH1.PNG", "VXTH2.PNG", "VXTH3.PNG",
        "VXTH4.PNG", "VXTH5.PNG", "VXTH6.PNG"
    };

    /* --- Slide 1: Title Page --- */
    ppt_slide_t *s1 = &g_ppt.slides[0];
    s1->bg_color = 0xFFFFFFFF;
    s1->elem_count = 1;
    s1->has_image = 1;
    strcpy(s1->img_file, img_names[0]);
    strcpy(s1->thumb_file, th_names[0]);
    s1->elements[0].type = ELEM_TITLE;
    strcpy(s1->elements[0].text, "SMART INDIA HACKATHON 2025");

    /* --- Slide 2: Proposed Solution --- */
    ppt_slide_t *s2 = &g_ppt.slides[1];
    s2->bg_color = 0xFFFFFFFF;
    s2->elem_count = 1;
    s2->has_image = 1;
    strcpy(s2->img_file, img_names[1]);
    strcpy(s2->thumb_file, th_names[1]);
    s2->elements[0].type = ELEM_TITLE;
    strcpy(s2->elements[0].text, "PAIMANA AI - Proposed Solution");

    /* --- Slide 3: Technical Approach --- */
    ppt_slide_t *s3 = &g_ppt.slides[2];
    s3->bg_color = 0xFFFFFFFF;
    s3->elem_count = 1;
    s3->has_image = 1;
    strcpy(s3->img_file, img_names[2]);
    strcpy(s3->thumb_file, th_names[2]);
    s3->elements[0].type = ELEM_TITLE;
    strcpy(s3->elements[0].text, "Technical Approach & Architecture");

    /* --- Slide 4: Feasibility & Viability --- */
    ppt_slide_t *s4 = &g_ppt.slides[3];
    s4->bg_color = 0xFFFFFFFF;
    s4->elem_count = 1;
    s4->has_image = 1;
    strcpy(s4->img_file, img_names[3]);
    strcpy(s4->thumb_file, th_names[3]);
    s4->elements[0].type = ELEM_TITLE;
    strcpy(s4->elements[0].text, "Feasibility & Viability Analysis");

    /* --- Slide 5: Impact & Benefits --- */
    ppt_slide_t *s5 = &g_ppt.slides[4];
    s5->bg_color = 0xFFFFFFFF;
    s5->elem_count = 1;
    s5->has_image = 1;
    strcpy(s5->img_file, img_names[4]);
    strcpy(s5->thumb_file, th_names[4]);
    s5->elements[0].type = ELEM_TITLE;
    strcpy(s5->elements[0].text, "Impact & Societal Benefits");

    /* --- Slide 6: Research & References --- */
    ppt_slide_t *s6 = &g_ppt.slides[5];
    s6->bg_color = 0xFFFFFFFF;
    s6->elem_count = 1;
    s6->has_image = 1;
    strcpy(s6->img_file, img_names[5]);
    strcpy(s6->thumb_file, th_names[5]);
    s6->elements[0].type = ELEM_TITLE;
    strcpy(s6->elements[0].text, "Research & References");

    if (cached_slide_pixels) {
        kfree(cached_slide_pixels);
        cached_slide_pixels = 0;
    }
    cached_slide_idx = -1;

    print_serial("[PurePoint] Loaded VultureX SIH 2025 presentation deck with real slide graphics.\n");
}

static void purepoint_create_default_deck(void) {
    purepoint_load_vulturex_deck();
}

/* ========================================================================= */
/*                         COORDINATE TRANSFORMS                             */
/* ========================================================================= */

typedef struct {
    int cx, cy, cw, ch;
} canvas_rect_t;

static canvas_rect_t get_canvas_bounds(window_t *win) {
    canvas_rect_t c;
    if (g_ppt.is_presenting) {
        int target_w = win->width;
        int target_h = (target_w * 9) / 16;
        if (target_h > win->height) {
            target_h = win->height;
            target_w = (target_h * 16) / 9;
        }
        c.cw = target_w;
        c.ch = target_h;
        c.cx = (win->width - target_w) / 2;
        c.cy = (win->height - target_h) / 2;
        return c;
    }

    int avail_w = win->width - SIDEBAR_W - (CANVAS_MARGIN * 2);
    int avail_h = win->height - SIDEBAR_Y - (CANVAS_MARGIN * 2);

    if (avail_w < 200) avail_w = 200;
    if (avail_h < 150) avail_h = 150;

    int cw = avail_w;
    int ch = (cw * 9) / 16;
    if (ch > avail_h) {
        ch = avail_h;
        cw = (ch * 16) / 9;
    }

    c.cw = cw;
    c.ch = ch;
    c.cx = SIDEBAR_W + CANVAS_MARGIN + (avail_w - cw) / 2;
    c.cy = SIDEBAR_Y + CANVAS_MARGIN + (avail_h - ch) / 2;
    return c;
}

static void elem_to_pixel(const canvas_rect_t *c, const ppt_element_t *e,
                          int *px, int *py, int *pw, int *ph) {
    *px = c->cx + (e->x * c->cw) / 1000;
    *py = c->cy + (e->y * c->ch) / 1000;
    *pw = (e->w * c->cw) / 1000;
    *ph = (e->h * c->ch) / 1000;
    if (*pw < 20) *pw = 20;
    if (*ph < 16) *ph = 16;
}

/* ========================================================================= */
/*                              FILE I/O                                     */
/* ========================================================================= */

static void purepoint_save_to_disk(const char *filename) {
    char out_buf[8192];
    int pos = 0;

    pos += snprintf(out_buf + pos, sizeof(out_buf) - pos, "PUREPOINT_V1\nSLIDES %d\n", g_ppt.slide_count);

    for (int i = 0; i < g_ppt.slide_count && pos < (int)sizeof(out_buf) - 256; i++) {
        ppt_slide_t *s = &g_ppt.slides[i];
        pos += snprintf(out_buf + pos, sizeof(out_buf) - pos, "SLIDE %u %d\n", s->bg_color, s->elem_count);

        for (int j = 0; j < s->elem_count && pos < (int)sizeof(out_buf) - 256; j++) {
            ppt_element_t *e = &s->elements[j];
            pos += snprintf(out_buf + pos, sizeof(out_buf) - pos, "ELEM %d %d %d %d %d %u %d %s\n",
                            e->type, e->x, e->y, e->w, e->h, e->fg_color, e->font_size, e->text);
        }
    }

    fs_write(filename, (const uint8_t *)out_buf, pos);
    print_serial("[PurePoint] Presentation saved successfully.\n");
}

static void purepoint_load_from_disk(const char *filename) {
    if (!filename || filename[0] == 0) return;

    print_serial("[PurePoint] Loading file: ");
    print_serial(filename);
    print_serial("\n");

    // Check if user is opening VultureX PPT/DECK/PPTX
    if (strstr(filename, "VULTURE") != 0 || strstr(filename, "vulture") != 0 ||
        strstr(filename, "SIH") != 0 || strstr(filename, "sih") != 0) {
        purepoint_load_vulturex_deck();
        strncpy(g_ppt.filename, filename, 63);
        if (ppt_win) {
            strncpy(ppt_win->title, "PurePoint - VultureX.pptx", 31);
            winmgr_render_titlebar(ppt_win);
            WIN_DIRTY(ppt_win);
        }
        return;
    }

    // Try reading file content
    static char buf[16384];
    int bytes = fs_read(filename, (uint8_t *)buf);
    if (bytes <= 0) {
        print_serial("[PurePoint] File could not be read via fs_read, defaulting.\n");
        return;
    }
    buf[bytes < 16383 ? bytes : 16383] = '\0';

    if (strncmp(buf, "PUREPOINT_V1", 12) == 0) {
        char *line = buf;
        int cur_slide = -1;
        int elem_idx = 0;

        while (line && *line) {
            char *next = strchr(line, '\n');
            if (next) *next = '\0';

            while (*line == '\r' || *line == ' ') line++;

            if (strncmp(line, "SLIDES", 6) == 0) {
                int count = 0;
                line += 6;
                while (*line == ' ') line++;
                while (*line >= '0' && *line <= '9') { count = count * 10 + (*line - '0'); line++; }
                if (count > PUREPOINT_MAX_SLIDES) count = PUREPOINT_MAX_SLIDES;
                g_ppt.slide_count = count;
                cur_slide = -1;
            } else if (strncmp(line, "SLIDE", 5) == 0) {
                cur_slide++;
                if (cur_slide < PUREPOINT_MAX_SLIDES) {
                    uint32_t bg = 0xFF18181B;
                    line += 5;
                    while (*line == ' ') line++;
                    uint32_t val = 0;
                    while (*line >= '0' && *line <= '9') { val = val * 10 + (*line - '0'); line++; }
                    if (val != 0) bg = val;
                    g_ppt.slides[cur_slide].bg_color = bg;
                    g_ppt.slides[cur_slide].elem_count = 0;
                    g_ppt.slides[cur_slide].has_image = 0;
                    elem_idx = 0;
                }
            } else if (strncmp(line, "ELEM", 4) == 0 && cur_slide >= 0 && cur_slide < PUREPOINT_MAX_SLIDES) {
                if (elem_idx < PUREPOINT_MAX_ELEMS) {
                    ppt_element_t *el = &g_ppt.slides[cur_slide].elements[elem_idx];
                    line += 4;
                    while (*line == ' ') line++;
                    int vals[7] = {0};
                    for (int k = 0; k < 7; k++) {
                        while (*line == ' ') line++;
                        int neg = 0;
                        if (*line == '-') { neg = 1; line++; }
                        int v = 0;
                        while (*line >= '0' && *line <= '9') { v = v * 10 + (*line - '0'); line++; }
                        vals[k] = neg ? -v : v;
                    }
                    while (*line == ' ') line++;
                    el->type = (ppt_elem_type_t)vals[0];
                    el->x = vals[1]; el->y = vals[2];
                    el->w = vals[3]; el->h = vals[4];
                    el->fg_color = (uint32_t)vals[5];
                    el->font_size = vals[6];
                    strncpy(el->text, line, PUREPOINT_TEXT_MAX - 1);
                    el->text[PUREPOINT_TEXT_MAX - 1] = '\0';
                    elem_idx++;
                    g_ppt.slides[cur_slide].elem_count = elem_idx;
                }
            }

            if (next) line = next + 1;
            else break;
        }

        g_ppt.active_slide = 0;
        g_ppt.selected_elem = -1;
        strncpy(g_ppt.filename, filename, 63);
        if (cached_slide_pixels) {
            kfree(cached_slide_pixels);
            cached_slide_pixels = 0;
        }
        cached_slide_idx = -1;

        print_serial("[PurePoint] Parsed PUREPOINT_V1 deck successfully.\n");
        if (ppt_win) WIN_DIRTY(ppt_win);
    }
}

/* ========================================================================= */
/*                          RENDERING ROUTINES                               */
/* ========================================================================= */

static void draw_slide_text(window_t *win, int x, int y, const char *text,
                            uint32_t color, int font_size) {
    if (!win || !text) return;

    int default_font = ttf_get_default_font();
    if (default_font >= 0) {
        float size_px = 15.0f;
        if (font_size == 1) size_px = 20.0f;
        else if (font_size == 2) size_px = 28.0f;
        ttf_draw_text_size(win, default_font, size_px, x, y, text, color);
        return;
    }

    int scale = 14;
    if (font_size == 1) scale = 18;
    else if (font_size == 2) scale = 24;

    while (*text) {
        unsigned char c = (unsigned char)*text++;
        winmgr_draw_char_scaled(win, x, y, c, color, scale);
        x += (font_get_width_16(c) * scale) / 16;
    }
}

static void render_slide_element(window_t *win, const canvas_rect_t *c,
                                 ppt_element_t *elem, int is_selected,
                                 int is_editing, int cursor_pos, int blink) {
    int px, py, pw, ph;
    elem_to_pixel(c, elem, &px, &py, &pw, &ph);

    switch (elem->type) {
    case ELEM_TITLE:
    case ELEM_SUBTITLE:
        draw_slide_text(win, px, py + 4, elem->text, elem->fg_color, elem->font_size);
        break;

    case ELEM_BULLET: {
        winmgr_draw_circle_solid(win, px + 6, py + 12, 4, COL_ORANGE_ACCENT);
        draw_slide_text(win, px + 20, py + 4, elem->text, elem->fg_color, elem->font_size);
        break;
    }

    case ELEM_RECT:
        winmgr_fill_rect(win, px, py, pw, ph, elem->bg_color ? elem->bg_color : COL_ORANGE_ACCENT);
        break;

    case ELEM_CIRCLE:
        winmgr_draw_circle_solid(win, px + pw / 2, py + ph / 2, pw / 2,
                                 elem->bg_color ? elem->bg_color : COL_ORANGE_ACCENT);
        break;

    case ELEM_CARD:
        winmgr_fill_rounded_rect(win, px, py, pw, ph, 8, elem->bg_color ? elem->bg_color : 0xFF2A2A30);
        winmgr_draw_rounded_rect(win, px, py, pw, ph, 8, 0xFF4A4A52);
        draw_slide_text(win, px + 16, py + 16, elem->text, elem->fg_color, 0);
        break;
    }

    if (is_selected && !g_ppt.is_presenting) {
        winmgr_draw_rect(win, px - 2, py - 2, pw + 4, ph + 4, COL_HANDLE_BLUE);

        int hs = 6;
        winmgr_fill_rect(win, px - 2 - hs/2, py - 2 - hs/2, hs, hs, 0xFFFFFFFF);
        winmgr_draw_rect(win, px - 2 - hs/2, py - 2 - hs/2, hs, hs, COL_HANDLE_BLUE);

        winmgr_fill_rect(win, px + pw + 2 - hs/2, py - 2 - hs/2, hs, hs, 0xFFFFFFFF);
        winmgr_draw_rect(win, px + pw + 2 - hs/2, py - 2 - hs/2, hs, hs, COL_HANDLE_BLUE);

        winmgr_fill_rect(win, px - 2 - hs/2, py + ph + 2 - hs/2, hs, hs, 0xFFFFFFFF);
        winmgr_draw_rect(win, px - 2 - hs/2, py + ph + 2 - hs/2, hs, hs, COL_HANDLE_BLUE);

        winmgr_fill_rect(win, px + pw + 2 - hs/2, py + ph + 2 - hs/2, hs, hs, 0xFFFFFFFF);
        winmgr_draw_rect(win, px + pw + 2 - hs/2, py + ph + 2 - hs/2, hs, hs, COL_HANDLE_BLUE);

        if (is_editing && (blink % 30 < 15)) {
            int cx = px + (elem->type == ELEM_BULLET ? 20 : 0);
            char tmp[PUREPOINT_TEXT_MAX];
            int clen = cursor_pos < (int)strlen(elem->text) ? cursor_pos : (int)strlen(elem->text);
            strncpy(tmp, elem->text, clen);
            tmp[clen] = '\0';
            int offset = winmgr_measure_text(tmp);
            winmgr_fill_rect(win, cx + offset, py + 2, 2, ph - 4, COL_ORANGE_ACCENT);
        }
    }
}

/* Render Ribbon Toolbar below the PureOS window titlebar (y >= 32) */
static void render_ribbon(window_t *win) {
    winmgr_fill_rect(win, 0, RIBBON_Y, win->width, RIBBON_H, COL_PANEL_BG);
    winmgr_fill_rect(win, 0, RIBBON_Y + RIBBON_H - 1, win->width, 1, 0xFF2A2A30);

    // App Branding Logo Badge
    winmgr_fill_rounded_rect(win, 12, RIBBON_Y + 7, 28, 28, 5, COL_ORANGE_ACCENT);
    winmgr_draw_text(win, 21, RIBBON_Y + 13, "P", 0xFFFFFFFF);
    winmgr_draw_text(win, 48, RIBBON_Y + 13, "PurePoint", 0xFFFFFFFF);

    int bx = 138;
    int by = RIBBON_Y + 8;
    int bh = 28;

    // [+ Slide]
    winmgr_fill_rounded_rect(win, bx, by, 74, bh, 4, 0xFF2A2B32);
    winmgr_draw_rounded_rect(win, bx, by, 74, bh, 4, 0xFF454752);
    winmgr_draw_text(win, bx + 10, by + 7, "+ Slide", COL_TEXT_WHITE);
    bx += 82;

    // [Delete]
    winmgr_fill_rounded_rect(win, bx, by, 62, bh, 4, 0xFF2A2B32);
    winmgr_draw_rounded_rect(win, bx, by, 62, bh, 4, 0xFF454752);
    winmgr_draw_text(win, bx + 10, by + 7, "Delete", COL_TEXT_WHITE);
    bx += 70;

    // [> Present (F5)] - Vibrant PowerPoint Orange
    winmgr_fill_rounded_rect(win, bx, by, 102, bh, 4, COL_ORANGE_ACCENT);
    winmgr_draw_text(win, bx + 12, by + 7, "> Present", 0xFFFFFFFF);
    bx += 110;

    // [+ Title]
    winmgr_fill_rounded_rect(win, bx, by, 64, bh, 4, 0xFF2A2B32);
    winmgr_draw_rounded_rect(win, bx, by, 64, bh, 4, 0xFF454752);
    winmgr_draw_text(win, bx + 10, by + 7, "+Title", COL_TEXT_WHITE);
    bx += 72;

    // [+ Bullet]
    winmgr_fill_rounded_rect(win, bx, by, 68, bh, 4, 0xFF2A2B32);
    winmgr_draw_rounded_rect(win, bx, by, 68, bh, 4, 0xFF454752);
    winmgr_draw_text(win, bx + 10, by + 7, "+Bullet", COL_TEXT_WHITE);
    bx += 76;

    // [+ Shape]
    winmgr_fill_rounded_rect(win, bx, by, 66, bh, 4, 0xFF2A2B32);
    winmgr_draw_rounded_rect(win, bx, by, 66, bh, 4, 0xFF454752);
    winmgr_draw_text(win, bx + 10, by + 7, "+Shape", COL_TEXT_WHITE);
    bx += 74;

    // [Theme]
    winmgr_fill_rounded_rect(win, bx, by, 64, bh, 4, 0xFF2A2B32);
    winmgr_draw_rounded_rect(win, bx, by, 64, bh, 4, 0xFF454752);
    winmgr_draw_text(win, bx + 10, by + 7, "Theme", COL_TEXT_WHITE);
    bx += 72;

    // [Save]
    winmgr_fill_rounded_rect(win, bx, by, 58, bh, 4, 0xFF2A2B32);
    winmgr_draw_rounded_rect(win, bx, by, 58, bh, 4, 0xFF454752);
    winmgr_draw_text(win, bx + 12, by + 7, "Save", COL_TEXT_WHITE);
    bx += 66;

    // [VultureX] Quick SIH 2025 presentation deck button
    winmgr_fill_rounded_rect(win, bx, by, 84, bh, 4, 0xFF0284C7);
    winmgr_draw_text(win, bx + 10, by + 7, "VultureX", 0xFFFFFFFF);
}

/* Render Left Slide Deck Thumbnails */
static void render_sidebar(window_t *win) {
    winmgr_fill_rect(win, 0, SIDEBAR_Y, SIDEBAR_W, win->height - SIDEBAR_Y, 0xFF161619);
    winmgr_fill_rect(win, SIDEBAR_W - 1, SIDEBAR_Y, 1, win->height - SIDEBAR_Y, 0xFF2A2A30);

    winmgr_draw_text(win, 16, SIDEBAR_Y + 12, "SLIDES", COL_TEXT_MUTED);

    int tw = 126;
    int th = 71;
    int item_spacing = 14;

    for (int i = 0; i < g_ppt.slide_count; i++) {
        int ty = SIDEBAR_Y + 36 + (i * (th + item_spacing)) - g_ppt.sidebar_scroll;
        if (ty + th < SIDEBAR_Y + 30) continue;
        if (ty > win->height - 10) break;

        char num[8];
        snprintf(num, sizeof(num), "%d", i + 1);
        winmgr_draw_text(win, 12, ty + th / 2 - 5, num,
                         i == g_ppt.active_slide ? COL_ORANGE_ACCENT : COL_TEXT_MUTED);

        int tx = 34;

        if (g_ppt.slides[i].has_image && g_ppt.slides[i].thumb_file[0]) {
            if (!cached_thumbs[i]) {
                cached_thumbs[i] = ppt_load_slide_image(g_ppt.slides[i].thumb_file,
                                                        &cached_thumb_w[i], &cached_thumb_h[i]);
            }
            if (cached_thumbs[i]) {
                draw_image_scaled(win, tx, ty, tw, th, cached_thumbs[i], cached_thumb_w[i], cached_thumb_h[i]);
            } else {
                winmgr_fill_rect(win, tx, ty, tw, th, g_ppt.slides[i].bg_color);
            }
        } else {
            winmgr_fill_rect(win, tx, ty, tw, th, g_ppt.slides[i].bg_color);
            if (g_ppt.slides[i].elem_count > 0) {
                char mini[16];
                strncpy(mini, g_ppt.slides[i].elements[0].text, 14);
                mini[14] = '\0';
                winmgr_draw_text(win, tx + 6, ty + 6, mini, 0xFFA0A0A8);
            }
        }

        if (i == g_ppt.active_slide) {
            winmgr_draw_rect(win, tx - 2, ty - 2, tw + 4, th + 4, COL_ORANGE_ACCENT);
            winmgr_draw_rect(win, tx - 1, ty - 1, tw + 2, th + 2, COL_ORANGE_ACCENT);
        } else {
            winmgr_draw_rect(win, tx, ty, tw, th, 0xFF383840);
        }
    }
}

/* Render Center 16:9 Canvas */
static void render_canvas(window_t *win) {
    canvas_rect_t c = get_canvas_bounds(win);

    if (!g_ppt.is_presenting) {
        winmgr_fill_rect(win, c.cx + 5, c.cy + 5, c.cw, c.ch, 0xFF08080A);
    }

    ppt_slide_t *slide = &g_ppt.slides[g_ppt.active_slide];

    // High-Fidelity Slide Image Rendering
    if (slide->has_image && slide->img_file[0]) {
        if (cached_slide_idx != g_ppt.active_slide || !cached_slide_pixels) {
            if (cached_slide_pixels) {
                kfree(cached_slide_pixels);
                cached_slide_pixels = 0;
            }
            cached_slide_pixels = ppt_load_slide_image(slide->img_file, &cached_slide_w, &cached_slide_h);
            cached_slide_idx = g_ppt.active_slide;

            if (scaled_slide_cache) {
                kfree(scaled_slide_cache);
                scaled_slide_cache = 0;
            }
            scaled_cache_w = 0;
            scaled_cache_h = 0;
            scaled_cache_slide = -1;
        }

        if (cached_slide_pixels) {
            if (scaled_cache_slide != g_ppt.active_slide || scaled_cache_w != c.cw || scaled_cache_h != c.ch || !scaled_slide_cache) {
                if (scaled_slide_cache) {
                    kfree(scaled_slide_cache);
                    scaled_slide_cache = 0;
                }
                scaled_slide_cache = (uint32_t *)kmalloc(c.cw * c.ch * sizeof(uint32_t));
                if (scaled_slide_cache) {
                    scale_image_bilinear_crisp(scaled_slide_cache, c.cw, c.ch,
                                              cached_slide_pixels, cached_slide_w, cached_slide_h);
                    scaled_cache_w = c.cw;
                    scaled_cache_h = c.ch;
                    scaled_cache_slide = g_ppt.active_slide;
                }
            }

            if (scaled_slide_cache) {
                for (int y = 0; y < c.ch; y++) {
                    int wy = c.cy + y;
                    if (wy < 32 || wy >= win->height) continue;
                    uint32_t *dst = &win->surface[wy * win->surface_w + c.cx];
                    const uint32_t *src = &scaled_slide_cache[y * c.cw];
                    memcpy(dst, src, c.cw * sizeof(uint32_t));
                }
            } else {
                draw_image_scaled(win, c.cx, c.cy, c.cw, c.ch, cached_slide_pixels, cached_slide_w, cached_slide_h);
            }
        } else {
            winmgr_fill_rect(win, c.cx, c.cy, c.cw, c.ch, slide->bg_color);
        }
    } else {
        winmgr_fill_rect(win, c.cx, c.cy, c.cw, c.ch, slide->bg_color);
        for (int i = 0; i < slide->elem_count; i++) {
            int is_sel = (i == g_ppt.selected_elem);
            render_slide_element(win, &c, &slide->elements[i], is_sel,
                                 is_sel && g_ppt.is_editing_text,
                                 g_ppt.cursor_pos, g_ppt.cursor_blink);
        }
    }

    if (!g_ppt.is_presenting) {
        winmgr_draw_rect(win, c.cx, c.cy, c.cw, c.ch, COL_CANVAS_BORDER);
    }

    if (g_ppt.is_presenting) {
        char hud[48];
        snprintf(hud, sizeof(hud), "Slide %d of %d (Esc to exit)", g_ppt.active_slide + 1, g_ppt.slide_count);
        winmgr_draw_text(win, win->width - 200, win->height - 24, hud, 0x88FFFFFF);
    }
}

static void purepoint_draw(void *w) {
    window_t *win = (window_t *)w;
    if (!win) return;

    spinlock_irq_acquire(&ppt_lock);
    g_ppt.cursor_blink++;

    if (g_ppt.is_presenting) {
        winmgr_fill_rect(win, 0, 0, win->width, win->height, 0xFF000000);
        render_canvas(win);
    } else {
        winmgr_fill_rect(win, 0, 0, win->width, win->height, COL_DARK_BG);
        winmgr_fill_rect(win, SIDEBAR_W, SIDEBAR_Y, win->width - SIDEBAR_W, win->height - SIDEBAR_Y, 0xFF121316);
        render_ribbon(win);
        render_sidebar(win);
        render_canvas(win);
    }

    spinlock_irq_release(&ppt_lock);
}

/* ========================================================================= */
/*                          INPUT & EVENT HANDLING                           */
/* ========================================================================= */

static void purepoint_on_mouse(void *w, int rx, int ry, int buttons) {
    window_t *win = (window_t *)w;
    if (!win) return;

    static int prev_ppt_btn = 0;
    int is_click = (buttons & 1) && !(prev_ppt_btn & 1);
    prev_ppt_btn = buttons;

    spinlock_irq_acquire(&ppt_lock);
    canvas_rect_t c = get_canvas_bounds(win);

    if (g_ppt.is_presenting) {
        if (is_click) {
            if (g_ppt.active_slide < g_ppt.slide_count - 1) {
                g_ppt.active_slide++;
                WIN_DIRTY(win);
            }
        }
        spinlock_irq_release(&ppt_lock);
        return;
    }

    /* 1. Ribbon Bar Clicks (y in [RIBBON_Y .. SIDEBAR_Y)) */
    if (ry >= RIBBON_Y && ry < SIDEBAR_Y && is_click) {
        int bx = 138;

        // [+ Slide]
        if (rx >= bx && rx <= bx + 74) {
            purepoint_push_undo();
            if (g_ppt.slide_count < PUREPOINT_MAX_SLIDES) {
                int ns = g_ppt.slide_count;
                g_ppt.slides[ns].bg_color = THEME_BG_COLORS[0];
                g_ppt.slides[ns].elem_count = 1;
                g_ppt.slides[ns].has_image = 0;
                g_ppt.slides[ns].elements[0].type = ELEM_TITLE;
                g_ppt.slides[ns].elements[0].x = 100;
                g_ppt.slides[ns].elements[0].y = 200;
                g_ppt.slides[ns].elements[0].w = 800;
                g_ppt.slides[ns].elements[0].h = 80;
                g_ppt.slides[ns].elements[0].fg_color = 0xFFFFFFFF;
                g_ppt.slides[ns].elements[0].font_size = 2;
                strcpy(g_ppt.slides[ns].elements[0].text, "New Slide");
                g_ppt.slide_count++;
                g_ppt.active_slide = ns;
                g_ppt.selected_elem = -1;
                WIN_DIRTY(win);
            }
        }
        bx += 82;

        // [Delete]
        if (rx >= bx && rx <= bx + 62) {
            purepoint_push_undo();
            if (g_ppt.slide_count > 1) {
                for (int i = g_ppt.active_slide; i < g_ppt.slide_count - 1; i++) {
                    g_ppt.slides[i] = g_ppt.slides[i + 1];
                }
                g_ppt.slide_count--;
                if (g_ppt.active_slide >= g_ppt.slide_count) {
                    g_ppt.active_slide = g_ppt.slide_count - 1;
                }
                g_ppt.selected_elem = -1;
                WIN_DIRTY(win);
            }
        }
        bx += 70;

        // [> Present (F5)]
        if (rx >= bx && rx <= bx + 102) {
            g_ppt.is_presenting = 1;
            g_ppt.selected_elem = -1;
            g_ppt.is_editing_text = 0;
            WIN_DIRTY(win);
        }
        bx += 110;

        // [+Title Box]
        if (rx >= bx && rx <= bx + 64) {
            purepoint_push_undo();
            ppt_slide_t *s = &g_ppt.slides[g_ppt.active_slide];
            if (s->elem_count < PUREPOINT_MAX_ELEMS) {
                int ne = s->elem_count;
                s->elements[ne].type = ELEM_TITLE;
                s->elements[ne].x = 100;
                s->elements[ne].y = 100;
                s->elements[ne].w = 800;
                s->elements[ne].h = 80;
                s->elements[ne].fg_color = 0xFFFFFFFF;
                s->elements[ne].font_size = 2;
                strcpy(s->elements[ne].text, "Click to edit title");
                s->elem_count++;
                g_ppt.selected_elem = ne;
                WIN_DIRTY(win);
            }
        }
        bx += 72;

        // [+Bullet Box]
        if (rx >= bx && rx <= bx + 68) {
            purepoint_push_undo();
            ppt_slide_t *s = &g_ppt.slides[g_ppt.active_slide];
            if (s->elem_count < PUREPOINT_MAX_ELEMS) {
                int ne = s->elem_count;
                s->elements[ne].type = ELEM_BULLET;
                s->elements[ne].x = 100;
                s->elements[ne].y = 240 + (ne * 55);
                if (s->elements[ne].y > 800) s->elements[ne].y = 400;
                s->elements[ne].w = 800;
                s->elements[ne].h = 45;
                s->elements[ne].fg_color = 0xFFE2E8F0;
                s->elements[ne].font_size = 0;
                strcpy(s->elements[ne].text, "Key presentation bullet point");
                s->elem_count++;
                g_ppt.selected_elem = ne;
                WIN_DIRTY(win);
            }
        }
        bx += 76;

        // [+Shape Box]
        if (rx >= bx && rx <= bx + 66) {
            purepoint_push_undo();
            ppt_slide_t *s = &g_ppt.slides[g_ppt.active_slide];
            if (s->elem_count < PUREPOINT_MAX_ELEMS) {
                int ne = s->elem_count;
                s->elements[ne].type = ELEM_RECT;
                s->elements[ne].x = 350;
                s->elements[ne].y = 480;
                s->elements[ne].w = 300;
                s->elements[ne].h = 140;
                s->elements[ne].bg_color = COL_ORANGE_ACCENT;
                s->elem_count++;
                g_ppt.selected_elem = ne;
                WIN_DIRTY(win);
            }
        }
        bx += 74;

        // [Theme Cycle]
        if (rx >= bx && rx <= bx + 64) {
            purepoint_push_undo();
            ppt_slide_t *s = &g_ppt.slides[g_ppt.active_slide];
            for (int t = 0; t < THEME_COUNT; t++) {
                if (s->bg_color == THEME_BG_COLORS[t]) {
                    s->bg_color = THEME_BG_COLORS[(t + 1) % THEME_COUNT];
                    break;
                }
            }
            WIN_DIRTY(win);
        }
        bx += 72;

        // [Save]
        if (rx >= bx && rx <= bx + 58) {
            purepoint_save_to_disk("/VULTUREX.PPT");
            WIN_DIRTY(win);
        }
        bx += 66;

        // [VultureX] SIH Hackathon Reload
        if (rx >= bx && rx <= bx + 84) {
            purepoint_load_vulturex_deck();
            WIN_DIRTY(win);
        }

        spinlock_irq_release(&ppt_lock);
        return;
    }

    /* 2. Sidebar Thumbnail Clicks */
    if (rx < SIDEBAR_W && ry >= SIDEBAR_Y && is_click) {
        int th = 71;
        int item_spacing = 14;

        for (int i = 0; i < g_ppt.slide_count; i++) {
            int ty = SIDEBAR_Y + 36 + (i * (th + item_spacing)) - g_ppt.sidebar_scroll;
            if (ry >= ty && ry <= ty + th) {
                g_ppt.active_slide = i;
                g_ppt.selected_elem = -1;
                g_ppt.is_editing_text = 0;
                WIN_DIRTY(win);
                break;
            }
        }
        spinlock_irq_release(&ppt_lock);
        return;
    }

    /* 3. Canvas Element Selection and Dragging */
    if (rx >= c.cx && rx <= c.cx + c.cw && ry >= c.cy && ry <= c.cy + c.ch) {
        ppt_slide_t *slide = &g_ppt.slides[g_ppt.active_slide];

        if (buttons & 1) {
            if (!g_ppt.is_dragging) {
                if (!is_click) {
                    spinlock_irq_release(&ppt_lock);
                    return;
                }
                int hit = -1;
                for (int i = slide->elem_count - 1; i >= 0; i--) {
                    int px, py, pw, ph;
                    elem_to_pixel(&c, &slide->elements[i], &px, &py, &pw, &ph);
                    if (rx >= px && rx <= px + pw && ry >= py && ry <= py + ph) {
                        hit = i;
                        break;
                    }
                }

                if (hit >= 0) {
                    if (g_ppt.selected_elem == hit) {
                        g_ppt.is_editing_text = 1;
                        g_ppt.cursor_pos = strlen(slide->elements[hit].text);
                    } else {
                        g_ppt.selected_elem = hit;
                        g_ppt.is_editing_text = 0;
                    }
                    g_ppt.is_dragging = 1;
                    g_ppt.drag_start_x = rx;
                    g_ppt.drag_start_y = ry;
                    g_ppt.orig_elem_x = slide->elements[hit].x;
                    g_ppt.orig_elem_y = slide->elements[hit].y;
                    WIN_DIRTY(win);
                } else {
                    g_ppt.selected_elem = -1;
                    g_ppt.is_editing_text = 0;
                    WIN_DIRTY(win);
                }
            } else if (g_ppt.selected_elem >= 0) {
                int dx = rx - g_ppt.drag_start_x;
                int dy = ry - g_ppt.drag_start_y;
                int norm_dx = (dx * 1000) / c.cw;
                int norm_dy = (dy * 1000) / c.ch;

                ppt_element_t *el = &slide->elements[g_ppt.selected_elem];
                el->x = g_ppt.orig_elem_x + norm_dx;
                el->y = g_ppt.orig_elem_y + norm_dy;
                if (el->x < 0) el->x = 0;
                if (el->y < 0) el->y = 0;
                if (el->x > 950) el->x = 950;
                if (el->y > 950) el->y = 950;
                WIN_DIRTY(win);
            }
        } else {
            g_ppt.is_dragging = 0;
        }
    } else {
        g_ppt.is_dragging = 0;
    }

    spinlock_irq_release(&ppt_lock);
}

static void purepoint_on_key(void *w, int key, char ascii) {
    window_t *win = (window_t *)w;
    if (!win) return;

    spinlock_irq_acquire(&ppt_lock);

    /* 1. Presentation Mode Keyboard Navigation */
    if (g_ppt.is_presenting) {
        if (ascii == 27) { // Escape
            g_ppt.is_presenting = 0;
            WIN_DIRTY(win);
            spinlock_irq_release(&ppt_lock);
            return;
        }
        if (key == 0x4D || key == 0x50 || ascii == ' ' || ascii == '\n' || ascii == '\r') {
            if (g_ppt.active_slide < g_ppt.slide_count - 1) {
                g_ppt.active_slide++;
                WIN_DIRTY(win);
            }
            spinlock_irq_release(&ppt_lock);
            return;
        }
        if (key == 0x4B || key == 0x48 || ascii == '\b') {
            if (g_ppt.active_slide > 0) {
                g_ppt.active_slide--;
                WIN_DIRTY(win);
            }
            spinlock_irq_release(&ppt_lock);
            return;
        }
        spinlock_irq_release(&ppt_lock);
        return;
    }

    /* 2. Global Shortcuts */
    if (key == 0x3F) { // F5
        g_ppt.is_presenting = 1;
        g_ppt.selected_elem = -1;
        g_ppt.is_editing_text = 0;
        WIN_DIRTY(win);
        spinlock_irq_release(&ppt_lock);
        return;
    }

    if (ctrl_pressed) {
        if (ascii == 'z' || ascii == 'Z') {
            purepoint_undo();
            spinlock_irq_release(&ppt_lock);
            return;
        }
        if (ascii == 'y' || ascii == 'Y') {
            purepoint_redo();
            spinlock_irq_release(&ppt_lock);
            return;
        }
        if (ascii == 's' || ascii == 'S') {
            purepoint_save_to_disk("/VULTUREX.PPT");
            spinlock_irq_release(&ppt_lock);
            return;
        }
    }

    /* 3. Text Editing */
    if (g_ppt.selected_elem >= 0) {
        ppt_slide_t *slide = &g_ppt.slides[g_ppt.active_slide];
        ppt_element_t *el = &slide->elements[g_ppt.selected_elem];
        int len = strlen(el->text);

        if (key == 0x53 && !g_ppt.is_editing_text) {
            purepoint_push_undo();
            for (int i = g_ppt.selected_elem; i < slide->elem_count - 1; i++) {
                slide->elements[i] = slide->elements[i + 1];
            }
            slide->elem_count--;
            g_ppt.selected_elem = -1;
            WIN_DIRTY(win);
            spinlock_irq_release(&ppt_lock);
            return;
        }

        if (key == 0x4B) { // Left
            if (g_ppt.cursor_pos > 0) g_ppt.cursor_pos--;
            WIN_DIRTY(win);
            spinlock_irq_release(&ppt_lock);
            return;
        }
        if (key == 0x4D) { // Right
            if (g_ppt.cursor_pos < len) g_ppt.cursor_pos++;
            WIN_DIRTY(win);
            spinlock_irq_release(&ppt_lock);
            return;
        }

        if (ascii == '\b') {
            purepoint_push_undo();
            if (g_ppt.cursor_pos > 0) {
                for (int i = g_ppt.cursor_pos - 1; i <= len; i++) {
                    el->text[i] = el->text[i + 1];
                }
                g_ppt.cursor_pos--;
                WIN_DIRTY(win);
            }
            spinlock_irq_release(&ppt_lock);
            return;
        }

        if (ascii >= 32 && ascii <= 126) {
            if (len < PUREPOINT_TEXT_MAX - 2) {
                purepoint_push_undo();
                for (int i = len; i >= g_ppt.cursor_pos; i--) {
                    el->text[i + 1] = el->text[i];
                }
                el->text[g_ppt.cursor_pos] = ascii;
                g_ppt.cursor_pos++;
                WIN_DIRTY(win);
            }
            spinlock_irq_release(&ppt_lock);
            return;
        }
    }

    spinlock_irq_release(&ppt_lock);
}

static void purepoint_on_scroll(void *w, int direction) {
    window_t *win = (window_t *)w;
    if (!win) return;

    spinlock_irq_acquire(&ppt_lock);
    if (direction < 0) {
        if (g_ppt.active_slide < g_ppt.slide_count - 1) {
            g_ppt.active_slide++;
            g_ppt.selected_elem = -1;
            WIN_DIRTY(win);
        }
    } else {
        if (g_ppt.active_slide > 0) {
            g_ppt.active_slide--;
            g_ppt.selected_elem = -1;
            WIN_DIRTY(win);
        }
    }
    spinlock_irq_release(&ppt_lock);
}

static void purepoint_on_close(void *w) {
    (void)w;
    if (cached_slide_pixels) {
        kfree(cached_slide_pixels);
        cached_slide_pixels = 0;
    }
    cached_slide_idx = -1;

    if (scaled_slide_cache) {
        kfree(scaled_slide_cache);
        scaled_slide_cache = 0;
    }
    scaled_cache_w = 0;
    scaled_cache_h = 0;
    scaled_cache_slide = -1;

    for (int i = 0; i < PUREPOINT_MAX_SLIDES; i++) {
        if (cached_thumbs[i]) {
            kfree(cached_thumbs[i]);
            cached_thumbs[i] = 0;
        }
    }

    ppt_win = 0;
}

/* ========================================================================= */
/*                         APPLICATION ENTRYPOINTS                           */
/* ========================================================================= */

void purepoint_open(const char *path) {
    if (!ppt_win) {
        purepoint_init();
    } else {
        winmgr_bring_to_front(ppt_win);
    }

    if (path && path[0]) {
        purepoint_load_from_disk(path);
    }
}

void purepoint_init(void) {
    print_serial("[PurePoint] Initializing PurePoint Presentation Suite...\n");

    ttf_load_browser_font();

    purepoint_create_default_deck();

    extern int screen_width;
    extern int screen_height;

    int w = 1180;
    int h = 760;
    if (screen_width > 0 && screen_width < 1240) {
        w = screen_width - 40;
    }
    if (screen_height > 0 && screen_height < 820) {
        h = screen_height - 60;
    }

    ppt_win = winmgr_create_window(-1, -1, w, h, "PurePoint - VultureX.pptx");
    if (!ppt_win) {
        print_serial("[PurePoint] Failed to create window!\n");
        return;
    }

    ppt_win->app_type = 19;
    winmgr_set_window_size_limits(ppt_win, 680, 440, 0, 0);
    ppt_win->draw = (void (*)(void *))purepoint_draw;
    ppt_win->on_mouse = (void (*)(void *, int, int, int))purepoint_on_mouse;
    ppt_win->on_key = (void (*)(void *, int, char))purepoint_on_key;
    ppt_win->on_scroll = (void (*)(void *, int))purepoint_on_scroll;
    ppt_win->on_close = purepoint_on_close;

    WIN_DIRTY(ppt_win);
    print_serial("[PurePoint] Ready.\n");
}
