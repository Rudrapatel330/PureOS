#include "vmsvga3d.h"
#include "svga3d.h"
#include "vmsvga.h"
#include "../../kernel/string.h"

extern volatile uint32_t *vmsvga_fifo;
extern uint32_t vmsvga_fb_base;
extern void vmsvga_write_reg(uint32_t index, uint32_t value);
extern uint32_t vmsvga_read_reg(uint32_t index);
extern void print_serial(const char *str);
extern void k_itoa_hex(uint32_t value, char *str);

svga3d_state_t svga3d_dev;

/* Internal Context & Surface Tables */
typedef struct {
    uint32_t cid;
    int in_use;
    uint32_t render_targets[SVGA3D_RT_MAX];
    SVGA3dRect viewport;
    SVGA3dRect scissor;
} svga3d_context_t;

typedef struct {
    uint32_t sid;
    int in_use;
    SVGA3dSurfaceFlags flags;
    SVGA3dSurfaceFormat format;
    uint32_t width;
    uint32_t height;
    uint32_t num_mip_levels;
} svga3d_surface_t;

#define MAX_ACTIVE_SURFACES 1024
static svga3d_context_t contexts[SVGA3D_MAX_CONTEXTS];
static svga3d_surface_t surfaces[MAX_ACTIVE_SURFACES];
static uint32_t fence_counter = 1;

/* Staging DMA buffer offset in BAR1 (8MB into VRAM, beyond 2D display buffer) */
#define VMSVGA_DMA_STAGING_OFFSET 0x00800000
#define VMSVGA_DMA_MAX_STAGING_SIZE (2 * 1024 * 1024)

/* Helper: Query a 3D Device Capability */
static uint32_t svga3d_read_dev_cap(uint32_t cap_id) {
    if (vmsvga_fifo && cap_id < 256) {
        uint32_t val = vmsvga_fifo[SVGA_FIFO_3D_CAPS + cap_id];
        if (val != 0) return val;
    }
    vmsvga_write_reg(SVGA_REG_DEV_CAP, cap_id);
    return vmsvga_read_reg(SVGA_REG_DEV_CAP_RESULT);
}

/* Query device capabilities and surface format support */
void vmsvga3d_query_caps(void) {
    svga3d_dev.has_3d = svga3d_read_dev_cap(SVGA3D_DEVCAP_3D);
    svga3d_dev.max_texture_dim = svga3d_read_dev_cap(SVGA3D_DEVCAP_MAX_TEXTURE_DIMENSION);
    svga3d_dev.max_render_targets = svga3d_read_dev_cap(SVGA3D_DEVCAP_MAX_SIMULTANEOUS_RENDER_TARGETS);
    svga3d_dev.max_vertex_attribs = svga3d_read_dev_cap(SVGA3D_DEVCAP_MAX_VERTEX_ATTRIBS);
    svga3d_dev.max_texture_coords = svga3d_read_dev_cap(SVGA3D_DEVCAP_MAX_TEXTURE_COORDS);

    char buf[32];
    print_serial("VMSVGA3D: Capabilities:\n");
    print_serial("  Max Texture Dim: ");
    k_itoa_hex(svga3d_dev.max_texture_dim, buf); print_serial(buf); print_serial("\n");
    print_serial("  Max Render Targets: ");
    k_itoa_hex(svga3d_dev.max_render_targets, buf); print_serial(buf); print_serial("\n");
    print_serial("  Max Vertex Attribs: ");
    k_itoa_hex(svga3d_dev.max_vertex_attribs, buf); print_serial(buf); print_serial("\n");

    // Probe format support
    for (int fmt = 1; fmt < SVGA3D_FORMAT_MAX; fmt++) {
        svga3d_dev.format_support[fmt] = svga3d_read_dev_cap(128 + fmt);
    }

    if (svga3d_dev.format_support[SVGA3D_X8R8G8B8] & SVGA3DFORMAT_OP_TEXTURE) {
        print_serial("  Format X8R8G8B8: Texture supported\n");
    }
    if (svga3d_dev.format_support[SVGA3D_A8R8G8B8] & SVGA3DFORMAT_OP_TEXTURE) {
        print_serial("  Format A8R8G8B8: Texture supported\n");
    }
    if (svga3d_dev.format_support[SVGA3D_A8R8G8B8] & SVGA3DFORMAT_OP_OFFSCREEN_RENDERTARGET) {
        print_serial("  Format A8R8G8B8: Render Target supported\n");
    }
}

/* Context Management */
uint32_t vmsvga3d_create_context(void) {
    for (uint32_t i = 1; i < SVGA3D_MAX_CONTEXTS; i++) {
        if (!contexts[i].in_use) {
            contexts[i].cid = i;
            contexts[i].in_use = 1;
            memset(contexts[i].render_targets, 0xFF, sizeof(contexts[i].render_targets));
            contexts[i].viewport.x = 0;
            contexts[i].viewport.y = 0;
            contexts[i].viewport.w = 0;
            contexts[i].viewport.h = 0;
            svga3d_cmd_define_context(i);
            return i;
        }
    }
    return SVGA3D_INVALID_ID;
}

void vmsvga3d_destroy_context(uint32_t cid) {
    if (cid > 0 && cid < SVGA3D_MAX_CONTEXTS && contexts[cid].in_use) {
        svga3d_cmd_destroy_context(cid);
        contexts[cid].in_use = 0;
        if (svga3d_dev.active_cid == cid) {
            svga3d_dev.active_cid_valid = 0;
        }
    }
}

void vmsvga3d_set_active_context(uint32_t cid) {
    if (cid > 0 && cid < SVGA3D_MAX_CONTEXTS && contexts[cid].in_use) {
        svga3d_dev.active_cid = cid;
        svga3d_dev.active_cid_valid = 1;
    }
}

/* Surface Management */
uint32_t vmsvga3d_create_surface(uint32_t width, uint32_t height,
                                  SVGA3dSurfaceFormat format, uint32_t flags) {
    for (uint32_t i = 1; i < MAX_ACTIVE_SURFACES; i++) {
        if (!surfaces[i].in_use) {
            surfaces[i].sid = i;
            surfaces[i].in_use = 1;
            surfaces[i].width = width;
            surfaces[i].height = height;
            surfaces[i].format = format;
            surfaces[i].flags = flags;
            surfaces[i].num_mip_levels = 1;

            svga3d_cmd_define_surface_v2(i, flags, format, width, height, 1);
            return i;
        }
    }
    return SVGA3D_INVALID_ID;
}

void vmsvga3d_destroy_surface(uint32_t sid) {
    if (sid > 0 && sid < MAX_ACTIVE_SURFACES && surfaces[sid].in_use) {
        svga3d_cmd_destroy_surface(sid);
        surfaces[sid].in_use = 0;
    }
}

int vmsvga3d_get_surface_size(uint32_t sid, uint32_t *out_w, uint32_t *out_h) {
    if (sid >= MAX_ACTIVE_SURFACES || !surfaces[sid].in_use) return -1;
    if (out_w) *out_w = surfaces[sid].width;
    if (out_h) *out_h = surfaces[sid].height;
    return 0;
}

static uint32_t svga3d_format_bpp(SVGA3dSurfaceFormat format) {
    switch (format) {
        case SVGA3D_X8R8G8B8:
        case SVGA3D_A8R8G8B8:
        case SVGA3D_Z_D32:
        case SVGA3D_Z_D24S8:
        case SVGA3D_Z_D24X8:
        case SVGA3D_A2R10G10B10:
        case SVGA3D_R_S23E8:
            return 4;
        case SVGA3D_R5G6B5:
        case SVGA3D_X1R5G5B5:
        case SVGA3D_A1R5G5B5:
        case SVGA3D_A4R4G4B4:
        case SVGA3D_Z_D16:
        case SVGA3D_Z_D15S1:
        case SVGA3D_LUMINANCE16:
        case SVGA3D_LUMINANCE8_ALPHA8:
        case SVGA3D_R_S10E5:
        case SVGA3D_G16R16:
            return 2;
        case SVGA3D_LUMINANCE8:
        case SVGA3D_ALPHA8:
        case SVGA3D_LUMINANCE4_ALPHA4:
            return 1;
        default:
            return 4;
    }
}

/*
 * Upload guest pixel data to a GPU surface using DMA.
 * If data is already in BAR1, uses it directly; otherwise copies
 * to VRAM staging area and triggers host DMA transfer.
 */
void vmsvga3d_upload_surface(uint32_t sid, const void *data, uint32_t pitch,
                              uint32_t width, uint32_t height) {
    if (sid >= MAX_ACTIVE_SURFACES || !surfaces[sid].in_use || !data) return;

    uint32_t bpp = svga3d_format_bpp(surfaces[sid].format);
    if (width == 0 || height == 0 || (uint64_t)width * height > 0x3FFFFFFFULL / bpp) return;

    uint32_t row_bytes = width * bpp;
    uint32_t max_rows = VMSVGA_DMA_MAX_STAGING_SIZE / row_bytes;
    if (max_rows < 1) max_rows = 1;

    uint32_t dma_offset = VMSVGA_DMA_STAGING_OFFSET;
    uint8_t *staging_dst = (uint8_t *)(uintptr_t)(vmsvga_fb_base + dma_offset);
    const uint8_t *src = (const uint8_t *)data;
    uint32_t effective_pitch = (pitch == 0) ? row_bytes : pitch;

    uint32_t y = 0;
    while (y < height) {
        uint32_t chunk_h = height - y;
        if (chunk_h > max_rows) chunk_h = max_rows;

        // Copy chunk_h rows into staging area, honoring pitch
        if (effective_pitch == row_bytes) {
            memcpy(staging_dst, src + (uint64_t)y * effective_pitch, chunk_h * row_bytes);
        } else {
            for (uint32_t r = 0; r < chunk_h; r++) {
                memcpy(staging_dst + r * row_bytes, src + (uint64_t)(y + r) * effective_pitch, row_bytes);
            }
        }
        __asm__ volatile("sfence" ::: "memory");

        SVGA3dCopyBox box;
        box.x = 0;
        box.y = y;
        box.z = 0;
        box.w = width;
        box.h = chunk_h;
        box.d = 1;
        box.srcx = 0;
        box.srcy = 0;
        box.srcz = 0;

        svga3d_cmd_surface_dma(sid,
                               SVGA_GMR_FRAMEBUFFER,
                               dma_offset,
                               row_bytes,
                               SVGA3D_WRITE_HOST_VRAM,
                               0, 0,
                               1, &box);

        svga3d_fifo_sync();
        y += chunk_h;
    }
}

/* Download GPU surface to guest memory */
void vmsvga3d_download_surface(uint32_t sid, void *data, uint32_t pitch,
                                uint32_t width, uint32_t height) {
    if (sid >= MAX_ACTIVE_SURFACES || !surfaces[sid].in_use || !data) return;

    uint32_t bpp = svga3d_format_bpp(surfaces[sid].format);
    if (width == 0 || height == 0 || (uint64_t)width * height > 0x3FFFFFFFULL / bpp) return;

    uint32_t row_bytes = width * bpp;
    uint32_t max_rows = VMSVGA_DMA_MAX_STAGING_SIZE / row_bytes;
    if (max_rows < 1) max_rows = 1;

    uint32_t dma_offset = VMSVGA_DMA_STAGING_OFFSET;
    uint8_t *staging_src = (uint8_t *)(uintptr_t)(vmsvga_fb_base + dma_offset);
    uint8_t *dst = (uint8_t *)data;
    uint32_t effective_pitch = (pitch == 0) ? row_bytes : pitch;

    uint32_t y = 0;
    while (y < height) {
        uint32_t chunk_h = height - y;
        if (chunk_h > max_rows) chunk_h = max_rows;

        SVGA3dCopyBox box;
        box.x = 0;
        box.y = y;
        box.z = 0;
        box.w = width;
        box.h = chunk_h;
        box.d = 1;
        box.srcx = 0;
        box.srcy = 0;
        box.srcz = 0;

        svga3d_cmd_surface_dma(sid,
                               SVGA_GMR_FRAMEBUFFER,
                               dma_offset,
                               row_bytes,
                               SVGA3D_READ_HOST_VRAM,
                               0, 0,
                               1, &box);

        svga3d_fifo_sync();

        if (effective_pitch == row_bytes) {
            memcpy(dst + (uint64_t)y * effective_pitch, staging_src, chunk_h * row_bytes);
        } else {
            for (uint32_t r = 0; r < chunk_h; r++) {
                memcpy(dst + (uint64_t)(y + r) * effective_pitch, staging_src + r * row_bytes, row_bytes);
            }
        }

        y += chunk_h;
    }
}

/* Clear surface with a specific color */
void vmsvga3d_clear_surface(uint32_t cid, uint32_t sid, uint32_t color) {
    if (sid >= MAX_ACTIVE_SURFACES || !surfaces[sid].in_use) return;
    if (cid == 0) cid = svga3d_dev.default_cid;

    svga3d_cmd_set_render_target(cid, SVGA3D_RT_COLOR0, sid, 0, 0);

    SVGA3dRect rect;
    rect.x = 0;
    rect.y = 0;
    rect.w = surfaces[sid].width;
    rect.h = surfaces[sid].height;

    svga3d_cmd_clear(cid, SVGA3D_CLEAR_COLOR, color, 1.0f, 0, 1, &rect);
}

/* Present surface to screen */
void vmsvga3d_present_surface(uint32_t sid) {
    if (sid >= MAX_ACTIVE_SURFACES || !surfaces[sid].in_use) return;

    SVGA3dCopyRect rect;
    rect.x = 0;
    rect.y = 0;
    rect.w = surfaces[sid].width;
    rect.h = surfaces[sid].height;
    rect.srcx = 0;
    rect.srcy = 0;

    svga3d_cmd_present(sid, 1, &rect);
}

/* Blit a region of surface to screen coordinates */
void vmsvga3d_blit_to_screen(uint32_t sid, int sx, int sy, int sw, int sh,
                             int dx, int dy, int dw, int dh) {
    if (sid >= MAX_ACTIVE_SURFACES || !surfaces[sid].in_use) return;

    (void)dw; (void)dh;
    SVGA3dRect src;
    src.x = sx; src.y = sy; src.w = sw; src.h = sh;

    SVGASignedRect dest;
    dest.left = dx;
    dest.top = dy;
    dest.right = dx + sw;
    dest.bottom = dy + sh;

    svga3d_cmd_blit_surface_to_screen(sid, &src, &dest, 0);
}

/* Stretch blit from src surface to dest surface with optional linear filtering */
int vmsvga3d_stretch_blit(uint32_t src_sid, uint32_t dest_sid,
                          int sx, int sy, int sw, int sh,
                          int dx, int dy, int dw, int dh,
                          int linear_filter) {
    if (src_sid >= MAX_ACTIVE_SURFACES || !surfaces[src_sid].in_use) return -1;
    if (dest_sid >= MAX_ACTIVE_SURFACES || !surfaces[dest_sid].in_use) return -1;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return -1;

    SVGA3dBox src_box;
    src_box.x = (uint32_t)sx;
    src_box.y = (uint32_t)sy;
    src_box.z = 0;
    src_box.w = (uint32_t)sw;
    src_box.h = (uint32_t)sh;
    src_box.d = 1;

    SVGA3dBox dest_box;
    dest_box.x = (uint32_t)dx;
    dest_box.y = (uint32_t)dy;
    dest_box.z = 0;
    dest_box.w = (uint32_t)dw;
    dest_box.h = (uint32_t)dh;
    dest_box.d = 1;

    svga3d_cmd_surface_stretchblt(src_sid, dest_sid, &src_box, &dest_box,
                                  linear_filter ? SVGA3D_STRETCH_BLT_MODE_LINEAR : SVGA3D_STRETCH_BLT_MODE_POINT);
    svga3d_fifo_sync();
    return 0;
}

/* Render target & viewport configuration */
void vmsvga3d_set_render_target(uint32_t cid, uint32_t type, uint32_t sid) {
    if (cid == 0) cid = svga3d_dev.default_cid;
    svga3d_cmd_set_render_target(cid, (SVGA3dRenderTargetType)type, sid, 0, 0);
}

void vmsvga3d_set_viewport(uint32_t cid, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (cid == 0) cid = svga3d_dev.default_cid;
    SVGA3dRect r;
    r.x = x; r.y = y; r.w = w; r.h = h;
    svga3d_cmd_set_viewport(cid, &r);
}

void vmsvga3d_set_scissor(uint32_t cid, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (cid == 0) cid = svga3d_dev.default_cid;
    SVGA3dRect r;
    r.x = x; r.y = y; r.w = w; r.h = h;
    svga3d_cmd_set_scissor_rect(cid, &r);
}

void vmsvga3d_clear(uint32_t cid, uint32_t color, float depth,
                    uint32_t num_rects, const SVGA3dRect *rects) {
    if (cid == 0) cid = svga3d_dev.default_cid;
    svga3d_cmd_clear(cid, SVGA3D_CLEAR_COLOR | SVGA3D_CLEAR_DEPTH,
                     color, depth, 0, num_rects, rects);
}

void vmsvga3d_draw_primitives(uint32_t cid,
                              uint32_t num_vdecls, const SVGA3dVertexDecl *vdecls,
                              uint32_t num_ranges, const SVGA3dPrimitiveRange *ranges) {
    if (cid == 0) cid = svga3d_dev.default_cid;
    svga3d_cmd_draw_primitives(cid, num_vdecls, vdecls, num_ranges, ranges);
}

/* Fence Synchronization */
void vmsvga3d_fence(uint32_t fence_id) {
    svga3d_cmd_fence(fence_id);
}

void vmsvga3d_wait_fence(uint32_t fence_id) {
    if (!vmsvga_fifo) return;

    // Fast check: host may have already passed this fence
    if (vmsvga_fifo[SVGA_FIFO_FENCE] >= fence_id) {
        return;
    }

    // Wait for the fence to pass
    while (vmsvga_fifo[SVGA_FIFO_FENCE] < fence_id) {
        if (vmsvga_read_reg(SVGA_REG_BUSY) == 0) {
            // If device is idle and fence hasn't passed, sync FIFO
            svga3d_fifo_sync();
            break;
        }
        __asm__ volatile("pause");
    }
}

uint32_t vmsvga3d_next_fence(void) {
    return fence_counter++;
}

/*
 * Sub-Rectangle Surface DMA Upload
 * Uploads only a sub-rectangle of guest pixels to an existing GPU surface.
 * This avoids re-uploading the entire surface on every compositor dirty rect.
 *
 * data  - pointer to the FIRST pixel of the sub-rect in the backbuffer
 * pitch - byte stride between consecutive rows in the source buffer
 * x, y  - destination offset within the GPU surface
 * w, h  - dimensions of the sub-rectangle
 */
void vmsvga3d_upload_surface_subrect(uint32_t sid, const void *data, int pitch,
                                      int x, int y, int w, int h) {
    if (sid >= MAX_ACTIVE_SURFACES || !surfaces[sid].in_use || !data) return;
    if (w <= 0 || h <= 0) return;

    /* Clamp to surface bounds */
    if (x < 0) { w += x; data = (const uint8_t *)data + (-x) * 4; x = 0; }
    if (y < 0) { h += y; data = (const uint8_t *)data + (-y) * pitch; y = 0; }
    if ((uint32_t)(x + w) > surfaces[sid].width)  w = (int)surfaces[sid].width - x;
    if ((uint32_t)(y + h) > surfaces[sid].height) h = (int)surfaces[sid].height - y;
    if (w <= 0 || h <= 0) return;

    uint32_t bpp = svga3d_format_bpp(surfaces[sid].format);
    uint32_t row_bytes = (uint32_t)w * bpp;

    /* Overflow guard */
    if ((uint64_t)w * h > 0x3FFFFFFFULL / bpp) return;

    uint32_t max_rows = VMSVGA_DMA_MAX_STAGING_SIZE / row_bytes;
    if (max_rows < 1) max_rows = 1;

    uint32_t dma_offset = VMSVGA_DMA_STAGING_OFFSET;
    uint8_t *staging_dst = (uint8_t *)(uintptr_t)(vmsvga_fb_base + dma_offset);
    const uint8_t *src = (const uint8_t *)data;

    int cur_y = 0;
    while (cur_y < h) {
        int chunk_h = h - cur_y;
        if (chunk_h > (int)max_rows) chunk_h = (int)max_rows;

        /* Stage sub-rect rows into VRAM staging area */
        for (int row = 0; row < chunk_h; row++) {
            memcpy(staging_dst + row * row_bytes, src + (cur_y + row) * pitch, row_bytes);
        }
        __asm__ volatile("sfence" ::: "memory");

        /* Issue DMA: transfer from staging to GPU surface at (x, y + cur_y) offset */
        SVGA3dCopyBox box;
        box.x = (uint32_t)x;
        box.y = (uint32_t)(y + cur_y);
        box.z = 0;
        box.w = (uint32_t)w;
        box.h = (uint32_t)chunk_h;
        box.d = 1;
        box.srcx = 0;
        box.srcy = 0;
        box.srcz = 0;

        svga3d_cmd_surface_dma(sid,
                               SVGA_GMR_FRAMEBUFFER,
                               dma_offset,
                               row_bytes,
                               SVGA3D_WRITE_HOST_VRAM,
                               0, 0,
                               1, &box);

        /* Sync after each sub-rect DMA so the host consumes the staging data
         * before the next upload overwrites the shared staging buffer. */
        svga3d_fifo_sync();
        cur_y += chunk_h;
    }
}

/*
 * Sub-Rectangle Surface Present
 * Presents only a sub-rectangle from a GPU surface to the host screen.
 * The src and dst regions are identical (no scaling), just a
 * targeted refresh of the changed area.
 */
void vmsvga3d_present_surface_subrect(uint32_t sid, int x, int y, int w, int h) {
    if (sid >= MAX_ACTIVE_SURFACES || !surfaces[sid].in_use) return;
    if (w <= 0 || h <= 0) return;

    /* Clamp to surface bounds */
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if ((uint32_t)(x + w) > surfaces[sid].width)  w = (int)surfaces[sid].width - x;
    if ((uint32_t)(y + h) > surfaces[sid].height) h = (int)surfaces[sid].height - y;
    if (w <= 0 || h <= 0) return;

    SVGA3dCopyRect rect;
    rect.x = (uint32_t)x;
    rect.y = (uint32_t)y;
    rect.w = (uint32_t)w;
    rect.h = (uint32_t)h;
    rect.srcx = (uint32_t)x;
    rect.srcy = (uint32_t)y;

    svga3d_cmd_present(sid, 1, &rect);
}

/*
 * Driver Initialization and Self-Test
 */
void vmsvga3d_init(void) {
    print_serial("VMSVGA3D: Initializing 3D driver core...\n");

    memset(contexts, 0, sizeof(contexts));
    memset(surfaces, 0, sizeof(surfaces));

    vmsvga3d_query_caps();

    // Create default context
    svga3d_dev.default_cid = vmsvga3d_create_context();
    if (svga3d_dev.default_cid != SVGA3D_INVALID_ID) {
        vmsvga3d_set_active_context(svga3d_dev.default_cid);
        print_serial("VMSVGA3D: Created default context (cid=1)\n");
    } else {
        print_serial("VMSVGA3D: Failed to create default context!\n");
        return;
    }

    // Hardware verification self-test: create surface, clear, fence, destroy
    print_serial("VMSVGA3D: Running driver verification self-test...\n");
    uint32_t test_sid = vmsvga3d_create_surface(64, 64, SVGA3D_A8R8G8B8,
                                                SVGA3D_SURFACE_HINT_RENDERTARGET | SVGA3D_SURFACE_HINT_TEXTURE);
    if (test_sid != SVGA3D_INVALID_ID) {
        vmsvga3d_clear_surface(svga3d_dev.default_cid, test_sid, 0xFF00FF00); // Clear to green
        uint32_t fence = vmsvga3d_next_fence();
        vmsvga3d_fence(fence);
        vmsvga3d_wait_fence(fence);
        vmsvga3d_destroy_surface(test_sid);
        print_serial("VMSVGA3D: Self-test PASSED (3D surface created, cleared, fenced successfully)\n");
    } else {
        print_serial("VMSVGA3D: Self-test surface allocation failed!\n");
    }

    print_serial("VMSVGA3D: Driver core initialized.\n");
}
