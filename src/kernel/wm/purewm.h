#ifndef PUREWM_H
#define PUREWM_H

#include "../sched/task.h"
#include <stdint.h>

#define PUREWM_SOCKET_PATH "/tmp/purewm-0"

#define PUREWM_MAX_CLIENTS            16
#define PUREWM_MAX_POOLS_PER_CLIENT   16
#define PUREWM_MAX_SURFACES_PER_CLIENT 8
#define PUREWM_MAX_SURFACE_DIM        4096
#define PUREWM_MAX_DAMAGE_RECTS       8
#define PUREWM_MAX_PACKET             256

// Client -> Server requests
#define PUREWM_REQ_CREATE_SURFACE     1
#define PUREWM_REQ_CREATE_POOL        2
#define PUREWM_REQ_DESTROY_POOL       3
#define PUREWM_REQ_ATTACH_BUFFER      4
#define PUREWM_REQ_DAMAGE             5
#define PUREWM_REQ_COMMIT             6
#define PUREWM_REQ_DESTROY_SURFACE    7
#define PUREWM_REQ_ACK_CONFIGURE      8

// Server -> Client events
#define PUREWM_EVT_CONFIGURE          101
#define PUREWM_EVT_FRAME_DONE         102
#define PUREWM_EVT_BUFFER_RELEASE     103
#define PUREWM_EVT_KEY                104
#define PUREWM_EVT_POINTER            105
#define PUREWM_EVT_CLOSE              106
#define PUREWM_EVT_ERROR              107

// Pointer event kinds
#define PUREWM_PTR_MOTION             0
#define PUREWM_PTR_BUTTON             1

typedef struct {
  uint32_t obj_id;   // 0 = global, >0 = surface_id or pool_id
  uint16_t opcode;   // PUREWM_REQ_* or PUREWM_EVT_*
  uint16_t size;     // Total packet size including this 16B header
  uint64_t serial;   // Sequence number / frame callback id
} __attribute__((packed)) purewm_msg_hdr_t;

typedef struct {
  int32_t w;
  int32_t h;
  uint32_t flags;    // WINDOW_FLAG_* subset safe for clients
  char title[32];
} __attribute__((packed)) purewm_req_create_surface_t;

typedef struct {
  uint32_t size_bytes;
} __attribute__((packed)) purewm_req_create_pool_t;

typedef struct {
  uint32_t pool_id;
  uint32_t offset;
  int32_t w;
  int32_t h;
  int32_t stride;
  uint8_t blend_mode;     // win_blend_mode_t
  uint8_t scaling_filter; // win_scale_filter_t
  uint8_t opacity;        // 0..255 (0 defaults to 255)
  uint8_t pad;
} __attribute__((packed)) purewm_req_attach_buffer_t;

typedef struct {
  int32_t x;
  int32_t y;
  int32_t w;
  int32_t h;
} __attribute__((packed)) purewm_req_damage_t;

typedef struct {
  int32_t w;
  int32_t h;
  uint32_t state_flags;
  uint32_t top_bar_px;
} __attribute__((packed)) purewm_evt_configure_t;

typedef struct {
  uint64_t vblank_seq;
  uint64_t vblank_ns;
} __attribute__((packed)) purewm_evt_frame_done_t;

typedef struct {
  uint32_t pool_id;
  uint32_t offset;
} __attribute__((packed)) purewm_evt_buffer_release_t;

typedef struct {
  int32_t keycode;
  int32_t ascii;
  uint32_t mods;
} __attribute__((packed)) purewm_evt_key_t;

typedef struct {
  uint32_t kind;
  int32_t local_x;
  int32_t local_y;
  uint32_t buttons;
} __attribute__((packed)) purewm_evt_pointer_t;

typedef struct {
  uint32_t reason;
} __attribute__((packed)) purewm_evt_close_t;

typedef struct {
  int32_t err_code;
  uint32_t bad_opcode;
} __attribute__((packed)) purewm_evt_error_t;

void purewm_init(void);
void purewm_poll(void);
void purewm_on_vblank(void);
void purewm_cleanup_task(task_t *t);
int purewm_dispatch_input(void *focused_win, int type, int d1, int d2, int d3);

#endif // PUREWM_H
