#include "svga3d.h"
#include "vmsvga.h"
#include "../../kernel/string.h"

extern volatile uint32_t *vmsvga_fifo;
extern void vmsvga_write_reg(uint32_t index, uint32_t value);
extern uint32_t vmsvga_read_reg(uint32_t index);
extern void print_serial(const char *str);

static uint32_t pending_reserve_bytes = 0;
static uint32_t pending_reserve_pos = 0;

/*
 * Reserve space in the FIFO for an SVGA / SVGA3D command.
 * Commands are 8-byte aligned. If the command would cross the FIFO
 * maximum boundary, the remainder of the buffer is padded with NOPs (0)
 * and the pointer wraps around to MIN.
 */
void *svga3d_fifo_reserve(uint32_t cmd_id, uint32_t payload_size) {
    if (!vmsvga_fifo) return 0;

    uint32_t hdr_size;
    if (cmd_id >= SVGA_3D_CMD_BASE) {
        hdr_size = sizeof(SVGA3dCmdHeader);
    } else {
        hdr_size = sizeof(uint32_t);
    }

    uint32_t total = hdr_size + payload_size;
    total = (total + 7) & ~7; // 8-byte alignment

    uint32_t min = vmsvga_fifo[SVGA_FIFO_MIN];
    uint32_t max = vmsvga_fifo[SVGA_FIFO_MAX];
    uint32_t next = vmsvga_fifo[SVGA_FIFO_NEXT_CMD];
    uint32_t stop = vmsvga_fifo[SVGA_FIFO_STOP];

    // Handle end-of-buffer wrap if command cannot fit before MAX
    if (next >= stop) {
        if (next + total > max) {
            // Cannot fit before MAX: wait for space after MIN
            while (stop - min <= total + sizeof(uint32_t)) {
                stop = vmsvga_fifo[SVGA_FIFO_STOP];
                __asm__ volatile("pause");
            }
            // Pad remaining space with NOPs up to MAX
            for (uint32_t p = next; p < max; p += sizeof(uint32_t)) {
                vmsvga_fifo[p / 4] = SVGA_CMD_NOP;
            }
            __asm__ volatile("sfence" ::: "memory");
            next = min;
            // Defer advancing NEXT_CMD to svga3d_fifo_commit to avoid wrap race
        }
    }

    // Wait until there is sufficient space before STOP
    while (1) {
        stop = vmsvga_fifo[SVGA_FIFO_STOP];
        uint32_t avail;
        if (next >= stop) {
            avail = (max - next) + (stop - min);
        } else {
            avail = stop - next;
        }
        if (avail > total + sizeof(uint32_t)) {
            break;
        }
        __asm__ volatile("pause");
    }

    // Set RESERVED sentinel before writing command payload
    if (vmsvga_fifo[SVGA_FIFO_CAPABILITIES] & SVGA_FIFO_CAP_RESERVE) {
        vmsvga_fifo[SVGA_FIFO_RESERVED] = total;
    }

    pending_reserve_bytes = total;
    pending_reserve_pos = next;

    if (cmd_id >= SVGA_3D_CMD_BASE) {
        volatile SVGA3dCmdHeader *header = (volatile SVGA3dCmdHeader *)(volatile void *)&vmsvga_fifo[next / 4];
        header->id = cmd_id;
        header->size = payload_size;
        return (void *)&header[1];
    } else {
        volatile uint32_t *cmd_ptr = (volatile uint32_t *)&vmsvga_fifo[next / 4];
        *cmd_ptr = cmd_id;
        return (void *)&cmd_ptr[1];
    }
}

/*
 * Commit the previously reserved command to the FIFO.
 */
void svga3d_fifo_commit(void) {
    if (!vmsvga_fifo || pending_reserve_bytes == 0) return;

    __asm__ volatile("sfence" ::: "memory");

    uint32_t min = vmsvga_fifo[SVGA_FIFO_MIN];
    uint32_t max = vmsvga_fifo[SVGA_FIFO_MAX];
    uint32_t next = pending_reserve_pos + pending_reserve_bytes;

    if (next >= max) {
        next = min;
    }

    vmsvga_fifo[SVGA_FIFO_NEXT_CMD] = next;

    if (vmsvga_fifo[SVGA_FIFO_CAPABILITIES] & SVGA_FIFO_CAP_RESERVE) {
        vmsvga_fifo[SVGA_FIFO_RESERVED] = 0;
    }

    pending_reserve_bytes = 0;
    pending_reserve_pos = 0;
}

/*
 * Synchronously drain FIFO execution.
 */
void svga3d_fifo_sync(void) {
    if (!vmsvga_fifo) return;
    vmsvga_write_reg(SVGA_REG_SYNC, 1);
    while (vmsvga_read_reg(SVGA_REG_BUSY) != 0) {
        __asm__ volatile("pause");
    }
}

/* Context Management */
void svga3d_cmd_define_context(uint32_t cid) {
    SVGA3dCmdDefineContext *cmd = (SVGA3dCmdDefineContext *)svga3d_fifo_reserve(
        SVGA_3D_CMD_CONTEXT_DEFINE, sizeof(SVGA3dCmdDefineContext));
    if (!cmd) return;
    cmd->cid = cid;
    svga3d_fifo_commit();
}

void svga3d_cmd_destroy_context(uint32_t cid) {
    SVGA3dCmdDestroyContext *cmd = (SVGA3dCmdDestroyContext *)svga3d_fifo_reserve(
        SVGA_3D_CMD_CONTEXT_DESTROY, sizeof(SVGA3dCmdDestroyContext));
    if (!cmd) return;
    cmd->cid = cid;
    svga3d_fifo_commit();
}

/* Surface Management */
void svga3d_cmd_define_surface_v2(uint32_t sid, SVGA3dSurfaceFlags flags,
                                  SVGA3dSurfaceFormat format,
                                  uint32_t width, uint32_t height,
                                  uint32_t num_mips) {
    if (num_mips == 0) num_mips = 1;
    uint32_t payload = sizeof(SVGA3dCmdDefineSurface_v2) + num_mips * sizeof(SVGA3dSize);
    SVGA3dCmdDefineSurface_v2 *cmd = (SVGA3dCmdDefineSurface_v2 *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SURFACE_DEFINE_V2, payload);
    if (!cmd) return;

    cmd->sid = sid;
    cmd->surfaceFlags = flags;
    cmd->format = format;
    for (int i = 0; i < 6; i++) {
        cmd->face[i].numMipLevels = (i == 0) ? num_mips : 0;
    }
    cmd->multisampleCount = 0;
    cmd->autogenFilter = SVGA3D_TEX_FILTER_NONE;

    SVGA3dSize *sizes = (SVGA3dSize *)&cmd[1];
    uint32_t w = width;
    uint32_t h = height;
    for (uint32_t m = 0; m < num_mips; m++) {
        sizes[m].width = (w > 0) ? w : 1;
        sizes[m].height = (h > 0) ? h : 1;
        sizes[m].depth = 1;
        w >>= 1;
        h >>= 1;
    }

    svga3d_fifo_commit();
}

void svga3d_cmd_destroy_surface(uint32_t sid) {
    SVGA3dCmdDestroySurface *cmd = (SVGA3dCmdDestroySurface *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SURFACE_DESTROY, sizeof(SVGA3dCmdDestroySurface));
    if (!cmd) return;
    cmd->sid = sid;
    svga3d_fifo_commit();
}

void svga3d_cmd_surface_dma(uint32_t sid, uint32_t gmr_id, uint32_t offset,
                             uint32_t pitch,
                             SVGA3dTransferType transfer, uint32_t face, uint32_t mipmap,
                             uint32_t num_boxes, const SVGA3dCopyBox *boxes) {
    if (num_boxes > 0 && !boxes) return;
    uint32_t payload = sizeof(SVGA3dCmdSurfaceDMA) + num_boxes * sizeof(SVGA3dCopyBox);
    SVGA3dCmdSurfaceDMA *cmd = (SVGA3dCmdSurfaceDMA *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SURFACE_DMA, payload);
    if (!cmd) return;

    cmd->guest.ptr.gmrId = gmr_id;
    cmd->guest.ptr.offset = offset;
    cmd->guest.pitch = pitch;
    cmd->host.sid = sid;
    cmd->host.face = face;
    cmd->host.mipmap = mipmap;
    cmd->transfer = transfer;

    if (boxes && num_boxes > 0) {
        memcpy(&cmd[1], boxes, num_boxes * sizeof(SVGA3dCopyBox));
    }

    svga3d_fifo_commit();
}

void svga3d_cmd_surface_stretchblt(uint32_t src_sid, uint32_t dest_sid,
                                   const SVGA3dBox *src_box,
                                   const SVGA3dBox *dest_box,
                                   SVGA3dStretchBltMode mode) {
    if (!src_box || !dest_box) return;
    SVGA3dCmdSurfaceStretchBlt *cmd = (SVGA3dCmdSurfaceStretchBlt *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SURFACE_STRETCHBLT, sizeof(SVGA3dCmdSurfaceStretchBlt));
    if (!cmd) return;

    cmd->src.sid = src_sid;
    cmd->src.face = 0;
    cmd->src.mipmap = 0;

    cmd->dest.sid = dest_sid;
    cmd->dest.face = 0;
    cmd->dest.mipmap = 0;

    cmd->boxSrc = *src_box;
    cmd->boxDest = *dest_box;
    cmd->mode = mode;

    svga3d_fifo_commit();
}

/* Render State & Configuration */
void svga3d_cmd_set_render_target(uint32_t cid, SVGA3dRenderTargetType type,
                                   uint32_t sid, uint32_t face, uint32_t mipmap) {
    SVGA3dCmdSetRenderTarget *cmd = (SVGA3dCmdSetRenderTarget *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SETRENDERTARGET, sizeof(SVGA3dCmdSetRenderTarget));
    if (!cmd) return;

    cmd->cid = cid;
    cmd->type = type;
    cmd->sid = sid;
    cmd->face = face;
    cmd->mipmap = mipmap;

    svga3d_fifo_commit();
}

void svga3d_cmd_set_viewport(uint32_t cid, const SVGA3dRect *rect) {
    if (!rect) return;
    SVGA3dCmdSetViewport *cmd = (SVGA3dCmdSetViewport *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SETVIEWPORT, sizeof(SVGA3dCmdSetViewport));
    if (!cmd) return;

    cmd->cid = cid;
    cmd->rect = *rect;

    svga3d_fifo_commit();
}

void svga3d_cmd_set_scissor_rect(uint32_t cid, const SVGA3dRect *rect) {
    if (!rect) return;
    SVGA3dCmdSetScissorRect *cmd = (SVGA3dCmdSetScissorRect *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SETSCISSORRECT, sizeof(SVGA3dCmdSetScissorRect));
    if (!cmd) return;

    cmd->cid = cid;
    cmd->rect = *rect;

    svga3d_fifo_commit();
}

void svga3d_cmd_set_render_state(uint32_t cid, SVGA3dRenderStateName state, uint32_t value) {
    SVGA3dRenderState item;
    item.state = state;
    item.uintValue = value;
    svga3d_cmd_set_render_states(cid, 1, &item);
}

void svga3d_cmd_set_render_states(uint32_t cid, uint32_t count, const SVGA3dRenderState *states) {
    if (!states || count == 0) return;
    uint32_t payload = sizeof(SVGA3dCmdSetRenderState) + count * sizeof(SVGA3dRenderState);
    SVGA3dCmdSetRenderState *cmd = (SVGA3dCmdSetRenderState *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SETRENDERSTATE, payload);
    if (!cmd) return;

    cmd->cid = cid;
    memcpy(&cmd[1], states, count * sizeof(SVGA3dRenderState));

    svga3d_fifo_commit();
}

void svga3d_cmd_set_texture_state(uint32_t cid, uint32_t stage, SVGA3dTextureStateName name, uint32_t value) {
    uint32_t payload = sizeof(SVGA3dCmdSetTextureState) + sizeof(SVGA3dTextureState);
    SVGA3dCmdSetTextureState *cmd = (SVGA3dCmdSetTextureState *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SETTEXTURESTATE, payload);
    if (!cmd) return;

    cmd->cid = cid;
    SVGA3dTextureState *ts = (SVGA3dTextureState *)&cmd[1];
    ts->stage = stage;
    ts->name = name;
    ts->value = value;

    svga3d_fifo_commit();
}

/* Clear and Draw Operations */
void svga3d_cmd_clear(uint32_t cid, SVGA3dClearFlag flags, uint32_t color,
                       float depth, uint32_t stencil, uint32_t num_rects,
                       const SVGA3dRect *rects) {
    if (num_rects > 0 && !rects) return;
    uint32_t payload = sizeof(SVGA3dCmdClear) + num_rects * sizeof(SVGA3dRect);
    SVGA3dCmdClear *cmd = (SVGA3dCmdClear *)svga3d_fifo_reserve(
        SVGA_3D_CMD_CLEAR, payload);
    if (!cmd) return;

    cmd->cid = cid;
    cmd->clearFlag = flags;
    cmd->color = color;
    cmd->depth = depth;
    cmd->stencil = stencil;

    if (rects && num_rects > 0) {
        memcpy(&cmd[1], rects, num_rects * sizeof(SVGA3dRect));
    }

    svga3d_fifo_commit();
}

void svga3d_cmd_draw_primitives(uint32_t cid,
                                uint32_t num_vdecls, const SVGA3dVertexDecl *vdecls,
                                uint32_t num_ranges, const SVGA3dPrimitiveRange *ranges) {
    if ((num_vdecls > 0 && !vdecls) || (num_ranges > 0 && !ranges)) return;
    uint32_t payload = sizeof(SVGA3dCmdDrawPrimitives)
                     + num_vdecls * sizeof(SVGA3dVertexDecl)
                     + num_ranges * sizeof(SVGA3dPrimitiveRange);
    SVGA3dCmdDrawPrimitives *cmd = (SVGA3dCmdDrawPrimitives *)svga3d_fifo_reserve(
        SVGA_3D_CMD_DRAWPRIMITIVES, payload);
    if (!cmd) return;

    cmd->cid = cid;
    cmd->numVertexDecls = num_vdecls;
    cmd->numRanges = num_ranges;

    uint8_t *ptr = (uint8_t *)&cmd[1];
    if (vdecls && num_vdecls > 0) {
        memcpy(ptr, vdecls, num_vdecls * sizeof(SVGA3dVertexDecl));
        ptr += num_vdecls * sizeof(SVGA3dVertexDecl);
    }
    if (ranges && num_ranges > 0) {
        memcpy(ptr, ranges, num_ranges * sizeof(SVGA3dPrimitiveRange));
    }

    svga3d_fifo_commit();
}

/* Shaders */
void svga3d_cmd_define_shader(uint32_t cid, uint32_t shid, SVGA3dShaderType type,
                              const uint32_t *bytecode, uint32_t bytecode_len) {
    uint32_t payload = sizeof(SVGA3dCmdDefineShader) + bytecode_len;
    SVGA3dCmdDefineShader *cmd = (SVGA3dCmdDefineShader *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SHADER_DEFINE, payload);
    if (!cmd) return;

    cmd->cid = cid;
    cmd->shid = shid;
    cmd->type = type;

    if (bytecode && bytecode_len > 0) {
        memcpy(&cmd[1], bytecode, bytecode_len);
    }

    svga3d_fifo_commit();
}

void svga3d_cmd_destroy_shader(uint32_t cid, uint32_t shid, SVGA3dShaderType type) {
    SVGA3dCmdDestroyShader *cmd = (SVGA3dCmdDestroyShader *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SHADER_DESTROY, sizeof(SVGA3dCmdDestroyShader));
    if (!cmd) return;

    cmd->cid = cid;
    cmd->shid = shid;
    cmd->type = type;

    svga3d_fifo_commit();
}

void svga3d_cmd_set_shader(uint32_t cid, SVGA3dShaderType type, uint32_t shid) {
    SVGA3dCmdSetShader *cmd = (SVGA3dCmdSetShader *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SET_SHADER, sizeof(SVGA3dCmdSetShader));
    if (!cmd) return;

    cmd->cid = cid;
    cmd->type = type;
    cmd->shid = shid;

    svga3d_fifo_commit();
}

void svga3d_cmd_set_shader_const(uint32_t cid, uint32_t reg, SVGA3dShaderType type,
                                 const uint32_t *values) {
    SVGA3dCmdSetShaderConst *cmd = (SVGA3dCmdSetShaderConst *)svga3d_fifo_reserve(
        SVGA_3D_CMD_SET_SHADER_CONST, sizeof(SVGA3dCmdSetShaderConst));
    if (!cmd) return;

    cmd->cid = cid;
    cmd->reg = reg;
    cmd->type = type;
    if (values) {
        cmd->values[0] = values[0];
        cmd->values[1] = values[1];
        cmd->values[2] = values[2];
        cmd->values[3] = values[3];
    } else {
        memset(cmd->values, 0, sizeof(cmd->values));
    }

    svga3d_fifo_commit();
}

/* Present & Screen Blits */
void svga3d_cmd_present(uint32_t sid, uint32_t num_rects, const SVGA3dCopyRect *rects) {
    if (num_rects > 0 && !rects) return;
    uint32_t payload = sizeof(SVGA3dCmdPresent) + num_rects * sizeof(SVGA3dCopyRect);
    SVGA3dCmdPresent *cmd = (SVGA3dCmdPresent *)svga3d_fifo_reserve(
        SVGA_3D_CMD_PRESENT, payload);
    if (!cmd) return;

    cmd->sid = sid;
    if (rects && num_rects > 0) {
        memcpy(&cmd[1], rects, num_rects * sizeof(SVGA3dCopyRect));
    }

    svga3d_fifo_commit();
}

void svga3d_cmd_blit_surface_to_screen(uint32_t sid, const SVGA3dRect *src,
                                       const SVGASignedRect *dest, uint32_t screen_id) {
    if (!src || !dest) return;
    SVGA3dCmdBlitSurfaceToScreen *cmd = (SVGA3dCmdBlitSurfaceToScreen *)svga3d_fifo_reserve(
        SVGA_3D_CMD_BLIT_SURFACE_TO_SCREEN, sizeof(SVGA3dCmdBlitSurfaceToScreen));
    if (!cmd) return;

    cmd->srcImage.sid = sid;
    cmd->srcImage.face = 0;
    cmd->srcImage.mipmap = 0;
    cmd->srcRect = *src;
    cmd->destScreenId = screen_id;
    cmd->destRect = *dest;

    svga3d_fifo_commit();
}

/* Fence synchronization */
void svga3d_cmd_fence(uint32_t fence_id) {
    uint32_t *cmd = (uint32_t *)svga3d_fifo_reserve(SVGA_CMD_FENCE, sizeof(uint32_t));
    if (!cmd) return;
    *cmd = fence_id;
    svga3d_fifo_commit();
}
