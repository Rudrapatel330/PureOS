#include "bga.h"
#include "gfx_device.h"
#include "../../boot/boot_info.h"
#include "../../kernel/hal/paging.h"

static graphics_device_t lfb_dev;
static uint32_t *lfb_base = 0;

static void lfb_flip(void) {
    // Single buffered, nothing to flip
}

static uint32_t *lfb_get_render_buffer(void) {
    return lfb_base;
}

int lfb_driver_init(void) {
    boot_info_t *info = get_boot_info();
    if (!info || info->magic != BOOT_INFO_MAGIC) {
        return 0;
    }
    
    uint64_t lfb_phys = ((uint64_t)info->fb_addr_hi << 32) | info->fb_addr_lo;
    uint32_t pitch_bytes = info->fb_pitch ? info->fb_pitch : (info->fb_width * 4);
    uint64_t map_bytes = (uint64_t)pitch_bytes * info->fb_height;
    if (map_bytes < 0x1000000ULL) map_bytes = 0x1000000ULL;
    if (map_bytes > 0x8000000ULL) map_bytes = 0x8000000ULL;

    if (lfb_phys != 0 && lfb_phys != 0xFFFFFFFFULL) {
        lfb_base = (uint32_t *)paging_map_wc(lfb_phys, map_bytes);
    }
    if (!lfb_base) {
        if (info->boot_method == BOOT_METHOD_UEFI) {
            lfb_base = (uint32_t *)0xE0000000;
        } else {
            lfb_base = (uint32_t *)(uintptr_t)lfb_phys;
            if ((uintptr_t)lfb_base >= 0xC0000000ULL && (uintptr_t)lfb_base < 0xC8000000ULL) {
                lfb_base = (uint32_t *)0xE0000000;
            }
        }
    }

    // Keep global framebuffer pointers synchronized with the WC MMIO mapping
    // so cursor fast-paths and present_rect() share the same >4GB-safe WC window.
    extern uint32_t *real_lfb;
    extern uint32_t *framebuffer;
    if (lfb_base) {
        real_lfb = lfb_base;
        framebuffer = lfb_base;
    }

    lfb_dev.width = info->fb_width;
    lfb_dev.height = info->fb_height;
    lfb_dev.bpp = info->fb_bpp;
    lfb_dev.pitch = pitch_bytes;
    lfb_dev.lfb_base = lfb_base;
    lfb_dev.vram_size = (uint32_t)map_bytes;
    lfb_dev.lfb_phys = lfb_phys;
    lfb_dev.is_iomem = 1;
    lfb_dev.is_wc = 1;
    lfb_dev.has_triple_buffer = 0;
    lfb_dev.flip = lfb_flip;
    lfb_dev.get_render_buffer = lfb_get_render_buffer;
    lfb_dev.set_mode = 0;
    lfb_dev.wait_vsync = 0;
    lfb_dev.get_vblank_status = 0;
    lfb_dev.fill_rect = 0;
    lfb_dev.copy_rect = 0;
    lfb_dev.update_rect = 0;
    
    gfx_device_register(&lfb_dev);
    return 1;
}
