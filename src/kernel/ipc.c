#include "ipc.h"
#include "purewm.h"
#include "heap.h"
#include "string.h"
#include "syscall.h"
#include "window.h"
#include "compositor.h"

extern void print_serial(const char *);
extern pml4_table_t *kernel_pml4;

// ==== Shared Memory Implementation ====
#define SHM_MAX_ATTACHES 128
static shm_segment_t shm_segments[SHM_MAX_SEGMENTS];
static shm_attach_rec_t shm_attaches[SHM_MAX_ATTACHES];
static int shm_next_id = 1;

void shm_init(void) {
  memset(shm_segments, 0, sizeof(shm_segments));
  memset(shm_attaches, 0, sizeof(shm_attaches));
  for (int i = 0; i < SHM_MAX_SEGMENTS; i++) {
    shm_segments[i].is_free = 1;
  }
  print_serial("IPC: Shared memory initialized.\n");
}

static int shm_can_access(task_t *t, const shm_segment_t *seg) {
  if (!t || !seg || seg->is_free) return 0;
  if (t->uid == 0 || t->uid == seg->uid || t->id == seg->creator_pid) return 1;
  return 0;
}

int shm_create(size_t size) {
  if (size == 0 || size > SHM_MAX_SIZE)
    return -1;

  // Find free slot
  int slot = -1;
  for (int i = 0; i < SHM_MAX_SEGMENTS; i++) {
    if (shm_segments[i].is_free) {
      slot = i;
      break;
    }
  }
  if (slot < 0)
    return -1;

  // Allocate physical pages
  uint32_t num_pages = (size + 4095) / 4096;
  uint32_t phys;
  void *buf = kmalloc_ap(num_pages * 4096, &phys);
  if (!buf)
    return -1;
  memset(buf, 0, num_pages * 4096);

  task_t *cur = get_current_task();
  shm_segments[slot].id = shm_next_id++;
  shm_segments[slot].size = size;
  shm_segments[slot].phys_addr = phys;
  shm_segments[slot].refcount = 0;
  shm_segments[slot].creator_pid = cur ? cur->id : 0;
  shm_segments[slot].uid = cur ? cur->uid : 0;
  shm_segments[slot].is_free = 0;

  return shm_segments[slot].id;
}

uint64_t shm_attach(task_t *t, int shmid) {
  if (!t || !t->pagedir) return 0;
  int slot = -1;
  for (int i = 0; i < SHM_MAX_SEGMENTS; i++) {
    if (!shm_segments[i].is_free && shm_segments[i].id == shmid) {
      slot = i;
      break;
    }
  }
  if (slot < 0)
    return 0;

  shm_segment_t *seg = &shm_segments[slot];
  if (!shm_can_access(t, seg)) {
    return 0; // UID/creator ACL denied
  }

  int rec = -1;
  for (int i = 0; i < SHM_MAX_ATTACHES; i++) {
    if (!shm_attaches[i].active) {
      rec = i;
      break;
    }
  }
  if (rec < 0) return 0;

  uint32_t num_pages = (seg->size + 4095) / 4096;
  size_t mapped_len = (size_t)num_pages * 4096;
  uint64_t vaddr = vm_find_free_addr(t, 0x50000000ULL);
  if (vm_region_add_shared(t, vaddr, mapped_len, 0x3, -1, 0) != 0) {
    return 0;
  }

  for (uint32_t i = 0; i < num_pages; i++) {
    paging_map_user_page(t->pagedir, vaddr + i * 4096,
                         seg->phys_addr + i * 4096,
                         0x2 | PAGING_FLAG_SHARED); // Non-executable RW + shared
  }

  shm_attaches[rec].active = 1;
  shm_attaches[rec].pid = t->id;
  shm_attaches[rec].shmid = shmid;
  shm_attaches[rec].vaddr = vaddr;
  shm_attaches[rec].mapped_len = mapped_len;
  seg->refcount++;

  return vaddr;
}

int shm_detach(task_t *t, uint64_t vaddr) {
  if (!t || !t->pagedir || !vaddr) return -1;

  int rec = -1;
  for (int i = 0; i < SHM_MAX_ATTACHES; i++) {
    if (shm_attaches[i].active && shm_attaches[i].pid == t->id &&
        shm_attaches[i].vaddr == vaddr) {
      rec = i;
      break;
    }
  }
  if (rec < 0) return -1;

  int shmid = shm_attaches[rec].shmid;
  size_t mapped_len = shm_attaches[rec].mapped_len;
  if (vm_region_remove_range(t, vaddr, mapped_len) != 0) {
    return -1; // VMA_SEALED protection
  }
  vm_unmap_range(t->pagedir, vaddr, mapped_len);
  shm_attaches[rec].active = 0;

  for (int i = 0; i < SHM_MAX_SEGMENTS; i++) {
    if (!shm_segments[i].is_free && shm_segments[i].id == shmid) {
      shm_segments[i].refcount--;
      if (shm_segments[i].refcount <= 0) {
        shm_segments[i].is_free = 1;
      }
      break;
    }
  }

  return 0;
}

int shm_stat(int shmid, shm_info_t *info) {
  if (!info) return -1;
  task_t *cur = get_current_task();
  for (int i = 0; i < SHM_MAX_SEGMENTS; i++) {
    if (!shm_segments[i].is_free && shm_segments[i].id == shmid) {
      if (!shm_can_access(cur, &shm_segments[i])) return -1;
      info->shmid = shm_segments[i].id;
      info->size = shm_segments[i].size;
      info->creator_pid = shm_segments[i].creator_pid;
      info->refcount = shm_segments[i].refcount;
      return 0;
    }
  }
  return -1;
}

// ==== Unix Domain Socket IPC ====
static ipc_pair_t ipc_pairs[IPC_MAX_PAIRS];

void ipc_init(void) {
  memset(ipc_pairs, 0, sizeof(ipc_pairs));
  print_serial("IPC: Unix domain sockets initialized.\n");
}

int ipc_socketpair(int fds[2]) {
  // Find a free pair
  int slot = -1;
  for (int i = 0; i < IPC_MAX_PAIRS; i++) {
    if (!ipc_pairs[i].used) {
      slot = i;
      break;
    }
  }
  if (slot < 0)
    return -1;

  ipc_pairs[slot].used = 1;
  ipc_pairs[slot].head = 0;
  ipc_pairs[slot].tail = 0;
  ipc_pairs[slot].read_open = 1;
  ipc_pairs[slot].write_open = 1;

  // Use a unique FD scheme: read_fd = pair index, write_fd = pair index + 1000
  ipc_pairs[slot].read_fd = slot;
  ipc_pairs[slot].write_fd = slot + 1000;

  fds[0] = ipc_pairs[slot].read_fd;
  fds[1] = ipc_pairs[slot].write_fd;

  return 0;
}

int ipc_send(int fd, const void *data, size_t len) {
  // Determine which pair this fd belongs to
  int slot = -1;
  if (fd >= 1000) {
    // Write end
    slot = fd - 1000;
  } else {
    // Read end (can also write)
    slot = fd;
  }

  if (slot < 0 || slot >= IPC_MAX_PAIRS || !ipc_pairs[slot].used)
    return -1;
  if (!ipc_pairs[slot].write_open)
    return -1;

  ipc_pair_t *pair = &ipc_pairs[slot];

  // Write to buffer
  size_t written = 0;
  while (written < len) {
    int next_head = (pair->head + 1) % IPC_BUFFER_SIZE;
    if (next_head == pair->tail) {
      // Buffer full
      break;
    }
    pair->buffer[pair->head] = ((const uint8_t *)data)[written];
    pair->head = next_head;
    written++;
  }

  return (int)written;
}

int ipc_recv(int fd, void *buf, size_t len) {
  // Determine which pair this fd belongs to
  int slot = -1;
  if (fd >= 1000) {
    slot = fd - 1000;
  } else {
    slot = fd;
  }

  if (slot < 0 || slot >= IPC_MAX_PAIRS || !ipc_pairs[slot].used)
    return -1;
  if (!ipc_pairs[slot].read_open)
    return 0;

  ipc_pair_t *pair = &ipc_pairs[slot];

  // Read from buffer
  size_t read = 0;
  while (read < len && pair->tail != pair->head) {
    ((uint8_t *)buf)[read] = pair->buffer[pair->tail];
    pair->tail = (pair->tail + 1) % IPC_BUFFER_SIZE;
    read++;
  }

  return (int)read;
}

// ==== Window Server Protocol ====
static wm_client_t wm_clients[WM_MAX_CLIENTS];
static wm_window_t wm_windows[WM_MAX_CLIENTS * WM_MAX_WINDOWS_PER_CLIENT];
int wm_mouse_x = 400;
int wm_mouse_y = 300;
int wm_mouse_buttons = 0;

void wm_init(void) {
  memset(wm_clients, 0, sizeof(wm_clients));
  memset(wm_windows, 0, sizeof(wm_windows));
  print_serial("IPC: Window server protocol initialized.\n");
}

int wm_connect(task_t *t) {
  for (int i = 0; i < WM_MAX_CLIENTS; i++) {
    if (!wm_clients[i].client_id && !wm_clients[i].task) {
      wm_clients[i].client_id = i + 1;
      wm_clients[i].task = t;
      wm_clients[i].window_count = 0;
      print_serial("IPC: WM client connected id=");
      char buf[16];
      extern void k_itoa(int, char *);
      k_itoa(wm_clients[i].client_id, buf);
      print_serial(buf);
      print_serial("\n");
      return wm_clients[i].client_id;
    }
  }
  return -1;
}

static void wm_dispatch_event_to_client(int client_id, int type, int d1, int d2, int d3) {
  for (int i = 0; i < WM_MAX_CLIENTS; i++) {
    if (wm_clients[i].client_id == client_id && wm_clients[i].task) {
      msg_t msg;
      msg.type = MSG_WINDOW_EVENT;
      msg.d1 = type;
      msg.d2 = d1;
      msg.d3 = d2;
      msg.d4 = d3;
      msg.ptr = 0;
      msg_send(wm_clients[i].task->id, &msg);
      break;
    }
  }
}

static void wm_user_on_close(void *w_ptr) {
  window_t *win = (window_t *)w_ptr;
  for (int i = 0; i < WM_MAX_CLIENTS * WM_MAX_WINDOWS_PER_CLIENT; i++) {
    if (wm_windows[i].active && wm_windows[i].real_win == win) {
      wm_dispatch_event_to_client(wm_windows[i].client_id, 3 /* close */, 0, 0, 0);
      break;
    }
  }
}

static void wm_user_on_key(void *w_ptr, int key, char ascii) {
  window_t *win = (window_t *)w_ptr;
  for (int i = 0; i < WM_MAX_CLIENTS * WM_MAX_WINDOWS_PER_CLIENT; i++) {
    if (wm_windows[i].active && wm_windows[i].real_win == win) {
      wm_dispatch_event_to_client(wm_windows[i].client_id, 0 /* key */, key, (int)ascii, 0);
      break;
    }
  }
}

static void wm_user_on_mouse(void *w_ptr, int mx, int my, int buttons) {
  window_t *win = (window_t *)w_ptr;
  for (int i = 0; i < WM_MAX_CLIENTS * WM_MAX_WINDOWS_PER_CLIENT; i++) {
    if (wm_windows[i].active && wm_windows[i].real_win == win) {
      wm_dispatch_event_to_client(wm_windows[i].client_id, (buttons ? 2 : 1) /* click or move */, mx, my, buttons);
      break;
    }
  }
}

static wm_client_t *wm_find_client_by_task(task_t *t) {
  if (!t) return 0;
  for (int i = 0; i < WM_MAX_CLIENTS; i++) {
    if (wm_clients[i].client_id && wm_clients[i].task == t) {
      return &wm_clients[i];
    }
  }
  return 0;
}

int wm_create_window(task_t *t, int w, int h) {
  wm_client_t *client = wm_find_client_by_task(t);
  if (!client)
    return -1;
  if (client->window_count >= WM_MAX_WINDOWS_PER_CLIENT)
    return -1;

  if (w <= 0 || h <= 0 || w > WM_MAX_SURFACE_DIM || h > WM_MAX_SURFACE_DIM)
    return -1;
  if ((uint64_t)w * (uint64_t)h > (uint64_t)WM_MAX_SURFACE_DIM * WM_MAX_SURFACE_DIM)
    return -1;

  // Find a free window slot
  for (int i = 0; i < WM_MAX_CLIENTS * WM_MAX_WINDOWS_PER_CLIENT; i++) {
    if (!wm_windows[i].active) {
      window_t *real_win = winmgr_create_window(-1, -1, w, h, "PureOS 2D Canvas");
      if (!real_win) {
        return -1;
      }
      real_win->owner_pid = t->id;
      real_win->on_close = wm_user_on_close;
      real_win->on_key = wm_user_on_key;
      real_win->on_mouse = wm_user_on_mouse;
      real_win->app_type = 99; // External / IPC surface
      real_win->is_floating = 1; // Canvas windows default to floating

      int win_id = i + 1;
      wm_windows[i].win_id = win_id;
      wm_windows[i].client_id = client->client_id;
      wm_windows[i].x = real_win->x;
      wm_windows[i].y = real_win->y;
      wm_windows[i].w = w;
      wm_windows[i].h = h;
      wm_windows[i].shm_vaddr = 0;
      wm_windows[i].shm_id = 0;
      wm_windows[i].active = 1;
      wm_windows[i].real_win = real_win;

      client->window_ids[client->window_count++] = win_id;
      return win_id;
    }
  }
  return -1;
}

int wm_submit_frame(task_t *t, int win_id, void *fb) {
  wm_client_t *client = wm_find_client_by_task(t);
  if (!client) {
    print_serial("IPC: wm_submit_frame denied - unknown client task\n");
    return -1;
  }
  if (!fb) { print_serial("IPC: fb is NULL!\n"); return -1; }
  for (int i = 0; i < WM_MAX_CLIENTS * WM_MAX_WINDOWS_PER_CLIENT; i++) {
    if (wm_windows[i].active && wm_windows[i].win_id == win_id) {
      if (wm_windows[i].client_id != client->client_id) {
        print_serial("IPC: wm_submit_frame denied - window ownership mismatch\n");
        return -1;
      }
      window_t *win = (window_t *)wm_windows[i].real_win;
      if (win && (win->surface || win->committed_surface)) {
        int client_w = wm_windows[i].w;
        int client_h = wm_windows[i].h;
        size_t client_fb_size = (size_t)client_w * client_h * 4;
        print_serial("IPC: found window, checking user range...\n");
        if (is_user_range(fb, client_fb_size)) {
          print_serial("IPC: user range OK, staging atomic frame...\n");
          int dst_w = 0, dst_h = 0;
          uint32_t *dst = winmgr_begin_ipc_staging(win, &dst_w, &dst_h);
          if (!dst || dst_w <= 0 || dst_h <= 0) {
            return -1;
          }
          if (dst_w == client_w && dst_h == client_h) {
            memcpy(dst, fb, client_fb_size);
          } else {
            // Window is tiled or resized: safely copy row-by-row into staging buffer
            int copy_w = (dst_w < client_w) ? dst_w : client_w;
            int copy_h = (dst_h < client_h) ? dst_h : client_h;
            for (int r = 0; r < copy_h; r++) {
              memcpy((uint8_t *)dst + (size_t)r * dst_w * 4,
                     (uint8_t *)fb + (size_t)r * client_w * 4,
                     (size_t)copy_w * 4);
            }
          }
          winmgr_commit_ipc_frame(win);
          extern int ui_dirty;
          ui_dirty = 1;
          print_serial("IPC: frame committed atomically!\n");
          return 0;
        } else {
          print_serial("IPC: is_user_range FAILED!\n");
          char buf[16];
          extern void k_itoa(int, char *);
          k_itoa((int)(uint64_t)fb, buf);
          print_serial("IPC: fb addr=");
          print_serial(buf);
          k_itoa((int)client_fb_size, buf);
          print_serial(" size=");
          print_serial(buf);
          print_serial("\n");
        }
      } else {
        print_serial("IPC: window or surface NULL!\n");
      }
      return -1;
    }
  }
  print_serial("IPC: win_id not found!\n");
  return -1;
}

int wm_get_event(task_t *t, wm_event_t *ev) {
  (void)t;
  if (!ev) return -1;
  // Check if there are pending messages for this task
  msg_t msg;
  while (msg_receive(&msg)) {
    if (msg.type == MSG_WINDOW_EVENT && msg.d1 >= 0) {
      ev->type = msg.d1;
      ev->d1 = msg.d2;
      ev->d2 = msg.d3;
      ev->d3 = msg.d4;
      return 1;
    }
    if (msg.type == MSG_MOUSE_CLICK) {
      ev->type = 2; // Mouse click event
      ev->d1 = msg.d1; // rx
      ev->d2 = msg.d2; // ry
      ev->d3 = msg.d3; // buttons
      return 1;
    }
    if (msg.type == MSG_MOUSE_MOVE) {
      ev->type = 1; // Mouse move event
      ev->d1 = msg.d1; // rx
      ev->d2 = msg.d2; // ry
      ev->d3 = msg.d3; // buttons
      return 1;
    }
    if (msg.type == MSG_KEYBOARD) {
      ev->type = 0; // Key event
      ev->d1 = msg.d1; // key
      ev->d2 = msg.d2; // ascii
      ev->d3 = 0;
      return 1;
    }
  }
  return 0;
}

int wm_get_mouse(task_t *t, int out[3]) {
  (void)t;
  if (!out) return -1;
  out[0] = wm_mouse_x;
  out[1] = wm_mouse_y;
  out[2] = wm_mouse_buttons;
  return 0;
}

void wm_cleanup_task(task_t *t) {
  if (!t) return;
  wm_client_t *client = wm_find_client_by_task(t);
  if (client) {
    int cid = client->client_id;
    for (int i = 0; i < WM_MAX_CLIENTS * WM_MAX_WINDOWS_PER_CLIENT; i++) {
      if (wm_windows[i].active && wm_windows[i].client_id == cid) {
        window_t *real_win = (window_t *)wm_windows[i].real_win;
        if (real_win) {
          real_win->on_close = 0;
          real_win->on_key = 0;
          real_win->on_mouse = 0;
          winmgr_close_window(real_win);
        }
        memset(&wm_windows[i], 0, sizeof(wm_window_t));
      }
    }
    memset(client, 0, sizeof(wm_client_t));
  }
  purewm_cleanup_task(t);
}

void wm_dispatch_input(int type, int d1, int d2, int d3) {
  extern window_t *active_window;
  window_t *focused = active_window;
  if (!focused || focused->id == 0) {
    return;
  }

  // First check PureWM AF_UNIX surfaces (strictly focused window owner only)
  if (purewm_dispatch_input(focused, type, d1, d2, d3)) {
    return;
  }

  // Otherwise route strictly to legacy WM window owning `focused` (never broadcast)
  for (int i = 0; i < WM_MAX_CLIENTS * WM_MAX_WINDOWS_PER_CLIENT; i++) {
    if (wm_windows[i].active && wm_windows[i].real_win == focused) {
      wm_dispatch_event_to_client(wm_windows[i].client_id, type, d1, d2, d3);
      return;
    }
  }
}
