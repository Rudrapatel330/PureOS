#include "virtio_pci.h"
#include "virtio_gpu.h"
#include "../bus/pci.h"

extern void print_serial(const char *str);
extern void k_itoa_hex(uint32_t value, char *str);
extern void *kernel_pml4;
extern void *get_page(uint64_t, int, void *);

extern int virtio_gpu_init_device(void *pci_info);

#define PCI_CAP_ID_VNDR 0x09

int virtio_gpu_init(void) {
    print_serial("VIRTIO: Scanning for VirtIO-GPU (0x1AF4:0x1050)...\n");
    uint8_t bus, slot, func;
    
    if (!pci_find_device(VIRTIO_VENDOR_ID, VIRTIO_GPU_DEVICE_ID, &bus, &slot, &func)) {
        print_serial("VIRTIO: VirtIO-GPU device NOT found.\n");
        return 0;
    }

    print_serial("VIRTIO: Found VirtIO-GPU device at Bus ");
    char b[10]; k_itoa_hex(bus, b); print_serial(b);
    print_serial("\n");

    // Enable bus mastering & Memory Space & I/O Space
    uint16_t cmd = pci_config_read_word(bus, slot, func, 0x04);
    pci_config_write_word(bus, slot, func, 0x04, cmd | 0x07);

    // Read capability pointer (offset 0x34)
    uint8_t cap_ptr = pci_config_read_byte(bus, slot, func, 0x34) & ~3;
    if (cap_ptr == 0) {
        print_serial("VIRTIO: No PCI capabilities found!\n");
        return 0;
    }

    virtio_gpu_pci_info_t info;
    info.common_cfg = 0;
    info.notify_base = 0;
    info.notify_multiplier = 0;
    info.bus = bus;
    info.slot = slot;
    info.func = func;

    // Track mapped physical base for up to 6 BARs
    uintptr_t bar_mapped_base[6] = {0};

    while (cap_ptr != 0) {
        uint8_t cap_id = pci_config_read_byte(bus, slot, func, cap_ptr);
        uint8_t next_ptr = pci_config_read_byte(bus, slot, func, cap_ptr + 1) & ~3;

        if (cap_id == PCI_CAP_ID_VNDR) {
            uint8_t cfg_type = pci_config_read_byte(bus, slot, func, cap_ptr + 3);
            uint8_t bar = pci_config_read_byte(bus, slot, func, cap_ptr + 4);
            uint32_t offset = pci_config_read_dword(bus, slot, func, cap_ptr + 8);
            uint32_t length = pci_config_read_dword(bus, slot, func, cap_ptr + 12);
            (void)length;

            if (bar < 6 && bar_mapped_base[bar] == 0) {
                uint32_t bar_low = pci_config_read_dword(bus, slot, func, 0x10 + 4 * bar);
                uint64_t bar_phys = (bar_low & 0xFFFFFFF0UL);
                if ((bar_low & 0x06) == 0x04) {
                    uint32_t bar_high = pci_config_read_dword(bus, slot, func, 0x14 + 4 * bar);
                    bar_phys |= ((uint64_t)bar_high << 32);
                }

                if (bar_phys != 0 && !(bar_low & 1)) {
                    // Map 256KB for this BAR using identity paging
                    for (uint64_t off = 0; off < 0x40000; off += 0x1000) {
                        uint64_t p = (bar_phys & ~0xFFFULL) + off;
                        void *pte_ptr = get_page(p, 1, kernel_pml4);
                        if (pte_ptr) {
                            struct {
                                uint64_t present : 1; uint64_t rw : 1; uint64_t user : 1;
                                uint64_t pwt : 1; uint64_t pcd : 1; uint64_t accessed : 1;
                                uint64_t dirty : 1; uint64_t pat : 1; uint64_t global : 1;
                                uint64_t unused : 3; uint64_t frame : 40; uint64_t unused2 : 11;
                                uint64_t nx : 1;
                            } *p_pte = pte_ptr;
                            p_pte->present = 1;
                            p_pte->rw = 1;
                            p_pte->user = 0;
                            p_pte->pcd = 1;
                            p_pte->frame = p >> 12;
                        }
                    }
                    uint64_t cr3;
                    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
                    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3));

                    bar_mapped_base[bar] = (uintptr_t)bar_phys;
                }
            }

            if (bar < 6 && bar_mapped_base[bar] != 0) {
                if (cfg_type == VIRTIO_PCI_CAP_COMMON_CFG) {
                    info.common_cfg = (volatile struct virtio_pci_common_cfg *)(bar_mapped_base[bar] + offset);
                    print_serial("VIRTIO: Found COMMON_CFG at BAR ");
                    k_itoa_hex(bar, b); print_serial(b); print_serial("\n");
                } else if (cfg_type == VIRTIO_PCI_CAP_NOTIFY_CFG) {
                    info.notify_base = (volatile uint8_t *)(bar_mapped_base[bar] + offset);
                    info.notify_multiplier = pci_config_read_dword(bus, slot, func, cap_ptr + 16);
                    print_serial("VIRTIO: Found NOTIFY_CFG at BAR ");
                    k_itoa_hex(bar, b); print_serial(b); print_serial("\n");
                }
            }
        }
        cap_ptr = next_ptr;
    }

    if (!info.common_cfg || !info.notify_base) {
        print_serial("VIRTIO: Failed to locate modern COMMON_CFG or NOTIFY_CFG.\n");
        return 0;
    }

    return virtio_gpu_init_device(&info);
}
