#ifndef VMSVGA3D_H
#define VMSVGA3D_H

#include <stdint.h>
#include "svga3d_reg.h"

#define SVGA3D_MAX_CONTEXTS   256
#define SVGA3D_MAX_SURFACES    (32 * 1024)

typedef struct {
    // Device capabilities
    int has_3d;
    uint32_t host_hw_version;
    uint32_t max_texture_dim;
    uint32_t max_render_targets;
    uint32_t max_vertex_attribs;
    uint32_t max_texture_coords;
    uint32_t format_support[SVGA3D_FORMAT_MAX];

    // Context tracking
    uint32_t active_cid;
    int active_cid_valid;
    uint32_t default_cid;
} svga3d_state_t;

extern svga3d_state_t svga3d_dev;

/* Initialization & capability querying */
void     vmsvga3d_init(void);
void     vmsvga3d_query_caps(void);

/* Context management */
uint32_t vmsvga3d_create_context(void);
void     vmsvga3d_destroy_context(uint32_t cid);
void     vmsvga3d_set_active_context(uint32_t cid);

/* Surface management */
uint32_t vmsvga3d_create_surface(uint32_t width, uint32_t height,
                                  SVGA3dSurfaceFormat format, uint32_t flags);
void     vmsvga3d_destroy_surface(uint32_t sid);
int      vmsvga3d_get_surface_size(uint32_t sid, uint32_t *out_w, uint32_t *out_h);
void     vmsvga3d_upload_surface(uint32_t sid, const void *data, uint32_t pitch,
                                  uint32_t width, uint32_t height);
void     vmsvga3d_download_surface(uint32_t sid, void *data, uint32_t pitch,
                                    uint32_t width, uint32_t height);
void     vmsvga3d_clear_surface(uint32_t cid, uint32_t sid, uint32_t color);
void     vmsvga3d_present_surface(uint32_t sid);
void     vmsvga3d_blit_to_screen(uint32_t sid, int sx, int sy, int sw, int sh,
                                 int dx, int dy, int dw, int dh);
int      vmsvga3d_stretch_blit(uint32_t src_sid, uint32_t dest_sid,
                               int sx, int sy, int sw, int sh,
                               int dx, int dy, int dw, int dh,
                               int linear_filter);

/* Render Operations */
void     vmsvga3d_set_render_target(uint32_t cid, uint32_t type, uint32_t sid);
void     vmsvga3d_set_viewport(uint32_t cid, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void     vmsvga3d_set_scissor(uint32_t cid, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void     vmsvga3d_clear(uint32_t cid, uint32_t color, float depth,
                        uint32_t num_rects, const SVGA3dRect *rects);

/* Draw primitives */
void     vmsvga3d_draw_primitives(uint32_t cid,
                                  uint32_t num_vdecls, const SVGA3dVertexDecl *vdecls,
                                  uint32_t num_ranges, const SVGA3dPrimitiveRange *ranges);

/* Synchronization & Fences */
void     vmsvga3d_fence(uint32_t fence_id);
void     vmsvga3d_wait_fence(uint32_t fence_id);
uint32_t vmsvga3d_next_fence(void);

/* Sub-Rectangle Surface DMA & Presentation (GPU compositor path) */
void     vmsvga3d_upload_surface_subrect(uint32_t sid, const void *data, int pitch,
                                          int x, int y, int w, int h);
void     vmsvga3d_present_surface_subrect(uint32_t sid, int x, int y, int w, int h);

#endif /* VMSVGA3D_H */
