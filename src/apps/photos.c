#include "../kernel/ui_layout.h"
#include "../fs/fs.h"
#include "../fs/vfs.h"
#include "../kernel/heap.h"
#include "../kernel/image.h"
#include "../kernel/string.h"
#include "../kernel/theme.h"
#include "../kernel/window.h"
#include "../kernel/task.h"
#include "../kernel/spinlock.h"

#define MAX_PHOTOS 128
#define THUMB_SIZE 180
#define GRID_PADDING 24
#define GRID_TEXT_H 20
#define TITLE_H 32

typedef struct {
  uint32_t *data;
  int w, h;
} thumb_t;

typedef struct {
  char filenames[MAX_PHOTOS][32];
  int file_sizes[MAX_PHOTOS];
  thumb_t thumbs[MAX_PHOTOS];
  char current_dir[128];
  int count;
  int selected_idx; // -1 for gallery, 0+ for viewer

  // Loaded full image data
  uint32_t *img_data;
  int img_w;
  int img_h;

  int scroll_y;
  char status[64];
  int prev_buttons;

  // Zoom and pan state
  float zoom;
  int pan_x;
  int pan_y;
  int is_dragging;
  int last_mx;
  int last_my;

  // Background thumbnail loading state (shared with loader task)
  spinlock_irq_t thumb_lock;
  int thumb_loading[MAX_PHOTOS];
  int gen;      // Generation stamp, so stale loader requests are ignored
  int closing;  // Set while the app is being torn down
} photos_app_t;

extern void print_serial(const char *);
extern void k_itoa(int, char *);

// Message types for the background image loader task
#define PHOTOS_MSG_THUMB (MSG_USER + 1) // d1=idx, d2=gen
#define PHOTOS_MSG_LOAD  (MSG_USER + 2) // d1=size, d2=idx, d3=gen, ptr=filename copy

// Shared state between the desktop (UI) task and the loader task
static window_t *g_photos_win;
static photos_app_t *g_photos_app;
static volatile int g_photos_busy; // 1 while the loader is decoding
static int g_photos_gen;
static int g_photos_loader_pid;

// Old full-image buffers are never freed by the loader (it may be preempted
// while the UI task is blitting them). Instead they are stashed here and
// freed by the UI task at the start of the next draw, when they are no
// longer in use.
static uint32_t *g_photos_deferred[8];
static int g_photos_deferred_n;

static void photos_drain_deferred(photos_app_t *app) {
  spinlock_irq_acquire(&app->thumb_lock);
  for (int i = 0; i < g_photos_deferred_n; i++) {
    if (g_photos_deferred[i]) stbi_image_free(g_photos_deferred[i]);
  }
  g_photos_deferred_n = 0;
  spinlock_irq_release(&app->thumb_lock);
}

static void photos_discard_image(photos_app_t *app) {
  spinlock_irq_acquire(&app->thumb_lock);
  uint32_t *old = app->img_data;
  app->img_data = 0;
  if (old) {
    if (g_photos_deferred_n < 8) {
      g_photos_deferred[g_photos_deferred_n++] = old;
    } else {
      stbi_image_free(old);
    }
  }
  spinlock_irq_release(&app->thumb_lock);
}

static void photos_load_image(photos_app_t *app, const char *filename, int expected_size) {
  print_serial("PHOTOS: Loading ");
  print_serial(filename);
  print_serial("\n");

  if (expected_size <= 0) {
    // Try vfs_stat first for full VFS paths
    vfs_stat_t vst;
    if (vfs_stat(filename, &vst) == 0 && vst.size > 0) {
      expected_size = vst.size;
    } else {
      // Fallback: scan root directory by basename
      const char *basename = filename;
      for (int k = 0; filename[k]; k++)
        if (filename[k] == '/') basename = &filename[k+1];
      FileInfo *files = (FileInfo *)kmalloc(sizeof(FileInfo) * MAX_PHOTOS);
      if (files) {
        int count = fs_list_files("/", files, MAX_PHOTOS);
        for (int i = 0; i < count; i++) {
          if (strcmp(files[i].name, basename) == 0) {
            expected_size = files[i].size;
            break;
          }
        }
        kfree(files);
      }
    }
  }

  if (expected_size <= 0 || expected_size > 1024 * 1024 * 64) {
    strcpy(app->status, "File too large/invalid.");
    return;
  }

  uint8_t *raw_data = (uint8_t *)kmalloc(expected_size + 16);
  if (!raw_data) {
    strcpy(app->status, "Out of memory.");
    return;
  }

  int size = 0;
  extern int vfs_open(const char *path, int flags);
  extern int vfs_read(int fd, uint8_t *buf, uint32_t size);
  extern void vfs_close(int fd);

  int fd = vfs_open(filename, 0); // O_RDONLY
  if (fd >= 0) {
    size = vfs_read(fd, raw_data, expected_size);
    vfs_close(fd);
  }

  if (size <= 0) {
    kfree(raw_data);
    strcpy(app->status, "Read failed.");
    return;
  }

  int w, h, n;
  unsigned char *pixels = stbi_load_from_memory(raw_data, size, &w, &h, &n, 4);
  kfree(raw_data);

  if (!pixels) {
    strcpy(app->status, "Decode failed.");
    return;
  }

  // Convert to ARGB (STB is RGBA)
  uint32_t *p32 = (uint32_t *)pixels;
  for (int i = 0; i < w * h; i++) {
    uint32_t p = p32[i];
    uint32_t r = p & 0xFF;
    uint32_t g = (p >> 8) & 0xFF;
    uint32_t b = (p >> 16) & 0xFF;
    uint32_t a = (p >> 24) & 0xFF;
    
    if (a < 255) {
      int cx = i % w;
      int cy = i / w;
      uint32_t bg = ((cx / 16) + (cy / 16)) % 2 == 0 ? 0x2A : 0x1A;
      uint32_t inv_a = 255 - a;
      r = (r * a + bg * inv_a) >> 8;
      g = (g * a + bg * inv_a) >> 8;
      b = (b * a + bg * inv_a) >> 8;
      a = 255;
    }
    p32[i] = (a << 24) | (r << 16) | (g << 8) | b;
  }

  // Publish the new image. The old buffer (if any) is stashed for the UI
  // task to free at the start of its next draw, so we never free a buffer
  // the UI task might be blitting right now.
  spinlock_irq_acquire(&app->thumb_lock);
  uint32_t *old = app->img_data;
  if (old) {
    if (g_photos_deferred_n < 8) {
      g_photos_deferred[g_photos_deferred_n++] = old;
    } else {
      stbi_image_free(old);
    }
  }
  app->img_data = (uint32_t *)pixels;
  app->img_w = w;
  app->img_h = h;
  app->zoom = 1.0f;
  app->pan_x = 0;
  app->pan_y = 0;
  spinlock_irq_release(&app->thumb_lock);

  strcpy(app->status, filename);
}

static void photos_create_thumbnail(photos_app_t *app, int idx) {
  if (app->thumbs[idx].data) return;

  char full_path[128];
  if (app->current_dir[0]) {
      strcpy(full_path, app->current_dir);
      if (full_path[strlen(full_path) - 1] != '/') strcat(full_path, "/");
      strcat(full_path, app->filenames[idx]);
  } else {
      strcpy(full_path, app->filenames[idx]);
  }

  extern int vfs_open(const char *, int);
  extern int vfs_read(int, uint8_t *, uint32_t);
  extern void vfs_close(int);

  int fd = vfs_open(full_path, 0);
  if (fd < 0) return;

  uint32_t expected_size = app->file_sizes[idx];
  if (expected_size == 0) expected_size = 500000; // arbitrary max for thumb
  uint8_t *raw_data = (uint8_t *)kmalloc(expected_size + 16);
  if (!raw_data) { vfs_close(fd); return; }

  int size = vfs_read(fd, raw_data, expected_size);
  vfs_close(fd);
  if (size <= 0) { kfree(raw_data); return; }

  int w, h, n;
  unsigned char *pixels = stbi_load_from_memory(raw_data, size, &w, &h, &n, 4);
  kfree(raw_data);
  if (!pixels) return;

  int tw = THUMB_SIZE;
  int th = (h * THUMB_SIZE) / w;
  if (th > THUMB_SIZE) {
    th = THUMB_SIZE;
    tw = (w * THUMB_SIZE) / h;
  }

  uint32_t *thumb_data = (uint32_t *)kmalloc(tw * th * 4);
  if (!thumb_data) { stbi_image_free(pixels); return; }

  uint32_t *src32 = (uint32_t *)pixels;
  for (int y = 0; y < th; y++) {
    int src_y_start = (y * h) / th;
    int src_y_end = ((y + 1) * h) / th;
    if (src_y_end == src_y_start) src_y_end++;
    if (src_y_end > h) src_y_end = h;

    for (int x = 0; x < tw; x++) {
      int src_x_start = (x * w) / tw;
      int src_x_end = ((x + 1) * w) / tw;
      if (src_x_end == src_x_start) src_x_end++;
      if (src_x_end > w) src_x_end = w;

      int sum_r = 0, sum_g = 0, sum_b = 0, sum_a = 0;
      int count = 0;

      for (int sy = src_y_start; sy < src_y_end; sy++) {
        uint32_t *row = &src32[sy * w];
        for (int sx = src_x_start; sx < src_x_end; sx++) {
          uint32_t p = row[sx];
          sum_r += p & 0xFF;
          sum_g += (p >> 8) & 0xFF;
          sum_b += (p >> 16) & 0xFF;
          sum_a += (p >> 24) & 0xFF;
          count++;
        }
      }

      if (count > 0) {
        sum_r /= count;
        sum_g /= count;
        sum_b /= count;
        sum_a /= count;
      }
      
      if (sum_a < 255) {
        uint32_t bg = ((x / 8) + (y / 8)) % 2 == 0 ? 0x2A : 0x1A;
        uint32_t inv_a = 255 - sum_a;
        sum_r = (sum_r * sum_a + bg * inv_a) >> 8;
        sum_g = (sum_g * sum_a + bg * inv_a) >> 8;
        sum_b = (sum_b * sum_a + bg * inv_a) >> 8;
        sum_a = 255;
      }

      thumb_data[y * tw + x] = (sum_a << 24) | (sum_r << 16) | (sum_g << 8) | sum_b;
    }
  }

  app->thumbs[idx].data = thumb_data;
  app->thumbs[idx].w = tw;
  app->thumbs[idx].h = th;

  stbi_image_free(pixels);
}

// ============ Background image loader ============

static void photos_loader_thread(void);

// Request a thumbnail decode from the loader task. Returns 0 on success.
static int photos_request_thumb(photos_app_t *app, int idx) {
  if (!app || idx < 0 || idx >= MAX_PHOTOS) return -1;
  msg_t m;
  m.type = PHOTOS_MSG_THUMB;
  m.d1 = idx;
  m.d2 = app->gen;
  m.d3 = 0;
  m.d4 = 0;
  m.ptr = 0;
  return msg_send_to_name("PhotosLoader", &m);
}

// Request a full image load from the loader task. The filename is copied so
// the request stays valid even if the app state changes. Returns 0 on success.
static int photos_request_full(photos_app_t *app, const char *filename,
                               int expected_size, int idx) {
  if (!app || !filename || !filename[0]) return -1;

  char *fname = (char *)kmalloc(160);
  if (!fname) return -1;
  strncpy(fname, filename, 159);
  fname[159] = 0;

  msg_t m;
  m.type = PHOTOS_MSG_LOAD;
  m.d1 = expected_size;
  m.d2 = idx;
  m.d3 = app->gen;
  m.d4 = 0;
  m.ptr = fname;
  if (msg_send_to_name("PhotosLoader", &m) != 0) {
    kfree(fname);
    return -1;
  }
  return 0;
}

// Run in its own task so slow image decoding never blocks the UI.
static void photos_loader_thread(void) {
  task_t *self = get_current_task();
  if (self) {
    self->state = TASK_STOPPED;
  }
  __asm__ volatile("int $49");

  msg_t msg;
  while (1) {
    if (msg_receive(&msg)) {
      if (msg.type == MSG_QUIT) {
        break;
      } else if (msg.type == PHOTOS_MSG_THUMB) {
        g_photos_busy = 1; // guard the whole block so on_close waits for us
        int idx = msg.d1;
        int gen = msg.d2;
        photos_app_t *app = g_photos_app;
        if (app && !app->closing && gen == app->gen && idx >= 0 &&
            idx < MAX_PHOTOS && !app->thumbs[idx].data &&
            app->selected_idx == -1) {
          photos_create_thumbnail(app, idx);

          spinlock_irq_acquire(&app->thumb_lock);
          app->thumb_loading[idx] = 0;
          spinlock_irq_release(&app->thumb_lock);

          window_t *win = g_photos_win;
          if (win && win->id) win->needs_redraw = 1;
        } else if (app && !app->closing && idx >= 0 && idx < MAX_PHOTOS) {
          spinlock_irq_acquire(&app->thumb_lock);
          app->thumb_loading[idx] = 0;
          spinlock_irq_release(&app->thumb_lock);
        }
        g_photos_busy = 0;
      } else if (msg.type == PHOTOS_MSG_LOAD) {
        g_photos_busy = 1; // guard the whole block so on_close waits for us
        int idx = msg.d2;
        int gen = msg.d3;
        char *fname = (char *)msg.ptr;
        photos_app_t *app = g_photos_app;
        if (app && !app->closing && gen == app->gen && fname &&
            idx == app->selected_idx) {
          photos_load_image(app, fname, msg.d1);

          window_t *win = g_photos_win;
          if (win && win->id) win->needs_redraw = 1;
        }
        if (fname) kfree(fname);
        g_photos_busy = 0;
      }
    } else {
      task_t *cur = get_current_task();
      if (cur) cur->state = TASK_STOPPED;
      __asm__ volatile("int $49");
    }
  }
  exit(0);
}

static void photos_refresh_list(photos_app_t *app) {
  FileInfo *files = (FileInfo *)kmalloc(sizeof(FileInfo) * MAX_PHOTOS);
  if (!files) return;

  const char *scan_dir = app->current_dir[0] ? app->current_dir : "/";
  int count = fs_list_files(scan_dir, files, MAX_PHOTOS);

  app->count = 0;
  for (int i = 0; i < count; i++) {
    const char *name = files[i].name;
    const char *ext = strrchr(name, '.');

    if (ext) {
      if (strncmp(name, "temp_temp_", 10) == 0) continue;

      int match = 0;
      if (strcmp(ext, ".png") == 0 || strcmp(ext, ".PNG") == 0) match = 1;
      else if (strcmp(ext, ".bmp") == 0 || strcmp(ext, ".BMP") == 0) match = 1;
      else if (strcmp(ext, ".jpg") == 0 || strcmp(ext, ".JPG") == 0) match = 1;
      else if (strcmp(ext, ".jpeg") == 0 || strcmp(ext, ".JPEG") == 0) match = 1;
      else if (strcmp(ext, ".gif") == 0 || strcmp(ext, ".GIF") == 0) match = 1;
      else if (strcmp(ext, ".tga") == 0 || strcmp(ext, ".TGA") == 0) match = 1;

      if (match) {
        // Safe copy preventing buffer overflow
        strncpy(app->filenames[app->count], name, 31);
        app->filenames[app->count][31] = '\0';
        app->file_sizes[app->count] = files[i].size;
        app->count++;
        if (app->count >= MAX_PHOTOS) break;
      }
    }
  }

  kfree(files);

  if (app->count == 0) strcpy(app->status, "No images found.");
  else strcpy(app->status, "Gallery View");
}

static void photos_draw_gallery(window_t *win, photos_app_t *app) {
  const theme_t *theme = theme_get();
  int w = win->width;
  int h = win->height;

  int cell_w = THUMB_SIZE + GRID_PADDING;
  int cell_h = THUMB_SIZE + GRID_PADDING + GRID_TEXT_H;
  int cols = (w - GRID_PADDING) / cell_w;
  if (cols < 1) cols = 1;

  int start_x = (w - (cols * cell_w - GRID_PADDING)) / 2;
  int start_y = TITLE_H + GRID_PADDING - app->scroll_y;

  for (int i = 0; i < app->count; i++) {
    int col = i % cols;
    int row = i / cols;
    int x = start_x + col * cell_w;
    int y = start_y + row * cell_h;

    // Viewport check: skip cells completely scrolled above TITLE_H or below window
    if (y + cell_h <= TITLE_H || y > h) continue;

    // Load thumbnail in the background (never block the UI on big images)
    if (!app->thumbs[i].data) {
      spinlock_irq_acquire(&app->thumb_lock);
      int pending = app->thumb_loading[i];
      if (!pending) app->thumb_loading[i] = 1;
      spinlock_irq_release(&app->thumb_lock);

      if (!pending) {
        if (photos_request_thumb(app, i) != 0) {
          // Send failed (queue full / loader busy): retry next frame
          spinlock_irq_acquire(&app->thumb_lock);
          app->thumb_loading[i] = 0;
          spinlock_irq_release(&app->thumb_lock);
        }
      }
    }

    if (app->thumbs[i].data) {
      // Center thumbnail in its cell
      int tx = x + (THUMB_SIZE - app->thumbs[i].w) / 2;
      int ty = y + (THUMB_SIZE - app->thumbs[i].h) / 2;
      
      // Draw shadow/border
      winmgr_draw_rect(win, tx - 1, ty - 1, app->thumbs[i].w + 2, app->thumbs[i].h + 2, theme->border);
      
      // Draw image
      winmgr_blit(win, tx, ty, app->thumbs[i].data, app->thumbs[i].w, app->thumbs[i].h, 0, 0, app->thumbs[i].w, app->thumbs[i].h);
    } else {
      // Loading placeholder
      winmgr_fill_rect(win, x, y, THUMB_SIZE, THUMB_SIZE, theme->menu_bg);
    }

    // Filename
    if (y + THUMB_SIZE + 5 >= TITLE_H) {
      char name_buf[16];
      strncpy(name_buf, app->filenames[i], 12);
      name_buf[12] = 0;
      if (strlen(app->filenames[i]) > 12) strcat(name_buf, "..");
      
      int tw = strlen(name_buf) * 8;
      winmgr_draw_text(win, x + (THUMB_SIZE - tw) / 2, y + THUMB_SIZE + 5, name_buf, theme->fg);
    }
  }

  // Update max scroll
  int total_rows = (app->count + cols - 1) / cols;
  win->max_scroll = (total_rows * cell_h) - h + GRID_PADDING * 2;
  if (win->max_scroll < 0) win->max_scroll = 0;
}

static inline uint32_t bilinear_pixel(uint32_t *data, int w, int h, int fx, int fy) {
  int sx = fx >> 16;
  int sy = fy >> 16;
  int x_diff = (fx >> 8) & 0xFF;
  int y_diff = (fy >> 8) & 0xFF;
  
  if (sx < 0) sx = 0; if (sx >= w - 1) sx = w - 2;
  if (sy < 0) sy = 0; if (sy >= h - 1) sy = h - 2;
  if (sx < 0 || sy < 0) return 0;

  uint32_t p00 = data[sy * w + sx];
  uint32_t p01 = data[sy * w + sx + 1];
  uint32_t p10 = data[(sy + 1) * w + sx];
  uint32_t p11 = data[(sy + 1) * w + sx + 1];

  int x_inv = 256 - x_diff;
  int y_inv = 256 - y_diff;

  int w00 = (x_inv * y_inv) >> 8;
  int w01 = (x_diff * y_inv) >> 8;
  int w10 = (x_inv * y_diff) >> 8;
  int w11 = (x_diff * y_diff) >> 8;

  uint32_t r = (((p00 >> 16) & 0xFF) * w00 + ((p01 >> 16) & 0xFF) * w01 + ((p10 >> 16) & 0xFF) * w10 + ((p11 >> 16) & 0xFF) * w11) >> 8;
  uint32_t g = (((p00 >> 8) & 0xFF) * w00 + ((p01 >> 8) & 0xFF) * w01 + ((p10 >> 8) & 0xFF) * w10 + ((p11 >> 8) & 0xFF) * w11) >> 8;
  uint32_t b = ((p00 & 0xFF) * w00 + (p01 & 0xFF) * w01 + (p10 & 0xFF) * w10 + (p11 & 0xFF) * w11) >> 8;
  uint32_t a = (((p00 >> 24) & 0xFF) * w00 + ((p01 >> 24) & 0xFF) * w01 + ((p10 >> 24) & 0xFF) * w10 + ((p11 >> 24) & 0xFF) * w11) >> 8;

  return (a << 24) | (r << 16) | (g << 8) | b;
}

static inline uint32_t sample_pixel(uint32_t *data, int w, int h, int fx, int fy, int dx_step, int dy_step) {
  if (dx_step <= 196608 && dy_step <= 196608) {
    return bilinear_pixel(data, w, h, fx, fy);
  }

  int sx_start = fx >> 16;
  int sx_end = (fx + dx_step) >> 16;
  if (sx_end == sx_start) sx_end++;
  
  int sy_start = fy >> 16;
  int sy_end = (fy + dy_step) >> 16;
  if (sy_end == sy_start) sy_end++;

  if (sx_start < 0) sx_start = 0;
  if (sy_start < 0) sy_start = 0;
  if (sx_end > w) sx_end = w;
  if (sy_end > h) sy_end = h;

  int sum_r = 0, sum_g = 0, sum_b = 0, sum_a = 0;
  int count = 0;

  for (int sy = sy_start; sy < sy_end; sy++) {
    uint32_t *row = &data[sy * w];
    for (int sx = sx_start; sx < sx_end; sx++) {
      uint32_t p = row[sx];
      sum_r += (p >> 16) & 0xFF;
      sum_g += (p >> 8) & 0xFF;
      sum_b += p & 0xFF;
      sum_a += (p >> 24) & 0xFF;
      count++;
    }
  }

  if (count == 0) return 0xFF000000;

  sum_r /= count;
  sum_g /= count;
  sum_b /= count;
  sum_a /= count;

  return (sum_a << 24) | (sum_r << 16) | (sum_g << 8) | sum_b;
}

static void photos_draw_viewer(window_t *win, photos_app_t *app) {
  const theme_t *theme = theme_get();

  // Snapshot the image fields under the lock so we never blit a torn
  // (pointer/dimensions) frame while the loader publishes a new image.
  uint32_t *img;
  int dw, dh;
  float zoom;
  int pan_x, pan_y;
  spinlock_irq_acquire(&app->thumb_lock);
  img = app->img_data;
  dw = app->img_w;
  dh = app->img_h;
  zoom = app->zoom;
  pan_x = app->pan_x;
  pan_y = app->pan_y;
  spinlock_irq_release(&app->thumb_lock);

  if (!img) {
    winmgr_draw_text(win, 20, 20, "Loading...", theme->fg);
    return;
  }

  int vw = win->width;
  int vh = win->height - TITLE_H;

  int tw = dw;
  int th = dh;

  if (dw > vw || dh > vh) {
    float sw = (float)vw / dw;
    float sh = (float)vh / dh;
    float scale = (sw < sh) ? sw : sh;
    tw = (int)(dw * scale);
    th = (int)(dh * scale);
  }

  tw = (int)(tw * zoom);
  th = (int)(th * zoom);

  int dx = (vw - tw) / 2 + pan_x;
  int dy = TITLE_H + (vh - th) / 2 + pan_y;

  // Background for viewer (darker)
  winmgr_fill_rect(win, 0, TITLE_H, vw, vh, 0xFF000000);

  int start_y = 0;
  int end_y = th;
  if (dy < TITLE_H) start_y = TITLE_H - dy;
  if (dy + end_y > win->height) end_y = win->height - dy;

  int start_x = 0;
  int end_x = tw;
  if (dx < 0) start_x = -dx;
  if (dx + end_x > win->width) end_x = win->width - dx;

  extern void vmsvga_scaled_blit_clip(const uint32_t *src, uint32_t src_w, uint32_t src_h,
                                      uint32_t *dst, uint32_t surface_w,
                                      uint32_t dst_x, uint32_t dst_y,
                                      uint32_t dst_w, uint32_t dst_h,
                                      uint32_t clip_x, uint32_t clip_y,
                                      uint32_t clip_w, uint32_t clip_h);

  if (end_x > start_x && end_y > start_y) {
      vmsvga_scaled_blit_clip(img, dw, dh, win->surface, win->surface_w,
                              dx + start_x, dy + start_y, tw, th,
                              start_x, start_y, end_x - start_x, end_y - start_y);
  }

  // Back button (top left of content area)
  int bx = 10;
  int by = TITLE_H + 10;
  winmgr_fill_rect(win, bx, by, 80, 30, 0x80000000);
  winmgr_draw_rect(win, bx, by, 80, 30, 0xFFFFFFFF);
  winmgr_draw_text(win, bx + 15, by + 8, "< Back", 0xFFFFFFFF);

  // Overlay file info
  char info[64];
  snprintf(info, sizeof(info), "%s (%dx%d) - %.1fx", app->filenames[app->selected_idx], dw, dh, zoom);
  int iw = winmgr_measure_text(info);
  winmgr_draw_text(win, (win->width - iw) / 2, win->height - 25, info, 0xFFFFFFFF);
}

static void photos_draw(void *w) {
  window_t *win = (window_t *)w;
  if (win->fading_mode == 2) return;
  photos_app_t *app = (photos_app_t *)win->user_data;
  if (!app) return;
  const theme_t *theme = theme_get();

  // Free old full-image buffers here, in the UI task, where it is safe
  photos_drain_deferred(app);

  winmgr_fill_rect(win, 0, TITLE_H, win->width, win->height - TITLE_H, theme->bg);

  if (app->selected_idx == -1) {
    photos_draw_gallery(win, app);
  } else {
    photos_draw_viewer(win, app);
  }
}

static void photos_on_mouse(void *w, int mx, int my, int buttons) {
  window_t *win = (window_t *)w;
  photos_app_t *app = (photos_app_t *)win->user_data;

  if (buttons && !app->prev_buttons) {
    if (app->selected_idx == -1) {
      // Gallery interaction
      int cell_w = THUMB_SIZE + GRID_PADDING;
      int cell_h = THUMB_SIZE + GRID_PADDING + GRID_TEXT_H;
      int cols = (win->width - GRID_PADDING) / cell_w;
      if (cols < 1) cols = 1;

      int start_x = (win->width - (cols * cell_w - GRID_PADDING)) / 2;
      int start_y = TITLE_H + GRID_PADDING - app->scroll_y;

      for (int i = 0; i < app->count; i++) {
        int col = i % cols;
        int row = i / cols;
        int x = start_x + col * cell_w;
        int y = start_y + row * cell_h;

        if (my >= TITLE_H && mx >= x && mx < x + THUMB_SIZE && my >= y && my < y + THUMB_SIZE) {
          app->selected_idx = i;
          
          char full_path[128];
          if (app->current_dir[0]) {
              strcpy(full_path, app->current_dir);
              if (full_path[strlen(full_path) - 1] != '/') strcat(full_path, "/");
              strcat(full_path, app->filenames[i]);
          } else {
              strcpy(full_path, app->filenames[i]);
          }
          
          photos_request_full(app, full_path, app->file_sizes[i], i);
          win->needs_redraw = 1;
          break;
        }
      }
    } else {
      // Back button click (10, TITLE_H + 10, 80, 30)
      if (mx >= 10 && mx <= 90 && my >= TITLE_H + 10 && my <= TITLE_H + 40) {
        app->selected_idx = -1;
        photos_discard_image(app);
        win->needs_redraw = 1;
      } else {
        app->is_dragging = 1;
        app->last_mx = mx;
        app->last_my = my;
      }
    }
  } else if (buttons && app->prev_buttons) {
    if (app->selected_idx != -1 && app->is_dragging) {
      app->pan_x += (mx - app->last_mx);
      app->pan_y += (my - app->last_my);
      app->last_mx = mx;
      app->last_my = my;
      win->needs_redraw = 1;
    }
  } else if (!buttons) {
    app->is_dragging = 0;
  }

  app->prev_buttons = buttons;
}

static void photos_on_scroll(void *w, int direction) {
  window_t *win = (window_t *)w;
  photos_app_t *app = (photos_app_t *)win->user_data;
  if (!app) return;

  if (app->selected_idx == -1) {
    app->scroll_y -= direction * 40;
    if (app->scroll_y < 0) app->scroll_y = 0;
    if (app->scroll_y > win->max_scroll) app->scroll_y = win->max_scroll;
    win->needs_redraw = 1;
  } else {
    // Zoom in viewer
    if (direction > 0) app->zoom *= 1.2f;
    else if (direction < 0) app->zoom /= 1.2f;
    if (app->zoom < 0.1f) app->zoom = 0.1f;
    if (app->zoom > 10.0f) app->zoom = 10.0f;
    win->needs_redraw = 1;
  }
}

static void photos_on_key(void *w, int key, char ascii) {
  window_t *win = (window_t *)w;
  photos_app_t *app = (photos_app_t *)win->user_data;
  if (!app) return;

  if (app->selected_idx != -1) {
    if (key == 0x4D) { // Right Arrow (typically 0x4D in some scancode mappings, wait, we might not know scancodes)
      // We will handle 'n' for next, 'p' for prev as a fallback.
    }
    if (ascii == 'n' || ascii == 'N' || key == 0x4D) { // 0x4D might be right arrow depending on keymap
      if (app->selected_idx < app->count - 1) {
        app->selected_idx++;
        
        char full_path[128];
        if (app->current_dir[0]) {
            strcpy(full_path, app->current_dir);
            if (full_path[strlen(full_path) - 1] != '/') strcat(full_path, "/");
            strcat(full_path, app->filenames[app->selected_idx]);
        } else {
            strcpy(full_path, app->filenames[app->selected_idx]);
        }
        
        photos_request_full(app, full_path,
                            app->file_sizes[app->selected_idx], app->selected_idx);
        win->needs_redraw = 1;
      }
    } else if (ascii == 'p' || ascii == 'P' || key == 0x4B) { // 0x4B might be left arrow
      if (app->selected_idx > 0) {
        app->selected_idx--;
        
        char full_path[128];
        if (app->current_dir[0]) {
            strcpy(full_path, app->current_dir);
            if (full_path[strlen(full_path) - 1] != '/') strcat(full_path, "/");
            strcat(full_path, app->filenames[app->selected_idx]);
        } else {
            strcpy(full_path, app->filenames[app->selected_idx]);
        }
        
        photos_request_full(app, full_path,
                            app->file_sizes[app->selected_idx], app->selected_idx);
        win->needs_redraw = 1;
      }
    } else if (key == 0x01) { // ESC maybe? Let's just use 'q' or Backspace
       app->selected_idx = -1;
       photos_discard_image(app);
       win->needs_redraw = 1;
    }
  }
}

static void photos_on_close(void *w) {
  window_t *win = (window_t *)w;
  photos_app_t *app = (photos_app_t *)win->user_data;
  if (app) {
    // Stop accepting new work and let the loader finish anything in flight
    app->closing = 1;
    g_photos_app = 0;
    g_photos_win = 0;

    int spins = 0;
    while (g_photos_busy && spins < 200000) {
      spins++;
      __asm__ volatile("int $49"); // yield so the loader can finish
    }

    if (app->img_data) stbi_image_free(app->img_data);
    photos_drain_deferred(app);
    for (int i = 0; i < MAX_PHOTOS; i++) {
      if (app->thumbs[i].data) kfree(app->thumbs[i].data);
    }
    kfree(app);
    win->user_data = 0;
  }
}

void photos_open(const char *path) {
  window_t *win = winmgr_get_window_by_app_type(12);
  photos_app_t *app;

  if (win) {
    app = (photos_app_t *)win->user_data;
    winmgr_bring_to_front(win);
  } else {
    win = winmgr_create_window(-1, -1, 800, 600, "Photos");
    if (!win) return;
    winmgr_set_window_size_limits(win, 540, 380, 0, 0);

    app = (photos_app_t *)kmalloc(sizeof(photos_app_t));
    memset(app, 0, sizeof(photos_app_t));
    app->selected_idx = -1;
    app->gen = ++g_photos_gen;
    spinlock_irq_init(&app->thumb_lock);

    // Start the background image loader task (only once)
    if (!get_task_by_name("PhotosLoader")) {
      task_t *t = create_task(photos_loader_thread, "PhotosLoader");
      if (t) g_photos_loader_pid = t->id;
    }

    win->user_data = app;
    win->draw = photos_draw;
    win->on_mouse = photos_on_mouse;
    win->on_scroll = (void (*)(void *, int))photos_on_scroll;
    win->on_key = photos_on_key;
    win->on_close = photos_on_close;
    win->app_type = 12;

    g_photos_app = app;
    g_photos_win = win;

    app->current_dir[0] = '\0';
    if (path && path[0] != 0) {
        strcpy(app->current_dir, path);
        char *last_slash = strrchr(app->current_dir, '/');
        if (last_slash) {
            if (last_slash == app->current_dir) {
                *(last_slash + 1) = '\0'; // root directory "/"
            } else {
                *last_slash = '\0';
            }
        }
    }

    photos_refresh_list(app);
  }

  if (path && path[0] != 0) {
    // Try to match against gallery list first
    int found = 0;
    for (int i = 0; i < app->count; i++) {
      if (strstr(path, app->filenames[i])) {
        app->selected_idx = i;
        photos_request_full(app, path, app->file_sizes[i], i);
        found = 1;
        break;
      }
    }
    // If not in gallery, load directly with full VFS path
    if (!found) {
      // Extract basename and add to list temporarily
      const char *basename = path;
      for (int k = 0; path[k]; k++)
        if (path[k] == '/') basename = &path[k+1];
      if (app->count < MAX_PHOTOS) {
        strncpy(app->filenames[app->count], basename, 31);
        app->filenames[app->count][31] = '\0';
        app->file_sizes[app->count] = 0;
        app->selected_idx = app->count;
        app->count++;
      } else {
        app->selected_idx = 0;
        strncpy(app->filenames[0], basename, 31);
        app->filenames[0][31] = '\0';
        app->file_sizes[0] = 0;
      }
      photos_request_full(app, path, 0, app->selected_idx);
    }
  }

  win->needs_redraw = 1;
}

void photos_init() { photos_open(0); }
