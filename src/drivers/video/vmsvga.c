#include "vmsvga.h"
#include "svga3d_reg.h"
#include "svga3d.h"
#include "vmsvga3d.h"
#include "../bus/pci.h"
#include "../bus/ports.h"
#include "../../kernel/hal/gfx_device.h"
#include "../../kernel/hal/paging.h"

extern void print_serial(const char *str);
extern void k_itoa_hex(uint32_t value, char *str);

#define SVGA_PCI_VENDOR 0x15AD
#define SVGA_PCI_DEVICE 0x0405

uint16_t vmsvga_io_base = 0;
uint32_t vmsvga_fb_base = 0;
uint32_t vmsvga_fb_size = 0;
static uint32_t vmsvga_fb_phys = 0;
static uint32_t *vmsvga_fb_virt = 0;
static uint32_t vmsvga_fifo_base = 0;
volatile uint32_t *vmsvga_fifo = 0;
int vmsvga_has_3d = 0;

static graphics_device_t vmsvga_dev;

// Forward declarations for hardware cursor ops
static void vmsvga_set_cursor_pos(int x, int y);
static void vmsvga_set_cursor_visible(int visible);
static void vmsvga_set_cursor_shape(int type);
static void vmsvga_init_hw_cursor(uint32_t caps);

void vmsvga_write_reg(uint32_t index, uint32_t value) {
    outl(vmsvga_io_base + 0, index);
    outl(vmsvga_io_base + 1, value);
}

uint32_t vmsvga_read_reg(uint32_t index) {
    outl(vmsvga_io_base + 0, index);
    return inl(vmsvga_io_base + 1);
}

static void vmsvga_sync(void) {
    vmsvga_write_reg(SVGA_REG_SYNC, 1);
    while (vmsvga_read_reg(SVGA_REG_BUSY));
}

static void vmsvga_write_fifo(uint32_t value) {
    if (!vmsvga_fifo) return;
    
    uint32_t next = vmsvga_fifo[SVGA_FIFO_NEXT_CMD];
    uint32_t max = vmsvga_fifo[SVGA_FIFO_MAX];
    uint32_t min = vmsvga_fifo[SVGA_FIFO_MIN];
    uint32_t stop = vmsvga_fifo[SVGA_FIFO_STOP];

    // Wait if FIFO is full
    uint32_t next_next = next + sizeof(uint32_t);
    if (next_next >= max) next_next = min;
    while (next_next == stop) {
        stop = vmsvga_fifo[SVGA_FIFO_STOP];
        __asm__ volatile("pause");
    }
    
    vmsvga_fifo[next / 4] = value;
    vmsvga_fifo[SVGA_FIFO_NEXT_CMD] = next_next;
}

#define MAX_VMSVGA_DIRTY 64
static int vmsvga_dirty_count = 0;
static int vmsvga_dirty_x[MAX_VMSVGA_DIRTY];
static int vmsvga_dirty_y[MAX_VMSVGA_DIRTY];
static int vmsvga_dirty_w[MAX_VMSVGA_DIRTY];
static int vmsvga_dirty_h[MAX_VMSVGA_DIRTY];

static void vmsvga_flip(void) {
    if (vmsvga_dev.has_triple_buffer) {
        if (vmsvga_dirty_count == 0 || vmsvga_dirty_count > MAX_VMSVGA_DIRTY) {
            vmsvga_write_fifo(SVGA_CMD_UPDATE);
            vmsvga_write_fifo(0);
            vmsvga_write_fifo(0);
            vmsvga_write_fifo(vmsvga_dev.width);
            vmsvga_write_fifo(vmsvga_dev.height);
        } else {
            for (int i = 0; i < vmsvga_dirty_count; i++) {
                vmsvga_write_fifo(SVGA_CMD_UPDATE);
                vmsvga_write_fifo(vmsvga_dirty_x[i]);
                vmsvga_write_fifo(vmsvga_dirty_y[i]);
                vmsvga_write_fifo(vmsvga_dirty_w[i]);
                vmsvga_write_fifo(vmsvga_dirty_h[i]);
            }
        }
        vmsvga_dirty_count = 0;
    }
}

static uint32_t* vmsvga_get_render_buffer(void) {
    return vmsvga_fb_virt ? vmsvga_fb_virt : (uint32_t*)(uintptr_t)vmsvga_fb_base;
}

static void vmsvga_update_rect(int x, int y, int w, int h) {
    if (vmsvga_dev.has_triple_buffer) {
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (x + w > vmsvga_dev.width) w = vmsvga_dev.width - x;
        if (y + h > vmsvga_dev.height) h = vmsvga_dev.height - y;
        if (w <= 0 || h <= 0) return;

        if (vmsvga_dirty_count < MAX_VMSVGA_DIRTY) {
            vmsvga_dirty_x[vmsvga_dirty_count] = x;
            vmsvga_dirty_y[vmsvga_dirty_count] = y;
            vmsvga_dirty_w[vmsvga_dirty_count] = w;
            vmsvga_dirty_h[vmsvga_dirty_count] = h;
            vmsvga_dirty_count++;
        } else {
            vmsvga_dirty_count = MAX_VMSVGA_DIRTY + 1; // trigger full update
        }
    }
}

static void vmsvga_fill_rect(int x, int y, int w, int h, uint32_t color) {
    if (vmsvga_dev.has_triple_buffer) {
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (x + w > vmsvga_dev.width) w = vmsvga_dev.width - x;
        if (y + h > vmsvga_dev.height) h = vmsvga_dev.height - y;
        if (w <= 0 || h <= 0) return;

        vmsvga_write_fifo(SVGA_CMD_RECT_FILL);
        vmsvga_write_fifo(color);
        vmsvga_write_fifo(x);
        vmsvga_write_fifo(y);
        vmsvga_write_fifo(w);
        vmsvga_write_fifo(h);
        vmsvga_update_rect(x, y, w, h);
    }
}

static void vmsvga_copy_rect(int src_x, int src_y, int dest_x, int dest_y, int w, int h) {
    if (vmsvga_dev.has_triple_buffer) {
        extern int screen_pitch;
        int max_h = (screen_pitch > 0) ? (int)(vmsvga_fb_size / screen_pitch) : vmsvga_dev.height;
        if (dest_x < 0) { w += dest_x; src_x -= dest_x; dest_x = 0; }
        if (dest_y < 0) { h += dest_y; src_y -= dest_y; dest_y = 0; }
        if (dest_x + w > vmsvga_dev.width) w = vmsvga_dev.width - dest_x;
        if (dest_y + h > max_h) h = max_h - dest_y;
        if (w <= 0 || h <= 0) return;

        vmsvga_write_fifo(SVGA_CMD_RECT_COPY);
        vmsvga_write_fifo(src_x);
        vmsvga_write_fifo(src_y);
        vmsvga_write_fifo(dest_x);
        vmsvga_write_fifo(dest_y);
        vmsvga_write_fifo(w);
        vmsvga_write_fifo(h);
        vmsvga_update_rect(dest_x, dest_y, w, h);
    }
}

/* Forward declarations for HAL adapter callbacks */
static uint32_t vmsvga_hal_create_surface_3d(int w, int h, int format) {
    return vmsvga3d_create_surface((uint32_t)w, (uint32_t)h, (SVGA3dSurfaceFormat)format,
                                  SVGA3D_SURFACE_HINT_RENDERTARGET | SVGA3D_SURFACE_HINT_TEXTURE);
}

static void vmsvga_hal_upload_surface_3d(uint32_t sid, void *data, int pitch) {
    // Resolve actual surface dimensions from the driver's surface table.
    // Previously this used vmsvga_dev.width/height (screen dimensions), which
    // caused heap OOB reads for surfaces smaller than screen and cropped
    // uploads for surfaces larger than screen.
    uint32_t w = 0, h = 0;
    if (vmsvga3d_get_surface_size(sid, &w, &h) == 0 && w > 0 && h > 0) {
        vmsvga3d_upload_surface(sid, data, (uint32_t)pitch, w, h);
    }
}

static void vmsvga_hal_clear_surface_3d(uint32_t sid, uint32_t color) {
    vmsvga3d_clear_surface(0, sid, color);
}

static void vmsvga_hal_upload_surface_subrect_3d(uint32_t sid, const void *data, int pitch,
                                                  int x, int y, int w, int h) {
    vmsvga3d_upload_surface_subrect(sid, data, pitch, x, y, w, h);
}

static void vmsvga_hal_present_surface_subrect_3d(uint32_t sid, int x, int y, int w, int h) {
    vmsvga3d_present_surface_subrect(sid, x, y, w, h);
}

static void vmsvga_hal_fence_3d(uint32_t fence_id) {
    vmsvga3d_fence(fence_id);
}

static uint32_t vmsvga_hal_next_fence_3d(void) {
    return vmsvga3d_next_fence();
}

static void vmsvga_hal_wait_fence_3d(uint32_t fence_id) {
    vmsvga3d_wait_fence(fence_id);
}

void vmsvga_init(void) {
    print_serial("VMSVGA: Scanning for VMware SVGA II (0x15AD:0x0405)...\n");
    uint8_t bus, slot, func;
    
    if (!pci_find_device(SVGA_PCI_VENDOR, SVGA_PCI_DEVICE, &bus, &slot, &func)) {
        print_serial("VMSVGA: VMware SVGA II device NOT found.\n");
        return;
    }

    print_serial("VMSVGA: Found VMware SVGA II device at Bus ");
    char b[16]; k_itoa_hex(bus, b); print_serial(b);
    print_serial("\n");

    // Enable bus mastering & Memory Space & I/O Space
    uint16_t cmd = pci_config_read_word(bus, slot, func, 0x04);
    pci_config_write_word(bus, slot, func, 0x04, cmd | 0x07);

    // Read BAR0 (I/O)
    vmsvga_io_base = pci_config_read_dword(bus, slot, func, 0x10) & 0xFFFFFFFC;
    // Read BAR1 (Framebuffer)
    vmsvga_fb_phys = pci_config_read_dword(bus, slot, func, 0x14) & 0xFFFFFFF0;
    vmsvga_fb_base = vmsvga_fb_phys;
    // If physical framebuffer collides with higher-half, keep 0xE0000000 alias for legacy callers
    if (vmsvga_fb_base >= 0xC0000000ULL && vmsvga_fb_base < 0xC8000000ULL) {
        vmsvga_fb_base = 0xE0000000;
    }
    // Read BAR2 (FIFO)
    vmsvga_fifo_base = pci_config_read_dword(bus, slot, func, 0x18) & 0xFFFFFFF0;

    print_serial("VMSVGA: IO Base: 0x"); k_itoa_hex(vmsvga_io_base, b); print_serial(b);
    print_serial(" FB Base: 0x"); k_itoa_hex(vmsvga_fb_base, b); print_serial(b);
    print_serial(" FIFO Base: 0x"); k_itoa_hex(vmsvga_fifo_base, b); print_serial(b); print_serial("\n");

    // Negotiate SVGA version: try SVGA_ID_3 first for 3D, fall back to SVGA_ID_2
    vmsvga_write_reg(SVGA_REG_ID, SVGA_ID_3);
    if (vmsvga_read_reg(SVGA_REG_ID) == SVGA_ID_3) {
        print_serial("VMSVGA: Negotiated SVGA_ID_3 (3D capable)\n");
    } else {
        vmsvga_write_reg(SVGA_REG_ID, SVGA_ID_2);
        if (vmsvga_read_reg(SVGA_REG_ID) != SVGA_ID_2) {
            print_serial("VMSVGA: Version negotiation failed!\n");
            return;
        }
        print_serial("VMSVGA: Negotiated SVGA_ID_2 (2D only)\n");
    }

    // Set guest operating system identifier
    vmsvga_write_reg(SVGA_REG_GUEST_ID, 0x5055524F); // "PURO" (PureOS)

    extern int screen_width;
    extern int screen_height;
    extern int screen_pitch;

    // Set VMSVGA mode to match our target width and height
    vmsvga_write_reg(SVGA_REG_WIDTH, screen_width);
    vmsvga_write_reg(SVGA_REG_HEIGHT, screen_height);
    vmsvga_write_reg(SVGA_REG_BPP, 32);
    vmsvga_write_reg(SVGA_REG_ENABLE, 1);

    // Read back the pitch assigned by the host
    screen_pitch = vmsvga_read_reg(SVGA_REG_BPL);

    // Read VRAM size
    vmsvga_fb_size = vmsvga_read_reg(SVGA_REG_VRAM_SIZE);
    print_serial("VMSVGA: VRAM Size: "); char vs[16]; k_itoa_hex(vmsvga_fb_size, vs); print_serial(vs); print_serial("\n");

    uint64_t wc_map_size = vmsvga_fb_size;
    if (wc_map_size == 0) wc_map_size = 0x1000000ULL;
    if (wc_map_size > 0x8000000ULL) wc_map_size = 0x8000000ULL;
    vmsvga_fb_virt = (uint32_t *)paging_map_wc(vmsvga_fb_phys, wc_map_size);
    if (!vmsvga_fb_virt) {
        vmsvga_fb_virt = (uint32_t *)(uintptr_t)vmsvga_fb_base;
    }

    // Setup FIFO with proper MMIO mapping (uncacheable pages)
    uint32_t fifo_size = vmsvga_read_reg(SVGA_REG_MEM_SIZE);
    vmsvga_fifo = (volatile uint32_t *)paging_map_mmio(vmsvga_fifo_base, fifo_size);
    if (!vmsvga_fifo) {
        print_serial("VMSVGA: MMIO mapping failed, falling back to raw physical pointer\n");
        vmsvga_fifo = (volatile uint32_t *)(uintptr_t)vmsvga_fifo_base;
    }

    #define FIFO_EXTENDED_REGS (SVGA_FIFO_3D_CAPS_LAST + 1)
    #define FIFO_MIN_SIZE (FIFO_EXTENDED_REGS * sizeof(uint32_t))

    if (fifo_size >= FIFO_MIN_SIZE + 4096) {
        vmsvga_fifo[SVGA_FIFO_MIN] = FIFO_MIN_SIZE;
        vmsvga_fifo[SVGA_FIFO_MAX] = fifo_size;
        vmsvga_fifo[SVGA_FIFO_NEXT_CMD] = FIFO_MIN_SIZE;
        vmsvga_fifo[SVGA_FIFO_STOP] = FIFO_MIN_SIZE;
    } else {
        vmsvga_fifo[SVGA_FIFO_MIN] = 4 * sizeof(uint32_t);
        vmsvga_fifo[SVGA_FIFO_MAX] = fifo_size;
        vmsvga_fifo[SVGA_FIFO_NEXT_CMD] = vmsvga_fifo[SVGA_FIFO_MIN];
        vmsvga_fifo[SVGA_FIFO_STOP] = vmsvga_fifo[SVGA_FIFO_MIN];
    }

    // Write guest 3D hardware version BEFORE enabling FIFO
    if (vmsvga_fifo[SVGA_FIFO_MIN] > sizeof(uint32_t) * SVGA_FIFO_GUEST_3D_HWVERSION) {
        vmsvga_fifo[SVGA_FIFO_GUEST_3D_HWVERSION] = SVGA3D_HWVERSION_WS8_B1;
    }

    __asm__ volatile("sfence" ::: "memory");
    vmsvga_write_reg(SVGA_REG_CONFIG_DONE, 1);

    print_serial("VMSVGA: FIFO Initialized.\n");

    // Populate base 2D graphics device
    vmsvga_dev.width = screen_width;
    vmsvga_dev.height = screen_height;
    vmsvga_dev.pitch = screen_pitch / 4;
    vmsvga_dev.lfb_base = vmsvga_fb_virt ? vmsvga_fb_virt : (uint32_t *)(uintptr_t)vmsvga_fb_base;
    vmsvga_dev.vram_size = (vmsvga_fb_size > 0x8000000U) ? 0x8000000U : vmsvga_fb_size;
    vmsvga_dev.lfb_phys = vmsvga_fb_phys;
    vmsvga_dev.is_iomem = 1;
    vmsvga_dev.is_wc = 1;
    vmsvga_dev.has_triple_buffer = 1;
    vmsvga_dev.has_hw_2d = 1;  // VMSVGA supports RECT_FILL and RECT_COPY via FIFO
    vmsvga_dev.flip = vmsvga_flip;
    vmsvga_dev.get_render_buffer = vmsvga_get_render_buffer;
    vmsvga_dev.fill_rect = vmsvga_fill_rect;
    vmsvga_dev.copy_rect = vmsvga_copy_rect;
    vmsvga_dev.update_rect = vmsvga_update_rect;
    vmsvga_dev.sync = vmsvga_sync;        // Host FIFO drain (hw_done)
    vmsvga_dev.wait_vsync = 0;           // Do not alias FIFO busy-spin as display VSync
    vmsvga_dev.get_vblank_status = 0;    // Virtual CRTC VBlank clock handled by gfx_device

    vmsvga_dev.has_hw_cursor = 0;
    vmsvga_dev.set_cursor_pos = vmsvga_set_cursor_pos;
    vmsvga_dev.set_cursor_visible = vmsvga_set_cursor_visible;
    vmsvga_dev.set_cursor_shape = vmsvga_set_cursor_shape;

    // Check for 3D acceleration support
    uint32_t caps = vmsvga_read_reg(SVGA_REG_CAPABILITIES);
    if (caps & SVGA_CAP_3D) {
        print_serial("VMSVGA: SVGA_CAP_3D detected!\n");
        uint32_t host_3d_version = 0;
        if (vmsvga_fifo[SVGA_FIFO_MIN] > sizeof(uint32_t) * SVGA_FIFO_3D_HWVERSION) {
            host_3d_version = vmsvga_fifo[SVGA_FIFO_3D_HWVERSION];
        }

        print_serial("VMSVGA: Host 3D HW Version: 0x");
        k_itoa_hex(host_3d_version, b); print_serial(b); print_serial("\n");

        if (host_3d_version != 0) {
            vmsvga3d_init();
            vmsvga_has_3d = 1;

            // Register 3D functions with the Graphics HAL
            vmsvga_dev.has_3d = 1;
            vmsvga_dev.create_surface_3d = vmsvga_hal_create_surface_3d;
            vmsvga_dev.destroy_surface_3d = vmsvga3d_destroy_surface;
            vmsvga_dev.upload_surface_3d = vmsvga_hal_upload_surface_3d;
            vmsvga_dev.clear_surface_3d = vmsvga_hal_clear_surface_3d;
            vmsvga_dev.present_surface_3d = vmsvga3d_present_surface;
            vmsvga_dev.blit_to_screen_3d = vmsvga3d_blit_to_screen;
            vmsvga_dev.stretch_blit_3d = vmsvga3d_stretch_blit;
            vmsvga_dev.download_surface_3d = vmsvga3d_download_surface;

            // Sub-rectangle ops for GPU compositor path
            vmsvga_dev.upload_surface_subrect_3d = vmsvga_hal_upload_surface_subrect_3d;
            vmsvga_dev.present_surface_subrect_3d = vmsvga_hal_present_surface_subrect_3d;

            // Fence synchronization
            vmsvga_dev.fence_3d = vmsvga_hal_fence_3d;
            vmsvga_dev.next_fence_3d = vmsvga_hal_next_fence_3d;
            vmsvga_dev.wait_fence_3d = vmsvga_hal_wait_fence_3d;
        } else {
            print_serial("VMSVGA: 3D acceleration disabled by host settings.\n");
        }
    } else {
        print_serial("VMSVGA: 3D capability not reported by device.\n");
    }

    // Hardware cursor initialization
    vmsvga_init_hw_cursor(caps);

    gfx_device_register(&vmsvga_dev);

    print_serial("VMSVGA: Registered with Graphics HAL (2D/3D ready).\n");
}

// --- VMSVGA Hardware Cursor ---

// 16x16 standard modern OS arrow cursor (1=white, 2=black outline, 0=transparent)
static const uint8_t vmsvga_cursor_arrow[16][16] = {
    {2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 0, 0, 0, 0, 0},
    {2, 1, 1, 2, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 2, 0, 2, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 2, 0, 0, 2, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 0, 0, 0, 0, 2, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0},
};

// 16x20 diagonal resize cursor (NW-SE arrow)
static const uint8_t vmsvga_cursor_resize[16][20] = {
    {2, 2, 2, 2, 2, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 1, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 1, 2, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 2, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 2, 2, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 2, 1, 2, 2},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 1, 1, 1, 2},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 2, 2, 2, 2},
};

// 16x16 I-beam text select cursor (hotspot 6, 8)
static const uint8_t vmsvga_cursor_ibeam[16][16] = {
    {0, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0, 0, 0, 0},
    {0, 0, 2, 1, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0},
    {0, 0, 2, 2, 2, 1, 1, 1, 2, 2, 2, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 2, 2, 2, 1, 1, 1, 2, 2, 2, 0, 0, 0, 0, 0},
    {0, 0, 2, 1, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0},
    {0, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0, 0, 0, 0},
};

static void vmsvga_define_alpha_cursor(uint32_t id, uint32_t hotspot_x, uint32_t hotspot_y,
                                       uint32_t width, uint32_t height, const uint32_t *pixels) {
    if (!vmsvga_fifo) return;
    vmsvga_write_fifo(SVGA_CMD_DEFINE_ALPHA_CURSOR);
    vmsvga_write_fifo(id);
    vmsvga_write_fifo(hotspot_x);
    vmsvga_write_fifo(hotspot_y);
    vmsvga_write_fifo(width);
    vmsvga_write_fifo(height);
    for (uint32_t i = 0; i < width * height; i++) {
        vmsvga_write_fifo(pixels[i]);
    }
    vmsvga_sync();
}

static void vmsvga_define_mono_cursor(uint32_t id, uint32_t hotspot_x, uint32_t hotspot_y,
                                      uint32_t width, uint32_t height,
                                      const uint32_t *and_mask, const uint32_t *xor_mask) {
    if (!vmsvga_fifo) return;
    vmsvga_write_fifo(SVGA_CMD_DEFINE_CURSOR);
    vmsvga_write_fifo(id);
    vmsvga_write_fifo(hotspot_x);
    vmsvga_write_fifo(hotspot_y);
    vmsvga_write_fifo(width);
    vmsvga_write_fifo(height);
    vmsvga_write_fifo(1); // andMaskDepth
    vmsvga_write_fifo(1); // xorMaskDepth
    uint32_t words_per_row = (width + 31) / 32;
    for (uint32_t i = 0; i < words_per_row * height; i++) {
        vmsvga_write_fifo(and_mask[i]);
    }
    for (uint32_t i = 0; i < words_per_row * height; i++) {
        vmsvga_write_fifo(xor_mask[i]);
    }
    vmsvga_sync();
}

static void vmsvga_set_cursor_shape(int type) {
    static int current_shape = -1;
    if (type == current_shape) return;
    current_shape = type;

    uint32_t caps = vmsvga_read_reg(SVGA_REG_CAPABILITIES);
    if (type == 1) {
        // Resize cursor (hotspot 10, 10)
        if (caps & SVGA_CAP_ALPHA_CURSOR) {
            uint32_t resize_px[20 * 20];
            for (int y = 0; y < 20; y++) {
                for (int x = 0; x < 20; x++) {
                    uint8_t p = (y < 16 && x < 20) ? vmsvga_cursor_resize[y][x] : 0;
                    resize_px[y * 20 + x] = (p == 1) ? 0xFFFFFFFF : (p == 2) ? 0xFF000000 : 0x00000000;
                }
            }
            vmsvga_define_alpha_cursor(0, 10, 10, 20, 20, resize_px);
        } else if (caps & SVGA_CAP_CURSOR) {
            uint32_t and_r[20], xor_r[20];
            for (int y = 0; y < 20; y++) {
                uint32_t a = 0, x_val = 0;
                for (int x = 0; x < 20; x++) {
                    uint8_t p = (y < 16 && x < 20) ? vmsvga_cursor_resize[y][x] : 0;
                    uint32_t bit = (1U << (31 - x));
                    if (p == 0) a |= bit;
                    else if (p == 1) x_val |= bit;
                }
                and_r[y] = a;
                xor_r[y] = x_val;
            }
            vmsvga_define_mono_cursor(0, 10, 10, 20, 20, and_r, xor_r);
        }
    } else if (type == 2) {
        // I-beam text select cursor (hotspot 6, 8)
        if (caps & SVGA_CAP_ALPHA_CURSOR) {
            uint32_t ibeam_px[16 * 16];
            for (int y = 0; y < 16; y++) {
                for (int x = 0; x < 16; x++) {
                    uint8_t p = vmsvga_cursor_ibeam[y][x];
                    ibeam_px[y * 16 + x] = (p == 1) ? 0xFFFFFFFF : (p == 2) ? 0xFF000000 : 0x00000000;
                }
            }
            vmsvga_define_alpha_cursor(0, 6, 8, 16, 16, ibeam_px);
        } else if (caps & SVGA_CAP_CURSOR) {
            uint32_t and_m[16], xor_m[16];
            for (int y = 0; y < 16; y++) {
                uint32_t a = 0, x_val = 0;
                for (int x = 0; x < 16; x++) {
                    uint8_t p = vmsvga_cursor_ibeam[y][x];
                    uint32_t bit = (1U << (31 - x));
                    if (p == 0) a |= bit;
                    else if (p == 1) x_val |= bit;
                }
                and_m[y] = a;
                xor_m[y] = x_val;
            }
            vmsvga_define_mono_cursor(0, 6, 8, 16, 16, and_m, xor_m);
        }
    } else {
        // Normal Arrow cursor (hotspot 0, 0)
        if (caps & SVGA_CAP_ALPHA_CURSOR) {
            uint32_t arrow_px[16 * 16];
            for (int y = 0; y < 16; y++) {
                for (int x = 0; x < 16; x++) {
                    uint8_t p = vmsvga_cursor_arrow[y][x];
                    arrow_px[y * 16 + x] = (p == 1) ? 0xFFFFFFFF : (p == 2) ? 0xFF000000 : 0x00000000;
                }
            }
            vmsvga_define_alpha_cursor(0, 0, 0, 16, 16, arrow_px);
        } else if (caps & SVGA_CAP_CURSOR) {
            uint32_t and_m[16], xor_m[16];
            for (int y = 0; y < 16; y++) {
                uint32_t a = 0, x_val = 0;
                for (int x = 0; x < 16; x++) {
                    uint8_t p = vmsvga_cursor_arrow[y][x];
                    uint32_t bit = (1U << (31 - x));
                    if (p == 0) a |= bit;
                    else if (p == 1) x_val |= bit;
                }
                and_m[y] = a;
                xor_m[y] = x_val;
            }
            vmsvga_define_mono_cursor(0, 0, 0, 16, 16, and_m, xor_m);
        }
    }
    vmsvga_set_cursor_visible(1);
}

static void vmsvga_init_hw_cursor(uint32_t caps) {
    char b[16];
    print_serial("VMSVGA: Hardware Cursor Check (caps = 0x");
    k_itoa_hex(caps, b); print_serial(b); print_serial(")...\n");

    int supported = (caps & (SVGA_CAP_ALPHA_CURSOR | SVGA_CAP_CURSOR)) != 0;
    if (supported) {
        if (caps & SVGA_CAP_ALPHA_CURSOR) {
            print_serial("VMSVGA: SVGA_CAP_ALPHA_CURSOR supported!\n");
        } else {
            print_serial("VMSVGA: Standard SVGA_CAP_CURSOR (AND/XOR) supported!\n");
        }
        vmsvga_dev.has_hw_cursor = 1;
        vmsvga_set_cursor_shape(0); // Activate normal arrow cursor
        vmsvga_set_cursor_pos(800, 450);
        print_serial("VMSVGA: Hardware cursor enabled and active (normal arrow).\n");
    } else {
        print_serial("VMSVGA: Hardware cursor not supported by capabilities. Falling back to software cursor.\n");
        vmsvga_dev.has_hw_cursor = 0;
        vmsvga_write_reg(SVGA_REG_CURSOR_ON, 0);
    }
}

static void vmsvga_set_cursor_pos(int x, int y) {
    if (vmsvga_fifo) {
        vmsvga_fifo[SVGA_FIFO_CURSOR_X] = (uint32_t)x;
        vmsvga_fifo[SVGA_FIFO_CURSOR_Y] = (uint32_t)y;
        vmsvga_fifo[SVGA_FIFO_CURSOR_COUNT]++;
    }
    vmsvga_write_reg(SVGA_REG_CURSOR_X, (uint32_t)x);
    vmsvga_write_reg(SVGA_REG_CURSOR_Y, (uint32_t)y);
}

static void vmsvga_set_cursor_visible(int visible) {
    if (vmsvga_fifo) {
        vmsvga_fifo[SVGA_FIFO_CURSOR_ON] = visible ? 1 : 0;
        vmsvga_fifo[SVGA_FIFO_CURSOR_COUNT]++;
    }
    vmsvga_write_reg(SVGA_REG_CURSOR_ON, visible ? 1 : 0);
}
