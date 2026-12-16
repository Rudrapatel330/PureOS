#include "../../kernel/wm/ui_layout.h"
/**
 * PureOS PDF Reader - Modern Google Chrome style UI with MuPDF renderer
 *
 * Features:
 * - Left thumbnail navigation sidebar with active page selection border (#8AB4F8)
 * - Chrome dark charcoal toolbar with sidebar toggle, document title, and page box
 * - Dedicated vector icons for Zoom In (+) and Zoom Out / Unzoom (-)
 * - Fit-to-width control, quick zoom reset, and sleek Open dialog
 * - Multi-page rendering, caching, and smooth scrolling
 */

#include "../../fs/fs.h"
#include "../../fs/vfs.h"
#include "../../kernel/mm/heap.h"
#include "../../kernel/sched/spinlock.h"
#include "../../kernel/string.h"
#include "../../kernel/sched/task.h"
#include "../../kernel/wm/theme.h"
#include "../../kernel/wm/window.h"

/* MuPDF headers */
#include "mupdf/fitz.h"
#include "mupdf/pdf.h"

extern void print_serial(const char *s);
extern void k_print_serial_hex(uint64_t val);
extern window_t *winmgr_create_window(int x, int y, int w, int h,
                                      const char *title);
extern void winmgr_bring_to_front(window_t *win);
extern void winmgr_close_window(window_t *win);
extern task_t *create_task(void (*entry)(), char *name);
extern void task_set_priority(int pid, int priority);
extern task_t *get_task_by_name(const char *name);
extern int msg_receive(msg_t *msg);
extern void exit(int status);

/* ======================== CONSTANTS & THEME ======================== */
#define PDF_TOOLBAR_Y       32
#define PDF_TOOLBAR_H       44
#define PDF_CONTENT_Y       (PDF_TOOLBAR_Y + PDF_TOOLBAR_H) /* 76 */
#define PDF_SIDEBAR_W       160
#define PDF_THUMB_CARD_W    110
#define PDF_THUMB_CARD_H    142
#define PDF_THUMB_STEP      168 /* Card height + page label + gap */

/* Google Chrome PDF Viewer Color Palette */
#define PDF_COL_TOOLBAR_BG   0xFF323639 /* Dark charcoal toolbar */
#define PDF_COL_CANVAS_BG    0xFF323639 /* Dark charcoal canvas */
#define PDF_COL_SIDEBAR_BG   0xFF202124 /* Deep dark sidebar */
#define PDF_COL_BORDER       0xFF3C4043 /* Border gray */
#define PDF_COL_DIVIDER      0xFF5F6368 /* Separator line / input border */
#define PDF_COL_INPUT_BG     0xFF1E1F22 /* Page box background */
#define PDF_COL_TEXT_PRI     0xFFFFFFFF /* Crisp white text */
#define PDF_COL_TEXT_SEC     0xFF9AA0A6 /* Secondary gray text */
#define PDF_COL_TEXT_ICON    0xFFE8EAED /* Clean light gray icon */
#define PDF_COL_HOVER_BG     0xFF4A4D51 /* Button hover pill */
#define PDF_COL_ACTIVE_BLUE  0xFF8AB4F8 /* Chrome signature blue selection */
#define PDF_COL_BTN_BLUE     0xFF1A73E8 /* Open PDF button blue */
#define PDF_COL_WHITE_PAGE   0xFFFFFFFF /* PDF paper background */

/* ======================== STATE ======================== */
static window_t *pdf_win = 0;
static int pdf_running = 0;
static int pdf_scroll_y = 0;
static int pdf_dialog_mode = 0; /* 0=none, 1=open file */
static int was_btn = 0;
extern int ui_dirty;
static spinlock_irq_t pdf_lock;

#define PDF_LOCK_TIMEOUT_MS 1000

static char pdf_filename[128] = "";
static char pdf_title[160] = "PDF Reader";

#define MAX_PDF_FILES 16
static char pdf_picker_files[MAX_PDF_FILES][32];
static int pdf_picker_count = 0;

/* Raw file buffer */
#define PDF_FILE_SIZE (1024 * 1024 * 2)
static uint8_t *pdf_file_buf = 0;
static int pdf_file_len = 0;
static uint32_t pdf_file_buf_cap = 0;

/* Page info */
static int pdf_page_count = 0;
static int pdf_current_page = 0; /* 0-based */

/* MuPDF context and document */
static fz_context *pdf_ctx = 0;
static fz_document *pdf_doc = 0;

/* Rendered page bitmap cache */
static uint32_t *pdf_page_pixels = 0;
static int pdf_page_w = 0;
static int pdf_page_h = 0;
static int pdf_rendered_page = -1;

/* Error message buffer */
static char pdf_error_msg[256] = "";

/* Zoom level (percentage) */
static int pdf_zoom = 100;
#define PDF_ZOOM_MIN 50
#define PDF_ZOOM_MAX 300
#define PDF_ZOOM_STEP 25

/* Sidebar state */
static int sidebar_visible = 1;
static int thumb_scroll_y = 0;
static int last_mouse_x = 0;
static int last_mouse_y = 0;
static int hovered_control = 0;

/* Thumbnail Cache */
#define MAX_THUMB_CACHE 24

typedef struct {
  int page_num;
  int w;
  int h;
  uint32_t *pixels;
} pdf_thumb_t;

static pdf_thumb_t pdf_thumbs[MAX_THUMB_CACHE];

/* ======================== MuPDF ALLOCATOR ======================== */

static void *pureos_malloc(void *opaque, size_t size) {
  (void)opaque;
  return kmalloc(size);
}

static void *pureos_realloc(void *opaque, void *old, size_t size) {
  (void)opaque;
  return realloc(old, size);
}

static void pureos_free(void *opaque, void *ptr) {
  (void)opaque;
  if (ptr)
    kfree(ptr);
}

static fz_alloc_context pureos_alloc = {0, pureos_malloc, pureos_realloc,
                                        pureos_free};

/* ======================== THUMBNAIL CACHE ======================== */

static void pdf_clear_thumb_cache(void) {
  for (int i = 0; i < MAX_THUMB_CACHE; i++) {
    if (pdf_thumbs[i].pixels) {
      kfree(pdf_thumbs[i].pixels);
      pdf_thumbs[i].pixels = 0;
    }
    pdf_thumbs[i].page_num = -1;
    pdf_thumbs[i].w = 0;
    pdf_thumbs[i].h = 0;
  }
}

static uint32_t *pdf_get_cached_thumbnail(int page_num, int *out_w, int *out_h) {
  for (int i = 0; i < MAX_THUMB_CACHE; i++) {
    if (pdf_thumbs[i].page_num == page_num && pdf_thumbs[i].pixels) {
      *out_w = pdf_thumbs[i].w;
      *out_h = pdf_thumbs[i].h;
      return pdf_thumbs[i].pixels;
    }
  }
  return 0;
}

static fz_pixmap *pdf_render_thumb_pixmap(int page_num) {
  fz_pixmap * volatile pix = 0;
  fz_context *local_ctx = pdf_ctx;
  fz_document *local_doc = pdf_doc;
  if (!local_ctx || !local_doc)
    return 0;

  fz_try(local_ctx) {
    fz_matrix ctm = fz_scale(0.18f, 0.18f);
    pix = fz_new_pixmap_from_page_number(local_ctx, local_doc, page_num, ctm,
                                         fz_device_rgb(local_ctx), 0);
  }
  fz_catch(local_ctx) {
    if (pix)
      fz_drop_pixmap(local_ctx, pix);
    return 0;
  }
  return pix;
}

static void pdf_generate_thumbnail(int page_num) {
  if (page_num < 0 || page_num >= pdf_page_count || !pdf_ctx || !pdf_doc)
    return;

  for (int i = 0; i < MAX_THUMB_CACHE; i++) {
    if (pdf_thumbs[i].page_num == page_num && pdf_thumbs[i].pixels)
      return;
  }

  int slot = -1;
  for (int i = 0; i < MAX_THUMB_CACHE; i++) {
    if (!pdf_thumbs[i].pixels) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    int max_d = -1;
    slot = 0;
    for (int i = 0; i < MAX_THUMB_CACHE; i++) {
      int d = pdf_thumbs[i].page_num - pdf_current_page;
      if (d < 0) d = -d;
      if (d > max_d) {
        max_d = d;
        slot = i;
      }
    }
    if (pdf_thumbs[slot].pixels) {
      kfree(pdf_thumbs[slot].pixels);
      pdf_thumbs[slot].pixels = 0;
      pdf_thumbs[slot].page_num = -1;
    }
  }

  fz_pixmap *pix = pdf_render_thumb_pixmap(page_num);
  if (!pix) return;

  fz_context *local_ctx = pdf_ctx;
  int w = fz_pixmap_width(local_ctx, pix);
  int h = fz_pixmap_height(local_ctx, pix);
  int n = fz_pixmap_components(local_ctx, pix);
  unsigned char *samples = fz_pixmap_samples(local_ctx, pix);

  uint32_t *pix_buf = (uint32_t *)kmalloc(w * h * sizeof(uint32_t));
  if (!pix_buf) {
    fz_drop_pixmap(local_ctx, pix);
    return;
  }

  for (int y = 0; y < h; y++) {
    unsigned char *row = samples + y * fz_pixmap_stride(local_ctx, pix);
    for (int x = 0; x < w; x++) {
      unsigned char r = row[x * n + 0];
      unsigned char g = row[x * n + 1];
      unsigned char b = row[x * n + 2];
      pix_buf[y * w + x] = 0xFF000000 | (r << 16) | (g << 8) | b;
    }
  }
  fz_drop_pixmap(local_ctx, pix);

  pdf_thumbs[slot].page_num = page_num;
  pdf_thumbs[slot].w = w;
  pdf_thumbs[slot].h = h;
  pdf_thumbs[slot].pixels = pix_buf;
}

/* ======================== MuPDF RENDERING ======================== */

static void pdf_cleanup_mupdf(void) {
  if (pdf_page_pixels) {
    kfree(pdf_page_pixels);
    pdf_page_pixels = 0;
  }
  pdf_page_w = 0;
  pdf_page_h = 0;
  pdf_rendered_page = -1;

  pdf_clear_thumb_cache();

  if (pdf_doc) {
    fz_drop_document(pdf_ctx, pdf_doc);
    pdf_doc = 0;
  }
  if (pdf_ctx) {
    fz_drop_context(pdf_ctx);
    pdf_ctx = 0;
  }
}

static int pdf_init_mupdf(void) {
  if (pdf_ctx)
    return 1;

  print_serial("MuPDF: Initializing context...\n");
  pdf_ctx = fz_new_context(&pureos_alloc, 0, 16 * 1024 * 1024);
  if (!pdf_ctx) {
    print_serial("MuPDF: Failed to create context!\n");
    strcpy(pdf_error_msg, "[Error] Failed to create MuPDF context");
    return 0;
  }

  /* Register PDF handler */
  fz_try(pdf_ctx) { fz_register_document_handlers(pdf_ctx); }
  fz_catch(pdf_ctx) {
    print_serial("MuPDF: Failed to register handlers!\n");
    strcpy(pdf_error_msg, "[Error] Failed to register document handlers");
    fz_drop_context(pdf_ctx);
    pdf_ctx = 0;
    return 0;
  }

  print_serial("MuPDF: Context ready.\n");
  return 1;
}

static int pdf_load_document(const uint8_t *data, int len) {
  if (!pdf_ctx)
    return 0;

  if (pdf_doc) {
    fz_drop_document(pdf_ctx, pdf_doc);
    pdf_doc = 0;
  }
  if (pdf_page_pixels) {
    kfree(pdf_page_pixels);
    pdf_page_pixels = 0;
  }
  pdf_rendered_page = -1;
  pdf_page_count = 0;
  pdf_clear_thumb_cache();

  print_serial("MuPDF: Loading document buffer...\n");
  fz_try(pdf_ctx) {
    fz_buffer *buf = fz_new_buffer_from_shared_data(pdf_ctx, data, (size_t)len);
    pdf_doc = fz_open_document_with_buffer(pdf_ctx, "application/pdf", buf);
    fz_drop_buffer(pdf_ctx, buf);

    pdf_page_count = fz_count_pages(pdf_ctx, pdf_doc);
    print_serial("MuPDF: Document loaded, pages=");
    char num[8];
    k_itoa(pdf_page_count, num);
    print_serial(num);
    print_serial("\n");
  }
  fz_catch(pdf_ctx) {
    print_serial("MuPDF: Load failed: ");
    print_serial(fz_caught_message(pdf_ctx));
    print_serial("\n");
    strcpy(pdf_error_msg, "[Error] Failed to open PDF: ");
    strcat(pdf_error_msg, fz_caught_message(pdf_ctx));
    pdf_doc = 0;
    pdf_page_count = 0;
    return 0;
  }

  /* Pre-cache initial thumbnails */
  int pre = pdf_page_count < 8 ? pdf_page_count : 8;
  for (int p = 0; p < pre; p++) {
    pdf_generate_thumbnail(p);
  }

  return 1;
}

static int pdf_render_page(int page_num) {
  if (spinlock_irq_acquire_timeout(&pdf_lock, PDF_LOCK_TIMEOUT_MS) != 0) {
    strcpy(pdf_error_msg, "[Error] PDF lock timeout");
    return 0;
  }
  if (!pdf_ctx || !pdf_doc) {
    spinlock_irq_release(&pdf_lock);
    return 0;
  }
  if (page_num < 0 || page_num >= pdf_page_count) {
    spinlock_irq_release(&pdf_lock);
    return 0;
  }
  if (page_num == pdf_rendered_page && pdf_page_pixels) {
    spinlock_irq_release(&pdf_lock);
    return 1;
  }

  fz_context *local_ctx = pdf_ctx;
  fz_document *local_doc = pdf_doc;
  int local_zoom = pdf_zoom;
  spinlock_irq_release(&pdf_lock);

  print_serial("MuPDF: Rendering page ");
  char num[8];
  k_itoa(page_num + 1, num);
  print_serial(num);
  print_serial("...\n");

  fz_pixmap *pix = 0;
  uint32_t *new_pixels = 0;
  int w = 0, h = 0;
  char err_buf[128] = {0};

  fz_try(local_ctx) {
    float scale = (float)local_zoom / 100.0f;
    fz_matrix ctm = fz_scale(scale, scale);

    pix = fz_new_pixmap_from_page_number(local_ctx, local_doc, page_num, ctm,
                                         fz_device_rgb(local_ctx), 0);

    w = fz_pixmap_width(local_ctx, pix);
    h = fz_pixmap_height(local_ctx, pix);
    int n = fz_pixmap_components(local_ctx, pix);
    unsigned char *samples = fz_pixmap_samples(local_ctx, pix);

    new_pixels = (uint32_t *)kmalloc(w * h * sizeof(uint32_t));
    if (!new_pixels) {
      strcpy(err_buf, "[Error] Out of memory for page render");
      fz_drop_pixmap(local_ctx, pix);
      pix = 0;
    } else {
      for (int y = 0; y < h; y++) {
        unsigned char *row = samples + y * fz_pixmap_stride(local_ctx, pix);
        for (int x = 0; x < w; x++) {
          unsigned char r = row[x * n + 0];
          unsigned char g = row[x * n + 1];
          unsigned char b = row[x * n + 2];
          new_pixels[y * w + x] = 0xFF000000 | (r << 16) | (g << 8) | b;
        }
      }
      fz_drop_pixmap(local_ctx, pix);
      pix = 0;

      print_serial("MuPDF: Rendered ");
      k_itoa(w, num);
      print_serial(num);
      print_serial("x");
      k_itoa(h, num);
      print_serial(num);
      print_serial("\n");
    }
  }
  fz_catch(local_ctx) {
    if (pix)
      fz_drop_pixmap(local_ctx, pix);
    strcpy(err_buf, "[Error] Render failed: ");
    strcat(err_buf, fz_caught_message(local_ctx));
  }

  if (spinlock_irq_acquire_timeout(&pdf_lock, PDF_LOCK_TIMEOUT_MS) != 0) {
    if (pix)
      fz_drop_pixmap(local_ctx, pix);
    strcpy(pdf_error_msg, "[Error] PDF lock timeout");
    return 0;
  }
  if (err_buf[0]) {
    strcpy(pdf_error_msg, err_buf);
    spinlock_irq_release(&pdf_lock);
    return 0;
  }

  if (pdf_page_pixels) {
    kfree(pdf_page_pixels);
  }

  pdf_page_pixels = new_pixels;
  pdf_page_w = w;
  pdf_page_h = h;
  pdf_rendered_page = page_num;

  spinlock_irq_release(&pdf_lock);

  /* Ensure thumbnail is cached for this page */
  pdf_generate_thumbnail(page_num);

  return 1;
}

/* ======================== OPEN FILE ======================== */

void pdfreader_open_file(const char *filename) {
  if (!filename || filename[0] == 0)
    return;

  if (spinlock_irq_acquire_timeout(&pdf_lock, PDF_LOCK_TIMEOUT_MS) != 0)
    goto show_error;
  strncpy(pdf_filename, filename, 127);
  pdf_filename[127] = 0;
  spinlock_irq_release(&pdf_lock);

  print_serial("PDF: Opening file: ");
  print_serial(filename);
  print_serial("\n");

  int read_len = 0;
  vfs_stat_t st;
  uint32_t expected_size = 0;
  if (vfs_stat(filename, &st) >= 0 && st.size > 0) {
    expected_size = (uint32_t)st.size;
  }

  char with_slash[160];
  if (expected_size == 0 && filename[0] != '/') {
    with_slash[0] = '/';
    strncpy(with_slash + 1, filename, 158);
    with_slash[159] = 0;
    if (vfs_stat(with_slash, &st) >= 0 && st.size > 0) {
      expected_size = (uint32_t)st.size;
    }
  }

  uint32_t alloc_size = (expected_size > 0) ? (expected_size + 4096) : (4 * 1024 * 1024);
  if (alloc_size < 2 * 1024 * 1024) alloc_size = 2 * 1024 * 1024;
  if (alloc_size > 32 * 1024 * 1024) alloc_size = 32 * 1024 * 1024;

  if (alloc_size > pdf_file_buf_cap || !pdf_file_buf) {
    if (pdf_doc && pdf_ctx) {
      fz_drop_document(pdf_ctx, pdf_doc);
      pdf_doc = 0;
    }
    if (pdf_file_buf) kfree(pdf_file_buf);
    pdf_file_buf = (uint8_t *)kmalloc(alloc_size);
    pdf_file_buf_cap = pdf_file_buf ? alloc_size : 0;
  }

  if (!pdf_file_buf) {
    if (spinlock_irq_acquire_timeout(&pdf_lock, PDF_LOCK_TIMEOUT_MS) == 0) {
      strcpy(pdf_error_msg, "[Error] Out of memory for PDF buffer");
      spinlock_irq_release(&pdf_lock);
    }
    goto show_error;
  }

  int fd = vfs_open(filename, 0);
  if (fd < 0 && filename[0] != '/') {
    fd = vfs_open(with_slash, 0);
  }
  if (fd >= 0) {
    read_len = vfs_read(fd, pdf_file_buf, pdf_file_buf_cap - 1);
    vfs_close(fd);
  }

  if (read_len <= 0) {
    read_len = fs_read(filename, pdf_file_buf);
  }
  if (read_len <= 0 && filename[0] != '/') {
    read_len = fs_read(with_slash, pdf_file_buf);
  }

  if (read_len <= 0) {
    char upper[128];
    for (int k = 0; filename[k] && k < 127; k++) {
      char c = filename[k];
      upper[k] = (c >= 'a' && c <= 'z') ? c - 32 : c;
      upper[k + 1] = 0;
    }
    read_len = fs_read(upper, pdf_file_buf);
    if (read_len <= 0 && upper[0] != '/') {
      char upper_slash[140];
      upper_slash[0] = '/';
      strcpy(upper_slash + 1, upper);
      read_len = fs_read(upper_slash, pdf_file_buf);
    }
  }

  if (read_len <= 0) {
    print_serial("PDF: [Error] Failed to read file: ");
    print_serial(filename);
    print_serial("\n");
    if (spinlock_irq_acquire_timeout(&pdf_lock, PDF_LOCK_TIMEOUT_MS) == 0) {
      strcpy(pdf_error_msg, "[Error] Could not read file: ");
      strcat(pdf_error_msg, filename);
      pdf_file_len = 0;
      spinlock_irq_release(&pdf_lock);
    }
    goto show_error;
  }

  pdf_file_len = read_len;

  if (!pdf_ctx) {
    if (!pdf_init_mupdf()) {
      goto show_error;
    }
  }

  if (!pdf_load_document(pdf_file_buf, pdf_file_len)) {
    goto show_error;
  }

  if (spinlock_irq_acquire_timeout(&pdf_lock, PDF_LOCK_TIMEOUT_MS) != 0)
    goto show_error;
  pdf_current_page = 0;
  pdf_scroll_y = 0;
  thumb_scroll_y = 0;
  pdf_error_msg[0] = 0;
  strcpy(pdf_title, "PDF Reader - ");
  const char *bname = pdf_filename;
  for (int b = 0; pdf_filename[b]; b++) {
    if (pdf_filename[b] == '/') bname = &pdf_filename[b + 1];
  }
  strcat(pdf_title, bname);
  spinlock_irq_release(&pdf_lock);

  pdf_render_page(0);
  goto update_window;

show_error:
  if (spinlock_irq_acquire_timeout(&pdf_lock, PDF_LOCK_TIMEOUT_MS) == 0) {
    pdf_page_count = 0;
    spinlock_irq_release(&pdf_lock);
  }

update_window:
  if (spinlock_irq_acquire_timeout(&pdf_lock, PDF_LOCK_TIMEOUT_MS) != 0)
    return;
  if (pdf_win) {
    int j = 0;
    while (pdf_title[j] && j < 31) {
      pdf_win->title[j] = pdf_title[j];
      j++;
    }
    pdf_win->title[j] = 0;
    pdf_win->needs_redraw = 1;
    WIN_DIRTY(pdf_win);
  }
  spinlock_irq_release(&pdf_lock);
}

/* ======================== VECTOR ICONS ======================== */

static void draw_sidebar_toggle_icon(window_t *win, int x, int y, uint32_t color) {
  winmgr_draw_line(win, x, y, x + 16, y, color);
  winmgr_draw_line(win, x, y + 1, x + 16, y + 1, color);
  winmgr_draw_line(win, x, y + 5, x + 16, y + 5, color);
  winmgr_draw_line(win, x, y + 6, x + 16, y + 6, color);
  winmgr_draw_line(win, x, y + 10, x + 16, y + 10, color);
  winmgr_draw_line(win, x, y + 11, x + 16, y + 11, color);
}

static void draw_zoom_out_icon(window_t *win, int cx, int cy, uint32_t color) {
  /* Magnifying glass lens */
  winmgr_draw_circle_aa(win, cx, cy, 5, color);
  /* Lens handle (diagonal down-right) */
  winmgr_draw_line(win, cx + 4, cy + 4, cx + 7, cy + 7, color);
  winmgr_draw_line(win, cx + 4, cy + 3, cx + 7, cy + 6, color);
  /* Minus (-) bar inside lens */
  winmgr_draw_line(win, cx - 2, cy, cx + 2, cy, color);
  winmgr_draw_line(win, cx - 2, cy + 1, cx + 2, cy + 1, color);
}

static void draw_zoom_in_icon(window_t *win, int cx, int cy, uint32_t color) {
  /* Magnifying glass lens */
  winmgr_draw_circle_aa(win, cx, cy, 5, color);
  /* Lens handle (diagonal down-right) */
  winmgr_draw_line(win, cx + 4, cy + 4, cx + 7, cy + 7, color);
  winmgr_draw_line(win, cx + 4, cy + 3, cx + 7, cy + 6, color);
  /* Plus (+) sign inside lens: horizontal and vertical bars */
  winmgr_draw_line(win, cx - 2, cy, cx + 2, cy, color);
  winmgr_draw_line(win, cx, cy - 2, cx, cy + 2, color);
}

static void draw_fit_width_icon(window_t *win, int cx, int cy, uint32_t color) {
  /* Page frame left and right borders */
  winmgr_draw_line(win, cx - 7, cy - 6, cx - 7, cy + 6, color);
  winmgr_draw_line(win, cx + 7, cy - 6, cx + 7, cy + 6, color);
  /* Horizontal connecting line */
  winmgr_draw_line(win, cx - 5, cy, cx + 5, cy, color);
  /* Left arrow head (<) */
  winmgr_draw_line(win, cx - 3, cy - 2, cx - 5, cy, color);
  winmgr_draw_line(win, cx - 3, cy + 2, cx - 5, cy, color);
  /* Right arrow head (>) */
  winmgr_draw_line(win, cx + 3, cy - 2, cx + 5, cy, color);
  winmgr_draw_line(win, cx + 3, cy + 2, cx + 5, cy, color);
}

static void draw_folder_icon(window_t *win, int x, int y, uint32_t color) {
  winmgr_draw_line(win, x, y, x + 4, y, color);
  winmgr_draw_line(win, x + 4, y, x + 6, y + 2, color);
  winmgr_draw_line(win, x + 6, y + 2, x + 12, y + 2, color);
  winmgr_draw_line(win, x, y, x, y + 10, color);
  winmgr_draw_line(win, x, y + 10, x + 14, y + 10, color);
  winmgr_draw_line(win, x + 14, y + 10, x + 14, y + 2, color);
}

/* ======================== DRAW ======================== */

static void pdfreader_draw(void *w) {
  window_t *win = (window_t *)w;
  if (!win)
    return;

  spinlock_irq_acquire(&pdf_lock);

  int width = win->width;
  int height = win->height;

  /* ---- 1. Chrome Dark Top Toolbar (Height 44px at y=32..76) ---- */
  winmgr_fill_rect(win, 0, PDF_TOOLBAR_Y, width, PDF_TOOLBAR_H, PDF_COL_TOOLBAR_BG);
  winmgr_draw_line(win, 0, PDF_CONTENT_Y - 1, width, PDF_CONTENT_Y - 1, PDF_COL_SIDEBAR_BG);

  /* Sidebar Toggle Hamburger (x=12, y=40, w=28, h=28) */
  if (hovered_control == 1) {
    winmgr_fill_rect(win, 10, PDF_TOOLBAR_Y + 7, 28, 28, PDF_COL_HOVER_BG);
  }
  draw_sidebar_toggle_icon(win, 16, PDF_TOOLBAR_Y + 15, PDF_COL_TEXT_ICON);

  /* Document Title on Left */
  const char *bname = pdf_filename[0] ? pdf_filename : "No Document";
  for (int b = 0; pdf_filename[b]; b++) {
    if (pdf_filename[b] == '/') bname = &pdf_filename[b + 1];
  }

  char title_disp[64];
  int tlen = 0;
  while (bname[tlen] && tlen < 32) {
    title_disp[tlen] = bname[tlen];
    tlen++;
  }
  title_disp[tlen] = 0;
  winmgr_draw_text(win, 46, PDF_TOOLBAR_Y + 16, title_disp, PDF_COL_TEXT_PRI);

  /* Center Controls */
  int cx = width / 2;

  if (pdf_page_count > 0) {
    /* Prev Page Button (<) */
    if (hovered_control == 2) {
      winmgr_fill_rect(win, cx - 172, PDF_TOOLBAR_Y + 9, 24, 24, PDF_COL_HOVER_BG);
    }
    winmgr_draw_text(win, cx - 165, PDF_TOOLBAR_Y + 15, "<", PDF_COL_TEXT_ICON);

    /* Page Number Input-style Box [ 1 ] */
    int box_x = cx - 142;
    int box_w = 38;
    int box_h = 24;
    int box_y = PDF_TOOLBAR_Y + 9;
    winmgr_fill_rect(win, box_x, box_y, box_w, box_h, PDF_COL_INPUT_BG);
    winmgr_draw_rect(win, box_x, box_y, box_w, box_h, PDF_COL_DIVIDER);

    char cur_pg_str[12];
    k_itoa(pdf_current_page + 1, cur_pg_str);
    int cpg_len = strlen(cur_pg_str);
    int cpg_x = box_x + (box_w - cpg_len * 8) / 2;
    winmgr_draw_text(win, cpg_x, box_y + 6, cur_pg_str, PDF_COL_TEXT_PRI);

    /* Separator / */
    winmgr_draw_text(win, cx - 98, PDF_TOOLBAR_Y + 15, "/", PDF_COL_TEXT_SEC);

    /* Total Pages */
    char total_pg_str[12];
    k_itoa(pdf_page_count, total_pg_str);
    winmgr_draw_text(win, cx - 86, PDF_TOOLBAR_Y + 15, total_pg_str, PDF_COL_TEXT_PRI);

    /* Next Page Button (>) */
    if (hovered_control == 4) {
      winmgr_fill_rect(win, cx - 64, PDF_TOOLBAR_Y + 9, 24, 24, PDF_COL_HOVER_BG);
    }
    winmgr_draw_text(win, cx - 57, PDF_TOOLBAR_Y + 15, ">", PDF_COL_TEXT_ICON);

    /* Divider | */
    winmgr_draw_line(win, cx - 32, PDF_TOOLBAR_Y + 12, cx - 32, PDF_TOOLBAR_Y + 32, PDF_COL_DIVIDER);

    /* Zoom Out / Unzoom Button with Dedicated Icon */
    if (hovered_control == 5) {
      winmgr_fill_rect(win, cx - 25, PDF_TOOLBAR_Y + 7, 30, 28, PDF_COL_HOVER_BG);
    }
    draw_zoom_out_icon(win, cx - 10, PDF_TOOLBAR_Y + 21, PDF_COL_TEXT_ICON);

    /* Zoom Percentage */
    if (hovered_control == 6) {
      winmgr_fill_rect(win, cx + 9, PDF_TOOLBAR_Y + 9, 46, 24, PDF_COL_HOVER_BG);
    }
    char zoom_str[12];
    k_itoa(pdf_zoom, zoom_str);
    strcat(zoom_str, "%");
    int zm_len = strlen(zoom_str);
    winmgr_draw_text(win, cx + 13 + (40 - zm_len * 8) / 2, PDF_TOOLBAR_Y + 15, zoom_str, PDF_COL_TEXT_PRI);

    /* Zoom In Button with Dedicated Icon */
    if (hovered_control == 7) {
      winmgr_fill_rect(win, cx + 59, PDF_TOOLBAR_Y + 7, 30, 28, PDF_COL_HOVER_BG);
    }
    draw_zoom_in_icon(win, cx + 74, PDF_TOOLBAR_Y + 21, PDF_COL_TEXT_ICON);

    /* Fit to Width Button */
    if (hovered_control == 8) {
      winmgr_fill_rect(win, cx + 93, PDF_TOOLBAR_Y + 7, 30, 28, PDF_COL_HOVER_BG);
    }
    draw_fit_width_icon(win, cx + 108, PDF_TOOLBAR_Y + 21, PDF_COL_TEXT_ICON);

    /* Divider | */
    winmgr_draw_line(win, cx + 129, PDF_TOOLBAR_Y + 12, cx + 129, PDF_TOOLBAR_Y + 32, PDF_COL_DIVIDER);
  }

  /* Right Action: Open PDF Button */
  int open_btn_w = 86;
  int open_btn_h = 26;
  int open_btn_x = width - open_btn_w - 12;
  int open_btn_y = PDF_TOOLBAR_Y + 8;
  winmgr_fill_rect(win, open_btn_x, open_btn_y, open_btn_w, open_btn_h, PDF_COL_BTN_BLUE);
  winmgr_draw_rect(win, open_btn_x, open_btn_y, open_btn_w, open_btn_h, 0xFF4285F4);
  draw_folder_icon(win, open_btn_x + 8, open_btn_y + 8, 0xFFFFFFFF);
  winmgr_draw_text(win, open_btn_x + 28, open_btn_y + 7, "Open", 0xFFFFFFFF);

  /* ---- 2. Left Thumbnail Sidebar (x=0..160, y=76..height) ---- */
  int main_x = 0;
  int main_w = width;

  if (sidebar_visible) {
    main_x = PDF_SIDEBAR_W;
    main_w = width - main_x;

    winmgr_fill_rect(win, 0, PDF_CONTENT_Y, PDF_SIDEBAR_W, height - PDF_CONTENT_Y, PDF_COL_SIDEBAR_BG);
    winmgr_draw_line(win, PDF_SIDEBAR_W - 1, PDF_CONTENT_Y, PDF_SIDEBAR_W - 1, height, PDF_COL_BORDER);

    if (pdf_page_count > 0) {
      int card_w = PDF_THUMB_CARD_W;
      int card_h = PDF_THUMB_CARD_H;
      int card_x = (PDF_SIDEBAR_W - card_w) / 2;

      for (int p = 0; p < pdf_page_count; p++) {
        int card_y = PDF_CONTENT_Y + 14 + p * PDF_THUMB_STEP - thumb_scroll_y;
        if (card_y + PDF_THUMB_STEP < PDF_CONTENT_Y) continue;
        if (card_y >= height) break;

        /* Selection border on current page */
        if (p == pdf_current_page) {
          winmgr_draw_rect(win, card_x - 3, card_y - 3, card_w + 6, card_h + 6, PDF_COL_ACTIVE_BLUE);
          winmgr_draw_rect(win, card_x - 2, card_y - 2, card_w + 4, card_h + 4, PDF_COL_ACTIVE_BLUE);
        } else {
          winmgr_draw_rect(win, card_x - 1, card_y - 1, card_w + 2, card_h + 2, 0xFF141517);
        }

        /* Card white paper canvas */
        winmgr_fill_rect(win, card_x, card_y, card_w, card_h, PDF_COL_WHITE_PAGE);

        /* Thumbnail Image or Stylized Placeholder */
        int tw = 0, th = 0;
        uint32_t *thumb_pix = pdf_get_cached_thumbnail(p, &tw, &th);

        if (thumb_pix && tw > 0 && th > 0 && win->surface) {
          int tx = card_x + (card_w - tw) / 2;
          int ty = card_y + (card_h - th) / 2;
          int copy_w = tw < card_w ? tw : card_w;
          int copy_h = th < card_h ? th : card_h;

          for (int py = 0; py < copy_h; py++) {
            int sy = ty + py;
            if (sy < PDF_CONTENT_Y || sy >= height) continue;
            uint32_t *dst_row = (uint32_t *)win->surface + (size_t)sy * win->width + tx;
            uint32_t *src_row = thumb_pix + (size_t)py * tw;
            memcpy(dst_row, src_row, copy_w * sizeof(uint32_t));
          }
        } else {
          /* Clean mini document placeholder lines */
          winmgr_fill_rect(win, card_x + 12, card_y + 16, 48, 5, 0xFF70757A);
          winmgr_fill_rect(win, card_x + 12, card_y + 28, 86, 3, 0xFFDADCE0);
          winmgr_fill_rect(win, card_x + 12, card_y + 36, 78, 3, 0xFFDADCE0);
          winmgr_fill_rect(win, card_x + 12, card_y + 44, 82, 3, 0xFFDADCE0);
          winmgr_fill_rect(win, card_x + 12, card_y + 52, 64, 3, 0xFFDADCE0);
          winmgr_fill_rect(win, card_x + 12, card_y + 64, 86, 3, 0xFFDADCE0);
          winmgr_fill_rect(win, card_x + 12, card_y + 72, 74, 3, 0xFFDADCE0);
          winmgr_fill_rect(win, card_x + 12, card_y + 80, 80, 3, 0xFFDADCE0);
          winmgr_fill_rect(win, card_x + 12, card_y + 92, 86, 3, 0xFFDADCE0);
          winmgr_fill_rect(win, card_x + 12, card_y + 100, 50, 3, 0xFFDADCE0);
        }

        /* Page Number centered below the card */
        char pnum_str[12];
        k_itoa(p + 1, pnum_str);
        int pn_len = strlen(pnum_str);
        int pn_x = card_x + (card_w - pn_len * 8) / 2;
        uint32_t pn_col = (p == pdf_current_page) ? PDF_COL_ACTIVE_BLUE : PDF_COL_TEXT_SEC;
        winmgr_draw_text(win, pn_x, card_y + card_h + 6, pnum_str, pn_col);
      }
    }
  }

  /* ---- 3. Main Viewer Canvas ---- */
  winmgr_fill_rect(win, main_x, PDF_CONTENT_Y, main_w, height - PDF_CONTENT_Y, PDF_COL_CANVAS_BG);

  if (pdf_error_msg[0]) {
    winmgr_draw_text(win, main_x + 24, PDF_CONTENT_Y + 24, pdf_error_msg, 0xFFFF6B6B);
  } else if (pdf_page_pixels && pdf_page_w > 0 && pdf_page_h > 0) {
    int page_x = main_x + (main_w - pdf_page_w) / 2;
    if (page_x < main_x + 16)
      page_x = main_x + 16;
    int page_y = PDF_CONTENT_Y + 16 - pdf_scroll_y;

    /* Drop shadow behind page */
    winmgr_fill_rect(win, page_x - 3, page_y - 2, pdf_page_w + 6, pdf_page_h + 6, 0xFF141517);
    winmgr_fill_rect(win, page_x - 1, page_y - 1, pdf_page_w + 2, pdf_page_h + 2, 0xFF222426);

    /* White paper base */
    winmgr_fill_rect(win, page_x, page_y, pdf_page_w, pdf_page_h, PDF_COL_WHITE_PAGE);

    /* Blit rendered page pixels */
    int vis_top = PDF_CONTENT_Y;
    int vis_bot = height;

    int src_x = 0;
    int dst_x = page_x;
    int copy_w = pdf_page_w;

    if (dst_x < main_x) {
      src_x = main_x - dst_x;
      copy_w -= src_x;
      dst_x = main_x;
    }
    if (dst_x + copy_w > width) {
      copy_w = width - dst_x;
    }

    if (copy_w > 0 && win->surface) {
      for (int py = 0; py < pdf_page_h; py++) {
        int screen_y = page_y + py;
        if (screen_y < vis_top)
          continue;
        if (screen_y >= vis_bot)
          break;

        uint32_t *src_row = pdf_page_pixels + (size_t)py * pdf_page_w + src_x;
        uint32_t *dst_row = (uint32_t *)win->surface + (size_t)screen_y * win->width + dst_x;
        memcpy(dst_row, src_row, copy_w * sizeof(uint32_t));
      }
    }

    /* Vertical Scrollbar */
    int content_h = height - PDF_CONTENT_Y;
    if (pdf_page_h + 32 > content_h && content_h > 40) {
      int bar_w = 8;
      int bar_x = width - bar_w - 2;
      int bar_y = PDF_CONTENT_Y + 2;
      int bar_h = content_h - 4;

      winmgr_fill_rect(win, bar_x, bar_y, bar_w, bar_h, 0xFF2B2E31);

      int thumb_h = (content_h * bar_h) / (pdf_page_h + 32);
      if (thumb_h < 24) thumb_h = 24;
      if (thumb_h > bar_h) thumb_h = bar_h;

      int max_scroll = pdf_page_h + 32 - content_h;
      int thumb_y = bar_y + (max_scroll > 0 ? (pdf_scroll_y * (bar_h - thumb_h)) / max_scroll : 0);
      winmgr_fill_rect(win, bar_x, thumb_y, bar_w, thumb_h, 0xFF5F6368);
    }
  } else {
    /* Welcome / No PDF loaded state */
    int card_w = 340;
    int card_h = 160;
    int card_x = main_x + (main_w - card_w) / 2;
    int card_y = PDF_CONTENT_Y + (height - PDF_CONTENT_Y - card_h) / 2;

    winmgr_fill_rect(win, card_x, card_y, card_w, card_h, 0xFF282A2D);
    winmgr_draw_rect(win, card_x, card_y, card_w, card_h, PDF_COL_BORDER);

    draw_folder_icon(win, card_x + 24, card_y + 24, PDF_COL_ACTIVE_BLUE);
    winmgr_draw_text(win, card_x + 48, card_y + 22, "PureOS PDF Reader", PDF_COL_TEXT_PRI);
    winmgr_draw_text(win, card_x + 24, card_y + 56, "Click 'Open' to select and read a PDF document.", PDF_COL_TEXT_SEC);

    int btn_x = card_x + 24;
    int btn_y = card_y + 96;
    winmgr_fill_rect(win, btn_x, btn_y, 110, 30, PDF_COL_BTN_BLUE);
    winmgr_draw_text(win, btn_x + 20, btn_y + 8, "Open File", 0xFFFFFFFF);
  }

  /* ---- 4. File Picker Dialog (Modal Overlay) ---- */
  if (pdf_dialog_mode == 1) {
    winmgr_fill_rect(win, 0, 0, width, height, 0x90000000);

    int dw = 380;
    int dh = 60 + (pdf_picker_count > 0 ? pdf_picker_count * 34 : 34) + 48;
    int dx = (width - dw) / 2;
    int dy = (height - dh) / 2;

    winmgr_fill_rect(win, dx, dy, dw, dh, 0xFF282A2D);
    winmgr_draw_rect(win, dx, dy, dw, dh, PDF_COL_ACTIVE_BLUE);
    winmgr_draw_text(win, dx + 16, dy + 16, "Select PDF Document", PDF_COL_TEXT_PRI);

    if (pdf_picker_count == 0) {
      winmgr_draw_text(win, dx + 24, dy + 48, "No PDF files found on /", PDF_COL_TEXT_SEC);
    } else {
      for (int i = 0; i < pdf_picker_count; i++) {
        int item_y = dy + 44 + i * 34;
        winmgr_fill_rect(win, dx + 14, item_y, dw - 28, 28, PDF_COL_INPUT_BG);
        winmgr_draw_rect(win, dx + 14, item_y, dw - 28, 28, PDF_COL_DIVIDER);
        draw_folder_icon(win, dx + 22, item_y + 8, PDF_COL_ACTIVE_BLUE);
        winmgr_draw_text(win, dx + 42, item_y + 7, pdf_picker_files[i], PDF_COL_TEXT_PRI);
      }
    }

    int cbtn_w = 76;
    int cbtn_h = 26;
    int cbtn_x = dx + dw - cbtn_w - 16;
    int cbtn_y = dy + dh - cbtn_h - 14;
    winmgr_fill_rect(win, cbtn_x, cbtn_y, cbtn_w, cbtn_h, PDF_COL_BORDER);
    winmgr_draw_text(win, cbtn_x + 16, cbtn_y + 6, "Cancel", PDF_COL_TEXT_PRI);
  }

  spinlock_irq_release(&pdf_lock);
}

/* ======================== INPUT & NAVIGATION ======================== */

static void pdfreader_on_scroll(int direction) {
  if (spinlock_irq_acquire_timeout(&pdf_lock, PDF_LOCK_TIMEOUT_MS) != 0)
    return;

  if (sidebar_visible && last_mouse_x < PDF_SIDEBAR_W) {
    thumb_scroll_y -= direction * 45;
    int content_h = pdf_win ? (pdf_win->height - PDF_CONTENT_Y) : 500;
    int max_thumb_scroll = pdf_page_count * PDF_THUMB_STEP - content_h + 20;
    if (max_thumb_scroll < 0) max_thumb_scroll = 0;
    if (thumb_scroll_y < 0) thumb_scroll_y = 0;
    if (thumb_scroll_y > max_thumb_scroll) thumb_scroll_y = max_thumb_scroll;
  } else {
    pdf_scroll_y -= direction * 35;
    if (pdf_scroll_y < 0)
      pdf_scroll_y = 0;

    int content_h = pdf_win ? (pdf_win->height - PDF_CONTENT_Y) : 400;
    int max_scroll = pdf_page_h - content_h + 32;
    if (max_scroll < 0)
      max_scroll = 0;
    if (pdf_scroll_y > max_scroll)
      pdf_scroll_y = max_scroll;
  }

  if (pdf_win)
    WIN_DIRTY(pdf_win);

  spinlock_irq_release(&pdf_lock);
}

static void pdfreader_go_to_page(int page) {
  if (page < 0)
    page = 0;
  if (page >= pdf_page_count)
    page = pdf_page_count - 1;
  if (page == pdf_current_page && pdf_rendered_page == page)
    return;

  pdf_current_page = page;
  pdf_scroll_y = 0;
  pdf_error_msg[0] = 0;

  /* Ensure thumbnail is in view */
  int card_y = PDF_CONTENT_Y + 14 + page * PDF_THUMB_STEP - thumb_scroll_y;
  int vis_h = pdf_win ? (pdf_win->height - PDF_CONTENT_Y) : 600;
  if (card_y < PDF_CONTENT_Y + 10) {
    thumb_scroll_y = page * PDF_THUMB_STEP;
    if (thumb_scroll_y < 0) thumb_scroll_y = 0;
  } else if (card_y + PDF_THUMB_STEP > PDF_CONTENT_Y + vis_h - 10) {
    thumb_scroll_y = page * PDF_THUMB_STEP - vis_h + PDF_THUMB_STEP + 20;
    if (thumb_scroll_y < 0) thumb_scroll_y = 0;
  }

  if (!pdf_render_page(page)) {
    /* Error set in pdf_error_msg */
  }

  if (pdf_win)
    WIN_DIRTY(pdf_win);
}

static void pdfreader_zoom(int delta) {
  int new_zoom = pdf_zoom + delta;
  if (new_zoom < PDF_ZOOM_MIN)
    new_zoom = PDF_ZOOM_MIN;
  if (new_zoom > PDF_ZOOM_MAX)
    new_zoom = PDF_ZOOM_MAX;
  if (new_zoom == pdf_zoom)
    return;

  pdf_zoom = new_zoom;
  pdf_rendered_page = -1;
  pdf_scroll_y = 0;
  pdf_error_msg[0] = 0;

  if (pdf_doc) {
    pdf_render_page(pdf_current_page);
  }

  if (pdf_win)
    WIN_DIRTY(pdf_win);
}

static void pdfreader_fit_width(void) {
  if (!pdf_win || pdf_page_w <= 0) return;
  int avail_w = pdf_win->width - (sidebar_visible ? PDF_SIDEBAR_W : 0) - 50;
  if (avail_w > 120) {
    int cur_z = pdf_zoom > 0 ? pdf_zoom : 100;
    int orig_w = (pdf_page_w * 100) / cur_z;
    if (orig_w > 0) {
      int target_z = (avail_w * 100) / orig_w;
      if (target_z < PDF_ZOOM_MIN) target_z = PDF_ZOOM_MIN;
      if (target_z > PDF_ZOOM_MAX) target_z = PDF_ZOOM_MAX;
      pdf_zoom = target_z;
      pdf_rendered_page = -1;
      pdf_scroll_y = 0;
      pdf_render_page(pdf_current_page);
      WIN_DIRTY(pdf_win);
    }
  }
}

static void pdfreader_handle_dialog_input(char c) {
  if (c == 27) {
    pdf_dialog_mode = 0;
  }
  if (pdf_win)
    WIN_DIRTY(pdf_win);
}

static void pdfreader_open_dialog(void) {
  pdf_dialog_mode = 1;
  pdf_picker_count = 0;
  FileInfo files[64];
  int n = fs_list_files("/", files, 64);
  for (int i = 0; i < n; i++) {
    if (!files[i].is_dir) {
      int len = strlen(files[i].name);
      if (len > 4) {
        char *ext = files[i].name + len - 4;
        char ext_up[5];
        for (int k = 0; k < 4; k++) {
          char c = ext[k];
          ext_up[k] = (c >= 'a' && c <= 'z') ? c - 32 : c;
        }
        ext_up[4] = 0;
        if (strcmp(ext_up, ".PDF") == 0 && pdf_picker_count < MAX_PDF_FILES) {
          strcpy(pdf_picker_files[pdf_picker_count++], files[i].name);
        }
      }
    }
  }
}

static void pdfreader_on_mouse(void *w, int rx, int ry, int buttons) {
  window_t *win = (window_t *)w;
  if (!win) return;

  last_mouse_x = rx;
  last_mouse_y = ry;

  int cx = win->width / 2;

  /* Hover detection */
  int prev_hover = hovered_control;
  hovered_control = 0;

  if (ry >= PDF_TOOLBAR_Y && ry < PDF_CONTENT_Y) {
    if (rx >= 10 && rx < 40) hovered_control = 1;
    else if (rx >= cx - 175 && rx < cx - 145) hovered_control = 2;
    else if (rx >= cx - 145 && rx < cx - 100) hovered_control = 3;
    else if (rx >= cx - 65 && rx < cx - 35) hovered_control = 4;
    else if (rx >= cx - 25 && rx < cx + 5) hovered_control = 5;  /* Zoom out */
    else if (rx >= cx + 8 && rx < cx + 56) hovered_control = 6;   /* 100% reset */
    else if (rx >= cx + 58 && rx < cx + 90) hovered_control = 7;  /* Zoom in */
    else if (rx >= cx + 92 && rx < cx + 125) hovered_control = 8; /* Fit width */
  }

  if (hovered_control != prev_hover) {
    WIN_DIRTY(win);
  }

  if (!(buttons & 1)) {
    was_btn = 0;
    return;
  }
  int click = !was_btn;
  was_btn = 1;

  if (!click)
    return;

  /* Dialog mode clicks */
  if (pdf_dialog_mode == 1) {
    int dw = 380;
    int dh = 60 + (pdf_picker_count > 0 ? pdf_picker_count * 34 : 34) + 48;
    int dx = (win->width - dw) / 2;
    int dy = (win->height - dh) / 2;

    int cbtn_w = 76;
    int cbtn_h = 26;
    int cbtn_x = dx + dw - cbtn_w - 16;
    int cbtn_y = dy + dh - cbtn_h - 14;

    /* Cancel button */
    if (rx >= cbtn_x && rx < cbtn_x + cbtn_w && ry >= cbtn_y && ry < cbtn_y + cbtn_h) {
      pdf_dialog_mode = 0;
      WIN_DIRTY(win);
      return;
    }

    /* File items */
    for (int i = 0; i < pdf_picker_count; i++) {
      int item_y = dy + 44 + i * 34;
      if (rx >= dx + 14 && rx < dx + dw - 14 && ry >= item_y && ry < item_y + 28) {
        strcpy(pdf_filename, pdf_picker_files[i]);
        pdf_dialog_mode = 0;

        char *fname = (char *)kmalloc(128);
        if (fname) {
          strcpy(fname, "/");
          strcat(fname, pdf_filename);
          msg_t m = {0};
          m.type = MSG_USER + 1;
          m.ptr = fname;
          msg_send_to_name("PDFReader", &m);
        }

        WIN_DIRTY(win);
        return;
      }
    }
    return;
  }

  /* Toolbar clicks */
  if (ry >= PDF_TOOLBAR_Y && ry < PDF_CONTENT_Y) {
    /* Sidebar toggle button (Hamburger) */
    if (rx >= 10 && rx < 42) {
      sidebar_visible = !sidebar_visible;
      WIN_DIRTY(win);
      return;
    }

    /* Open PDF button */
    int open_btn_w = 86;
    int open_btn_x = win->width - open_btn_w - 12;
    if (rx >= open_btn_x && rx < open_btn_x + open_btn_w) {
      pdfreader_open_dialog();
      WIN_DIRTY(win);
      return;
    }

    if (pdf_page_count > 0) {
      /* Prev page button (<) */
      if (rx >= cx - 175 && rx < cx - 145) {
        pdfreader_go_to_page(pdf_current_page - 1);
        return;
      }

      /* Next page button (>) */
      if (rx >= cx - 65 && rx < cx - 35) {
        pdfreader_go_to_page(pdf_current_page + 1);
        return;
      }

      /* Zoom Out / Unzoom (-) */
      if (rx >= cx - 26 && rx < cx + 6) {
        pdfreader_zoom(-PDF_ZOOM_STEP);
        return;
      }

      /* Zoom percentage reset (100%) */
      if (rx >= cx + 8 && rx < cx + 56) {
        pdf_zoom = 100;
        pdf_rendered_page = -1;
        pdf_scroll_y = 0;
        pdf_render_page(pdf_current_page);
        WIN_DIRTY(win);
        return;
      }

      /* Zoom In (+) */
      if (rx >= cx + 58 && rx < cx + 92) {
        pdfreader_zoom(PDF_ZOOM_STEP);
        return;
      }

      /* Fit to width */
      if (rx >= cx + 92 && rx < cx + 126) {
        pdfreader_fit_width();
        return;
      }
    }
    return;
  }

  /* Sidebar thumbnail clicks */
  if (sidebar_visible && rx >= 0 && rx < PDF_SIDEBAR_W && ry >= PDF_CONTENT_Y) {
    int click_y = ry - (PDF_CONTENT_Y + 14) + thumb_scroll_y;
    if (click_y >= 0) {
      int clicked_page = click_y / PDF_THUMB_STEP;
      if (clicked_page >= 0 && clicked_page < pdf_page_count) {
        pdfreader_go_to_page(clicked_page);
        return;
      }
    }
    return;
  }

  /* Welcome card click */
  if (pdf_page_count == 0 && ry >= PDF_CONTENT_Y) {
    pdfreader_open_dialog();
    WIN_DIRTY(win);
    return;
  }
}

static void pdfreader_on_key(void *w, int key, char ascii) {
  (void)w;
  (void)key;

  if (pdf_dialog_mode > 0) {
    if (ascii)
      pdfreader_handle_dialog_input(ascii);
    return;
  }

  if (ascii == 0) {
    if (key == 0x48) { /* Up */
      pdfreader_on_scroll(1);
    } else if (key == 0x50) { /* Down */
      pdfreader_on_scroll(-1);
    } else if (key == 0x4B) { /* Left = prev page */
      pdfreader_go_to_page(pdf_current_page - 1);
    } else if (key == 0x4D) { /* Right = next page */
      pdfreader_go_to_page(pdf_current_page + 1);
    }
  } else if (ascii == ' ') {
    pdfreader_on_scroll(-10);
  } else if (ascii == '+' || ascii == '=') {
    pdfreader_zoom(PDF_ZOOM_STEP);
  } else if (ascii == '-') {
    pdfreader_zoom(-PDF_ZOOM_STEP);
  } else if (ascii == '0') {
    pdf_zoom = 100;
    pdf_rendered_page = -1;
    pdf_scroll_y = 0;
    pdf_render_page(pdf_current_page);
    if (pdf_win) WIN_DIRTY(pdf_win);
  } else if (ascii == 'f' || ascii == 'F') {
    pdfreader_fit_width();
  } else if (ascii == 't' || ascii == 'T') {
    sidebar_visible = !sidebar_visible;
    if (pdf_win) WIN_DIRTY(pdf_win);
  }
}

/* ======================== THREAD ======================== */

static void pdfreader_thread_entry(void) {
  print_serial("PDFReader thread started.\n");

  msg_t msg;
  while (pdf_running) {
    if (msg_receive(&msg)) {
      if (msg.type == MSG_KEYBOARD) {
        pdfreader_on_key(pdf_win, msg.d1, (char)msg.d2);
      } else if (msg.type == MSG_MOUSE_CLICK) {
        pdfreader_on_mouse(pdf_win, msg.d1, msg.d2, msg.d3);
      } else if (msg.type == MSG_MOUSE_SCROLL) {
        pdfreader_on_scroll(msg.d4);
      } else if (msg.type == MSG_QUIT) {
        pdf_running = 0;
        break;
      } else if (msg.type == MSG_USER + 1) {
        char *fname = (char *)msg.ptr;
        if (fname) {
          pdfreader_open_file(fname);
          kfree(fname);
        }
      }
    } else {
      /* Background idle processing: pre-render thumbnails near current page */
      int rendered_any = 0;
      if (pdf_doc && pdf_page_count > 0) {
        for (int p = 0; p < pdf_page_count && p < MAX_THUMB_CACHE; p++) {
          int tw = 0, th = 0;
          if (!pdf_get_cached_thumbnail(p, &tw, &th)) {
            pdf_generate_thumbnail(p);
            rendered_any = 1;
            if (pdf_win) WIN_DIRTY(pdf_win);
            break;
          }
        }
      }

      if (!rendered_any) {
        task_t *self = get_current_task();
        if (self)
          self->state = TASK_STOPPED;
        __asm__ volatile("int $49");
      }
    }
  }

  pdf_cleanup_mupdf();
  if (pdf_file_buf) {
    kfree(pdf_file_buf);
    pdf_file_buf = 0;
  }

  print_serial("PDFReader thread exiting.\n");
  pdf_running = 0;
  exit(0);
}

/* ======================== INIT ======================== */

static void pdfreader_on_close(void *w) {
  (void)w;
  pdf_running = 0;
  pdf_win = 0;
  pdf_cleanup_mupdf();
  if (pdf_file_buf) {
    kfree(pdf_file_buf);
    pdf_file_buf = 0;
    pdf_file_buf_cap = 0;
  }
}

static void pdfreader_init_internal(const char *initial_file) {
  if (pdf_running && pdf_win && pdf_win->id != 0) {
    task_t *t = get_task_by_name("PDFReader");
    if (t && t->state != TASK_ZOMBIE) {
      pdf_win->is_minimized = 0;
      winmgr_bring_to_front(pdf_win);
      if (initial_file && initial_file[0]) {
        char *fname = (char *)kmalloc(128);
        if (fname) {
          strncpy(fname, initial_file, 127);
          fname[127] = 0;
          msg_t m = {0};
          m.type = MSG_USER + 1;
          m.ptr = fname;
          msg_send_to_name("PDFReader", &m);
        }
      }
      return;
    }
    pdf_running = 0;
  }

  /* Create modern desktop PDF viewer window */
  pdf_win = winmgr_create_window(-1, -1, 1000, 720, "PDF Reader");
  if (!pdf_win) {
    print_serial("PDFREADER: Failed to create window (OOM)\n");
    return;
  }

  spinlock_irq_init(&pdf_lock);

  pdf_win->app_type = 10; /* APP_PDFREADER */
  winmgr_set_window_size_limits(pdf_win, 640, 450, 0, 0);
  pdf_win->bg_color = PDF_COL_TOOLBAR_BG;
  pdf_win->draw = (void (*)(void *))pdfreader_draw;
  pdf_win->on_mouse = (void (*)(void *, int, int, int))pdfreader_on_mouse;
  pdf_win->on_key = (void (*)(void *, int, char))pdfreader_on_key;
  pdf_win->on_close = (void (*)(void *))pdfreader_on_close;
  pdf_win->owner_pid = 0;

  /* Reset state */
  pdf_file_len = 0;
  pdf_scroll_y = 0;
  thumb_scroll_y = 0;
  sidebar_visible = 1;
  pdf_dialog_mode = 0;
  pdf_page_count = 0;
  pdf_current_page = 0;
  pdf_zoom = 100;
  pdf_error_msg[0] = 0;
  pdf_rendered_page = -1;
  pdf_page_pixels = 0;
  pdf_filename[0] = 0;
  hovered_control = 0;

  char to_open[128] = {0};
  if (initial_file && initial_file[0]) {
    strncpy(to_open, initial_file, 127);
    to_open[127] = 0;
  } else {
    FileInfo files[64];
    int n = fs_list_files("/", files, 64);
    for (int i = 0; i < n; i++) {
      if (!files[i].is_dir) {
        int len = strlen(files[i].name);
        if (len >= 4) {
          char *ext = files[i].name + len - 4;
          char ext_up[5];
          for (int k = 0; k < 4; k++) {
            char c = ext[k];
            ext_up[k] = (c >= 'a' && c <= 'z') ? c - 32 : c;
          }
          ext_up[4] = 0;
          if (strcmp(ext_up, ".PDF") == 0) {
            strcpy(to_open, "/");
            strcat(to_open, files[i].name);
            break;
          }
        }
      }
    }
  }

  print_serial("PDF: Window created.\n");

  pdf_running = 1;

  task_t *t = create_task(pdfreader_thread_entry, "PDFReader");
  if (t) {
    task_set_priority(t->id, 3);
    pdf_win->owner_pid = t->id;

    if (to_open[0] != 0) {
      char *fname = (char *)kmalloc(128);
      if (fname) {
        strcpy(fname, to_open);
        msg_t m = {0};
        m.type = MSG_USER + 1;
        m.ptr = fname;
        msg_send_to_name("PDFReader", &m);
      }
    }
  } else {
    print_serial("PDFREADER: Failed to start thread\n");
    pdf_running = 0;
    winmgr_close_window(pdf_win);
    pdf_win = 0;
  }
}

void pdfreader_init(void) {
  pdfreader_init_internal(NULL);
}

void pdfreader_open(const char *filename) {
  if (!filename || filename[0] == 0)
    return;
  pdfreader_init_internal(filename);
}
