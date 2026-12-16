#include "../kernel/window.h"
#include "../kernel/string.h"
#include "../kernel/heap.h"
#include "../fs/fs.h"
#include "../drivers/mp3.h"
#include "../kernel/image.h"

// Colors matching the Spotify theme
#define COL_SP_BG           0xFF121212
#define COL_SP_SIDEBAR      0xFF0B0E14
#define COL_SP_BOTTOM       0xFF181818
#define COL_SP_CARD         0xFF181818
#define COL_SP_CARD_HOVER   0xFF262A36
#define COL_SP_TEXT_WHT     0xFFFFFFFF
#define COL_SP_TEXT_MUTED   0xFFA0A6B2
#define COL_SP_ACCENT       0xFF1DB954
#define COL_SP_GRAD_TOP     0xFF2A1C3D

typedef struct {
    char title[128];
    char filename_mp3[128];
    char filename_png[128];
    uint32_t *cover_img;
    int cover_w;
    int cover_h;
} song_entry_t;

#define MAX_SONGS 32
#define MAX_SEARCH_RESULTS 16

typedef enum {
    SECTION_LIKED_SONGS = 0,
    SECTION_LOCAL_SONGS = 1,
    SECTION_CHILL_VIBES = 2,
    SECTION_FOCUS       = 3,
    SECTION_WORKOUT     = 4,
    SECTION_GAMING      = 5,
    SECTION_LATE_NIGHT  = 6,
    SECTION_SEARCH      = 7
} song_section_t;

#define SECTION_COUNT 7

typedef struct {
    const char *title;
    const char *subtitle;
    uint32_t grad_top;
    uint32_t grad_bot;
} playlist_card_info_t;

typedef struct {
    window_t *win;
    
    // Local songs stored on system
    song_entry_t local_songs[MAX_SONGS];
    int local_song_count;
    
    // YouTube search results (displayed in center area!)
    song_entry_t search_results[MAX_SEARCH_RESULTS];
    int search_result_count;
    
    // Currently playing song
    song_entry_t current_song;
    int has_current_song;
    int current_is_local;
    int current_local_idx;
    int is_playing;
    
    // UI state
    song_section_t active_section;
    int hover_section;      // sidebar playlist card hovered (0..6)
    int hover_center_row;   // center row hovered (0..N)
    int hover_btn;          // 1=prev, 2=play, 3=next
    
    // Smooth transitions
    animation_t section_anim;      // for silky-smooth section transitions
    animation_t progress_anim;
    animation_t thumb_scale_anim;
    
    // Now playing expanded modal
    int show_now_playing;
    animation_t now_playing_anim;
    
    // Search
    char search_query[64];
    int search_cursor;
    int search_focused;
    int yt_fetching;
    int yt_loading_audio;
    
    // Lyrics
    char lyrics_text[8192];
    int lyrics_loaded; // 0=none, 1=loading, 2=loaded, -1=failed
    float lyrics_scroll_y;
    float lyrics_line_scales[512];
} song_app_t;

window_t *song_player_win = 0;

extern unsigned int get_timer_ticks(void);
extern void compositor_invalidate_rect(int x, int y, int w, int h);

static void play_local_song(song_app_t *app, int idx);
static void draw_bottom_bar(window_t *win, song_app_t *app);
static void render_search_row(window_t *win, song_app_t *app, int i, int row_y, int is_hover);
static void render_local_row(window_t *win, song_app_t *app, int i, int row_y, int is_hover);

void song_player_update(window_t *win) {
    song_app_t *app = (song_app_t *)win->user_data;
    if (!app) return;
    
    extern void audio_poll(void);
    audio_poll();

    // Auto-advance song if playback finished
    if (app->is_playing) {
        uint32_t pos_ms = 0, dur_ms = 0;
        mp3_get_progress(&pos_ms, &dur_ms);
        extern int audio_is_playback_done(void);
        if ((dur_ms > 0 && pos_ms >= dur_ms) || (audio_is_playback_done() && dur_ms > 0)) {
            if (app->current_is_local && app->local_song_count > 0) {
                int next_idx = (app->current_local_idx + 1) % app->local_song_count;
                play_local_song(app, next_idx);
            } else {
                app->is_playing = 0;
            }
        }
    }

    static unsigned int last_song_update = 0;
    unsigned int now = get_timer_ticks();
    
    // Update progress bar ~5 times per second (every 50 ticks) — saves massive CPU
    if (app->is_playing && (now - last_song_update >= 50)) {
        last_song_update = now;
        // Only invalidate the bottom bar + wave margin, NOT the entire window
        if (app->now_playing_anim.current_val > 0.001f) {
            win->needs_redraw = 1;
            winmgr_invalidate_rect(win, 0, 0, win->width, win->height);
            compositor_invalidate_rect(win->x, win->y, win->width, win->height);
        } else {
            draw_bottom_bar(win, app);
            int by = win->height - 110; // 90px bar + 20px wave headroom
            compositor_invalidate_rect(win->x, win->y + by, win->width, 110);
        }
    }
}

// Helper to get app state
static song_app_t *get_app(window_t *win) {
    return (song_app_t *)win->user_data;
}

#define SONG_FILE_CACHE_ENTRIES 4

typedef struct {
    char filename[128];
    uint8_t *data;
    int size;
    uint32_t last_used;
} song_file_cache_t;

static song_file_cache_t g_song_cache[SONG_FILE_CACHE_ENTRIES] = {0};
static uint32_t g_song_cache_clock = 1;

// Retrieve a cached file buffer in RAM, reading from disk only on cache miss.
// Returned pointer is managed by the cache and MUST NOT be freed by the caller.
static const uint8_t *song_get_cached_file(const char *filename, int *out_size) {
    if (!filename || !filename[0]) return NULL;

    // 1. Check if already cached in RAM
    for (int i = 0; i < SONG_FILE_CACHE_ENTRIES; i++) {
        if (g_song_cache[i].data && strcmp(g_song_cache[i].filename, filename) == 0) {
            g_song_cache[i].last_used = ++g_song_cache_clock;
            if (out_size) *out_size = g_song_cache[i].size;
            return g_song_cache[i].data;
        }
    }

    // 2. Cache miss: find empty or LRU slot
    int lru_idx = 0;
    uint32_t min_clock = 0xFFFFFFFF;
    for (int i = 0; i < SONG_FILE_CACHE_ENTRIES; i++) {
        if (!g_song_cache[i].data) {
            lru_idx = i;
            break;
        }
        if (g_song_cache[i].last_used < min_clock) {
            min_clock = g_song_cache[i].last_used;
            lru_idx = i;
        }
    }

    // 3. Evict old entry if slot was occupied
    if (g_song_cache[lru_idx].data) {
        kfree(g_song_cache[lru_idx].data);
        g_song_cache[lru_idx].data = NULL;
        g_song_cache[lru_idx].filename[0] = 0;
    }

    // 4. Read from disk into cache slot
    file_entry_t *f = fs_find(filename);
    if (!f) return NULL;
    uint8_t *buf = (uint8_t *)kmalloc(f->size);
    if (!buf) return NULL;
    int rs = fs_read(filename, buf);
    if (rs <= 0) {
        kfree(buf);
        return NULL;
    }

    strncpy(g_song_cache[lru_idx].filename, filename, sizeof(g_song_cache[lru_idx].filename) - 1);
    g_song_cache[lru_idx].filename[sizeof(g_song_cache[lru_idx].filename) - 1] = 0;
    g_song_cache[lru_idx].data = buf;
    g_song_cache[lru_idx].size = rs;
    g_song_cache[lru_idx].last_used = ++g_song_cache_clock;

    if (out_size) *out_size = rs;
    return buf;
}

// Backward-compatible alias
static inline const uint8_t *song_read_file(const char *filename, int *out_size) {
    return song_get_cached_file(filename, out_size);
}

// Helper to load image
static uint32_t *load_cover_image(const char *filename, int *w, int *h) {
    int file_size = 0;
    const uint8_t *file_data = song_get_cached_file(filename, &file_size);
    if (!file_data) return NULL;
    
    int channels;
    uint8_t *img = stbi_load_from_memory(file_data, file_size, w, h, &channels, 4);
    if (!img) return NULL;
    
    int total_pixels = (*w) * (*h);
    uint32_t *argb = (uint32_t *)kmalloc(total_pixels * 4);
    for (int i = 0; i < total_pixels; i++) {
        uint8_t r = img[i*4 + 0];
        uint8_t g = img[i*4 + 1];
        uint8_t b = img[i*4 + 2];
        uint8_t a = img[i*4 + 3];
        argb[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    stbi_image_free(img);
    return argb;
}

static void load_local_songs(song_app_t *app) {
    app->local_song_count = 0;
    FileInfo *list = (FileInfo *)kmalloc(256 * sizeof(FileInfo));
    if (!list) return;
    int count = fs_list_files("/", list, 256);
    for (int i = 0; i < count && app->local_song_count < MAX_SONGS; i++) {
        if (list[i].name[0] == 0) continue;
        if (strstr(list[i].name, ".MP3") || strstr(list[i].name, ".mp3")) {
            song_entry_t *s = &app->local_songs[app->local_song_count];
            strcpy(s->filename_mp3, list[i].name);
            strcpy(s->title, list[i].name);
            char *dot = strstr(s->title, ".");
            if (dot) *dot = 0;

            if (strstr(list[i].name, "MISS") || strstr(list[i].name, "miss")) {
                strcpy(s->title, "Missing Piece - David Michael Wyatt");
            } else if (strstr(list[i].name, "ONE") || strstr(list[i].name, "DIRE") ||
                       strstr(list[i].name, "one") || strstr(list[i].name, "dire")) {
                strcpy(s->title, "Night Changes - One Direction");
            }

            strcpy(s->filename_png, list[i].name);
            char *pdot = strstr(s->filename_png, ".");
            if (pdot) strcpy(pdot, ".PNG");
            else strcat(s->filename_png, ".PNG");

            s->cover_img = load_cover_image(s->filename_png, &s->cover_w, &s->cover_h);
            app->local_song_count++;
        }
    }
    kfree(list);
}

static char search_query_global[64];
static void yt_search_thread(void) {
    char url[256];
    strcpy(url, "http://10.0.2.2:7862/ytsearch?q=");
    int j = strlen(url);
    for (int i = 0; search_query_global[i] && j < 255; i++) {
        if (search_query_global[i] == ' ') url[j++] = '+';
        else url[j++] = search_query_global[i];
    }
    url[j] = 0;
    
    char *res = kmalloc(32768);
    if (res && song_player_win) {
        extern int http_get(const char*, char*, int);
        int len = http_get(url, res, 32767);
        if (len > 0) {
            res[len] = 0;
            song_app_t *app = get_app(song_player_win);
            if (app) {
                // Free previous search cover images if any
                for (int i = 0; i < app->search_result_count; i++) {
                    if (app->search_results[i].cover_img) {
                        kfree(app->search_results[i].cover_img);
                        app->search_results[i].cover_img = 0;
                    }
                }
                app->search_result_count = 0;
                char *line = res;
                while (line && *line && app->search_result_count < MAX_SEARCH_RESULTS) {
                    char *next = strchr(line, '\n');
                    if (next) *next = 0;
                    char *sep = strchr(line, '|');
                    if (sep) {
                        *sep = 0;
                        song_entry_t *entry = &app->search_results[app->search_result_count];
                        strncpy(entry->title, line, 127);
                        entry->title[127] = 0;
                        strcpy(entry->filename_mp3, "yt:");
                        strncat(entry->filename_mp3, sep + 1, 11);
                        entry->cover_img = 0;
                        entry->cover_w = 0;
                        entry->cover_h = 0;
                        app->search_result_count++;
                    }
                    if (next) line = next + 1;
                    else break;
                }
                app->yt_fetching = 0;
                song_player_win->needs_redraw = 1;
                WIN_DIRTY(song_player_win);

                // Download thumbnails progressively into search_results with cooperative yielding
                for (int i = 0; i < app->search_result_count; i++) {
                    if (strncmp(app->search_results[i].filename_mp3, "yt:", 3) == 0 && !app->search_results[i].cover_img) {
                        char thumb_url[256];
                        strcpy(thumb_url, "http://10.0.2.2:7862/ytthumb?id=");
                        strncat(thumb_url, app->search_results[i].filename_mp3 + 3, 20);
                        
                        char *tdata = kmalloc(32768); // 32KB is plenty for 44x44 optimized JPEG
                        if (tdata) {
                            int tlen = http_get(thumb_url, tdata, 32767);
                            if (tlen > 0) {
                                int w, h, channels;
                                uint8_t *img = stbi_load_from_memory((uint8_t*)tdata, tlen, &w, &h, &channels, 4);
                                if (img) {
                                    int target_w = 44, target_h = 44;
                                    uint32_t *thumb = (uint32_t *)kmalloc(target_w * target_h * sizeof(uint32_t));
                                    if (thumb) {
                                        for (int ty = 0; ty < target_h; ty++) {
                                            int sy = (ty * h) / target_h;
                                            for (int tx = 0; tx < target_w; tx++) {
                                                int sx = (tx * w) / target_w;
                                                int p = sy * w + sx;
                                                uint8_t r = img[p*4 + 0];
                                                uint8_t g = img[p*4 + 1];
                                                uint8_t b = img[p*4 + 2];
                                                uint8_t a = img[p*4 + 3];
                                                thumb[ty * target_w + tx] = (a << 24) | (r << 16) | (g << 8) | b;
                                            }
                                        }
                                        app->search_results[i].cover_img = thumb;
                                        app->search_results[i].cover_w = target_w;
                                        app->search_results[i].cover_h = target_h;
                                        if (app->active_section == SECTION_SEARCH && !app->section_anim.active && song_player_win) {
                                            float at = app->section_anim.current_val;
                                            if (at < 0.0f) at = 0.0f;
                                            if (at > 1.0f) at = 1.0f;
                                            int sy = (int)((1.0f - at) * 18.0f);
                                            int row_y = 75 + sy + 40 + i * 56;
                                            render_search_row(song_player_win, app, i, row_y, app->hover_center_row == i);
                                        } else if (song_player_win) {
                                            song_player_win->needs_redraw = 1;
                                            WIN_DIRTY(song_player_win);
                                        }
                                    }
                                    stbi_image_free(img);
                                }
                            }
                            kfree(tdata);
                        }
                        // Cooperative yield after each thumbnail to keep OS 100% fluid
                        extern void kernel_poll_events(void);
                        kernel_poll_events();
                        __asm__ volatile("int $49");
                    }
                }
            }
        }
        kfree(res);
    }
    if (song_player_win) {
        song_app_t *app = get_app(song_player_win);
        if (app) app->yt_fetching = 0;
    }
    extern void exit(int status);
    exit(0);
}

static char lyrics_fetch_title[128];
static void lyrics_fetch_thread(void) {
    if (song_player_win) {
        song_app_t *app = (song_app_t *)song_player_win->user_data;
        if (app) app->lyrics_loaded = 1;
        song_player_win->needs_redraw = 1;
        WIN_DIRTY(song_player_win);
    }

    char url[512];
    strcpy(url, "http://10.0.2.2:7862/ytlyrics?q=");
    int j = strlen(url);
    for (int i = 0; lyrics_fetch_title[i] && j < 511 - 3; i++) {
        unsigned char c = lyrics_fetch_title[i];
        if (c == ' ') {
            url[j++] = '+';
        } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            url[j++] = c;
        } else {
            const char *hex = "0123456789ABCDEF";
            url[j++] = '%';
            url[j++] = hex[c >> 4];
            url[j++] = hex[c & 15];
        }
    }
    url[j] = 0;
    
    char *ldata = kmalloc(8192);
    if (ldata) {
        extern int http_get(const char*, char*, int);
        int len = http_get(url, ldata, 8191);
        if (song_player_win) {
            song_app_t *app = (song_app_t *)song_player_win->user_data;
            if (app) {
                if (len > 0) {
                    ldata[len] = 0;
                    strncpy(app->lyrics_text, ldata, 8191);
                    app->lyrics_text[8191] = 0;
                    app->lyrics_loaded = 2;
                } else {
                    app->lyrics_loaded = -1;
                }
                app->lyrics_scroll_y = 0;
                song_player_win->needs_redraw = 1;
                WIN_DIRTY(song_player_win);
            }
        }
        kfree(ldata);
    }
    extern void exit(int status);
    exit(0);
}

static char yt_fetch_vid[64];

static void local_play_thread(void) {
    if (song_player_win) {
        song_app_t *app = (song_app_t *)song_player_win->user_data;
        if (!app) return;

        extern void kernel_poll_events(void);
        kernel_poll_events();
        __asm__ volatile("int $49");

        int fsize = 0;
        const uint8_t *fdata = song_get_cached_file(app->current_song.filename_mp3, &fsize);
        if (fdata) {
            mp3_play(fdata, fsize);
        }
        song_player_win->needs_redraw = 1;
        WIN_DIRTY(song_player_win);
    }
}

static void yt_play_thread(void) {
    if (song_player_win) {
        song_app_t *app = (song_app_t *)song_player_win->user_data;
        if (app) app->yt_loading_audio = 1;
        song_player_win->needs_redraw = 1;
        WIN_DIRTY(song_player_win);
    }

    // Yield before heavy work so UI can update the loading indicator
    extern void kernel_poll_events(void);
    kernel_poll_events();
    __asm__ volatile("int $49");

    char url[256];
    strcpy(url, "http://10.0.2.2:7862/ytplay?id=");
    strcat(url, yt_fetch_vid);
    int max_size = 6000000;
    uint8_t *fdata = kmalloc(max_size);
    int played = 0;
    if (fdata) {
        extern int http_get(const char*, char*, int);
        int rs = http_get(url, (char*)fdata, max_size);

        // Yield after download completes so UI stays fluid during decode
        kernel_poll_events();
        __asm__ volatile("int $49");

        if (rs > 1000) {
            int ret = mp3_play(fdata, rs);
            if (ret == 0) played = 1;
        }
        kfree(fdata);
    }

    // Yield after decode to let the system breathe
    kernel_poll_events();
    __asm__ volatile("int $49");
    
    if (song_player_win) {
        song_app_t *app = (song_app_t *)song_player_win->user_data;
        if (app) {
            app->yt_loading_audio = 0;
            app->is_playing = played;
        }
        song_player_win->needs_redraw = 1;
        WIN_DIRTY(song_player_win);
    }
    
    extern void exit(int status);
    exit(0);
}

static void song_stretch_blit(window_t *win, int dx, int dy, int dw, int dh, const uint32_t *src, int sw, int sh) {
    if (!src || !win || !win->surface || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    int min_y = (!(win->flags & WINDOW_FLAG_NO_TITLEBAR) && !win->in_frame_render) ? 32 : 0;
    int surf_w = win->surface_w > 0 ? win->surface_w : win->width;
    int surf_h = win->surface_h > 0 ? win->surface_h : win->height;

    // Fast path 1: 1:1 direct blit (e.g. 44x44 pre-scaled thumbnails)
    if (dw == sw && dh == sh) {
        for (int y = 0; y < dh; y++) {
            int sy_pos = dy + y;
            if (sy_pos < min_y || sy_pos >= surf_h) continue;
            int row_x = dx;
            int row_w = dw;
            int src_x = 0;
            if (row_x < 0) {
                src_x = -row_x;
                row_w += row_x;
                row_x = 0;
            }
            if (row_x + row_w > surf_w) {
                row_w = surf_w - row_x;
            }
            if (row_w <= 0) continue;

            uint32_t *dst_row = &win->surface[sy_pos * surf_w + row_x];
            const uint32_t *src_row = &src[y * sw + src_x];
            for (int x = 0; x < row_w; x++) {
                uint32_t c = src_row[x];
                if ((c >> 24) >= 128) {
                    dst_row[x] = c;
                }
            }
        }
        return;
    }

    // Fast path 2: Scaled blit with pre-calculated row offsets
    for (int y = 0; y < dh; y++) {
        int sy_pos = dy + y;
        if (sy_pos < min_y || sy_pos >= surf_h) continue;
        int sy = (y * sh) / dh;
        const uint32_t *src_row = &src[sy * sw];

        for (int x = 0; x < dw; x++) {
            int sx_pos = dx + x;
            if (sx_pos < 0 || sx_pos >= surf_w) continue;
            int sx = (x * sw) / dw;
            uint32_t color = src_row[sx];
            if ((color >> 24) >= 128) {
                win->surface[sy_pos * surf_w + sx_pos] = color;
            }
        }
    }
}

static const playlist_card_info_t g_playlists[SECTION_COUNT] = {
    { "Liked Songs",  "352 songs",   0xFF7928CA, 0xFF4A00E0 },
    { "Local Songs",  "Local Files", 0xFF00B4DB, 0xFF0083B0 },
    { "Chill Vibes",  "By You",      0xFF1A365D, 0xFF0F172A },
    { "Focus",        "By You",      0xFF1E293B, 0xFF0F172A },
    { "Workout",      "By You",      0xFFEA580C, 0xFF9A3412 },
    { "Gaming",       "By You",      0xFF7C3AED, 0xFF4338CA },
    { "Late Night",   "By You",      0xFF1E1B4B, 0xFF0F172A }
};

static void int_to_str(int n, char *buf) {
    if (n == 0) { buf[0] = '0'; buf[1] = 0; return; }
    char tmp[16];
    int i = 0, j = 0;
    while (n > 0 && i < 15) {
        tmp[i++] = '0' + (n % 10);
        n /= 10;
    }
    while (i > 0) {
        buf[j++] = tmp[--i];
    }
    buf[j] = 0;
}

static inline uint32_t song_grad_col(int y) {
    if (y <= 0) return 0xFF210B3B;
    if (y >= 350) return COL_SP_BG;
    int r = 0x21 + ((0x12 - 0x21) * y) / 350;
    int g = 0x0B + ((0x12 - 0x0B) * y) / 350;
    int b = 0x3B + ((0x12 - 0x3B) * y) / 350;
    return 0xFF000000 | (r << 16) | (g << 8) | b;
}

static void clear_row_bg(window_t *win, int x, int y, int w, int h) {
    if (y >= 350) {
        winmgr_fill_rect(win, x, y, w, h, COL_SP_BG);
    } else if (y + h <= 350) {
        winmgr_fill_rect_gradient_v(win, x, y, w, h, song_grad_col(y), song_grad_col(y + h));
    } else {
        int h1 = 350 - y;
        winmgr_fill_rect_gradient_v(win, x, y, w, h1, song_grad_col(y), COL_SP_BG);
        winmgr_fill_rect(win, x, 350, w, h - h1, COL_SP_BG);
    }
}

static void render_search_row(window_t *win, song_app_t *app, int i, int row_y, int is_hover) {
    if (!win || !app || i < 0 || i >= app->search_result_count) return;
    int mx = 250;
    int mw = win->width - mx;
    int mh = win->height - 90;
    if (row_y > mh - 40) return;

    int is_playing_this = (app->has_current_song && !app->current_is_local &&
                           strcmp(app->current_song.title, app->search_results[i].title) == 0 && app->is_playing);

    // Clear row background first
    clear_row_bg(win, mx + 30, row_y - 6, mw - 60, 52);

    if (is_hover) {
        winmgr_draw_rounded_rect_ex(win, mx + 30, row_y - 6, mw - 60, 52, COL_SP_CARD_HOVER, 0, 0, 8);
    }

    // # or Play icon
    char num_buf[8];
    int_to_str(i + 1, num_buf);
    if (is_playing_this) {
        winmgr_draw_text(win, mx + 40, row_y + 12, "||", COL_SP_ACCENT);
    } else if (is_hover) {
        winmgr_draw_text(win, mx + 40, row_y + 12, ">", COL_SP_TEXT_WHT);
    } else {
        winmgr_draw_text(win, mx + 40, row_y + 12, num_buf, COL_SP_TEXT_MUTED);
    }

    // Thumbnail (44x44)
    if (app->search_results[i].cover_img) {
        song_stretch_blit(win, mx + 70, row_y, 44, 44, app->search_results[i].cover_img, app->search_results[i].cover_w, app->search_results[i].cover_h);
    } else {
        winmgr_draw_rounded_rect_ex(win, mx + 70, row_y, 44, 44, 0xFF222634, 0, 0, 6);
        winmgr_draw_text(win, mx + 84, row_y + 14, "YT", COL_SP_ACCENT);
    }

    // Title & Source
    uint32_t t_col = is_playing_this ? COL_SP_ACCENT : COL_SP_TEXT_WHT;
    char disp_title[60];
    strncpy(disp_title, app->search_results[i].title, 55);
    disp_title[55] = 0;
    if (strlen(app->search_results[i].title) > 55) strcat(disp_title, "...");

    winmgr_draw_text(win, mx + 130, row_y + 4, disp_title, t_col);
    winmgr_draw_text(win, mx + 130, row_y + 24, "YouTube Music • Streaming", COL_SP_TEXT_MUTED);

    winmgr_draw_text(win, mx + mw - 120, row_y + 14, is_playing_this ? "Playing" : "Online", is_playing_this ? COL_SP_ACCENT : COL_SP_TEXT_MUTED);

    compositor_invalidate_rect(win->x + mx + 30, win->y + row_y - 6, mw - 60, 52);
}

static void render_local_row(window_t *win, song_app_t *app, int i, int row_y, int is_hover) {
    if (!win || !app || i < 0 || i >= app->local_song_count) return;
    int mx = 250;
    int mw = win->width - mx;
    int mh = win->height - 90;
    if (row_y > mh - 40) return;

    int is_playing_this = (app->has_current_song && app->current_is_local &&
                           app->current_local_idx == i && app->is_playing);

    // Clear row background first
    clear_row_bg(win, mx + 30, row_y - 6, mw - 60, 48);

    if (is_hover) {
        winmgr_draw_rounded_rect_ex(win, mx + 30, row_y - 6, mw - 60, 48, COL_SP_CARD_HOVER, 0, 0, 8);
    }

    // # or Play icon
    char num_buf[8];
    int_to_str(i + 1, num_buf);
    winmgr_draw_text(win, mx + 40, row_y + 10, is_hover ? ">" : num_buf, is_playing_this ? COL_SP_ACCENT : COL_SP_TEXT_MUTED);

    // Cover thumbnail (36x36)
    if (app->local_songs[i].cover_img) {
        song_stretch_blit(win, mx + 70, row_y, 36, 36, app->local_songs[i].cover_img, app->local_songs[i].cover_w, app->local_songs[i].cover_h);
    } else {
        winmgr_draw_rounded_rect_ex(win, mx + 70, row_y, 36, 36, 0xFF2A2E3B, 0, 0, 6);
        winmgr_draw_circle_solid(win, mx + 88, row_y + 18, 5, 0xFF00B4DB);
    }

    // Title & Subtitle
    winmgr_draw_text(win, mx + 120, row_y + 2, app->local_songs[i].title, is_playing_this ? COL_SP_ACCENT : COL_SP_TEXT_WHT);
    int p_idx = (int)app->active_section;
    if (p_idx >= SECTION_COUNT) p_idx = 0;
    winmgr_draw_text(win, mx + 120, row_y + 20, (app->active_section == SECTION_LOCAL_SONGS) ? "Local Audio • PureOS" : g_playlists[p_idx].title, COL_SP_TEXT_MUTED);

    // Status & Audio badge
    if (app->active_section == SECTION_LOCAL_SONGS) {
        if (is_playing_this) {
            winmgr_draw_text(win, mx + mw - 220, row_y + 10, "Playing", COL_SP_ACCENT);
        } else {
            winmgr_draw_text(win, mx + mw - 220, row_y + 10, "Ready", COL_SP_TEXT_MUTED);
        }
        winmgr_draw_text(win, mx + mw - 80, row_y + 10, "MP3", COL_SP_TEXT_MUTED);
    } else {
        winmgr_draw_text(win, mx + mw - 120, row_y + 10, "PureOS", COL_SP_TEXT_MUTED);
    }

    compositor_invalidate_rect(win->x + mx + 30, win->y + row_y - 6, mw - 60, 48);
}

static void draw_playlist_icon(window_t *win, int x, int y, int size, int section_idx) {
    if (section_idx < 0 || section_idx >= SECTION_COUNT) return;
    uint32_t top = g_playlists[section_idx].grad_top;
    uint32_t bot = g_playlists[section_idx].grad_bot;
    
    // Draw rounded background with subtle vertical gradient
    winmgr_draw_rounded_rect_ex(win, x, y, size, size, top, 0, 0, 8);
    for (int r = 4; r < size - 4; r++) {
        float f = (float)r / (float)size;
        int cr = (int)(((top >> 16) & 0xFF) * (1.0f - f) + ((bot >> 16) & 0xFF) * f);
        int cg = (int)(((top >> 8) & 0xFF) * (1.0f - f) + ((bot >> 8) & 0xFF) * f);
        int cb = (int)((top & 0xFF) * (1.0f - f) + (bot & 0xFF) * f);
        uint32_t col = 0xFF000000 | (cr << 16) | (cg << 8) | cb;
        winmgr_fill_rect(win, x + 1, y + r, size - 2, 1, col);
    }
    
    int cx = x + size / 2;
    int cy = y + size / 2;
    
    if (section_idx == SECTION_LIKED_SONGS) {
        // Crisp White Heart Icon matching Image 2
        winmgr_draw_circle_solid(win, cx - 4, cy - 3, 5, 0xFFFFFFFF);
        winmgr_draw_circle_solid(win, cx + 4, cy - 3, 5, 0xFFFFFFFF);
        for (int dy = 0; dy <= 9; dy++) {
            int span = 8 - (dy * 8) / 9;
            if (span < 1) span = 1;
            winmgr_fill_rect(win, cx - span, cy - 1 + dy, span * 2 + 1, 1, 0xFFFFFFFF);
        }
    } else if (section_idx == SECTION_LOCAL_SONGS) {
        // Sleek Vinyl Record Disc with cyan label and groove rings
        winmgr_draw_circle_solid(win, cx, cy, 14, 0xFF14171F);
        winmgr_draw_circle_aa(win, cx, cy, 13, 0xFF384050);
        winmgr_draw_circle_aa(win, cx, cy, 9, 0xFF202634);
        winmgr_draw_circle_solid(win, cx, cy, 5, 0xFF00B4DB);
        winmgr_draw_circle_solid(win, cx, cy, 2, 0xFFFFFFFF);
    } else if (section_idx == SECTION_CHILL_VIBES) {
        // Mountain silhouettes & night lake
        winmgr_draw_circle_solid(win, cx + 6, cy - 6, 4, 0xFFE2E8F0);
        for (int my = 0; my < 10; my++) {
            int span = my;
            winmgr_fill_rect(win, cx - 8 - span/2, cy + 2 + my/2, span + 1, 1, 0xFF334155);
        }
        for (int my = 0; my < 12; my++) {
            int span = my * 4 / 3;
            winmgr_fill_rect(win, cx + 2 - span/2, cy - 1 + my, span + 1, 1, 0xFF1E293B);
        }
        winmgr_fill_rect(win, x + 4, y + size - 8, size - 8, 3, 0xFF0F172A);
    } else if (section_idx == SECTION_FOCUS) {
        // Glowing moon with soft halo
        winmgr_draw_circle_solid(win, cx, cy, 9, 0xFFF8FAFC);
        winmgr_draw_circle_aa(win, cx, cy, 12, 0x6694A3B8);
    } else if (section_idx == SECTION_WORKOUT) {
        // Glowing sun & energy equalizer
        winmgr_draw_circle_solid(win, cx, cy - 4, 6, 0xFFFEF08A);
        winmgr_fill_rect(win, cx - 8, cy + 5, 2, 5, 0xFFFFFFFF);
        winmgr_fill_rect(win, cx - 4, cy + 2, 2, 8, 0xFFFFFFFF);
        winmgr_fill_rect(win, cx,     cy,     2, 10, 0xFFFFFFFF);
        winmgr_fill_rect(win, cx + 4, cy + 3, 2, 7, 0xFFFFFFFF);
        winmgr_fill_rect(win, cx + 8, cy + 6, 2, 4, 0xFFFFFFFF);
    } else if (section_idx == SECTION_GAMING) {
        // Radiant cyber starburst
        for (int dy = -7; dy <= 7; dy++) {
            int span = 7 - (dy < 0 ? -dy : dy);
            winmgr_fill_rect(win, cx - span, cy + dy, span * 2 + 1, 1, 0xFFC084FC);
        }
        winmgr_draw_circle_solid(win, cx, cy, 3, 0xFFFFFFFF);
    } else { // LATE NIGHT
        // Crescent moon
        winmgr_draw_circle_solid(win, cx, cy, 8, 0xFFE0E7FF);
        winmgr_draw_circle_solid(win, cx + 4, cy - 2, 7, top);
    }
}

static void draw_sidebar(window_t *win, song_app_t *app) {
    int sw = 250;
    int sh = win->height - 90;
    
    // Deep dark sidebar background matching Image 2
    winmgr_fill_rect(win, 0, 0, sw, sh, COL_SP_SIDEBAR);
    
    // Header: "Playlists" and "+"
    winmgr_draw_text(win, 24, 24, "Playlists", COL_SP_TEXT_WHT);
    winmgr_draw_text(win, sw - 36, 22, "+", COL_SP_TEXT_MUTED);
    
    int start_y = 60;
    int card_h = 56;
    int card_w = sw - 24;
    
    for (int i = 0; i < SECTION_COUNT; i++) {
        int card_y = start_y + i * (card_h + 4);
        int is_active = (app->active_section == (song_section_t)i);
        int is_hover = (app->hover_section == i);
        
        // Background highlight
        if (is_active) {
            winmgr_draw_rounded_rect_ex(win, 12, card_y, card_w, card_h, 0xFF1C2230, 0, 0, 8);
        } else if (is_hover) {
            winmgr_draw_rounded_rect_ex(win, 12, card_y, card_w, card_h, 0xFF141722, 0, 0, 8);
        }
        
        // Playlist Icon
        draw_playlist_icon(win, 20, card_y + 6, 44, i);
        
        // Text Titles
        uint32_t title_col = is_active ? COL_SP_ACCENT : COL_SP_TEXT_WHT;
        winmgr_draw_text(win, 74, card_y + 12, g_playlists[i].title, title_col);
        
        // Subtitle
        if (i == SECTION_LOCAL_SONGS) {
            char sub_buf[32];
            char cnt_str[16];
            int_to_str(app->local_song_count, cnt_str);
            strcpy(sub_buf, cnt_str);
            strcat(sub_buf, app->local_song_count == 1 ? " song" : " songs");
            winmgr_draw_text(win, 74, card_y + 32, sub_buf, COL_SP_TEXT_MUTED);
        } else {
            winmgr_draw_text(win, 74, card_y + 32, g_playlists[i].subtitle, COL_SP_TEXT_MUTED);
        }
    }
}

static int __attribute__((unused)) parse_lrc_time(const char *line, char **out_text) {
    if (line[0] == '[') {
        char *end = strchr(line, ']');
        if (end) {
            *out_text = end + 1;
            if (**out_text == ' ') (*out_text)++;
            if (line[3] == ':') {
                int m = (line[1] - '0') * 10 + (line[2] - '0');
                int s = (line[4] - '0') * 10 + (line[5] - '0');
                return m * 60 + s;
            }
            return -1; // metadata tag
        }
    }
    *out_text = (char *)line;
    return -1;
}

static void draw_main_area(window_t *win, song_app_t *app) {
    int mx = 250;
    int mw = win->width - mx;
    int mh = win->height - 90;
    
    // Smooth vertical gradient background
    winmgr_fill_rect_gradient_v(win, mx, 0, mw, 350, 0xFF210B3B, COL_SP_BG);
    winmgr_fill_rect(win, mx, 350, mw, mh - 350, COL_SP_BG);
    
    // Top Center Search Bar
    int search_w = 400;
    int search_x = mx + (mw - search_w) / 2;
    int search_y = 18;
    
    winmgr_draw_rounded_rect_ex(win, search_x, search_y, search_w, 38, 0xFF22252F, 0, 0, 19);
    if (app->search_focused) {
        winmgr_draw_rounded_rect_ex(win, search_x - 1, search_y - 1, search_w + 2, 40, 0, 1, COL_SP_ACCENT, 20);
    }
    
    if (strlen(app->search_query) == 0 && !app->search_focused) {
        winmgr_draw_text(win, search_x + 20, search_y + 11, "Search YouTube Music songs...", COL_SP_TEXT_MUTED);
    } else {
        winmgr_draw_text_mono(win, search_x + 20, search_y + 11, app->search_query, COL_SP_TEXT_WHT);
        if (app->search_focused) {
            int cur_x = search_x + 20 + winmgr_measure_text_mono(app->search_query);
            winmgr_draw_rect(win, cur_x, search_y + 10, 2, 18, COL_SP_TEXT_WHT);
        }
    }
    if (app->yt_fetching) {
        winmgr_draw_text(win, search_x + search_w + 15, search_y + 11, "Searching...", COL_SP_ACCENT);
    }
    
    // Smooth spring animation vertical offset for buttery-smooth transitions
    float anim_t = app->section_anim.current_val;
    if (anim_t < 0.0f) anim_t = 0.0f;
    if (anim_t > 1.0f) anim_t = 1.0f;
    int slide_y = (int)((1.0f - anim_t) * 18.0f);
    
    if (app->active_section == SECTION_LOCAL_SONGS) {
        // === LOCAL SONGS VIEW (CENTER AREA) ===
        int hero_y = 75 + slide_y;
        
        // Large Cover Art (110x110)
        if (app->local_song_count > 0 && app->local_songs[0].cover_img) {
            song_stretch_blit(win, mx + 30, hero_y, 110, 110, app->local_songs[0].cover_img, app->local_songs[0].cover_w, app->local_songs[0].cover_h);
        } else {
            draw_playlist_icon(win, mx + 30, hero_y, 110, SECTION_LOCAL_SONGS);
        }
        
        // Meta details
        winmgr_draw_text(win, mx + 160, hero_y + 10, "PLAYLIST", COL_SP_TEXT_MUTED);
        winmgr_draw_text(win, mx + 160, hero_y + 30, "Local Songs", COL_SP_TEXT_WHT);
        
        char meta_str[64];
        char cnt_str[16];
        int_to_str(app->local_song_count, cnt_str);
        strcpy(meta_str, cnt_str);
        strcat(meta_str, app->local_song_count == 1 ? " song • PureOS Local Files" : " songs • PureOS Local Files");
        winmgr_draw_text(win, mx + 160, hero_y + 55, meta_str, COL_SP_TEXT_MUTED);
        
        // Play All Button
        int btn_w = 110;
        int btn_h = 34;
        int btn_x = mx + 160;
        int btn_y = hero_y + 80;
        winmgr_draw_rounded_rect_ex(win, btn_x, btn_y, btn_w, btn_h, COL_SP_ACCENT, 0, 0, 17);
        winmgr_draw_text(win, btn_x + 22, btn_y + 9, ">  Play All", 0xFF000000);
        
        // Table Header
        int table_y = hero_y + 135;
        winmgr_draw_text(win, mx + 40, table_y, "#", COL_SP_TEXT_MUTED);
        winmgr_draw_text(win, mx + 90, table_y, "TITLE", COL_SP_TEXT_MUTED);
        winmgr_draw_text(win, mx + mw - 220, table_y, "STATUS", COL_SP_TEXT_MUTED);
        winmgr_draw_text(win, mx + mw - 80, table_y, "AUDIO", COL_SP_TEXT_MUTED);
        winmgr_fill_rect(win, mx + 30, table_y + 18, mw - 60, 1, 0xFF282832);
        
        // Rows
        int row_y = table_y + 26;
        if (app->local_song_count == 0) {
            winmgr_draw_text(win, mx + 90, row_y + 20, "No local MP3 files found in system root.", COL_SP_TEXT_MUTED);
        }
        for (int i = 0; i < app->local_song_count; i++) {
            if (row_y > mh - 40) break;
            render_local_row(win, app, i, row_y, app->hover_center_row == i);
            row_y += 52;
        }
    } else if (app->active_section == SECTION_SEARCH) {
        // === SEARCH RESULTS (CENTER AREA) ===
        int start_y = 75 + slide_y;
        
        char search_title[128];
        if (strlen(app->search_query) > 0) {
            strcpy(search_title, "Search Results for \"");
            strcat(search_title, app->search_query);
            strcat(search_title, "\"");
            winmgr_draw_text(win, mx + 35, start_y, search_title, COL_SP_TEXT_WHT);
        } else {
            winmgr_draw_text(win, mx + 35, start_y, "YouTube Music Search", COL_SP_TEXT_WHT);
        }
        
        if (app->yt_fetching) {
            winmgr_draw_text(win, mx + 35, start_y + 35, "Searching YouTube Music, please wait...", COL_SP_ACCENT);
        } else if (app->search_result_count == 0) {
            winmgr_draw_text(win, mx + 35, start_y + 35, "Type a song name above and press Enter to search.", COL_SP_TEXT_MUTED);
        }
        
        int row_y = start_y + 40;
        for (int i = 0; i < app->search_result_count; i++) {
            if (row_y > mh - 40) break;
            render_search_row(win, app, i, row_y, app->hover_center_row == i);
            row_y += 56;
        }
    } else {
        // === PLAYLIST VIEWS (Liked Songs, Chill, Focus, Workout, Gaming, Late Night) ===
        int hero_y = 75 + slide_y;
        int p_idx = (int)app->active_section;
        if (p_idx >= SECTION_COUNT) p_idx = 0;
        
        draw_playlist_icon(win, mx + 30, hero_y, 110, p_idx);
        
        winmgr_draw_text(win, mx + 160, hero_y + 10, "PLAYLIST", COL_SP_TEXT_MUTED);
        winmgr_draw_text(win, mx + 160, hero_y + 30, g_playlists[p_idx].title, COL_SP_TEXT_WHT);
        
        char desc[64];
        strcpy(desc, g_playlists[p_idx].subtitle);
        strcat(desc, " • Curated Selection");
        winmgr_draw_text(win, mx + 160, hero_y + 55, desc, COL_SP_TEXT_MUTED);
        
        int btn_w = 110;
        int btn_h = 34;
        int btn_x = mx + 160;
        int btn_y = hero_y + 80;
        winmgr_draw_rounded_rect_ex(win, btn_x, btn_y, btn_w, btn_h, COL_SP_ACCENT, 0, 0, 17);
        winmgr_draw_text(win, btn_x + 22, btn_y + 9, ">  Play All", 0xFF000000);
        
        int table_y = hero_y + 135;
        winmgr_draw_text(win, mx + 40, table_y, "#", COL_SP_TEXT_MUTED);
        winmgr_draw_text(win, mx + 90, table_y, "TITLE", COL_SP_TEXT_MUTED);
        winmgr_draw_text(win, mx + mw - 120, table_y, "SOURCE", COL_SP_TEXT_MUTED);
        winmgr_fill_rect(win, mx + 30, table_y + 18, mw - 60, 1, 0xFF282832);
        
        int row_y = table_y + 26;
        for (int i = 0; i < app->local_song_count; i++) {
            if (row_y > mh - 40) break;
            render_local_row(win, app, i, row_y, app->hover_center_row == i);
            row_y += 52;
        }
    }
}

static void draw_bottom_bar(window_t *win, song_app_t *app) {
    int bw = win->width;
    int by = win->height - 90;
    
    winmgr_fill_rect(win, 0, by, bw, 90, COL_SP_BOTTOM);
    winmgr_fill_rect(win, 0, by, bw, 1, 0xFF282828); // Top border
    
    // Now Playing Left Side
    if (app->has_current_song) {
        song_entry_t *s = &app->current_song;
        if (s->cover_img) {
            song_stretch_blit(win, 30, by + 15, 60, 60, s->cover_img, s->cover_w, s->cover_h);
        } else {
            winmgr_draw_rounded_rect_ex(win, 30, by + 15, 60, 60, 0xFF222634, 0, 0, 6);
            draw_playlist_icon(win, 30, by + 15, 60, SECTION_LOCAL_SONGS);
        }
        
        char disp[32];
        strncpy(disp, s->title, 26); disp[26] = 0;
        winmgr_draw_text(win, 105, by + 25, disp, COL_SP_TEXT_WHT);
        winmgr_draw_text(win, 105, by + 45, app->current_is_local ? "Local Audio • PureOS" : "YouTube Music", COL_SP_TEXT_MUTED);
    }
    
    // Controls Center
    int cx = bw / 2;
    int cy = by + 25;
    
    // Prev
    winmgr_draw_text(win, cx - 60, cy, "|<", (app->hover_btn == 1) ? COL_SP_TEXT_WHT : COL_SP_TEXT_MUTED);
    
    // Play/Pause
    winmgr_draw_rounded_rect_ex(win, cx - 18, cy - 8, 36, 36, COL_SP_TEXT_WHT, 0, 0, 18); // Circle
    if (app->is_playing) {
        winmgr_fill_rect(win, cx - 6, cy + 2, 4, 12, COL_SP_SIDEBAR);
        winmgr_fill_rect(win, cx + 2, cy + 2, 4, 12, COL_SP_SIDEBAR);
    } else {
        winmgr_draw_text(win, cx - 5, cy + 2, ">", COL_SP_SIDEBAR);
    }
    
    // Next
    winmgr_draw_text(win, cx + 50, cy, ">|", (app->hover_btn == 3) ? COL_SP_TEXT_WHT : COL_SP_TEXT_MUTED);
    
    // Progress Bar
    uint32_t pos_ms = 0;
    uint32_t dur_ms = 0;
    
    // Always get progress so we show the time even when paused
    mp3_get_progress(&pos_ms, &dur_ms);
    
    if (app->is_playing) {
        // Check if playback has finished
        extern int ac97_is_playback_done(void);
        if ((dur_ms > 0 && pos_ms >= dur_ms) || (ac97_is_playback_done() && dur_ms > 0)) {
            if (app->current_is_local && app->local_song_count > 0) {
                int next_idx = (app->current_local_idx + 1) % app->local_song_count;
                play_local_song(app, next_idx);
            } else {
                app->is_playing = 0;
            }
        }
    }
    
    char pos_str[16] = "0:00";
    char dur_str[16] = "0:00";
    
    if (dur_ms > 0) {
        int pm = (pos_ms / 1000) / 60;
        int ps = (pos_ms / 1000) % 60;
        int dm = (dur_ms / 1000) / 60;
        int ds = (dur_ms / 1000) % 60;
        
        pos_str[0] = '0' + (pm % 10);
        pos_str[1] = ':';
        pos_str[2] = '0' + (ps / 10);
        pos_str[3] = '0' + (ps % 10);
        pos_str[4] = 0;
        
        dur_str[0] = '0' + (dm % 10);
        dur_str[1] = ':';
        dur_str[2] = '0' + (ds / 10);
        dur_str[3] = '0' + (ds % 10);
        dur_str[4] = 0;
    }
    
    winmgr_draw_text(win, cx - 250, by + 65, pos_str, COL_SP_TEXT_MUTED);
    winmgr_draw_rounded_rect_ex(win, cx - 200, by + 70, 400, 6, 0xFF3E3E3E, 0, 0, 3);
    
    if (app->yt_loading_audio) {
        // Draw moving gray striped lines on the seek bar
        unsigned int ticks = get_timer_ticks();
        int offset = (ticks / 2) % 20;
        for (int i = -20; i < 400; i += 20) {
            int draw_x = cx - 200 + i + offset;
            int draw_w = 10;
            if (draw_x >= cx + 200) continue;
            if (draw_x + draw_w > cx + 200) draw_w = (cx + 200) - draw_x;
            if (draw_x < cx - 200) {
                int shrink = (cx - 200) - draw_x;
                if (shrink >= draw_w) continue;
                draw_w -= shrink;
                draw_x = cx - 200;
            }
            if (draw_w > 0) {
                winmgr_draw_rounded_rect_ex(win, draw_x, by + 70, draw_w, 6, 0xFFAAAAAA, 0, 0, 0); 
            }
        }
        win->needs_redraw = 1;
        WIN_DIRTY(song_player_win);
    } else if (dur_ms > 0) {
        int target_w = (pos_ms * 400) / dur_ms;
        if (target_w > 400) target_w = 400;
        if (target_w < 0) target_w = 0;
        
        // Smoothly interpolate the progress bar
        int diff = target_w - (int)app->progress_anim.current_val;
        if (diff < 0) diff = -diff;
        
        if (!app->progress_anim.active || (int)app->progress_anim.end_val != target_w) {
            if (diff > 50) {
                // If it's a huge jump (e.g. song change or scrub), jump instantly
                anim_init_val(&app->progress_anim, target_w);
            } else {
                // Otherwise glide smoothly to the new second
                anim_start(&app->progress_anim, app->progress_anim.current_val, target_w, 0.5f, EASE_OUT_CUBIC);
            }
        }
        
        // Tick animation (30fps based on song_player_update frequency)
        anim_tick(&app->progress_anim, 0.033f); 
        anim_tick(&app->thumb_scale_anim, 0.033f);
        if (app->thumb_scale_anim.active) {
            win->needs_redraw = 1;
            WIN_DIRTY(song_player_win);
        }
        
        int w = (int)app->progress_anim.current_val;
        
        float pct = (float)w / 400.0f;
        if (pct < 0.0f) pct = 0.0f;
        if (pct > 1.0f) pct = 1.0f;
        
        // CPU-cheap integer-only RGB color cycling (no sin() calls!)
        // Uses a 12-entry lookup table to approximate smooth rainbow cycling
        static const uint32_t rainbow_lut[12] = {
            0xFFFF3737, 0xFFFF8C37, 0xFFFFD137, 0xFFB5FF37,
            0xFF37FF6E, 0xFF37FFD1, 0xFF37B5FF, 0xFF3762FF,
            0xFF8C37FF, 0xFFFF37D1, 0xFFFF376E, 0xFFFF3737
        };
        static int color_idx = 0;
        static int color_sub = 0; // sub-step for smooth interpolation
        if (app->is_playing) {
            color_sub += 3; // Speed of cycling
            if (color_sub >= 16) { color_sub = 0; color_idx = (color_idx + 1) % 12; }
        }
        // Interpolate between two adjacent LUT entries using integer math
        uint32_t c0 = rainbow_lut[color_idx];
        uint32_t c1 = rainbow_lut[(color_idx + 1) % 12];
        int r = (int)(((c0 >> 16) & 0xFF) * (16 - color_sub) + ((c1 >> 16) & 0xFF) * color_sub) >> 4;
        int g = (int)(((c0 >> 8) & 0xFF) * (16 - color_sub) + ((c1 >> 8) & 0xFF) * color_sub) >> 4;
        int b = (int)((c0 & 0xFF) * (16 - color_sub) + (c1 & 0xFF) * color_sub) >> 4;
        uint32_t fill_color = 0xFF000000 | (r << 16) | (g << 8) | b;
        
        winmgr_draw_rounded_rect_ex(win, cx - 200, by + 70, w, 6, fill_color, 0, 0, 3);
        
        // Lightweight wave visualization using integer-only math (no sin()!)
        if (app->is_playing) {
            static int wave_phase = 0;
            wave_phase += 3;
            if (wave_phase > 255) wave_phase -= 256;
            
            int base_y = by + 70;
            
            // Draw separated vertical bars with pseudo-wave pattern
            for (int ix = 4; ix < w - 4; ix += 6) {
                // Cheap triangle wave approximation using integer XOR
                int t1 = ((ix * 7 + wave_phase) & 63) - 32;
                if (t1 < 0) t1 = -t1;
                int t2 = ((ix * 3 + wave_phase * 2) & 31) - 16;
                if (t2 < 0) t2 = -t2;
                int h_bar = (t1 * t2) >> 5;  // combine two triangle waves
                if (h_bar < 1) h_bar = 1;
                if (h_bar > 15) h_bar = 15;
                
                winmgr_fill_rect(win, cx - 200 + ix, base_y - h_bar, 2, h_bar, 0xFFFFFFFF);
            }
        }
        float thumb_scale = app->thumb_scale_anim.current_val;
        if (thumb_scale < 0.1f) thumb_scale = 1.0f; // safety
        
        int tw = (int)(12 * thumb_scale);
        int th = (int)(12 * thumb_scale);
        int tx = cx - 200 + w - (tw / 2);
        int ty = by + 73 - (th / 2);
        
        winmgr_draw_rounded_rect_ex(win, tx, ty, tw, th, COL_SP_TEXT_WHT, 0, 0, tw/2); // thumb
    }
    
    winmgr_draw_text(win, cx + 220, by + 65, dur_str, COL_SP_TEXT_MUTED);
}

static void draw_now_playing(window_t *win, song_app_t *app) {
    float t = app->now_playing_anim.current_val; // 0.0 to 1.0
    if (t <= 0.001f) return;
    
    int bw = win->width;
    int bh = win->height;
    
    // Slide up from bottom
    int offset_y = (int)((1.0f - t) * bh);
    
    for (int y = 0; y < bh; y += 5) {
        if (y + offset_y >= bh) break;
        int alpha = 255 - (y * 255 / bh);
        int r = (0x33 * alpha + 0x12 * (255 - alpha)) / 255;
        int g = (0x22 * alpha + 0x12 * (255 - alpha)) / 255;
        int b = (0x44 * alpha + 0x12 * (255 - alpha)) / 255;
        uint32_t c = 0xFF000000 | (r << 16) | (g << 8) | b;
        winmgr_fill_rect(win, 0, y + offset_y, bw, 5, c);
    }
    
    winmgr_draw_text(win, 30, 30 + offset_y, "v  Back", COL_SP_TEXT_WHT);
    winmgr_draw_text(win, bw/2 - 50, 30 + offset_y, "NOW PLAYING", COL_SP_TEXT_MUTED);
    
    if (app->has_current_song) {
        song_entry_t *s = &app->current_song;
        
        int by = bh - 90;
        
        // Initial coords
        int start_cv_size = 60;
        int start_cv_x = 30;
        int start_cv_y = by + 15;
        
        int start_px = bw/2 - 200;
        int start_py = by + 70;
        int start_p_width = 400;
        
        int start_cx_btn = bw/2;
        int start_ctrl_y = by + 25;
        
        // Target coords
        int target_cv_size = 320;
        int target_cv_x = bw/2 - target_cv_size/2;
        int target_cv_y = 120;
        
        int target_p_width = 460; 
        int target_px = bw/2 - target_p_width/2;
        int target_py = target_cv_y + target_cv_size + 110;
        
        int target_cx_btn = bw/2;
        int target_ctrl_y = target_py + 70;
        
        // Interpolate
        int cv_size = start_cv_size + (int)((target_cv_size - start_cv_size) * t);
        int cv_x = start_cv_x + (int)((target_cv_x - start_cv_x) * t);
        int cv_y = start_cv_y + (int)((target_cv_y - start_cv_y) * t);
        
        int px = start_px + (int)((target_px - start_px) * t);
        int py = start_py + (int)((target_py - start_py) * t);
        int p_width = start_p_width + (int)((target_p_width - start_p_width) * t);
        
        int cx_btn = start_cx_btn + (int)((target_cx_btn - start_cx_btn) * t);
        int ctrl_y = start_ctrl_y + (int)((target_ctrl_y - start_ctrl_y) * t);
        
        // Shadow (fix transparency bug by using solid dark opaque color)
        int shadow_size = cv_size;
        int shadow_offset = (int)(15 * t);
        if (shadow_offset > 0) {
            winmgr_fill_rect(win, cv_x + shadow_offset, cv_y + shadow_offset, shadow_size, shadow_size, 0xFF080808); 
        }
        
        if (s->cover_img) {
            song_stretch_blit(win, cv_x, cv_y, cv_size, cv_size, s->cover_img, s->cover_w, s->cover_h);
        } else {
            winmgr_draw_rounded_rect_ex(win, cv_x, cv_y, cv_size, cv_size, 0xFF333333, 0, 0, (int)(16 * t + 4 * (1.0f - t)));
        }
        
        // Text fades and moves
        int target_tx = target_cv_x;
        int target_ty = target_cv_y + target_cv_size + 40;
        int start_tx = 110;
        int start_ty = by + 25;
        
        int tx = start_tx + (int)((target_tx - start_tx) * t);
        int ty = start_ty + (int)((target_ty - start_ty) * t);
        
        winmgr_draw_text(win, tx, ty, s->title, COL_SP_TEXT_WHT);
        winmgr_draw_text(win, tx, ty + 20 + (int)(5 * t), app->current_is_local ? "Local Audio • PureOS" : "YouTube Music", COL_SP_TEXT_MUTED);
        
        // Progress Bar
        uint32_t pos_ms = 0;
        uint32_t dur_ms = 0;
        mp3_get_progress(&pos_ms, &dur_ms);
        
        char pos_str[16] = "0:00";
        char dur_str[16] = "0:00";
        if (dur_ms > 0) {
            int pm = (pos_ms / 1000) / 60;
            int ps = (pos_ms / 1000) % 60;
            int dm = (dur_ms / 1000) / 60;
            int ds = (dur_ms / 1000) % 60;
            pos_str[0] = '0' + (pm % 10); pos_str[1] = ':'; pos_str[2] = '0' + (ps / 10); pos_str[3] = '0' + (ps % 10); pos_str[4] = 0;
            dur_str[0] = '0' + (dm % 10); dur_str[1] = ':'; dur_str[2] = '0' + (ds / 10); dur_str[3] = '0' + (ds % 10); dur_str[4] = 0;
        }
        
        // Text labels for progress move outward
        int start_p_tx = start_px - 50;
        int target_p_tx = target_px;
        int start_d_tx = start_px + start_p_width + 20;
        int target_d_tx = target_px + target_p_width - 35;
        
        int p_tx = start_p_tx + (int)((target_p_tx - start_p_tx) * t);
        int p_ty = start_py - 5 + (int)((target_py - 5 - (start_py - 5)) * t);
        int d_tx = start_d_tx + (int)((target_d_tx - start_d_tx) * t);
        
        winmgr_draw_text(win, p_tx, p_ty, pos_str, COL_SP_TEXT_MUTED);
        winmgr_draw_text(win, d_tx, p_ty, dur_str, COL_SP_TEXT_MUTED);
        
        // Base bar
        int bar_h = 6 + (int)(2 * t);
        int bar_y = py + (int)(15 * t);
        
        winmgr_draw_rounded_rect_ex(win, px, bar_y, p_width, bar_h, 0xFF3E3E3E, 0, 0, bar_h/2);
        
        if (dur_ms > 0) {
            int w = (int)app->progress_anim.current_val; 
            int cur_w = (w * p_width) / 400; 
            
            // CPU-cheap integer-only RGB cycling for now-playing modal
            static const uint32_t np_rainbow[12] = {
                0xFFFF3737, 0xFFFF8C37, 0xFFFFD137, 0xFFB5FF37,
                0xFF37FF6E, 0xFF37FFD1, 0xFF37B5FF, 0xFF3762FF,
                0xFF8C37FF, 0xFFFF37D1, 0xFFFF376E, 0xFFFF3737
            };
            static int np_cidx = 0;
            static int np_csub = 0;
            if (app->is_playing) {
                np_csub += 3;
                if (np_csub >= 16) { np_csub = 0; np_cidx = (np_cidx + 1) % 12; }
            }
            uint32_t nc0 = np_rainbow[np_cidx];
            uint32_t nc1 = np_rainbow[(np_cidx + 1) % 12];
            int r = (int)(((nc0 >> 16) & 0xFF) * (16 - np_csub) + ((nc1 >> 16) & 0xFF) * np_csub) >> 4;
            int g = (int)(((nc0 >> 8) & 0xFF) * (16 - np_csub) + ((nc1 >> 8) & 0xFF) * np_csub) >> 4;
            int b = (int)((nc0 & 0xFF) * (16 - np_csub) + (nc1 & 0xFF) * np_csub) >> 4;
            uint32_t fill_color = 0xFF000000 | (r << 16) | (g << 8) | b;
            
            winmgr_draw_rounded_rect_ex(win, px, bar_y, cur_w, bar_h, fill_color, 0, 0, bar_h/2);
            
            float thumb_scale = app->thumb_scale_anim.current_val;
            int tw = (int)((12 + 4 * t) * thumb_scale);
            int th = (int)((12 + 4 * t) * thumb_scale);
            winmgr_draw_rounded_rect_ex(win, px + cur_w - (tw/2), bar_y + (bar_h/2) - (th/2), tw, th, COL_SP_TEXT_WHT, 0, 0, tw/2);
        }
        
        // Controls
        int prev_x = (start_cx_btn - 60) + (int)(((target_cx_btn - 80) - (start_cx_btn - 60)) * t);
        int play_x = cx_btn;
        int next_x = (start_cx_btn + 50) + (int)(((target_cx_btn + 65) - (start_cx_btn + 50)) * t);
        
        int play_size = 36 + (int)(24 * t); // 36 to 60
        
        winmgr_draw_text(win, prev_x, ctrl_y, "|<", (app->hover_btn == 1) ? COL_SP_TEXT_WHT : COL_SP_TEXT_MUTED);
        
        int play_y_offset = -8 + (int)((-20 - (-8)) * t); 
        winmgr_draw_rounded_rect_ex(win, play_x - play_size/2, ctrl_y + play_y_offset, play_size, play_size, COL_SP_TEXT_WHT, 0, 0, play_size/2);
        
        if (app->is_playing) {
            int bar_w = 4 + (int)(2 * t);
            int bar_h2 = 12 + (int)(18 * t);
            int bar_y_offset = 2 + (int)((-5 - 2) * t);
            int offset_x1 = -6 - (int)(4*t);
            int offset_x2 = 2 + (int)(2*t);
            winmgr_fill_rect(win, play_x + offset_x1, ctrl_y + bar_y_offset, bar_w, bar_h2, COL_SP_SIDEBAR);
            winmgr_fill_rect(win, play_x + offset_x2, ctrl_y + bar_y_offset, bar_w, bar_h2, COL_SP_SIDEBAR);
        } else {
            int text_y_offset = 2 + (int)((0 - 2) * t);
            winmgr_draw_text(win, play_x - 5, ctrl_y + text_y_offset, ">", COL_SP_SIDEBAR);
        }
        winmgr_draw_text(win, next_x, ctrl_y, ">|", (app->hover_btn == 3) ? COL_SP_TEXT_WHT : COL_SP_TEXT_MUTED);
    }
}

void song_draw(window_t *win) {
    song_app_t *app = get_app(win);
    if (!app) return;
    
    anim_tick(&app->section_anim, 0.016f);
    anim_tick(&app->now_playing_anim, 0.016f);
    if (app->section_anim.active || app->now_playing_anim.active) {
        win->needs_redraw = 1;
        WIN_DIRTY(song_player_win);
    }
    
    // Fast path: If only the bottom bar region is dirty (e.g. progress bar tick),
    // skip re-rendering the sidebar, gradient, and 16 song rows!
    if (win->sub_dirty_active && win->sub_dirty.y >= win->height - 110 &&
        !app->section_anim.active && app->now_playing_anim.current_val < 0.001f) {
        draw_bottom_bar(win, app);
        return;
    }
    
    draw_sidebar(win, app);
    draw_main_area(win, app);
    draw_bottom_bar(win, app);
    
    if (app->now_playing_anim.current_val > 0.001f) {
        draw_now_playing(win, app);
    }
}

static void play_local_song(song_app_t *app, int idx) {
    if (idx < 0 || idx >= app->local_song_count) return;
    mp3_stop();
    memcpy(&app->current_song, &app->local_songs[idx], sizeof(song_entry_t));
    app->has_current_song = 1;
    app->current_is_local = 1;
    app->current_local_idx = idx;
    app->is_playing = 1;
    
    app->lyrics_loaded = 0;
    strcpy(lyrics_fetch_title, app->current_song.title);
    extern void* create_task(void (*entry)(), char *name);
    create_task(lyrics_fetch_thread, "YTLyrics");
    
    extern void* create_task(void (*entry)(), char *name);
    create_task(local_play_thread, "LocPlay");
    winmgr_invalidate_rect(app->win, 0, 0, app->win->width, app->win->height);
}

static void play_search_song(song_app_t *app, int idx) {
    if (idx < 0 || idx >= app->search_result_count) return;
    mp3_stop();
    memcpy(&app->current_song, &app->search_results[idx], sizeof(song_entry_t));
    app->has_current_song = 1;
    app->current_is_local = 0;
    app->current_local_idx = -1;
    app->is_playing = 1;
    
    app->lyrics_loaded = 0;
    strcpy(lyrics_fetch_title, app->current_song.title);
    extern void* create_task(void (*entry)(), char *name);
    create_task(lyrics_fetch_thread, "YTLyrics");
    
    if (strncmp(app->current_song.filename_mp3, "yt:", 3) == 0) {
        strcpy(yt_fetch_vid, app->current_song.filename_mp3 + 3);
        extern void* create_task(void (*entry)(), char *name);
        create_task(yt_play_thread, "YTPlay");
    }
    winmgr_invalidate_rect(app->win, 0, 0, app->win->width, app->win->height);
}

void song_handle_mouse(window_t *win, int mx, int my, int buttons) {
    song_app_t *app = get_app(win);
    if (!app) return;

    static int prev_song_btn = 0;
    int is_click = (buttons & 1) && !(prev_song_btn & 1);
    prev_song_btn = buttons;
    
    int new_hover_section = -1;
    int new_hover_center_row = -1;
    int new_hover_btn = 0;
    
    float t = app->now_playing_anim.current_val;
    
    if (t > 0.5f) {
        int bw = win->width;
        int offset_y = (int)((1.0f - t) * win->height);
        
        // Back button
        if (mx >= 20 && mx <= 80 && my >= 20 + offset_y && my <= 60 + offset_y) {
            if (is_click) {
                anim_start_spring(&app->now_playing_anim, t, 0.0f, 400.0f, 35.0f);
            }
        }
        
        int target_cv_y = 120;
        int target_cv_size = 320;
        int target_p_width = 460;
        int target_py = target_cv_y + target_cv_size + 110;
        int target_ctrl_y = target_py + 70;
        
        int start_py = win->height - 90 + 70;
        int py = start_py + (int)((target_py - start_py) * t);
        int start_ctrl_y = win->height - 90 + 25;
        int ctrl_y = start_ctrl_y + (int)((target_ctrl_y - start_ctrl_y) * t);
        
        int cx_btn = bw/2;
        if (my >= ctrl_y - 30 && my <= ctrl_y + 40) {
            if (mx >= cx_btn - 100 && mx <= cx_btn - 50) new_hover_btn = 1;
            else if (mx >= cx_btn - 30 && mx <= cx_btn + 30) new_hover_btn = 2;
            else if (mx >= cx_btn + 50 && mx <= cx_btn + 100) new_hover_btn = 3;
        }
        
        int start_px = bw/2 - 200;
        int target_px = bw/2 - target_p_width/2;
        int px = start_px + (int)((target_px - start_px) * t);
        int start_p_width = 400;
        int p_width = start_p_width + (int)((target_p_width - start_p_width) * t);
        if (my >= py && my <= py + 30 && mx >= px && mx <= px + p_width) {
            if (!app->thumb_scale_anim.active && app->thumb_scale_anim.current_val != 1.5f) {
                anim_start_spring(&app->thumb_scale_anim, app->thumb_scale_anim.current_val, 1.5f, 400.0f, 25.0f);
            }
        } else {
            if (!app->thumb_scale_anim.active && app->thumb_scale_anim.current_val != 1.0f) {
                anim_start_spring(&app->thumb_scale_anim, app->thumb_scale_anim.current_val, 1.0f, 400.0f, 25.0f);
            }
        }
    } else {
        int mx_center = 250;
        int mw_center = win->width - mx_center;
        
        // 1. Sidebar Playlists hover & click
        if (mx >= 10 && mx <= 240 && my >= 60 && my <= 60 + SECTION_COUNT * 60) {
            int s_idx = (my - 60) / 60;
            if (s_idx >= 0 && s_idx < SECTION_COUNT) {
                new_hover_section = s_idx;
                if (is_click) {
                    if (app->active_section != (song_section_t)s_idx) {
                        app->active_section = (song_section_t)s_idx;
                        anim_start_spring(&app->section_anim, 0.0f, 1.0f, 420.0f, 32.0f);
                        winmgr_invalidate_rect(win, 0, 0, win->width, win->height);
                    }
                }
            }
        }
        
        // 2. Search bar hover & click
        int search_w = 400;
        int search_x = mx_center + (mw_center - search_w) / 2;
        int search_y = 18;
        
        if (mx >= search_x && mx <= search_x + search_w && my >= search_y && my <= search_y + 38) {
            if (is_click) {
                app->search_focused = 1;
                if (app->active_section != SECTION_SEARCH) {
                    app->active_section = SECTION_SEARCH;
                    anim_start_spring(&app->section_anim, 0.0f, 1.0f, 420.0f, 32.0f);
                    winmgr_invalidate_rect(win, 0, 0, win->width, win->height);
                }
            }
        } else if (is_click) {
            app->search_focused = 0;
        }
        
        // 3. Center Area rows hover & click
        float anim_t = app->section_anim.current_val;
        if (anim_t < 0.0f) anim_t = 0.0f;
        if (anim_t > 1.0f) anim_t = 1.0f;
        int slide_y = (int)((1.0f - anim_t) * 18.0f);
        
        if (app->active_section == SECTION_LOCAL_SONGS) {
            int hero_y = 75 + slide_y;
            // Play All button
            int btn_w = 110;
            int btn_h = 34;
            int btn_x = mx_center + 160;
            int btn_y = hero_y + 80;
            if (mx >= btn_x && mx <= btn_x + btn_w && my >= btn_y && my <= btn_y + btn_h) {
                if (is_click && app->local_song_count > 0) {
                    play_local_song(app, 0);
                }
            }
            
            // Song Rows
            int table_y = hero_y + 135;
            int rel_y = my - (table_y + 20);
            if (mx >= mx_center + 30 && mx <= win->width - 30 && rel_y >= 0) {
                int row = rel_y / 52;
                if (row >= 0 && row < app->local_song_count) {
                    new_hover_center_row = row;
                    if (is_click) {
                        play_local_song(app, row);
                    }
                }
            }
        } else if (app->active_section == SECTION_SEARCH) {
            int start_y = 75 + slide_y + 34;
            int rel_y = my - start_y;
            if (mx >= mx_center + 30 && mx <= win->width - 30 && rel_y >= 0) {
                int row = rel_y / 56;
                if (row >= 0 && row < app->search_result_count) {
                    new_hover_center_row = row;
                    if (is_click) {
                        play_search_song(app, row);
                    }
                }
            }
        } else {
            // Other playlists: Play All button
            int hero_y = 75 + slide_y;
            int btn_w = 110;
            int btn_h = 34;
            int btn_x = mx_center + 160;
            int btn_y = hero_y + 80;
            if (mx >= btn_x && mx <= btn_x + btn_w && my >= btn_y && my <= btn_y + btn_h) {
                if (is_click && app->local_song_count > 0) {
                    play_local_song(app, 0);
                }
            }
            int table_y = hero_y + 135;
            int rel_y = my - (table_y + 20);
            if (mx >= mx_center + 30 && mx <= win->width - 30 && rel_y >= 0) {
                int row = rel_y / 52;
                if (row >= 0 && row < app->local_song_count) {
                    new_hover_center_row = row;
                    if (is_click) {
                        play_local_song(app, row);
                    }
                }
            }
        }
        
        // 4. Bottom bar controls
        int bw = win->width;
        int by = win->height - 90;
        int cx = bw / 2;
        
        if (my >= by && my <= by + 60) {
            if (mx >= cx - 50 && mx <= cx - 20) new_hover_btn = 1; // Prev
            else if (mx >= cx - 15 && mx <= cx + 15) new_hover_btn = 2; // Play
            else if (mx >= cx + 20 && mx <= cx + 50) new_hover_btn = 3; // Next
        }
        
        if (my >= by + 60 && my <= by + 80 && mx >= cx - 210 && mx <= cx + 210) {
            if (!app->thumb_scale_anim.active && app->thumb_scale_anim.current_val != 1.5f) {
                anim_start_spring(&app->thumb_scale_anim, app->thumb_scale_anim.current_val, 1.5f, 400.0f, 25.0f);
            }
        } else {
            if (!app->thumb_scale_anim.active && app->thumb_scale_anim.current_val != 1.0f) {
                anim_start_spring(&app->thumb_scale_anim, app->thumb_scale_anim.current_val, 1.0f, 400.0f, 25.0f);
            }
        }
        
        // Open Now Playing (Click on bottom album art)
        if (mx >= 30 && mx <= 90 && my >= by + 15 && my <= by + 75) {
            if (is_click && app->has_current_song) {
                anim_start_spring(&app->now_playing_anim, t, 1.0f, 400.0f, 35.0f);
            }
        }
    }

    if (new_hover_section != app->hover_section || new_hover_center_row != app->hover_center_row || new_hover_btn != app->hover_btn || app->thumb_scale_anim.active || app->now_playing_anim.active) {
        int prev_sec = app->hover_section;
        int prev_row = app->hover_center_row;
        int prev_btn = app->hover_btn;

        app->hover_section = new_hover_section;
        app->hover_center_row = new_hover_center_row;
        app->hover_btn = new_hover_btn;

        // Fast path: If only center row hover changed and no modal is animating, directly repaint the dirty rows!
        if (prev_sec == new_hover_section && prev_btn == new_hover_btn &&
            !app->thumb_scale_anim.active && !app->now_playing_anim.active &&
            !app->section_anim.active && t < 0.001f) {
            float at = app->section_anim.current_val;
            if (at < 0.0f) at = 0.0f;
            if (at > 1.0f) at = 1.0f;
            int sy = (int)((1.0f - at) * 18.0f);
            
            if (app->active_section == SECTION_SEARCH) {
                int base_y = 75 + sy + 40;
                if (prev_row >= 0 && prev_row < app->search_result_count) {
                    render_search_row(win, app, prev_row, base_y + prev_row * 56, 0);
                }
                if (new_hover_center_row >= 0 && new_hover_center_row < app->search_result_count) {
                    render_search_row(win, app, new_hover_center_row, base_y + new_hover_center_row * 56, 1);
                }
            } else if (app->active_section == SECTION_LOCAL_SONGS || (int)app->active_section < SECTION_COUNT) {
                int base_y = 75 + sy + 135 + 26;
                if (prev_row >= 0 && prev_row < app->local_song_count) {
                    render_local_row(win, app, prev_row, base_y + prev_row * 52, 0);
                }
                if (new_hover_center_row >= 0 && new_hover_center_row < app->local_song_count) {
                    render_local_row(win, app, new_hover_center_row, base_y + new_hover_center_row * 52, 1);
                }
            }
        } else {
            win->needs_redraw = 1;
            winmgr_invalidate_rect(win, 0, 0, win->width, win->height);
        }
    }
    
    if (is_click) { // Left click on player controls
        if (app->hover_btn == 2) {
            app->is_playing = !app->is_playing;
            if (app->is_playing && app->has_current_song) {
                if (app->current_is_local) {
                    extern void* create_task(void (*entry)(), char *name);
                    create_task(local_play_thread, "LocPlay");
                } else if (strncmp(app->current_song.filename_mp3, "yt:", 3) == 0) {
                    strcpy(yt_fetch_vid, app->current_song.filename_mp3 + 3);
                    extern void* create_task(void (*entry)(), char *name);
                    create_task(yt_play_thread, "YTPlay");
                }
            } else {
                mp3_stop();
            }
            winmgr_invalidate_rect(win, 0, 0, win->width, win->height);
        } else if (app->hover_btn == 1) { // Prev
            if (app->current_is_local && app->current_local_idx > 0) {
                play_local_song(app, app->current_local_idx - 1);
            }
        } else if (app->hover_btn == 3) { // Next
            if (app->current_is_local && app->current_local_idx < app->local_song_count - 1) {
                play_local_song(app, app->current_local_idx + 1);
            }
        }
    }
}

void song_handle_key(window_t *win, int key, char ascii) {
    song_app_t *app = get_app(win);
    if (!app) return;
    
    if (!app->search_focused) {
        if (ascii == '/' || key == 0x35) { // Forward slash focuses search bar
            app->search_focused = 1;
            if (app->active_section != SECTION_SEARCH) {
                app->active_section = SECTION_SEARCH;
                anim_start_spring(&app->section_anim, 0.0f, 1.0f, 420.0f, 32.0f);
            }
            win->needs_redraw = 1;
            WIN_DIRTY(song_player_win);
            return;
        } else if (ascii >= '1' && ascii <= '7') { // Quick playlist switch (1=Liked, 2=Local, etc.)
            int idx = ascii - '1';
            if (app->active_section != (song_section_t)idx) {
                app->active_section = (song_section_t)idx;
                anim_start_spring(&app->section_anim, 0.0f, 1.0f, 420.0f, 32.0f);
                win->needs_redraw = 1;
                WIN_DIRTY(song_player_win);
            }
            return;
        } else if (key == 0x39 || ascii == ' ') { // Space bar toggles playback
            app->is_playing = !app->is_playing;
            if (app->is_playing && app->has_current_song) {
                if (app->current_is_local) {
                    extern void* create_task(void (*entry)(), char *name);
                    create_task(local_play_thread, "LocPlay");
                } else if (strncmp(app->current_song.filename_mp3, "yt:", 3) == 0) {
                    strcpy(yt_fetch_vid, app->current_song.filename_mp3 + 3);
                    extern void* create_task(void (*entry)(), char *name);
                    create_task(yt_play_thread, "YTPlay");
                }
            } else {
                mp3_stop();
            }
            win->needs_redraw = 1;
            WIN_DIRTY(song_player_win);
            return;
        } else if (key == 0x1C || ascii == '\n' || ascii == '\r') { // Enter on local songs plays song 0
            if (app->active_section == SECTION_LOCAL_SONGS && app->local_song_count > 0) {
                play_local_song(app, 0);
                return;
            }
        }
        return;
    }
    
    if (key == 0x01 || ascii == 27) { // Escape unfocuses search
        app->search_focused = 0;
        win->needs_redraw = 1;
        WIN_DIRTY(song_player_win);
        return;
    }
    
    if (key == 0x0E || ascii == '\b') {
        if (app->search_cursor > 0) {
            app->search_query[--app->search_cursor] = 0;
            win->needs_redraw = 1;
            WIN_DIRTY(song_player_win);
        }
    } else if (key == 0x1C || ascii == '\n' || ascii == '\r') {
        app->search_focused = 0;
        app->yt_fetching = 1;
        app->active_section = SECTION_SEARCH;
        app->search_result_count = 0;
        anim_start_spring(&app->section_anim, 0.0f, 1.0f, 420.0f, 32.0f);
        strcpy(search_query_global, app->search_query);
        win->needs_redraw = 1;
        WIN_DIRTY(song_player_win);
        extern void* create_task(void (*entry)(), char *name);
        create_task(yt_search_thread, "YTSearch");
    } else if (ascii >= 32 && ascii <= 126 && app->search_cursor < 63) {
        app->search_query[app->search_cursor++] = ascii;
        app->search_query[app->search_cursor] = 0;
        if (app->active_section != SECTION_SEARCH) {
            app->active_section = SECTION_SEARCH;
            anim_start_spring(&app->section_anim, 0.0f, 1.0f, 420.0f, 32.0f);
        }
        win->needs_redraw = 1;
        WIN_DIRTY(song_player_win);
    }
}

void song_handle_scroll(window_t *win, int direction) {
    song_app_t *app = get_app(win);
    if (!app || app->lyrics_loaded != 2) return;
    app->lyrics_scroll_y += direction * 60.0f;
    if (app->lyrics_scroll_y > 0) app->lyrics_scroll_y = 0;
    winmgr_invalidate_rect(win, 0, 0, win->width, win->height);
}

static void song_on_close(void *w) {
    window_t *win = (window_t *)w;
    if (song_player_win == win) song_player_win = 0;
    song_app_t *app = get_app(win);
    if (!app) return;
    mp3_stop();
    for (int i = 0; i < app->local_song_count; i++) {
        if (app->local_songs[i].cover_img) {
            kfree(app->local_songs[i].cover_img);
        }
    }
    for (int i = 0; i < app->search_result_count; i++) {
        if (app->search_results[i].cover_img) {
            kfree(app->search_results[i].cover_img);
        }
    }
    kfree(app);
    win->user_data = 0;
}

void song_app_init() {
    window_t *win = winmgr_create_window(-1, -1, 1024, 768, "Music");
    if (!win) return;
    
    song_app_t *app = (song_app_t *)kmalloc(sizeof(song_app_t));
    memset(app, 0, sizeof(song_app_t));
    
    app->win = win;
    app->active_section = SECTION_LOCAL_SONGS;
    app->hover_section = -1;
    app->hover_center_row = -1;
    app->hover_btn = 0;
    anim_init(&app->progress_anim);
    anim_init_val(&app->thumb_scale_anim, 1.0f);
    anim_init_val(&app->now_playing_anim, 0.0f);
    anim_init_val(&app->section_anim, 1.0f);
    app->show_now_playing = 0;
    win->user_data = app;
    win->flags |= WINDOW_FLAG_NO_TITLEBAR;
    win->app_type = 17; // APP_MUSIC
    winmgr_set_window_size_limits(win, 600, 400, 0, 0);
    song_player_win = win;
    
    win->draw = (void (*)(void *))song_draw;
    win->on_mouse = (void (*)(void *, int, int, int))song_handle_mouse;
    win->on_key = (void (*)(void *, int, char))song_handle_key;
    win->on_scroll = (void (*)(void *, int))song_handle_scroll;
    win->on_close = song_on_close;
    
    // Scan for MP3s in root directory
    load_local_songs(app);
    
    winmgr_invalidate_rect(win, 0, 0, win->width, win->height);
}

// ─── Public Queries and Controls for Action Center / System Media ────

int song_player_is_active(void) {
    if (!song_player_win || !song_player_win->user_data) return 0;
    song_app_t *app = (song_app_t *)song_player_win->user_data;
    return app->has_current_song;
}

const char *song_player_get_title(void) {
    if (!song_player_win || !song_player_win->user_data) return "";
    song_app_t *app = (song_app_t *)song_player_win->user_data;
    return app->current_song.title;
}

const char *song_player_get_subtitle(void) {
    if (!song_player_win || !song_player_win->user_data) return "";
    song_app_t *app = (song_app_t *)song_player_win->user_data;
    return app->current_is_local ? "Local Audio • PureOS" : "YouTube Music";
}

int song_player_get_is_playing(void) {
    if (!song_player_win || !song_player_win->user_data) return 0;
    song_app_t *app = (song_app_t *)song_player_win->user_data;
    return app->is_playing;
}

void song_player_get_cover(const uint32_t **out_pixels, int *out_w, int *out_h) {
    if (!song_player_win || !song_player_win->user_data) {
        if (out_pixels) *out_pixels = 0;
        if (out_w) *out_w = 0;
        if (out_h) *out_h = 0;
        return;
    }
    song_app_t *app = (song_app_t *)song_player_win->user_data;
    if (out_pixels) *out_pixels = app->current_song.cover_img;
    if (out_w) *out_w = app->current_song.cover_w;
    if (out_h) *out_h = app->current_song.cover_h;
}

void song_player_toggle_playback(void) {
    if (!song_player_win || !song_player_win->user_data) return;
    song_app_t *app = (song_app_t *)song_player_win->user_data;
    if (!app->has_current_song) {
        if (app->local_song_count > 0) {
            play_local_song(app, 0);
        }
        return;
    }
    app->is_playing = !app->is_playing;
    if (app->is_playing) {
        if (app->current_is_local) {
            extern void* create_task(void (*entry)(), char *name);
            create_task(local_play_thread, "LocPlay");
        } else if (strncmp(app->current_song.filename_mp3, "yt:", 3) == 0) {
            strcpy(yt_fetch_vid, app->current_song.filename_mp3 + 3);
            extern void* create_task(void (*entry)(), char *name);
            create_task(yt_play_thread, "YTPlay");
        }
    } else {
        mp3_stop();
    }
    song_player_win->needs_redraw = 1;
    WIN_DIRTY(song_player_win);
}

void song_player_play_prev(void) {
    if (!song_player_win || !song_player_win->user_data) return;
    song_app_t *app = (song_app_t *)song_player_win->user_data;
    if (app->current_is_local && app->current_local_idx > 0) {
        play_local_song(app, app->current_local_idx - 1);
        song_player_win->needs_redraw = 1;
        WIN_DIRTY(song_player_win);
    }
}

void song_player_play_next(void) {
    if (!song_player_win || !song_player_win->user_data) return;
    song_app_t *app = (song_app_t *)song_player_win->user_data;
    if (app->current_is_local && app->current_local_idx < app->local_song_count - 1) {
        play_local_song(app, app->current_local_idx + 1);
        song_player_win->needs_redraw = 1;
        WIN_DIRTY(song_player_win);
    }
}
