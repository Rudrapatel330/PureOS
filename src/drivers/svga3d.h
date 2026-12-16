#ifndef SVGA3D_H
#define SVGA3D_H

#include <stdint.h>
#include "svga3d_reg.h"

/*
 * Low-level SVGA3D FIFO Command Builder
 */

/* FIFO reservation and synchronization primitives */
void *svga3d_fifo_reserve(uint32_t cmd_id, uint32_t payload_size);
void  svga3d_fifo_commit(void);
void  svga3d_fifo_sync(void);

/* Context Management Commands */
void svga3d_cmd_define_context(uint32_t cid);
void svga3d_cmd_destroy_context(uint32_t cid);

/* Surface Management Commands */
void svga3d_cmd_define_surface_v2(uint32_t sid, SVGA3dSurfaceFlags flags,
                                  SVGA3dSurfaceFormat format,
                                  uint32_t width, uint32_t height,
                                  uint32_t num_mips);
void svga3d_cmd_destroy_surface(uint32_t sid);
void svga3d_cmd_surface_dma(uint32_t sid, uint32_t gmr_id, uint32_t offset,
                             uint32_t pitch,
                             SVGA3dTransferType transfer, uint32_t face, uint32_t mipmap,
                             uint32_t num_boxes, const SVGA3dCopyBox *boxes);
void svga3d_cmd_surface_stretchblt(uint32_t src_sid, uint32_t dest_sid,
                                   const SVGA3dBox *src_box,
                                   const SVGA3dBox *dest_box,
                                   SVGA3dStretchBltMode mode);

/* Render State & Pipeline Configuration */
void svga3d_cmd_set_render_target(uint32_t cid, SVGA3dRenderTargetType type,
                                   uint32_t sid, uint32_t face, uint32_t mipmap);
void svga3d_cmd_set_viewport(uint32_t cid, const SVGA3dRect *rect);
void svga3d_cmd_set_scissor_rect(uint32_t cid, const SVGA3dRect *rect);
void svga3d_cmd_set_render_state(uint32_t cid, SVGA3dRenderStateName state, uint32_t value);
void svga3d_cmd_set_render_states(uint32_t cid, uint32_t count, const SVGA3dRenderState *states);
void svga3d_cmd_set_texture_state(uint32_t cid, uint32_t stage, SVGA3dTextureStateName name, uint32_t value);

/* Clear and Draw Operations */
void svga3d_cmd_clear(uint32_t cid, SVGA3dClearFlag flags, uint32_t color,
                      float depth, uint32_t stencil, uint32_t num_rects,
                      const SVGA3dRect *rects);
void svga3d_cmd_draw_primitives(uint32_t cid,
                                uint32_t num_vdecls, const SVGA3dVertexDecl *vdecls,
                                uint32_t num_ranges, const SVGA3dPrimitiveRange *ranges);

/* Shaders */
void svga3d_cmd_define_shader(uint32_t cid, uint32_t shid, SVGA3dShaderType type,
                              const uint32_t *bytecode, uint32_t bytecode_len);
void svga3d_cmd_destroy_shader(uint32_t cid, uint32_t shid, SVGA3dShaderType type);
void svga3d_cmd_set_shader(uint32_t cid, SVGA3dShaderType type, uint32_t shid);
void svga3d_cmd_set_shader_const(uint32_t cid, uint32_t reg, SVGA3dShaderType type,
                                 const uint32_t *values);

/* Present and Screen Blits */
void svga3d_cmd_present(uint32_t sid, uint32_t num_rects, const SVGA3dCopyRect *rects);
void svga3d_cmd_blit_surface_to_screen(uint32_t sid, const SVGA3dRect *src,
                                       const SVGASignedRect *dest, uint32_t screen_id);

/* Synchronization */
void svga3d_cmd_fence(uint32_t fence_id);

#endif /* SVGA3D_H */
