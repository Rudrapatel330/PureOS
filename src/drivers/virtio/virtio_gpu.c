#include "virtio_gpu.h"
#include "virtio_pci.h"
#include "virtio_queue.h"
#include "../../kernel/hal/gfx_device.h"
#include "../../kernel/string.h"

extern void print_serial(const char *str);
extern void k_itoa_hex(uint32_t value, char *str);
extern void *kmalloc_ap(size_t size, uint32_t *phys);
extern int screen_width;
extern int screen_height;
extern int screen_pitch;
extern uint32_t *framebuffer;
extern uint32_t *real_lfb;

#define VIRTIO_STATUS_ACKNOWLEDGE 1
#define VIRTIO_STATUS_DRIVER      2
#define VIRTIO_STATUS_DRIVER_OK   4
#define VIRTIO_STATUS_FEATURES_OK 8
#define VIRTIO_STATUS_FAILED      128

static graphics_device_t vgpu_dev;
static virtqueue_t controlq;

static volatile struct virtio_pci_common_cfg *vgpu_common = 0;
static volatile uint8_t *vgpu_notify = 0;
static uint32_t vgpu_notify_mult = 0;

static uint32_t *vgpu_fb = 0;
static uint32_t vgpu_fb_phys = 0;
static int vgpu_width = 1024;
static int vgpu_height = 768;

static uint8_t *vgpu_dma_buf = 0;
static uint32_t vgpu_dma_phys = 0;

static int dirty_active = 0;
static int dirty_x0 = 0;
static int dirty_y0 = 0;
static int dirty_x1 = 0;
static int dirty_y1 = 0;

static int virtio_gpu_submit(uint32_t cmd_len, uint32_t resp_len) {
    if (!controlq.desc || !vgpu_dma_buf) return -1;

    int desc0 = virtq_alloc_desc(&controlq);
    if (desc0 < 0) return -1;
    int desc1 = virtq_alloc_desc(&controlq);
    if (desc1 < 0) {
        virtq_free_desc(&controlq, desc0);
        return -1;
    }

    // Descriptor 0: Command (device read-only)
    controlq.desc[desc0].addr = (uint64_t)vgpu_dma_phys;
    controlq.desc[desc0].len = cmd_len;
    controlq.desc[desc0].flags = VIRTQ_DESC_F_NEXT;
    controlq.desc[desc0].next = desc1;

    // Descriptor 1: Response (device write-only at offset 2048)
    controlq.desc[desc1].addr = (uint64_t)(vgpu_dma_phys + 2048);
    controlq.desc[desc1].len = resp_len;
    controlq.desc[desc1].flags = VIRTQ_DESC_F_WRITE;
    controlq.desc[desc1].next = 0xFFFF;

    uint16_t avail_idx = controlq.avail->idx;
    controlq.avail->ring[avail_idx % controlq.queue_size] = desc0;
    __asm__ volatile("" : : : "memory");
    controlq.avail->idx = avail_idx + 1;
    __asm__ volatile("" : : : "memory");

    // Ring doorbell
    uint32_t notify_offset = controlq.notify_offset * vgpu_notify_mult;
    *(volatile uint16_t *)(uintptr_t)(vgpu_notify + notify_offset) = controlq.queue_index;

    // Wait for device to process command
    uint32_t timeout = 2000000;
    while (controlq.used->idx == controlq.last_used_idx && --timeout > 0) {
        __asm__ volatile("pause");
    }

    controlq.last_used_idx = controlq.used->idx;

    virtq_free_desc(&controlq, desc1);
    virtq_free_desc(&controlq, desc0);

    if (timeout == 0) {
        print_serial("VIRTIO-GPU: Command timeout!\n");
        return -2;
    }

    struct virtio_gpu_ctrl_hdr *resp = (struct virtio_gpu_ctrl_hdr *)(vgpu_dma_buf + 2048);
    if (resp->type != VIRTIO_GPU_RESP_OK_NODATA && resp->type != VIRTIO_GPU_RESP_OK_DISPLAY_INFO) {
        char err[10]; k_itoa_hex(resp->type, err);
        print_serial("VIRTIO-GPU: Command error response: 0x");
        print_serial(err); print_serial("\n");
        return -3;
    }

    return 0;
}

static void vgpu_update_rect(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > vgpu_width) w = vgpu_width - x;
    if (y + h > vgpu_height) h = vgpu_height - y;
    if (w <= 0 || h <= 0) return;

    if (!dirty_active) {
        dirty_x0 = x;
        dirty_y0 = y;
        dirty_x1 = x + w;
        dirty_y1 = y + h;
        dirty_active = 1;
    } else {
        if (x < dirty_x0) dirty_x0 = x;
        if (y < dirty_y0) dirty_y0 = y;
        if (x + w > dirty_x1) dirty_x1 = x + w;
        if (y + h > dirty_y1) dirty_y1 = y + h;
    }
}

static void vgpu_flip(void) {
    if (!dirty_active) {
        dirty_x0 = 0;
        dirty_y0 = 0;
        dirty_x1 = vgpu_width;
        dirty_y1 = vgpu_height;
    }

    int dw = dirty_x1 - dirty_x0;
    int dh = dirty_y1 - dirty_y0;
    if (dw <= 0 || dh <= 0) {
        dirty_active = 0;
        return;
    }

    // 1. TRANSFER_TO_HOST_2D
    struct virtio_gpu_transfer_to_host_2d *xfer = (struct virtio_gpu_transfer_to_host_2d *)vgpu_dma_buf;
    memset(xfer, 0, sizeof(*xfer));
    xfer->hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    xfer->resource_id = 1;
    xfer->r.x = dirty_x0;
    xfer->r.y = dirty_y0;
    xfer->r.width = dw;
    xfer->r.height = dh;
    xfer->offset = (uint64_t)(dirty_y0 * vgpu_width + dirty_x0) * 4;

    struct virtio_gpu_ctrl_hdr *resp = (struct virtio_gpu_ctrl_hdr *)(vgpu_dma_buf + 2048);
    memset(resp, 0, sizeof(*resp));

    if (virtio_gpu_submit(sizeof(*xfer), sizeof(*resp)) != 0) {
        dirty_active = 0;
        return;
    }

    // 2. RESOURCE_FLUSH
    struct virtio_gpu_resource_flush *flush = (struct virtio_gpu_resource_flush *)vgpu_dma_buf;
    memset(flush, 0, sizeof(*flush));
    flush->hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    flush->resource_id = 1;
    flush->r.x = dirty_x0;
    flush->r.y = dirty_y0;
    flush->r.width = dw;
    flush->r.height = dh;

    virtio_gpu_submit(sizeof(*flush), sizeof(*resp));

    dirty_active = 0;
}

static uint32_t *vgpu_get_render_buffer(void) {
    return vgpu_fb;
}

int virtio_gpu_init_device(void *pci_info_ptr) {
    virtio_gpu_pci_info_t *pci_info = (virtio_gpu_pci_info_t *)pci_info_ptr;
    if (!pci_info || !pci_info->common_cfg || !pci_info->notify_base) {
        return 0;
    }

    vgpu_common = pci_info->common_cfg;
    vgpu_notify = pci_info->notify_base;
    vgpu_notify_mult = pci_info->notify_multiplier;

    print_serial("VIRTIO-GPU: Performing device handshake...\n");

    // 1. Reset device
    vgpu_common->device_status = 0;
    for (volatile int i = 0; i < 1000; i++) {}

    // 2. Set ACKNOWLEDGE status bit
    vgpu_common->device_status = VIRTIO_STATUS_ACKNOWLEDGE;

    // 3. Set DRIVER status bit
    vgpu_common->device_status |= VIRTIO_STATUS_DRIVER;

    // 4. Negotiate Features (VirtIO 1.0 compliance: bit 32 = VIRTIO_F_VERSION_1)
    vgpu_common->driver_feature_select = 0;
    vgpu_common->driver_feature = 0;
    vgpu_common->driver_feature_select = 1;
    vgpu_common->driver_feature = 1; // bit 32

    // 5. Set FEATURES_OK
    vgpu_common->device_status |= VIRTIO_STATUS_FEATURES_OK;
    if (!(vgpu_common->device_status & VIRTIO_STATUS_FEATURES_OK)) {
        print_serial("VIRTIO-GPU: Device rejected FEATURES_OK!\n");
        return 0;
    }

    // 6. Setup Virtqueue 0 (controlq)
    vgpu_common->queue_select = 0;
    uint16_t qsize = vgpu_common->queue_size;
    if (qsize == 0) {
        print_serial("VIRTIO-GPU: controlq size is 0!\n");
        return 0;
    }
    if (qsize > 256) qsize = 256;

    uint32_t desc_sz = qsize * sizeof(struct virtq_desc);
    uint32_t avail_sz = sizeof(struct virtq_avail) + qsize * sizeof(uint16_t);
    uint32_t used_sz = sizeof(struct virtq_used) + qsize * sizeof(struct virtq_used_elem);
    uint32_t total_sz = (desc_sz + avail_sz + 4095) & ~4095;
    total_sz += (used_sz + 4095) & ~4095;

    uint32_t q_phys = 0;
    void *q_mem = kmalloc_ap(total_sz, &q_phys);
    if (!q_mem) {
        print_serial("VIRTIO-GPU: Failed to allocate virtqueue memory!\n");
        return 0;
    }
    memset(q_mem, 0, total_sz);

    virtq_init(&controlq, 0, qsize, vgpu_common->queue_notify_off, q_mem);

    vgpu_common->queue_desc = (uint64_t)q_phys;
    vgpu_common->queue_driver = (uint64_t)(q_phys + (uintptr_t)controlq.avail - (uintptr_t)q_mem);
    vgpu_common->queue_device = (uint64_t)(q_phys + (uintptr_t)controlq.used - (uintptr_t)q_mem);
    vgpu_common->queue_enable = 1;

    // 7. Set DRIVER_OK
    vgpu_common->device_status |= VIRTIO_STATUS_DRIVER_OK;
    print_serial("VIRTIO-GPU: Virtqueue 0 initialized. DRIVER_OK set.\n");

    // 8. Allocate DMA buffer (4096 bytes: first 2048 for cmd, next 2048 for resp)
    vgpu_dma_buf = (uint8_t *)kmalloc_ap(4096, &vgpu_dma_phys);
    if (!vgpu_dma_buf) {
        print_serial("VIRTIO-GPU: Failed to allocate DMA command buffer!\n");
        return 0;
    }
    memset(vgpu_dma_buf, 0, 4096);

    // 9. Allocate Framebuffer
    vgpu_width = (screen_width > 0) ? screen_width : 1024;
    vgpu_height = (screen_height > 0) ? screen_height : 768;
    uint32_t fb_size = vgpu_width * vgpu_height * 4;

    vgpu_fb = (uint32_t *)kmalloc_ap(fb_size, &vgpu_fb_phys);
    if (!vgpu_fb) {
        print_serial("VIRTIO-GPU: Failed to allocate framebuffer RAM!\n");
        return 0;
    }
    memset(vgpu_fb, 0, fb_size);

    print_serial("VIRTIO-GPU: Framebuffer allocated (");
    char dim[10];
    k_itoa_hex(vgpu_width, dim); print_serial(dim); print_serial("x");
    k_itoa_hex(vgpu_height, dim); print_serial(dim); print_serial(")\n");

    // 10. Send RESOURCE_CREATE_2D
    struct virtio_gpu_resource_create_2d *create = (struct virtio_gpu_resource_create_2d *)vgpu_dma_buf;
    memset(create, 0, sizeof(*create));
    create->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    create->resource_id = 1;
    create->format = VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM;
    create->width = vgpu_width;
    create->height = vgpu_height;

    struct virtio_gpu_ctrl_hdr *resp = (struct virtio_gpu_ctrl_hdr *)(vgpu_dma_buf + 2048);
    memset(resp, 0, sizeof(*resp));

    if (virtio_gpu_submit(sizeof(*create), sizeof(*resp)) != 0) {
        print_serial("VIRTIO-GPU: RESOURCE_CREATE_2D failed!\n");
        return 0;
    }

    // 11. Send RESOURCE_ATTACH_BACKING
    struct virtio_gpu_resource_attach_backing *attach = (struct virtio_gpu_resource_attach_backing *)vgpu_dma_buf;
    memset(attach, 0, sizeof(*attach));
    attach->hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    attach->resource_id = 1;
    attach->nr_entries = 1;

    struct virtio_gpu_mem_entry *mem = (struct virtio_gpu_mem_entry *)(vgpu_dma_buf + sizeof(*attach));
    mem->addr = (uint64_t)vgpu_fb_phys;
    mem->length = fb_size;
    mem->padding = 0;

    memset(resp, 0, sizeof(*resp));
    if (virtio_gpu_submit(sizeof(*attach) + sizeof(*mem), sizeof(*resp)) != 0) {
        print_serial("VIRTIO-GPU: RESOURCE_ATTACH_BACKING failed!\n");
        return 0;
    }

    // 12. Send SET_SCANOUT
    struct virtio_gpu_set_scanout *scanout = (struct virtio_gpu_set_scanout *)vgpu_dma_buf;
    memset(scanout, 0, sizeof(*scanout));
    scanout->hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
    scanout->resource_id = 1;
    scanout->scanout_id = 0;
    scanout->r.x = 0;
    scanout->r.y = 0;
    scanout->r.width = vgpu_width;
    scanout->r.height = vgpu_height;

    memset(resp, 0, sizeof(*resp));
    if (virtio_gpu_submit(sizeof(*scanout), sizeof(*resp)) != 0) {
        print_serial("VIRTIO-GPU: SET_SCANOUT failed!\n");
        return 0;
    }

    // 13. Register Graphics Device HAL
    vgpu_dev.width = vgpu_width;
    vgpu_dev.height = vgpu_height;
    vgpu_dev.bpp = 32;
    vgpu_dev.pitch = vgpu_width;
    vgpu_dev.lfb_base = vgpu_fb;
    vgpu_dev.has_triple_buffer = 1;
    vgpu_dev.flip = vgpu_flip;
    vgpu_dev.get_render_buffer = vgpu_get_render_buffer;
    vgpu_dev.update_rect = vgpu_update_rect;
    vgpu_dev.set_mode = 0;

    gfx_device_register(&vgpu_dev);

    framebuffer = vgpu_fb;
    real_lfb = vgpu_fb;
    screen_pitch = vgpu_width * 4;

    print_serial("VIRTIO-GPU: Initialization complete. Registered with Graphics HAL.\n");
    return 1;
}
