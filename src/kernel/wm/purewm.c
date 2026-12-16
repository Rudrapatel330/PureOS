#include "purewm.h"
#include "compositor.h"
#include "../mm/heap.h"
#include "../sched/spinlock.h"
#include "../string.h"
#include "window.h"
#include "../../fs/memfd.h"
#include "../../net/core/unix_sock.h"

extern void print_serial(const char *);
extern int is_kernel_virt_addr(uint64_t addr);
extern void *phys_to_virt(uint64_t phys);
extern void gfx_device_get_vblank_info(uint64_t *seq, uint64_t *last_ns,
                                       uint64_t *next_ns);
extern int ui_dirty;

typedef struct {
  int active;
  uint32_t pool_id;
  uint32_t size_bytes;
  memfd_state_t *memfd;
} purewm_pool_t;

typedef struct {
  int active;
  uint32_t surface_id;
  int client_idx;
  window_t *real_win;
  int32_t width;
  int32_t height;
  uint32_t top_bar_px;

  // Pending attached SHM slice
  int has_pending_buf;
  uint32_t pending_pool_id;
  uint32_t pending_offset;
  int32_t pending_w;
  int32_t pending_h;
  int32_t pending_stride;
  uint8_t pending_blend;
  uint8_t pending_filter;
  uint8_t pending_opacity;

  // Pending damage rects
  rect_t damage_rects[PUREWM_MAX_DAMAGE_RECTS];
  int damage_count;

  // Pending 60Hz VBlank callback
  int pending_frame_cb;
  uint64_t pending_frame_serial;
  uint64_t last_ack_serial;
} purewm_surface_t;

typedef struct {
  int active;
  uint32_t pid;
  uint32_t uid;
  uint32_t gid;
  unix_sock_t *sock;

  // Stream packet reassembly state
  uint8_t rx_buf[PUREWM_MAX_PACKET];
  uint32_t rx_len;
  file_handle_t *pending_fd;

  purewm_pool_t pools[PUREWM_MAX_POOLS_PER_CLIENT];
  purewm_surface_t surfaces[PUREWM_MAX_SURFACES_PER_CLIENT];
} purewm_client_t;

static unix_sock_t *g_purewm_listener = 0;
static purewm_client_t g_purewm_clients[PUREWM_MAX_CLIENTS];
static spinlock_t g_purewm_lock;
static int g_purewm_inited = 0;

static void purewm_send_event(purewm_client_t *cli, uint32_t obj_id,
                              uint16_t opcode, uint64_t serial,
                              const void *payload, uint16_t payload_len) {
  if (!cli || !cli->active || !cli->sock) return;
  uint16_t total = (uint16_t)(sizeof(purewm_msg_hdr_t) + payload_len);
  if (total > PUREWM_MAX_PACKET) return;

  uint8_t pkt[PUREWM_MAX_PACKET];
  purewm_msg_hdr_t *hdr = (purewm_msg_hdr_t *)pkt;
  hdr->obj_id = obj_id;
  hdr->opcode = opcode;
  hdr->size = total;
  hdr->serial = serial;
  if (payload && payload_len > 0) {
    memcpy(pkt + sizeof(purewm_msg_hdr_t), payload, payload_len);
  }
  unix_sock_write_kernel(cli->sock, pkt, total);
}

static void purewm_send_error(purewm_client_t *cli, uint32_t obj_id,
                              int32_t err_code, uint32_t bad_opcode) {
  purewm_evt_error_t ev;
  ev.err_code = err_code;
  ev.bad_opcode = bad_opcode;
  purewm_send_event(cli, obj_id, PUREWM_EVT_ERROR, 0, &ev, sizeof(ev));
}

static purewm_pool_t *purewm_find_pool(purewm_client_t *cli, uint32_t pool_id) {
  if (!cli || pool_id == 0) return 0;
  for (int i = 0; i < PUREWM_MAX_POOLS_PER_CLIENT; i++) {
    if (cli->pools[i].active && cli->pools[i].pool_id == pool_id) {
      return &cli->pools[i];
    }
  }
  return 0;
}

static purewm_surface_t *purewm_find_surface(purewm_client_t *cli,
                                             uint32_t surface_id) {
  if (!cli || surface_id == 0) return 0;
  for (int i = 0; i < PUREWM_MAX_SURFACES_PER_CLIENT; i++) {
    if (cli->surfaces[i].active && cli->surfaces[i].surface_id == surface_id) {
      return &cli->surfaces[i];
    }
  }
  return 0;
}

static purewm_surface_t *purewm_find_surface_by_win(window_t *win,
                                                    int *out_cli_idx) {
  if (!win) return 0;
  for (int c = 0; c < PUREWM_MAX_CLIENTS; c++) {
    if (!g_purewm_clients[c].active) continue;
    for (int s = 0; s < PUREWM_MAX_SURFACES_PER_CLIENT; s++) {
      if (g_purewm_clients[c].surfaces[s].active &&
          g_purewm_clients[c].surfaces[s].real_win == win) {
        if (out_cli_idx) *out_cli_idx = c;
        return &g_purewm_clients[c].surfaces[s];
      }
    }
  }
  return 0;
}

static void purewm_close_surface(purewm_surface_t *surf) {
  if (!surf || !surf->active) return;
  window_t *win = surf->real_win;
  surf->real_win = 0;
  surf->active = 0;
  surf->pending_frame_cb = 0;
  if (win && win->id != 0) {
    win->on_close = 0;
    win->on_key = 0;
    win->on_mouse = 0;
    winmgr_close_window(win);
  }
}

static void purewm_destroy_client(purewm_client_t *cli) {
  if (!cli || !cli->active) return;

  for (int i = 0; i < PUREWM_MAX_SURFACES_PER_CLIENT; i++) {
    if (cli->surfaces[i].active) {
      purewm_close_surface(&cli->surfaces[i]);
    }
  }
  for (int i = 0; i < PUREWM_MAX_POOLS_PER_CLIENT; i++) {
    if (cli->pools[i].active) {
      if (cli->pools[i].memfd) {
        memfd_state_put(cli->pools[i].memfd);
      }
      memset(&cli->pools[i], 0, sizeof(purewm_pool_t));
    }
  }
  if (cli->pending_fd) {
    vfs_handle_put(cli->pending_fd);
    cli->pending_fd = 0;
  }
  if (cli->sock) {
    unix_sock_close_kernel(cli->sock);
    cli->sock = 0;
  }
  memset(cli, 0, sizeof(purewm_client_t));
}

// Native window callbacks routed exclusively to the owning PureWM client
static void purewm_win_on_close(void *w_ptr) {
  window_t *win = (window_t *)w_ptr;
  spinlock_acquire(&g_purewm_lock);
  int cidx = -1;
  purewm_surface_t *surf = purewm_find_surface_by_win(win, &cidx);
  if (surf && cidx >= 0) {
    purewm_evt_close_t ev;
    ev.reason = 1;
    purewm_send_event(&g_purewm_clients[cidx], surf->surface_id, PUREWM_EVT_CLOSE,
                      0, &ev, sizeof(ev));
    surf->real_win = 0;
    surf->active = 0;
  }
  spinlock_release(&g_purewm_lock);
}

static void purewm_win_on_key(void *w_ptr, int key, char ascii) {
  window_t *win = (window_t *)w_ptr;
  spinlock_acquire(&g_purewm_lock);
  int cidx = -1;
  purewm_surface_t *surf = purewm_find_surface_by_win(win, &cidx);
  if (surf && cidx >= 0) {
    purewm_evt_key_t ev;
    ev.keycode = key;
    ev.ascii = (int32_t)(uint8_t)ascii;
    ev.mods = 0;
    purewm_send_event(&g_purewm_clients[cidx], surf->surface_id, PUREWM_EVT_KEY,
                      0, &ev, sizeof(ev));
  }
  spinlock_release(&g_purewm_lock);
}

static void purewm_win_on_mouse(void *w_ptr, int mx, int my, int buttons) {
  window_t *win = (window_t *)w_ptr;
  spinlock_acquire(&g_purewm_lock);
  int cidx = -1;
  purewm_surface_t *surf = purewm_find_surface_by_win(win, &cidx);
  if (surf && cidx >= 0) {
    int32_t ly = my - (int32_t)surf->top_bar_px;
    if (ly < 0) ly = 0;

    purewm_evt_pointer_t ev;
    ev.kind = buttons ? PUREWM_PTR_BUTTON : PUREWM_PTR_MOTION;
    ev.local_x = mx;
    ev.local_y = ly;
    ev.buttons = (uint32_t)buttons;
    purewm_send_event(&g_purewm_clients[cidx], surf->surface_id,
                      PUREWM_EVT_POINTER, 0, &ev, sizeof(ev));
  }
  spinlock_release(&g_purewm_lock);
}

// Copy damaged rectangle pixels directly from memfd physical frames into win->surface
static int purewm_blit_memfd_rect(memfd_state_t *st, uint32_t base_offset,
                                  int32_t src_w, int32_t src_h,
                                  int32_t src_stride, rect_t dmg,
                                  uint32_t *dst, int dst_w, int dst_h,
                                  int top_bar_px) {
  if (!st || !dst || dst_w <= 0 || dst_h <= 0) return -22;

  int32_t rx0 = dmg.x;
  int32_t ry0 = dmg.y;
  int32_t rx1 = dmg.x + dmg.w;
  int32_t ry1 = dmg.y + dmg.h;
  if (rx0 < 0) rx0 = 0;
  if (ry0 < 0) ry0 = 0;
  if (rx1 > src_w) rx1 = src_w;
  if (ry1 > src_h) ry1 = src_h;
  if (rx1 > dst_w) rx1 = dst_w;
  if (top_bar_px + ry1 > dst_h) ry1 = dst_h - top_bar_px;
  if (rx0 >= rx1 || ry0 >= ry1) return 0;

  uint32_t row_bytes = (uint32_t)(rx1 - rx0) * 4U;

  spinlock_acquire(&st->lock);
  for (int32_t sy = ry0; sy < ry1; sy++) {
    uint64_t src_byte_off =
        (uint64_t)base_offset + (uint64_t)sy * (uint64_t)src_stride +
        (uint64_t)rx0 * 4U;
    if (src_byte_off + row_bytes > (uint64_t)st->size) {
      spinlock_release(&st->lock);
      return -14; // Out-of-bounds SHM access
    }

    uint8_t *dst_row =
        (uint8_t *)&dst[(top_bar_px + sy) * dst_w + rx0];
    uint32_t copied = 0;
    while (copied < row_bytes) {
      uint64_t pos = src_byte_off + copied;
      uint32_t pg = (uint32_t)(pos >> 12);
      uint32_t pgoff = (uint32_t)(pos & 0xFFFU);
      if (pg >= st->frame_count || st->frames[pg] == 0) {
        spinlock_release(&st->lock);
        return -14;
      }
      uint32_t chunk = 4096U - pgoff;
      if (chunk > row_bytes - copied) {
        chunk = row_bytes - copied;
      }
      memcpy(dst_row + copied,
             (const uint8_t *)phys_to_virt(st->frames[pg]) + pgoff, chunk);
      copied += chunk;
    }
  }
  spinlock_release(&st->lock);
  return 0;
}

static void purewm_handle_create_surface(purewm_client_t *cli,
                                         const purewm_msg_hdr_t *hdr,
                                         const void *payload) {
  if (hdr->obj_id == 0 ||
      hdr->size < sizeof(purewm_msg_hdr_t) + sizeof(purewm_req_create_surface_t)) {
    purewm_send_error(cli, hdr->obj_id, -22, hdr->opcode);
    return;
  }
  if (purewm_find_surface(cli, hdr->obj_id)) {
    purewm_send_error(cli, hdr->obj_id, -17, hdr->opcode); // -EEXIST
    return;
  }

  const purewm_req_create_surface_t *req =
      (const purewm_req_create_surface_t *)payload;
  if (req->w <= 0 || req->h <= 0 || req->w > PUREWM_MAX_SURFACE_DIM ||
      req->h > PUREWM_MAX_SURFACE_DIM ||
      (uint64_t)req->w * (uint64_t)req->h >
          (uint64_t)PUREWM_MAX_SURFACE_DIM * PUREWM_MAX_SURFACE_DIM) {
    purewm_send_error(cli, hdr->obj_id, -22, hdr->opcode);
    return;
  }

  int sslot = -1;
  for (int i = 0; i < PUREWM_MAX_SURFACES_PER_CLIENT; i++) {
    if (!cli->surfaces[i].active) {
      sslot = i;
      break;
    }
  }
  if (sslot < 0) {
    purewm_send_error(cli, hdr->obj_id, -12, hdr->opcode);
    return;
  }

  char title[32];
  memcpy(title, req->title, 32);
  title[31] = '\0';
  if (title[0] == '\0') {
    strcpy(title, "PureWM Client");
  }

  uint32_t safe_flags =
      req->flags & (WINDOW_FLAG_NO_TITLEBAR | WINDOW_FLAG_NO_BORDER |
                    WINDOW_FLAG_TRANSPARENT | WINDOW_FLAG_OPAQUE);
  uint32_t top_bar = (safe_flags & WINDOW_FLAG_NO_TITLEBAR) ? 0 : 32;
  int win_h = req->h + (int)top_bar;
  if (win_h > PUREWM_MAX_SURFACE_DIM) win_h = PUREWM_MAX_SURFACE_DIM;

  window_t *win = winmgr_create_window(-1, -1, req->w, win_h, title);
  if (!win) {
    purewm_send_error(cli, hdr->obj_id, -12, hdr->opcode);
    return;
  }

  win->flags |= safe_flags;
  win->owner_pid = (int)cli->pid;
  win->app_type = 99;
  win->is_floating = 1;
  win->on_close = purewm_win_on_close;
  win->on_key = purewm_win_on_key;
  win->on_mouse = purewm_win_on_mouse;

  purewm_surface_t *surf = &cli->surfaces[sslot];
  memset(surf, 0, sizeof(purewm_surface_t));
  surf->active = 1;
  surf->surface_id = hdr->obj_id;
  surf->client_idx = (int)(cli - g_purewm_clients);
  surf->real_win = win;
  surf->width = req->w;
  surf->height = req->h;
  surf->top_bar_px = top_bar;

  purewm_evt_configure_t cfg;
  cfg.w = req->w;
  cfg.h = req->h;
  cfg.state_flags = win->flags;
  cfg.top_bar_px = top_bar;
  purewm_send_event(cli, surf->surface_id, PUREWM_EVT_CONFIGURE,
                    hdr->serial ? hdr->serial : 1ULL, &cfg, sizeof(cfg));
}

static void purewm_handle_create_pool(purewm_client_t *cli,
                                      const purewm_msg_hdr_t *hdr,
                                      const void *payload) {
  if (hdr->obj_id == 0 ||
      hdr->size < sizeof(purewm_msg_hdr_t) + sizeof(purewm_req_create_pool_t)) {
    purewm_send_error(cli, hdr->obj_id, -22, hdr->opcode);
    return;
  }
  if (purewm_find_pool(cli, hdr->obj_id)) {
    purewm_send_error(cli, hdr->obj_id, -17, hdr->opcode); // -EEXIST
    return;
  }

  file_handle_t *fh = cli->pending_fd;
  cli->pending_fd = 0; // Take ownership of FD attached to this message
  if (!fh || !fh->dentry || !fh->dentry->inode ||
      fh->dentry->inode->f_ops != &memfd_file_ops ||
      !fh->dentry->inode->fs_data) {
    if (fh) vfs_handle_put(fh);
    purewm_send_error(cli, hdr->obj_id, -9, hdr->opcode); // -EBADF
    return;
  }

  memfd_state_t *st = (memfd_state_t *)fh->dentry->inode->fs_data;
  const purewm_req_create_pool_t *req =
      (const purewm_req_create_pool_t *)payload;

  spinlock_acquire(&st->lock);
  int sealed_shrink = (st->seals & F_SEAL_SHRINK) != 0;
  uint32_t backing_sz = st->size;
  if (!sealed_shrink || req->size_bytes < 4 || req->size_bytes > backing_sz ||
      req->size_bytes > MEMFD_MAX_SIZE) {
    spinlock_release(&st->lock);
    vfs_handle_put(fh);
    purewm_send_error(cli, hdr->obj_id, sealed_shrink ? -22 : -1, hdr->opcode);
    return;
  }
  memfd_state_get(st);
  spinlock_release(&st->lock);
  vfs_handle_put(fh);

  int pslot = -1;
  for (int i = 0; i < PUREWM_MAX_POOLS_PER_CLIENT; i++) {
    if (!cli->pools[i].active) {
      pslot = i;
      break;
    }
  }
  if (pslot < 0) {
    memfd_state_put(st);
    purewm_send_error(cli, hdr->obj_id, -12, hdr->opcode);
    return;
  }

  cli->pools[pslot].active = 1;
  cli->pools[pslot].pool_id = hdr->obj_id;
  cli->pools[pslot].size_bytes = req->size_bytes;
  cli->pools[pslot].memfd = st;
}

static void purewm_handle_destroy_pool(purewm_client_t *cli,
                                       const purewm_msg_hdr_t *hdr) {
  purewm_pool_t *pool = purewm_find_pool(cli, hdr->obj_id);
  if (!pool) {
    purewm_send_error(cli, hdr->obj_id, -9, hdr->opcode);
    return;
  }
  if (pool->memfd) {
    memfd_state_put(pool->memfd);
  }
  memset(pool, 0, sizeof(purewm_pool_t));
}

static void purewm_handle_attach_buffer(purewm_client_t *cli,
                                        const purewm_msg_hdr_t *hdr,
                                        const void *payload) {
  if (hdr->size <
      sizeof(purewm_msg_hdr_t) + sizeof(purewm_req_attach_buffer_t)) {
    purewm_send_error(cli, hdr->obj_id, -22, hdr->opcode);
    return;
  }
  purewm_surface_t *surf = purewm_find_surface(cli, hdr->obj_id);
  if (!surf) {
    purewm_send_error(cli, hdr->obj_id, -2, hdr->opcode); // -ENOENT
    return;
  }
  const purewm_req_attach_buffer_t *req =
      (const purewm_req_attach_buffer_t *)payload;
  purewm_pool_t *pool = purewm_find_pool(cli, req->pool_id);
  if (!pool || !pool->memfd) {
    purewm_send_error(cli, hdr->obj_id, -9, hdr->opcode);
    return;
  }

  if (req->w <= 0 || req->h <= 0 || req->w > PUREWM_MAX_SURFACE_DIM ||
      req->h > PUREWM_MAX_SURFACE_DIM || req->stride < req->w * 4) {
    purewm_send_error(cli, hdr->obj_id, -22, hdr->opcode);
    return;
  }

  uint64_t end_bytes = (uint64_t)req->offset +
                       (uint64_t)(req->h - 1) * (uint64_t)req->stride +
                       (uint64_t)req->w * 4ULL;
  if (end_bytes > (uint64_t)pool->size_bytes) {
    purewm_send_error(cli, hdr->obj_id, -22, hdr->opcode);
    return;
  }

  surf->has_pending_buf = 1;
  surf->pending_pool_id = req->pool_id;
  surf->pending_offset = req->offset;
  surf->pending_w = req->w;
  surf->pending_h = req->h;
  surf->pending_stride = req->stride;
  surf->pending_blend = req->blend_mode;
  surf->pending_filter = req->scaling_filter;
  surf->pending_opacity = (req->opacity == 0) ? 255 : req->opacity;
}

static void purewm_handle_damage(purewm_client_t *cli,
                                 const purewm_msg_hdr_t *hdr,
                                 const void *payload) {
  if (hdr->size < sizeof(purewm_msg_hdr_t) + sizeof(purewm_req_damage_t)) {
    purewm_send_error(cli, hdr->obj_id, -22, hdr->opcode);
    return;
  }
  purewm_surface_t *surf = purewm_find_surface(cli, hdr->obj_id);
  if (!surf) {
    purewm_send_error(cli, hdr->obj_id, -2, hdr->opcode);
    return;
  }
  const purewm_req_damage_t *req = (const purewm_req_damage_t *)payload;
  if (req->w <= 0 || req->h <= 0) return;

  if (surf->damage_count < PUREWM_MAX_DAMAGE_RECTS) {
    rect_t r = {req->x, req->y, req->w, req->h};
    surf->damage_rects[surf->damage_count++] = r;
  } else {
    // Coalesce into last slot bounding box when damage array is saturated
    rect_t *last = &surf->damage_rects[PUREWM_MAX_DAMAGE_RECTS - 1];
    int x0 = (req->x < last->x) ? req->x : last->x;
    int y0 = (req->y < last->y) ? req->y : last->y;
    int x1 = ((req->x + req->w) > (last->x + last->w)) ? (req->x + req->w)
                                                       : (last->x + last->w);
    int y1 = ((req->y + req->h) > (last->y + last->h)) ? (req->y + req->h)
                                                       : (last->y + last->h);
    last->x = x0;
    last->y = y0;
    last->w = x1 - x0;
    last->h = y1 - y0;
  }
}

static void purewm_handle_commit(purewm_client_t *cli,
                                 const purewm_msg_hdr_t *hdr) {
  purewm_surface_t *surf = purewm_find_surface(cli, hdr->obj_id);
  if (!surf || !surf->real_win) {
    purewm_send_error(cli, hdr->obj_id, -2, hdr->opcode);
    return;
  }

  if (surf->has_pending_buf) {
    purewm_pool_t *pool = purewm_find_pool(cli, surf->pending_pool_id);
    if (!pool || !pool->memfd) {
      purewm_send_error(cli, hdr->obj_id, -9, hdr->opcode);
      return;
    }

    window_t *win = surf->real_win;
    int dst_w = 0, dst_h = 0;
    uint32_t *dst = winmgr_begin_ipc_staging(win, &dst_w, &dst_h);
    if (!dst || dst_w <= 0 || dst_h <= 0) {
      purewm_send_error(cli, hdr->obj_id, -12, hdr->opcode);
      return;
    }

    if (surf->pending_blend <= WIN_BLEND_COVERAGE) {
      win->blend_mode = surf->pending_blend;
    }
    if (surf->pending_filter <= WIN_SCALE_FILTER_BILINEAR) {
      win->scaling_filter = surf->pending_filter;
    }
    win->opacity = surf->pending_opacity;

    if (surf->damage_count == 0) {
      surf->damage_rects[0] = (rect_t){0, 0, surf->pending_w, surf->pending_h};
      surf->damage_count = 1;
    }

    for (int d = 0; d < surf->damage_count; d++) {
      int rc = purewm_blit_memfd_rect(
          pool->memfd, surf->pending_offset, surf->pending_w, surf->pending_h,
          surf->pending_stride, surf->damage_rects[d], dst, dst_w, dst_h,
          (int)surf->top_bar_px);
      if (rc < 0) {
        winmgr_abort_staged_draw(win);
        surf->damage_count = 0;
        purewm_send_error(cli, hdr->obj_id, rc, hdr->opcode);
        return;
      }
    }

    winmgr_commit_ipc_frame(win);
    for (int d = 0; d < surf->damage_count; d++) {
      rect_t r = surf->damage_rects[d];
      compositor_invalidate_rect(win->x + r.x,
                                 win->y + (int)surf->top_bar_px + r.y,
                                 r.w, r.h);
    }
    ui_dirty = 1;

    // Staging copy completed safely: release SHM slice immediately for reuse
    purewm_evt_buffer_release_t rel;
    rel.pool_id = surf->pending_pool_id;
    rel.offset = surf->pending_offset;
    purewm_send_event(cli, surf->surface_id, PUREWM_EVT_BUFFER_RELEASE, 0,
                      &rel, sizeof(rel));

    surf->has_pending_buf = 0;
  }

  surf->damage_count = 0;
  if (hdr->serial != 0) {
    surf->pending_frame_cb = 1;
    surf->pending_frame_serial = hdr->serial;
  }
}

static void purewm_dispatch_packet(purewm_client_t *cli, const uint8_t *pkt,
                                   uint32_t pkt_len) {
  if (!cli || !pkt || pkt_len < sizeof(purewm_msg_hdr_t)) return;
  const purewm_msg_hdr_t *hdr = (const purewm_msg_hdr_t *)pkt;
  const void *payload = pkt + sizeof(purewm_msg_hdr_t);

  switch (hdr->opcode) {
  case PUREWM_REQ_CREATE_SURFACE:
    purewm_handle_create_surface(cli, hdr, payload);
    break;
  case PUREWM_REQ_CREATE_POOL:
    purewm_handle_create_pool(cli, hdr, payload);
    break;
  case PUREWM_REQ_DESTROY_POOL:
    purewm_handle_destroy_pool(cli, hdr);
    break;
  case PUREWM_REQ_ATTACH_BUFFER:
    purewm_handle_attach_buffer(cli, hdr, payload);
    break;
  case PUREWM_REQ_DAMAGE:
    purewm_handle_damage(cli, hdr, payload);
    break;
  case PUREWM_REQ_COMMIT:
    purewm_handle_commit(cli, hdr);
    break;
  case PUREWM_REQ_DESTROY_SURFACE: {
    purewm_surface_t *surf = purewm_find_surface(cli, hdr->obj_id);
    if (surf) {
      purewm_close_surface(surf);
    } else {
      purewm_send_error(cli, hdr->obj_id, -2, hdr->opcode);
    }
    break;
  }
  case PUREWM_REQ_ACK_CONFIGURE: {
    purewm_surface_t *surf = purewm_find_surface(cli, hdr->obj_id);
    if (surf) surf->last_ack_serial = hdr->serial;
    break;
  }
  default:
    purewm_send_error(cli, hdr->obj_id, -38, hdr->opcode); // -ENOSYS
    break;
  }

  // Drop unconsumed FD if client attached SCM_RIGHTS to an opcode that doesn't accept one
  if (cli->pending_fd) {
    vfs_handle_put(cli->pending_fd);
    cli->pending_fd = 0;
  }
}

static void purewm_pump_client(purewm_client_t *cli) {
  if (!cli || !cli->active || !cli->sock) return;

  for (int iter = 0; iter < 32; iter++) {
    uint32_t want = sizeof(purewm_msg_hdr_t);
    if (cli->rx_len >= sizeof(purewm_msg_hdr_t)) {
      const purewm_msg_hdr_t *hdr = (const purewm_msg_hdr_t *)cli->rx_buf;
      if (hdr->size < sizeof(purewm_msg_hdr_t) ||
          hdr->size > PUREWM_MAX_PACKET) {
        purewm_send_error(cli, hdr->obj_id, -22, hdr->opcode);
        purewm_destroy_client(cli);
        return;
      }
      want = hdr->size;
    }

    if (cli->rx_len < want) {
      file_handle_t *rx_files[2] = {0, 0};
      int rx_file_cnt = 0;
      uint32_t need = want - cli->rx_len;
      int n = unix_sock_read_kernel(cli->sock, cli->rx_buf + cli->rx_len, need,
                                    rx_files, &rx_file_cnt, 2);
      if (rx_file_cnt > 0) {
        if (cli->pending_fd) vfs_handle_put(cli->pending_fd);
        cli->pending_fd = rx_files[0];
        for (int f = 1; f < rx_file_cnt; f++) {
          vfs_handle_put(rx_files[f]);
        }
      }
      if (n == 0) {
        purewm_destroy_client(cli);
        return;
      }
      if (n < 0) {
        break; // -EAGAIN
      }
      cli->rx_len += (uint32_t)n;
    }

    if (cli->rx_len >= sizeof(purewm_msg_hdr_t)) {
      const purewm_msg_hdr_t *hdr = (const purewm_msg_hdr_t *)cli->rx_buf;
      if (hdr->size < sizeof(purewm_msg_hdr_t) ||
          hdr->size > PUREWM_MAX_PACKET) {
        purewm_send_error(cli, hdr->obj_id, -22, hdr->opcode);
        purewm_destroy_client(cli);
        return;
      }
      if (cli->rx_len == hdr->size) {
        uint8_t local_pkt[PUREWM_MAX_PACKET];
        uint32_t plen = hdr->size;
        memcpy(local_pkt, cli->rx_buf, plen);
        cli->rx_len = 0;
        purewm_dispatch_packet(cli, local_pkt, plen);
      }
    }
  }
}

void purewm_init(void) {
  if (g_purewm_inited) return;
  memset(g_purewm_clients, 0, sizeof(g_purewm_clients));
  spinlock_init(&g_purewm_lock);
  g_purewm_listener = unix_sock_listen_kernel(PUREWM_SOCKET_PATH);
  g_purewm_inited = 1;
  if (g_purewm_listener) {
    print_serial("PUREWM: Zero-copy compositor server listening on " PUREWM_SOCKET_PATH "\n");
  } else {
    print_serial("PUREWM: WARNING - failed to bind " PUREWM_SOCKET_PATH "\n");
  }
}

void purewm_poll(void) {
  if (!g_purewm_inited) return;
  spinlock_acquire(&g_purewm_lock);

  // Accept queued Ring-3 connections
  while (g_purewm_listener) {
    unix_sock_t *conn = unix_sock_accept_kernel(g_purewm_listener);
    if (!conn) break;

    int slot = -1;
    for (int i = 0; i < PUREWM_MAX_CLIENTS; i++) {
      if (!g_purewm_clients[i].active) {
        slot = i;
        break;
      }
    }
    if (slot < 0) {
      unix_sock_close_kernel(conn);
      continue;
    }

    purewm_client_t *cli = &g_purewm_clients[slot];
    memset(cli, 0, sizeof(purewm_client_t));
    cli->active = 1;
    cli->sock = conn;
    cli->pid = conn->peer_cred.pid;
    cli->uid = conn->peer_cred.uid;
    cli->gid = conn->peer_cred.gid;
  }

  for (int i = 0; i < PUREWM_MAX_CLIENTS; i++) {
    if (g_purewm_clients[i].active) {
      purewm_pump_client(&g_purewm_clients[i]);
    }
  }

  spinlock_release(&g_purewm_lock);
}

void purewm_on_vblank(void) {
  if (!g_purewm_inited) return;
  uint64_t seq = 0, last_ns = 0, next_ns = 0;
  gfx_device_get_vblank_info(&seq, &last_ns, &next_ns);

  spinlock_acquire(&g_purewm_lock);
  for (int c = 0; c < PUREWM_MAX_CLIENTS; c++) {
    purewm_client_t *cli = &g_purewm_clients[c];
    if (!cli->active) continue;
    for (int s = 0; s < PUREWM_MAX_SURFACES_PER_CLIENT; s++) {
      purewm_surface_t *surf = &cli->surfaces[s];
      if (surf->active && surf->pending_frame_cb) {
        purewm_evt_frame_done_t ev;
        ev.vblank_seq = seq;
        ev.vblank_ns = last_ns;
        uint64_t cb_serial = surf->pending_frame_serial;
        surf->pending_frame_cb = 0;
        surf->pending_frame_serial = 0;
        purewm_send_event(cli, surf->surface_id, PUREWM_EVT_FRAME_DONE,
                          cb_serial, &ev, sizeof(ev));
      }
    }
  }
  spinlock_release(&g_purewm_lock);
}

void purewm_cleanup_task(task_t *t) {
  if (!g_purewm_inited || !t) return;
  spinlock_acquire(&g_purewm_lock);
  for (int i = 0; i < PUREWM_MAX_CLIENTS; i++) {
    if (g_purewm_clients[i].active &&
        g_purewm_clients[i].pid == (uint32_t)t->id) {
      purewm_destroy_client(&g_purewm_clients[i]);
    }
  }
  spinlock_release(&g_purewm_lock);
}

int purewm_dispatch_input(void *focused_win, int type, int d1, int d2, int d3) {
  if (!g_purewm_inited || !focused_win) return 0;
  int found = 0;
  spinlock_acquire(&g_purewm_lock);
  int cidx = -1;
  purewm_surface_t *surf =
      purewm_find_surface_by_win((window_t *)focused_win, &cidx);
  if (surf && cidx >= 0) {
    purewm_client_t *cli = &g_purewm_clients[cidx];
    if (type == 0) {
      purewm_evt_key_t kev;
      kev.keycode = d1;
      kev.ascii = d2;
      kev.mods = (uint32_t)d3;
      purewm_send_event(cli, surf->surface_id, PUREWM_EVT_KEY, 0, &kev,
                        sizeof(kev));
    } else if (type == 1 || type == 2) {
      purewm_evt_pointer_t pev;
      pev.kind = (type == 2) ? PUREWM_PTR_BUTTON : PUREWM_PTR_MOTION;
      pev.local_x = d1;
      pev.local_y = d2;
      pev.buttons = (uint32_t)d3;
      purewm_send_event(cli, surf->surface_id, PUREWM_EVT_POINTER, 0, &pev,
                        sizeof(pev));
    } else if (type == 3) {
      purewm_evt_close_t cev;
      cev.reason = (uint32_t)d1;
      purewm_send_event(cli, surf->surface_id, PUREWM_EVT_CLOSE, 0, &cev,
                        sizeof(cev));
    }
    found = 1;
  }
  spinlock_release(&g_purewm_lock);
  return found;
}
