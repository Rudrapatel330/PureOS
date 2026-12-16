#include "gfx_device.h"

extern uint64_t get_timer_ns_hires(void);
extern int task_sleep_ns(uint64_t duration_ns, int is_abstime, uint64_t *rem_ns_out);

graphics_device_t *current_gfx_device = 0;

static uint64_t g_vblank_epoch_ns = 0;
static uint64_t g_vblank_period_ns = GFX_VBLANK_DEFAULT_PERIOD_NS;

static uint64_t gfx_calc_framedur_ns(uint32_t refresh_hz) {
    if (refresh_hz < 30U || refresh_hz > 240U) {
        refresh_hz = GFX_VBLANK_DEFAULT_HZ;
    }
    return (1000000000ULL + (uint64_t)(refresh_hz / 2U)) / (uint64_t)refresh_hz;
}

void gfx_device_vblank_init(uint32_t refresh_hz) {
    if (refresh_hz < 30U || refresh_hz > 240U) {
        refresh_hz = GFX_VBLANK_DEFAULT_HZ;
    }
    g_vblank_period_ns = gfx_calc_framedur_ns(refresh_hz);
    if (g_vblank_epoch_ns == 0) {
        g_vblank_epoch_ns = get_timer_ns_hires();
    }
    if (current_gfx_device) {
        current_gfx_device->refresh_hz = refresh_hz;
        current_gfx_device->framedur_ns = g_vblank_period_ns;
    }
}

uint64_t gfx_device_get_frame_period_ns(void) {
    if (current_gfx_device && current_gfx_device->framedur_ns >= 4000000ULL) {
        return current_gfx_device->framedur_ns;
    }
    return g_vblank_period_ns ? g_vblank_period_ns : GFX_VBLANK_DEFAULT_PERIOD_NS;
}

void gfx_device_get_vblank_info(uint64_t *seq_out, uint64_t *last_vbl_ns, uint64_t *next_vbl_ns) {
    uint64_t now = get_timer_ns_hires();
    uint64_t period = gfx_device_get_frame_period_ns();
    if (g_vblank_epoch_ns == 0) {
        g_vblank_epoch_ns = now;
    }
    uint64_t elapsed = (now >= g_vblank_epoch_ns) ? (now - g_vblank_epoch_ns) : 0;
    uint64_t seq = elapsed / period;
    uint64_t last = g_vblank_epoch_ns + seq * period;
    if (seq_out) *seq_out = seq;
    if (last_vbl_ns) *last_vbl_ns = last;
    if (next_vbl_ns) *next_vbl_ns = last + period;
}

uint64_t gfx_device_next_vblank_deadline(uint64_t cur_deadline_ns, uint64_t now_ns) {
    uint64_t period = gfx_device_get_frame_period_ns();
    if (cur_deadline_ns == 0) {
        return now_ns + period;
    }
    if (now_ns < cur_deadline_ns) {
        return cur_deadline_ns;
    }
    uint64_t overrun = (now_ns - cur_deadline_ns) / period + 1ULL;
    // Mirror Linux hrtimer_forward_now / anti-catchup bound (>4 missed frames resets phase)
    if (overrun > 4ULL) {
        return now_ns + period;
    }
    return cur_deadline_ns + overrun * period;
}

void gfx_device_wait_until_ns(uint64_t deadline_ns, int allow_sleep) {
    uint64_t now = get_timer_ns_hires();
    if (now >= deadline_ns) {
        return;
    }
    // Coarse sleep only when slack exceeds 2x the 4ms PIT / 8ms scheduler quantum,
    // guaranteeing wake-up prior to the target VBlank edge without frame overruns.
    if (allow_sleep) {
        uint64_t rem = deadline_ns - now;
        if (rem > 9000000ULL) {
            task_sleep_ns(rem - 8500000ULL, 0, 0);
        }
    }
    while (get_timer_ns_hires() < deadline_ns) {
        __asm__ volatile("pause");
    }
}

void gfx_device_register(graphics_device_t *dev) {
    current_gfx_device = dev;
    if (dev) {
        uint32_t hz = (dev->refresh_hz >= 30U && dev->refresh_hz <= 240U)
                          ? dev->refresh_hz
                          : GFX_VBLANK_DEFAULT_HZ;
        gfx_device_vblank_init(hz);
    }
}

void gfx_device_flip(void) {
    if (current_gfx_device && current_gfx_device->flip) {
        current_gfx_device->flip();
    }
}

uint32_t *gfx_device_get_render_buffer(void) {
    if (current_gfx_device && current_gfx_device->get_render_buffer) {
        return current_gfx_device->get_render_buffer();
    }
    if (current_gfx_device) {
        return current_gfx_device->lfb_base;
    }
    return 0;
}

void gfx_device_set_mode(int w, int h, int bpp) {
    if (current_gfx_device && current_gfx_device->set_mode) {
        current_gfx_device->set_mode(w, h, bpp);
    }
}

void gfx_device_wait_vsync(void) {
    if (current_gfx_device && current_gfx_device->wait_vsync) {
        current_gfx_device->wait_vsync();
        return;
    }
    // Virtual CRTC VBlank wait fallback (Linux drm_vblank / vkms model)
    uint64_t next_vbl_ns = 0;
    gfx_device_get_vblank_info(0, 0, &next_vbl_ns);
    gfx_device_wait_until_ns(next_vbl_ns, 1);
}

int gfx_device_get_vblank_status(void) {
    if (current_gfx_device && current_gfx_device->get_vblank_status) {
        return current_gfx_device->get_vblank_status();
    }
    // Report whether beam is currently in a 1ms virtual VBlank window around period start
    uint64_t last_vbl_ns = 0;
    gfx_device_get_vblank_info(0, &last_vbl_ns, 0);
    uint64_t now = get_timer_ns_hires();
    return (now >= last_vbl_ns && (now - last_vbl_ns) < 1000000ULL) ? 1 : 0;
}

void gfx_device_fill_rect(int x, int y, int w, int h, uint32_t color) {
    if (current_gfx_device && current_gfx_device->fill_rect) {
        current_gfx_device->fill_rect(x, y, w, h, color);
    }
}

void gfx_device_copy_rect(int src_x, int src_y, int dest_x, int dest_y, int w, int h) {
    if (current_gfx_device && current_gfx_device->copy_rect) {
        current_gfx_device->copy_rect(src_x, src_y, dest_x, dest_y, w, h);
    }
}

void gfx_device_update_rect(int x, int y, int w, int h) {
    if (current_gfx_device && current_gfx_device->update_rect) {
        current_gfx_device->update_rect(x, y, w, h);
    }
}

void gfx_device_sync(void) {
    if (current_gfx_device && current_gfx_device->sync) {
        current_gfx_device->sync();
    }
}

int gfx_device_has_hw_2d(void) {
    return (current_gfx_device && current_gfx_device->has_hw_2d);
}

void gfx_device_set_cursor_pos(int x, int y) {
    if (current_gfx_device && current_gfx_device->set_cursor_pos) {
        current_gfx_device->set_cursor_pos(x, y);
    }
}

void gfx_device_set_cursor_visible(int visible) {
    if (current_gfx_device && current_gfx_device->set_cursor_visible) {
        current_gfx_device->set_cursor_visible(visible);
    }
}

void gfx_device_set_cursor_shape(int type) {
    if (current_gfx_device && current_gfx_device->set_cursor_shape) {
        current_gfx_device->set_cursor_shape(type);
    }
}

int gfx_device_has_hw_cursor(void) {
    return (current_gfx_device && current_gfx_device->has_hw_cursor);
}

// 3D Acceleration Dispatch Wrappers
int gfx_device_has_3d(void) {
    return (current_gfx_device && current_gfx_device->has_3d);
}

uint32_t gfx_device_create_surface_3d(int w, int h, int format) {
    if (current_gfx_device && current_gfx_device->create_surface_3d) {
        return current_gfx_device->create_surface_3d(w, h, format);
    }
    return 0;
}

void gfx_device_destroy_surface_3d(uint32_t sid) {
    if (current_gfx_device && current_gfx_device->destroy_surface_3d) {
        current_gfx_device->destroy_surface_3d(sid);
    }
}

void gfx_device_upload_surface_3d(uint32_t sid, void *data, int pitch) {
    if (current_gfx_device && current_gfx_device->upload_surface_3d) {
        current_gfx_device->upload_surface_3d(sid, data, pitch);
    }
}

void gfx_device_clear_surface_3d(uint32_t sid, uint32_t color) {
    if (current_gfx_device && current_gfx_device->clear_surface_3d) {
        current_gfx_device->clear_surface_3d(sid, color);
    }
}

void gfx_device_present_surface_3d(uint32_t sid) {
    if (current_gfx_device && current_gfx_device->present_surface_3d) {
        current_gfx_device->present_surface_3d(sid);
    }
}

void gfx_device_blit_to_screen_3d(uint32_t sid, int sx, int sy, int sw, int sh,
                                   int dx, int dy, int dw, int dh) {
    if (current_gfx_device && current_gfx_device->blit_to_screen_3d) {
        current_gfx_device->blit_to_screen_3d(sid, sx, sy, sw, sh, dx, dy, dw, dh);
    }
}

void gfx_device_download_surface_3d(uint32_t sid, void *data, uint32_t pitch,
                                    uint32_t width, uint32_t height) {
    if (current_gfx_device && current_gfx_device->download_surface_3d) {
        current_gfx_device->download_surface_3d(sid, data, pitch, width, height);
    }
}

int gfx_device_stretch_blit_3d(uint32_t src_sid, uint32_t dest_sid,
                               int sx, int sy, int sw, int sh,
                               int dx, int dy, int dw, int dh,
                               int linear_filter) {
    if (current_gfx_device && current_gfx_device->stretch_blit_3d) {
        return current_gfx_device->stretch_blit_3d(src_sid, dest_sid, sx, sy, sw, sh, dx, dy, dw, dh, linear_filter);
    }
    return -1;
}

// 3D Sub-Rectangle Dispatch Wrappers
void gfx_device_upload_surface_subrect_3d(uint32_t sid, const void *data, int pitch,
                                           int x, int y, int w, int h) {
    if (current_gfx_device && current_gfx_device->upload_surface_subrect_3d) {
        current_gfx_device->upload_surface_subrect_3d(sid, data, pitch, x, y, w, h);
    }
}

void gfx_device_present_surface_subrect_3d(uint32_t sid, int x, int y, int w, int h) {
    if (current_gfx_device && current_gfx_device->present_surface_subrect_3d) {
        current_gfx_device->present_surface_subrect_3d(sid, x, y, w, h);
    }
}

// 3D Fence Dispatch Wrappers
void gfx_device_fence_3d(uint32_t fence_id) {
    if (current_gfx_device && current_gfx_device->fence_3d) {
        current_gfx_device->fence_3d(fence_id);
    }
}

uint32_t gfx_device_next_fence_3d(void) {
    if (current_gfx_device && current_gfx_device->next_fence_3d) {
        return current_gfx_device->next_fence_3d();
    }
    return 0;
}

void gfx_device_wait_fence_3d(uint32_t fence_id) {
    if (current_gfx_device && current_gfx_device->wait_fence_3d) {
        current_gfx_device->wait_fence_3d(fence_id);
    }
}
