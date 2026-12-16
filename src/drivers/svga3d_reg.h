#ifndef SVGA3D_REG_H
#define SVGA3D_REG_H

#include <stdint.h>

/*
 * PureOS VMSVGA 3D Protocol Definitions
 * Based on VMware SVGA II / SVGA3D Architecture Specification
 */

#define SVGA_MAGIC              0x900000U
#define SVGA_MAKE_ID(ver)       ((SVGA_MAGIC << 8) | (ver))

#define SVGA_VERSION_0          0
#define SVGA_ID_0               SVGA_MAKE_ID(SVGA_VERSION_0)
#define SVGA_VERSION_1          1
#define SVGA_ID_1               SVGA_MAKE_ID(SVGA_VERSION_1)
#define SVGA_VERSION_2          2
#define SVGA_ID_2               SVGA_MAKE_ID(SVGA_VERSION_2)
#define SVGA_VERSION_3          3
#define SVGA_ID_3               SVGA_MAKE_ID(SVGA_VERSION_3)

#define SVGA_ID_INVALID         ((uint32_t)-1)

/* Port offsets relative to BAR0 */
#define SVGA_INDEX_PORT         0x0
#define SVGA_VALUE_PORT         0x1
#define SVGA_BIOS_PORT          0x2
#define SVGA_IRQSTATUS_PORT     0x8

/* SVGA Device Registers */
enum {
    SVGA_REG_ID                         = 0,
    SVGA_REG_ENABLE                     = 1,
    SVGA_REG_WIDTH                      = 2,
    SVGA_REG_HEIGHT                     = 3,
    SVGA_REG_MAX_WIDTH                  = 4,
    SVGA_REG_MAX_HEIGHT                 = 5,
    SVGA_REG_DEPTH                      = 6,
    SVGA_REG_BITS_PER_PIXEL             = 7,
    SVGA_REG_BPP                        = 7,
    SVGA_REG_PSEUDOCOLOR                = 8,
    SVGA_REG_RED_MASK                   = 9,
    SVGA_REG_GREEN_MASK                 = 10,
    SVGA_REG_BLUE_MASK                  = 11,
    SVGA_REG_BYTES_PER_LINE             = 12,
    SVGA_REG_BPL                        = 12,
    SVGA_REG_FB_START                   = 13,
    SVGA_REG_FB_OFFSET                  = 14,
    SVGA_REG_VRAM_SIZE                  = 15,
    SVGA_REG_FB_SIZE                    = 16,
    SVGA_REG_CAPABILITIES               = 17,
    SVGA_REG_MEM_START                  = 18,
    SVGA_REG_MEM_SIZE                   = 19,
    SVGA_REG_CONFIG_DONE                = 20,
    SVGA_REG_SYNC                       = 21,
    SVGA_REG_BUSY                       = 22,
    SVGA_REG_GUEST_ID                   = 23,
    SVGA_REG_CURSOR_ID                  = 24,
    SVGA_REG_CURSOR_X                   = 25,
    SVGA_REG_CURSOR_Y                   = 26,
    SVGA_REG_CURSOR_ON                  = 27,
    SVGA_REG_HOST_BITS_PER_PIXEL        = 28,
    SVGA_REG_SCRATCH_SIZE               = 29,
    SVGA_REG_MEM_REGS                   = 30,
    SVGA_REG_NUM_DISPLAYS               = 31,
    SVGA_REG_PITCHLOCK                  = 32,
    SVGA_REG_IRQMASK                    = 33,
    SVGA_REG_NUM_GUEST_DISPLAYS         = 34,
    SVGA_REG_DISPLAY_ID                 = 35,
    SVGA_REG_DISPLAY_IS_PRIMARY         = 36,
    SVGA_REG_DISPLAY_POSITION_X         = 37,
    SVGA_REG_DISPLAY_POSITION_Y         = 38,
    SVGA_REG_DISPLAY_WIDTH              = 39,
    SVGA_REG_DISPLAY_HEIGHT             = 40,
    SVGA_REG_GMR_ID                     = 41,
    SVGA_REG_GMR_DESCRIPTOR             = 42,
    SVGA_REG_GMR_MAX_IDS                = 43,
    SVGA_REG_GMR_MAX_DESCRIPTOR_LENGTH  = 44,
    SVGA_REG_TRACES                     = 45,
    SVGA_REG_GMRS_MAX_PAGES             = 46,
    SVGA_REG_MEMORY_SIZE                = 47,
    SVGA_REG_COMMAND_LOW                = 48,
    SVGA_REG_COMMAND_HIGH               = 49,
    SVGA_REG_MAX_PRIMARY_MEM            = 50,
    SVGA_REG_SUGGESTED_GBOBJECT_MEM_SIZE_KB = 51,
    SVGA_REG_DEV_CAP_ALT                = 52,
    SVGA_REG_DEV_CAP                    = 55,
    SVGA_REG_DEV_CAP_RESULT             = 56,
    SVGA_REG_TOP                        = 57
};

/* Capability Bit Flags */
#define SVGA_CAP_NONE                   0x00000000
#define SVGA_CAP_RECT_COPY              0x00000002
#define SVGA_CAP_CURSOR                 0x00000020
#define SVGA_CAP_CURSOR_BYPASS          0x00000040
#define SVGA_CAP_CURSOR_BYPASS_2        0x00000080
#define SVGA_CAP_8BIT_EMULATION         0x00000100
#define SVGA_CAP_ALPHA_CURSOR           0x00000200
#define SVGA_CAP_3D                     0x00004000
#define SVGA_CAP_EXTENDED_FIFO          0x00008000
#define SVGA_CAP_MULTIMON               0x00010000
#define SVGA_CAP_PITCHLOCK              0x00020000
#define SVGA_CAP_IRQMASK                0x00040000
#define SVGA_CAP_DISPLAY_TOPOLOGY       0x00080000
#define SVGA_CAP_GMR                    0x00100000
#define SVGA_CAP_TRACES                 0x00200000
#define SVGA_CAP_GMR2                   0x00400000
#define SVGA_CAP_SCREEN_OBJECT_2        0x00800000

/* FIFO Registers (32-bit word offsets into BAR2) */
enum {
    SVGA_FIFO_MIN                       = 0,
    SVGA_FIFO_MAX                       = 1,
    SVGA_FIFO_NEXT_CMD                  = 2,
    SVGA_FIFO_STOP                      = 3,
    SVGA_FIFO_CAPABILITIES              = 4,
    SVGA_FIFO_FLAGS                     = 5,
    SVGA_FIFO_FENCE                     = 6,
    SVGA_FIFO_3D_HWVERSION              = 7,
    SVGA_FIFO_PITCHLOCK                 = 8,
    SVGA_FIFO_CURSOR_ON                 = 9,
    SVGA_FIFO_CURSOR_X                  = 10,
    SVGA_FIFO_CURSOR_Y                  = 11,
    SVGA_FIFO_CURSOR_COUNT              = 12,
    SVGA_FIFO_CURSOR_LAST_UPDATED       = 13,
    SVGA_FIFO_RESERVED                  = 14,
    SVGA_FIFO_CURSOR_SCREEN_ID          = 15,
    SVGA_FIFO_FENCE_GOAL                = 16,
    SVGA_FIFO_BUSY                      = 17,
    SVGA_FIFO_NUM_REGS                  = 18,
    SVGA_FIFO_GUEST_3D_HWVERSION        = 32,
    SVGA_FIFO_3D_CAPS                   = 33,
    SVGA_FIFO_3D_CAPS_LAST              = 288
};

/* FIFO Capabilities */
#define SVGA_FIFO_CAP_NONE              0
#define SVGA_FIFO_CAP_FENCE             (1 << 0)
#define SVGA_FIFO_CAP_ACCELFRONT        (1 << 1)
#define SVGA_FIFO_CAP_PITCHLOCK         (1 << 2)
#define SVGA_FIFO_CAP_RESERVE           (1 << 6)
#define SVGA_FIFO_CAP_SYNC              (1 << 7)
#define SVGA_FIFO_CAP_WAIT_FOR_SYNC     (1 << 8)
#define SVGA_FIFO_CAP_SCREEN_OBJECT     (1 << 9)
#define SVGA_FIFO_CAP_GMR2              (1 << 10)
#define SVGA_FIFO_CAP_3D_HWVERSION_REVISED (1 << 11)

/* 2D FIFO Commands */
#define SVGA_CMD_NOP                    0
#define SVGA_CMD_UPDATE                 1
#define SVGA_CMD_RECT_FILL              2
#define SVGA_CMD_RECT_COPY              3
#define SVGA_CMD_DEFINE_CURSOR          19
#define SVGA_CMD_DESTROY_CURSOR         20
#define SVGA_CMD_SET_CURSOR_STATE       21
#define SVGA_CMD_SET_CURSOR_SCANLINE    22
#define SVGA_CMD_DEFINE_ALPHA_CURSOR    22
#define SVGA_CMD_UPDATE_VERBOSE         25
#define SVGA_CMD_FRONT_ROP_FILL         29
#define SVGA_CMD_FENCE                  30
#define SVGA_CMD_ESCAPE                 33
#define SVGA_CMD_DEFINE_SCREEN          34
#define SVGA_CMD_DESTROY_SCREEN         35
#define SVGA_CMD_DEFINE_GMRFB           36
#define SVGA_CMD_BLIT_GMRFB_TO_SCREEN   37
#define SVGA_CMD_BLIT_SCREEN_TO_GMRFB   38
#define SVGA_CMD_ANNOTATION             39

/* 3D Hardware Versions */
#define SVGA3D_MAKE_HWVERSION(major, minor) (((major) << 16) | ((minor) & 0xFF))
typedef enum {
    SVGA3D_HWVERSION_WS5_RC1   = SVGA3D_MAKE_HWVERSION(0, 1),
    SVGA3D_HWVERSION_WS6_B1    = SVGA3D_MAKE_HWVERSION(1, 1),
    SVGA3D_HWVERSION_WS65_B1   = SVGA3D_MAKE_HWVERSION(2, 0),
    SVGA3D_HWVERSION_WS8_B1    = SVGA3D_MAKE_HWVERSION(2, 1),
    SVGA3D_HWVERSION_CURRENT   = SVGA3D_HWVERSION_WS8_B1,
} SVGA3dHardwareVersion;

/* 3D FIFO Command IDs (1040..1081) */
#define SVGA_3D_CMD_BASE                   1040

#define SVGA_3D_CMD_SURFACE_DEFINE         (SVGA_3D_CMD_BASE + 0)
#define SVGA_3D_CMD_SURFACE_DESTROY        (SVGA_3D_CMD_BASE + 1)
#define SVGA_3D_CMD_SURFACE_COPY           (SVGA_3D_CMD_BASE + 2)
#define SVGA_3D_CMD_SURFACE_STRETCHBLT     (SVGA_3D_CMD_BASE + 3)
#define SVGA_3D_CMD_SURFACE_DMA            (SVGA_3D_CMD_BASE + 4)
#define SVGA_3D_CMD_CONTEXT_DEFINE         (SVGA_3D_CMD_BASE + 5)
#define SVGA_3D_CMD_CONTEXT_DESTROY        (SVGA_3D_CMD_BASE + 6)
#define SVGA_3D_CMD_SETTRANSFORM           (SVGA_3D_CMD_BASE + 7)
#define SVGA_3D_CMD_SETZRANGE              (SVGA_3D_CMD_BASE + 8)
#define SVGA_3D_CMD_SETRENDERSTATE         (SVGA_3D_CMD_BASE + 9)
#define SVGA_3D_CMD_SETRENDERTARGET        (SVGA_3D_CMD_BASE + 10)
#define SVGA_3D_CMD_SETTEXTURESTATE        (SVGA_3D_CMD_BASE + 11)
#define SVGA_3D_CMD_SETMATERIAL            (SVGA_3D_CMD_BASE + 12)
#define SVGA_3D_CMD_SETLIGHTDATA           (SVGA_3D_CMD_BASE + 13)
#define SVGA_3D_CMD_SETLIGHTENABLED        (SVGA_3D_CMD_BASE + 14)
#define SVGA_3D_CMD_SETVIEWPORT            (SVGA_3D_CMD_BASE + 15)
#define SVGA_3D_CMD_SETCLIPPLANE           (SVGA_3D_CMD_BASE + 16)
#define SVGA_3D_CMD_CLEAR                  (SVGA_3D_CMD_BASE + 17)
#define SVGA_3D_CMD_PRESENT                (SVGA_3D_CMD_BASE + 18)
#define SVGA_3D_CMD_SHADER_DEFINE          (SVGA_3D_CMD_BASE + 19)
#define SVGA_3D_CMD_SHADER_DESTROY         (SVGA_3D_CMD_BASE + 20)
#define SVGA_3D_CMD_SET_SHADER             (SVGA_3D_CMD_BASE + 21)
#define SVGA_3D_CMD_SET_SHADER_CONST       (SVGA_3D_CMD_BASE + 22)
#define SVGA_3D_CMD_DRAWPRIMITIVES         (SVGA_3D_CMD_BASE + 23)
#define SVGA_3D_CMD_SETSCISSORRECT         (SVGA_3D_CMD_BASE + 24)
#define SVGA_3D_CMD_BEGIN_QUERY            (SVGA_3D_CMD_BASE + 25)
#define SVGA_3D_CMD_END_QUERY              (SVGA_3D_CMD_BASE + 26)
#define SVGA_3D_CMD_WAIT_FOR_QUERY         (SVGA_3D_CMD_BASE + 27)
#define SVGA_3D_CMD_PRESENT_READBACK       (SVGA_3D_CMD_BASE + 28)
#define SVGA_3D_CMD_BLIT_SURFACE_TO_SCREEN (SVGA_3D_CMD_BASE + 29)
#define SVGA_3D_CMD_SURFACE_DEFINE_V2      (SVGA_3D_CMD_BASE + 30)
#define SVGA_3D_CMD_GENERATE_MIPMAPS       (SVGA_3D_CMD_BASE + 31)
#define SVGA_3D_CMD_ACTIVATE_SURFACE       (SVGA_3D_CMD_BASE + 40)
#define SVGA_3D_CMD_DEACTIVATE_SURFACE     (SVGA_3D_CMD_BASE + 41)

/* Generic types */
typedef uint32_t SVGA3dBool;
#define SVGA3D_NUM_CLIPPLANES                   6
#define SVGA3D_MAX_SIMULTANEOUS_RENDER_TARGETS  8
#define SVGA3D_MAX_CONTEXT_IDS                  256
#define SVGA3D_MAX_SURFACE_IDS                  (32 * 1024)
#define SVGA3D_MAX_SURFACE_FACES                6
#define SVGA3D_MAX_VERTEX_ARRAYS                32
#define SVGA3D_INVALID_ID                       ((uint32_t)-1)

/* GMR IDs */
#define SVGA_GMR_NULL                           ((uint32_t)-1)
#define SVGA_GMR_FRAMEBUFFER                    ((uint32_t)-2)

/* Surface Formats */
typedef enum SVGA3dSurfaceFormat {
    SVGA3D_FORMAT_INVALID      = 0,
    SVGA3D_X8R8G8B8            = 1,
    SVGA3D_A8R8G8B8            = 2,
    SVGA3D_R5G6B5              = 3,
    SVGA3D_X1R5G5B5            = 4,
    SVGA3D_A1R5G5B5            = 5,
    SVGA3D_A4R4G4B4            = 6,
    SVGA3D_Z_D32               = 7,
    SVGA3D_Z_D16               = 8,
    SVGA3D_Z_D24S8             = 9,
    SVGA3D_Z_D15S1             = 10,
    SVGA3D_LUMINANCE8          = 11,
    SVGA3D_LUMINANCE4_ALPHA4   = 12,
    SVGA3D_LUMINANCE16         = 13,
    SVGA3D_LUMINANCE8_ALPHA8   = 14,
    SVGA3D_DXT1                = 15,
    SVGA3D_DXT2                = 16,
    SVGA3D_DXT3                = 17,
    SVGA3D_DXT4                = 18,
    SVGA3D_DXT5                = 19,
    SVGA3D_BUMPU8V8            = 20,
    SVGA3D_ARGB_S10E5          = 24,
    SVGA3D_ARGB_S23E8          = 25,
    SVGA3D_A2R10G10B10         = 26,
    SVGA3D_ALPHA8              = 32,
    SVGA3D_R_S10E5             = 33,
    SVGA3D_R_S23E8             = 34,
    SVGA3D_RG_S10E5            = 35,
    SVGA3D_RG_S23E8            = 36,
    SVGA3D_BUFFER              = 37,
    SVGA3D_Z_D24X8             = 38,
    SVGA3D_G16R16              = 40,
    SVGA3D_A16B16G16R16        = 41,
    SVGA3D_UYVY                = 42,
    SVGA3D_YUY2                = 43,
    SVGA3D_NV12                = 44,
    SVGA3D_AYUV                = 45,
    SVGA3D_BC4_UNORM           = 108,
    SVGA3D_BC5_UNORM           = 111,
    SVGA3D_FORMAT_MAX
} SVGA3dSurfaceFormat;

/* Surface Flags */
typedef enum {
    SVGA3D_SURFACE_CUBEMAP            = (1 << 0),
    SVGA3D_SURFACE_HINT_STATIC        = (1 << 1),
    SVGA3D_SURFACE_HINT_DYNAMIC       = (1 << 2),
    SVGA3D_SURFACE_HINT_INDEXBUFFER   = (1 << 3),
    SVGA3D_SURFACE_HINT_VERTEXBUFFER  = (1 << 4),
    SVGA3D_SURFACE_HINT_TEXTURE       = (1 << 5),
    SVGA3D_SURFACE_HINT_RENDERTARGET  = (1 << 6),
    SVGA3D_SURFACE_HINT_DEPTHSTENCIL  = (1 << 7),
    SVGA3D_SURFACE_HINT_WRITEONLY     = (1 << 8),
    SVGA3D_SURFACE_MASKABLE_ANTIALIAS = (1 << 9),
    SVGA3D_SURFACE_AUTOGENMIPMAPS     = (1 << 10),
} SVGA3dSurfaceFlags;

/* Surface Format Operations (from DEVCAP queries) */
typedef enum {
    SVGA3DFORMAT_OP_TEXTURE                     = 0x00000001,
    SVGA3DFORMAT_OP_VOLUMETEXTURE               = 0x00000002,
    SVGA3DFORMAT_OP_CUBETEXTURE                 = 0x00000004,
    SVGA3DFORMAT_OP_OFFSCREEN_RENDERTARGET      = 0x00000008,
    SVGA3DFORMAT_OP_SAME_FORMAT_RENDERTARGET    = 0x00000010,
    SVGA3DFORMAT_OP_ZSTENCIL                    = 0x00000040,
    SVGA3DFORMAT_OP_DISPLAYMODE                 = 0x00000400,
    SVGA3DFORMAT_OP_3DACCELERATION              = 0x00000800,
} SVGA3dFormatOp;

/* Device Capability IDs */
typedef enum SVGA3dDevcap {
    SVGA3D_DEVCAP_3D                           = 0,
    SVGA3D_DEVCAP_MAX_TEXTURES                 = 1,
    SVGA3D_DEVCAP_MAX_TEXTURE_DIMENSION        = 2,
    SVGA3D_DEVCAP_MAX_VOLUME_TEXTURE_DIMENSION = 3,
    SVGA3D_DEVCAP_MAX_TEXTURE_REPEAT           = 4,
    SVGA3D_DEVCAP_MAX_SIMULTANEOUS_RENDER_TARGETS = 5,
    SVGA3D_DEVCAP_MAX_POINTSPRITES             = 6,
    SVGA3D_DEVCAP_MAX_VERTEX_ATTRIBS           = 8,
    SVGA3D_DEVCAP_MAX_VERTEX_SHADER_INSTRUCTIONS = 9,
    SVGA3D_DEVCAP_MAX_FRAGMENT_SHADER_INSTRUCTIONS = 10,
    SVGA3D_DEVCAP_MAX_TEXTURE_COORDS           = 11,
    /* Per-format capability = 128 + format */
    SVGA3D_DEVCAP_SURFACEFMT_X8R8G8B8          = 128 + 1,
    SVGA3D_DEVCAP_SURFACEFMT_A8R8G8B8          = 128 + 2,
} SVGA3dDevcap;

/* Clear Flags */
typedef enum {
    SVGA3D_CLEAR_COLOR   = 0x00000001,
    SVGA3D_CLEAR_DEPTH   = 0x00000002,
    SVGA3D_CLEAR_STENCIL = 0x00000004
} SVGA3dClearFlag;

/* Render Target Types */
typedef enum {
    SVGA3D_RT_DEPTH   = 0,
    SVGA3D_RT_STENCIL = 1,
    SVGA3D_RT_COLOR0  = 2,
    SVGA3D_RT_COLOR1  = 3,
    SVGA3D_RT_COLOR2  = 4,
    SVGA3D_RT_COLOR3  = 5,
    SVGA3D_RT_COLOR4  = 6,
    SVGA3D_RT_COLOR5  = 7,
    SVGA3D_RT_COLOR6  = 8,
    SVGA3D_RT_COLOR7  = 9,
    SVGA3D_RT_MAX,
    SVGA3D_RT_INVALID = ((uint32_t)-1)
} SVGA3dRenderTargetType;

/* Transfer Types */
typedef enum {
    SVGA3D_WRITE_HOST_VRAM = 1,
    SVGA3D_READ_HOST_VRAM  = 2
} SVGA3dTransferType;

/* Shader Types */
typedef enum {
    SVGA3D_SHADERTYPE_VS = 1,
    SVGA3D_SHADERTYPE_PS = 2
} SVGA3dShaderType;

typedef enum {
    SVGA3D_CONST_TYPE_FLOAT = 1,
    SVGA3D_CONST_TYPE_INT   = 2,
    SVGA3D_CONST_TYPE_BOOL  = 3
} SVGA3dShaderConstType;

/* Texture Filters */
typedef enum {
    SVGA3D_TEX_FILTER_NONE    = 0,
    SVGA3D_TEX_FILTER_POINT   = 1,
    SVGA3D_TEX_FILTER_LINEAR  = 2,
    SVGA3D_TEX_FILTER_ANISOTROPIC = 3
} SVGA3dTextureFilter;

/* Primitive Types */
typedef enum {
    SVGA3D_PRIMITIVE_POINTLIST     = 1,
    SVGA3D_PRIMITIVE_LINELIST      = 2,
    SVGA3D_PRIMITIVE_LINESTRIP     = 3,
    SVGA3D_PRIMITIVE_TRIANGLELIST  = 4,
    SVGA3D_PRIMITIVE_TRIANGLESTRIP = 5,
    SVGA3D_PRIMITIVE_TRIANGLEFAN   = 6
} SVGA3dPrimitiveType;

/* Vertex Decl Types and Usages */
typedef enum {
    SVGA3D_DECLTYPE_FLOAT1    = 0,
    SVGA3D_DECLTYPE_FLOAT2    = 1,
    SVGA3D_DECLTYPE_FLOAT3    = 2,
    SVGA3D_DECLTYPE_FLOAT4    = 3,
    SVGA3D_DECLTYPE_D3DCOLOR  = 4,
    SVGA3D_DECLTYPE_UBYTE4    = 5,
    SVGA3D_DECLTYPE_SHORT2    = 6,
    SVGA3D_DECLTYPE_SHORT4    = 7,
    SVGA3D_DECLTYPE_UBYTE4N   = 8,
    SVGA3D_DECLTYPE_SHORT2N   = 9,
    SVGA3D_DECLTYPE_SHORT4N   = 10,
    SVGA3D_DECLTYPE_FLOAT16_2 = 15,
    SVGA3D_DECLTYPE_FLOAT16_4 = 16
} SVGA3dDeclType;

typedef enum {
    SVGA3D_DECLUSAGE_POSITION     = 0,
    SVGA3D_DECLUSAGE_BLENDWEIGHT  = 1,
    SVGA3D_DECLUSAGE_BLENDINDICES = 2,
    SVGA3D_DECLUSAGE_NORMAL       = 3,
    SVGA3D_DECLUSAGE_PSIZE        = 4,
    SVGA3D_DECLUSAGE_TEXCOORD     = 5,
    SVGA3D_DECLUSAGE_TANGENT      = 6,
    SVGA3D_DECLUSAGE_BINORMAL     = 7,
    SVGA3D_DECLUSAGE_TESSFACTOR   = 8,
    SVGA3D_DECLUSAGE_COLOR        = 10
} SVGA3dDeclUsage;

/* Render State Names */
typedef enum {
    SVGA3D_RS_INVALID                   = 0,
    SVGA3D_RS_ZENABLE                   = 1,
    SVGA3D_RS_ZWRITEENABLE              = 2,
    SVGA3D_RS_ALPHATESTENABLE           = 3,
    SVGA3D_RS_DITHERENABLE              = 4,
    SVGA3D_RS_BLENDENABLE               = 5,
    SVGA3D_RS_FOGENABLE                 = 6,
    SVGA3D_RS_SPECULARENABLE            = 7,
    SVGA3D_RS_STENCILENABLE             = 8,
    SVGA3D_RS_LIGHTINGENABLE            = 9,
    SVGA3D_RS_NORMALIZENORMALS          = 10,
    SVGA3D_RS_POINTSPRITEENABLE         = 11,
    SVGA3D_RS_POINTSCALEENABLE          = 12,
    SVGA3D_RS_STENCILREF                = 13,
    SVGA3D_RS_STENCILMASK               = 14,
    SVGA3D_RS_STENCILWRITEMASK          = 15,
    SVGA3D_RS_FILLMODE                  = 29,
    SVGA3D_RS_SHADEMODE                 = 30,
    SVGA3D_RS_SRCBLEND                  = 32,
    SVGA3D_RS_DSTBLEND                  = 33,
    SVGA3D_RS_CULLMODE                  = 35,
    SVGA3D_RS_ZFUNC                     = 36,
    SVGA3D_RS_ALPHAFUNC                 = 37,
    SVGA3D_RS_STENCILFUNC               = 38,
    SVGA3D_RS_STENCILFAIL               = 39,
    SVGA3D_RS_STENCILZFAIL              = 40,
    SVGA3D_RS_STENCILPASS               = 41,
    SVGA3D_RS_ALPHAREF                  = 42,
    SVGA3D_RS_COLORWRITEENABLE          = 47,
    SVGA3D_RS_SCISSORTESTENABLE         = 55,
    SVGA3D_RS_BLENDCOLOR                = 56,
} SVGA3dRenderStateName;

/* Blend Ops */
typedef enum {
    SVGA3D_BLENDOP_ZERO             = 1,
    SVGA3D_BLENDOP_ONE              = 2,
    SVGA3D_BLENDOP_SRCCOLOR         = 3,
    SVGA3D_BLENDOP_INVSRCCOLOR      = 4,
    SVGA3D_BLENDOP_SRCALPHA         = 5,
    SVGA3D_BLENDOP_INVSRCALPHA      = 6,
    SVGA3D_BLENDOP_DESTALPHA        = 7,
    SVGA3D_BLENDOP_INVDESTALPHA     = 8,
    SVGA3D_BLENDOP_DESTCOLOR        = 9,
    SVGA3D_BLENDOP_INVDESTCOLOR     = 10
} SVGA3dBlendOp;

/* Comparison Functions */
typedef enum {
    SVGA3D_CMP_NEVER                = 1,
    SVGA3D_CMP_LESS                 = 2,
    SVGA3D_CMP_EQUAL                = 3,
    SVGA3D_CMP_LESSEQUAL            = 4,
    SVGA3D_CMP_GREATER              = 5,
    SVGA3D_CMP_NOTEQUAL             = 6,
    SVGA3D_CMP_GREATEREQUAL         = 7,
    SVGA3D_CMP_ALWAYS               = 8
} SVGA3dCmpFunc;

/* Texture State Names */
typedef enum {
    SVGA3D_TS_INVALID               = 0,
    SVGA3D_TS_COLOROP               = 1,
    SVGA3D_TS_COLORARG1             = 2,
    SVGA3D_TS_COLORARG2             = 3,
    SVGA3D_TS_ALPHAOP               = 4,
    SVGA3D_TS_ALPHAARG1             = 5,
    SVGA3D_TS_ALPHAARG2             = 6,
    SVGA3D_TS_TEXTURETRANSFORMSFLAGS= 24,
    SVGA3D_TS_ADDRESS               = 100,
    SVGA3D_TS_ADDRESS_U             = 101,
    SVGA3D_TS_ADDRESS_V             = 102,
    SVGA3D_TS_ADDRESS_W             = 103,
    SVGA3D_TS_BORDERCOLOR           = 104,
    SVGA3D_TS_MAGFILTER             = 105,
    SVGA3D_TS_MINFILTER             = 106,
    SVGA3D_TS_MIPFILTER             = 107
} SVGA3dTextureStateName;

/* Basic Geometric Structures */
typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
} SVGA3dSize;

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
} SVGA3dRect;

typedef struct {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} SVGASignedRect;

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
    uint32_t srcx;
    uint32_t srcy;
} SVGA3dCopyRect;

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t z;
    uint32_t w;
    uint32_t h;
    uint32_t d;
    uint32_t srcx;
    uint32_t srcy;
    uint32_t srcz;
} SVGA3dCopyBox;

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t z;
    uint32_t w;
    uint32_t h;
    uint32_t d;
} SVGA3dBox;

typedef enum {
    SVGA3D_STRETCH_BLT_MODE_POINT  = 0,
    SVGA3D_STRETCH_BLT_MODE_LINEAR = 1,
    SVGA3D_STRETCH_BLT_MODE_MAX
} SVGA3dStretchBltMode;

typedef struct {
    uint32_t numMipLevels;
} SVGA3dSurfaceFace;

typedef struct {
    uint32_t sid;
    uint32_t face;
    uint32_t mipmap;
} SVGA3dSurfaceImageId;

/* Guest Memory Pointers */
typedef struct {
    uint32_t gmrId;
    uint32_t offset;
} SVGAGuestPtr;

typedef struct {
    uint32_t ppn;
    uint32_t numPages;
} SVGAGuestMemDescriptor;

/* Command Header (8 bytes, precedes all 3D commands) */
typedef struct {
    uint32_t id;
    uint32_t size;  /* Size of payload in bytes (excluding header) */
} SVGA3dCmdHeader;

/* Command Payload Structures */

/* Context Define & Destroy */
typedef struct {
    uint32_t cid;
} SVGA3dCmdDefineContext;

typedef struct {
    uint32_t cid;
} SVGA3dCmdDestroyContext;

/* Surface Define V1 */
typedef struct {
    uint32_t sid;
    SVGA3dSurfaceFlags surfaceFlags;
    SVGA3dSurfaceFormat format;
    SVGA3dSurfaceFace face[6];
    /* Followed immediately by array of SVGA3dSize */
} SVGA3dCmdDefineSurface;

/* Surface Define V2 */
typedef struct {
    uint32_t sid;
    SVGA3dSurfaceFlags surfaceFlags;
    SVGA3dSurfaceFormat format;
    SVGA3dSurfaceFace face[6];
    uint32_t multisampleCount;
    SVGA3dTextureFilter autogenFilter;
    /* Followed immediately by array of SVGA3dSize */
} SVGA3dCmdDefineSurface_v2;

/* Surface Destroy */
typedef struct {
    uint32_t sid;
} SVGA3dCmdDestroySurface;

/* Guest Image (Guest pointer + pitch) */
typedef struct {
    SVGAGuestPtr ptr;
    uint32_t pitch;
} SVGA3dGuestImage;

/* Surface DMA */
typedef struct {
    SVGA3dGuestImage guest;
    SVGA3dSurfaceImageId host;
    SVGA3dTransferType transfer;
    /* Followed immediately by array of SVGA3dCopyBox */
} SVGA3dCmdSurfaceDMA;

/* Surface Stretch Blt */
typedef struct {
    SVGA3dSurfaceImageId src;
    SVGA3dSurfaceImageId dest;
    SVGA3dBox boxSrc;
    SVGA3dBox boxDest;
    SVGA3dStretchBltMode mode;
} SVGA3dCmdSurfaceStretchBlt;

/* Clear */
typedef struct {
    uint32_t cid;
    SVGA3dClearFlag clearFlag;
    uint32_t color;
    float depth;
    uint32_t stencil;
    /* Followed immediately by array of SVGA3dRect */
} SVGA3dCmdClear;

/* Set Render Target */
typedef struct {
    uint32_t cid;
    SVGA3dRenderTargetType type;
    uint32_t sid;
    uint32_t face;
    uint32_t mipmap;
} SVGA3dCmdSetRenderTarget;

/* Set Viewport */
typedef struct {
    uint32_t cid;
    SVGA3dRect rect;
} SVGA3dCmdSetViewport;

/* Set Scissor Rect */
typedef struct {
    uint32_t cid;
    SVGA3dRect rect;
} SVGA3dCmdSetScissorRect;

/* Render State Item & Command */
typedef struct {
    SVGA3dRenderStateName state;
    union {
        uint32_t uintValue;
        float floatValue;
    };
} SVGA3dRenderState;

typedef struct {
    uint32_t cid;
    /* Followed by SVGA3dRenderState array */
} SVGA3dCmdSetRenderState;

/* Texture State Item & Command */
typedef struct {
    uint32_t stage;
    SVGA3dTextureStateName name;
    uint32_t value;
} SVGA3dTextureState;

typedef struct {
    uint32_t cid;
    /* Followed by SVGA3dTextureState array */
} SVGA3dCmdSetTextureState;

/* Vertex Declaration & Primitive Ranges */
typedef struct {
    uint32_t stream;
    uint32_t offset;
    SVGA3dDeclType type;
    SVGA3dDeclUsage usage;
    uint32_t usageIndex;
} SVGA3dVertexDecl;

typedef struct {
    uint32_t primitiveType;
    uint32_t primitiveCount;
    uint32_t startIndex;
    uint32_t indexBias;
} SVGA3dPrimitiveRange;

typedef struct {
    uint32_t cid;
    uint32_t numVertexDecls;
    uint32_t numRanges;
    /* Followed by SVGA3dVertexDecl[numVertexDecls] */
    /* Followed by SVGA3dPrimitiveRange[numRanges] */
} SVGA3dCmdDrawPrimitives;

/* Shader Commands */
typedef struct {
    uint32_t cid;
    uint32_t shid;
    SVGA3dShaderType type;
    /* Followed by bytecode */
} SVGA3dCmdDefineShader;

typedef struct {
    uint32_t cid;
    SVGA3dShaderType type;
    uint32_t shid;
} SVGA3dCmdSetShader;

typedef struct {
    uint32_t cid;
    uint32_t reg;
    SVGA3dShaderType type;
    uint32_t values[4];
} SVGA3dCmdSetShaderConst;

typedef struct {
    uint32_t cid;
    uint32_t shid;
    SVGA3dShaderType type;
} SVGA3dCmdDestroyShader;

/* Present */
typedef struct {
    uint32_t sid;
    /* Followed by array of SVGA3dCopyRect */
} SVGA3dCmdPresent;

/* Blit Surface to Screen */
typedef struct {
    SVGA3dSurfaceImageId srcImage;
    SVGA3dRect srcRect;
    uint32_t destScreenId;
    SVGASignedRect destRect;
    /* Followed by optional clip rects */
} SVGA3dCmdBlitSurfaceToScreen;

/* Fence Command */
typedef struct {
    uint32_t fence;
} SVGAFifoCmdFence;

#endif /* SVGA3D_REG_H */
