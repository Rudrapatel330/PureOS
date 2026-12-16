#ifndef GFX_DEVICE_H
#define GFX_DEVICE_H

#include <stdint.h>

typedef struct {
    // Info
    int width;
    int height;
    int bpp;
    int pitch;

    // Hardware pointers
    uint32_t *lfb_base;
    uint32_t vram_size;
    uint64_t lfb_phys;
    uint8_t is_iomem;
    uint8_t is_wc;
    
    // Capabilities
    int has_triple_buffer;
    int has_hw_2d;          // Set by backends implementing fill_rect + copy_rect (VMSVGA)
    uint32_t refresh_hz;    // Active CRTC refresh rate (default 60 Hz)
    uint64_t framedur_ns;   // Exact frame duration in ns (e.g. 16666667 ns for 60 Hz)
    
    // Ops
    void (*flip)(void);
    uint32_t *(*get_render_buffer)(void);
    void (*set_mode)(int w, int h, int bpp);
    void (*wait_vsync)(void);
    int (*get_vblank_status)(void);
    
    // HW Accel Ops
    void (*fill_rect)(int x, int y, int w, int h, uint32_t color);
    void (*copy_rect)(int src_x, int src_y, int dest_x, int dest_y, int w, int h);
    void (*update_rect)(int x, int y, int w, int h);
    void (*sync)(void);

    // Hardware Cursor Ops
    int has_hw_cursor;
    void (*set_cursor_pos)(int x, int y);
    void (*set_cursor_visible)(int visible);
    void (*set_cursor_shape)(int type);

    // 3D Acceleration Ops
    int has_3d;
    uint32_t (*create_surface_3d)(int w, int h, int format);
    void (*destroy_surface_3d)(uint32_t sid);
    void (*upload_surface_3d)(uint32_t sid, void *data, int pitch);
    void (*clear_surface_3d)(uint32_t sid, uint32_t color);
    void (*present_surface_3d)(uint32_t sid);
    void (*blit_to_screen_3d)(uint32_t sid, int sx, int sy, int sw, int sh,
                               int dx, int dy, int dw, int dh);

    // 3D Sub-Rectangle Ops (GPU compositor path)
    void (*upload_surface_subrect_3d)(uint32_t sid, const void *data, int pitch,
                                      int x, int y, int w, int h);
    void (*present_surface_subrect_3d)(uint32_t sid, int x, int y, int w, int h);

    // 3D Stretch Blit & Readback
    int (*stretch_blit_3d)(uint32_t src_sid, uint32_t dest_sid,
                           int sx, int sy, int sw, int sh,
                           int dx, int dy, int dw, int dh,
                           int linear_filter);
    void (*download_surface_3d)(uint32_t sid, void *data, uint32_t pitch,
                                uint32_t width, uint32_t height);

    // 3D Fence Synchronization
    void (*fence_3d)(uint32_t fence_id);
    uint32_t (*next_fence_3d)(void);
    void (*wait_fence_3d)(uint32_t fence_id);
} graphics_device_t;

extern graphics_device_t *current_gfx_device;

#define GFX_VBLANK_DEFAULT_HZ        60U
#define GFX_VBLANK_DEFAULT_PERIOD_NS 16666667ULL

void gfx_device_register(graphics_device_t *dev);
void gfx_device_flip(void);
uint32_t *gfx_device_get_render_buffer(void);
void gfx_device_set_mode(int w, int h, int bpp);
void gfx_device_wait_vsync(void);
int gfx_device_get_vblank_status(void);

// VBlank Clock & Phase-Locked Frame Pacing (Linux drm_vblank / vkms model)
void gfx_device_vblank_init(uint32_t refresh_hz);
uint64_t gfx_device_get_frame_period_ns(void);
void gfx_device_get_vblank_info(uint64_t *seq_out, uint64_t *last_vbl_ns, uint64_t *next_vbl_ns);
uint64_t gfx_device_next_vblank_deadline(uint64_t cur_deadline_ns, uint64_t now_ns);
void gfx_device_wait_until_ns(uint64_t deadline_ns, int allow_sleep);

// HW Accel Wrappers
void gfx_device_fill_rect(int x, int y, int w, int h, uint32_t color);
void gfx_device_copy_rect(int src_x, int src_y, int dest_x, int dest_y, int w, int h);
void gfx_device_update_rect(int x, int y, int w, int h);
void gfx_device_sync(void);
int gfx_device_has_hw_2d(void);

// HW Cursor Wrappers
void gfx_device_set_cursor_pos(int x, int y);
void gfx_device_set_cursor_visible(int visible);
void gfx_device_set_cursor_shape(int type);
int gfx_device_has_hw_cursor(void);

// 3D Accel Wrappers
int gfx_device_has_3d(void);
uint32_t gfx_device_create_surface_3d(int w, int h, int format);
void gfx_device_destroy_surface_3d(uint32_t sid);
void gfx_device_upload_surface_3d(uint32_t sid, void *data, int pitch);
void gfx_device_download_surface_3d(uint32_t sid, void *data, uint32_t pitch,
                                    uint32_t width, uint32_t height);
void gfx_device_clear_surface_3d(uint32_t sid, uint32_t color);
void gfx_device_present_surface_3d(uint32_t sid);
void gfx_device_blit_to_screen_3d(uint32_t sid, int sx, int sy, int sw, int sh,
                                   int dx, int dy, int dw, int dh);
int gfx_device_stretch_blit_3d(uint32_t src_sid, uint32_t dest_sid,
                               int sx, int sy, int sw, int sh,
                               int dx, int dy, int dw, int dh,
                               int linear_filter);

// 3D Sub-Rectangle Wrappers
void gfx_device_upload_surface_subrect_3d(uint32_t sid, const void *data, int pitch,
                                           int x, int y, int w, int h);
void gfx_device_present_surface_subrect_3d(uint32_t sid, int x, int y, int w, int h);

// 3D Fence Wrappers
void gfx_device_fence_3d(uint32_t fence_id);
uint32_t gfx_device_next_fence_3d(void);
void gfx_device_wait_fence_3d(uint32_t fence_id);

#endif /* GFX_DEVICE_H */
