#include "bga.h"
#include "ports.h"
#include "timer.h"
#include "gfx_device.h"
#include "../kernel/screen.h"
#include "../boot/boot_info.h"
#include "../kernel/hal/paging.h"
#include "../kernel/compositor.h"

#define FORCE_SINGLE_BUFFER 1

static int hypervisor_is_virtualbox(void) {
  uint32_t eax, ebx, ecx, edx;
  
  // Check if hypervisor is present
  __asm__ volatile("cpuid" : "=c"(ecx) : "a"(1) : "ebx", "edx");
  if (!(ecx & (1 << 31))) return 0;
  
  // Get hypervisor vendor ID
  __asm__ volatile("cpuid" : "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x40000000) : "memory");
  
  // Vendor is in EBX, ECX, EDX. For VirtualBox it's "VBoxVBoxVBox"
  char vendor[13];
  *(uint32_t*)&vendor[0] = ebx;
  *(uint32_t*)&vendor[4] = ecx;
  *(uint32_t*)&vendor[8] = edx;
  vendor[12] = 0;
  
  // Compare with "VBoxVBoxVBox"
  const char* vbox = "VBoxVBoxVBox";
  for (int i = 0; i < 12; i++) {
    if (vendor[i] != vbox[i]) return 0;
  }
  
  return 1;
}

uint32_t bga_missed_vsyncs = 0;
static uint64_t bga_last_flip_ms = 0;

void bga_write_register(uint16_t index, uint16_t value) {
  outw(VBE_DISPI_IOPORT_INDEX, index);
  outw(VBE_DISPI_IOPORT_DATA, value);
}

uint16_t bga_read_register(uint16_t index) {
  outw(VBE_DISPI_IOPORT_INDEX, index);
  return inw(VBE_DISPI_IOPORT_DATA);
}

int bga_is_available() {
  uint16_t id = bga_read_register(VBE_DISPI_INDEX_ID);
  // basic check for BGA versions B0C0 to B0C5
  return (id >= VBE_DISPI_ID0 && id <= VBE_DISPI_ID5);
}

void bga_set_video_mode(uint16_t width, uint16_t height, uint16_t bpp,
                        int use_linear_framebuffer, int clear_video_memory) {
  bga_write_register(VBE_DISPI_INDEX_ENABLE, VBE_DISPI_DISABLED);
  bga_write_register(VBE_DISPI_INDEX_XRES, width);
  bga_write_register(VBE_DISPI_INDEX_YRES, height);
  bga_write_register(VBE_DISPI_INDEX_VIRT_WIDTH, width);
  extern int bga_triple_buffering_enabled;
  
  if (FORCE_SINGLE_BUFFER || hypervisor_is_virtualbox()) {
      bga_write_register(VBE_DISPI_INDEX_VIRT_HEIGHT, height);
      bga_triple_buffering_enabled = 0;
  } else {
      bga_write_register(VBE_DISPI_INDEX_VIRT_HEIGHT, height * 3);
      uint16_t actual_virt_height = bga_read_register(VBE_DISPI_INDEX_VIRT_HEIGHT);
      
      if (actual_virt_height >= height * 3) {
          bga_triple_buffering_enabled = 2; // 2 means Triple Buffering (3 pages)
      } else {
          // Try Double Buffering (2 pages)
          bga_write_register(VBE_DISPI_INDEX_VIRT_HEIGHT, height * 2);
          actual_virt_height = bga_read_register(VBE_DISPI_INDEX_VIRT_HEIGHT);
          if (actual_virt_height >= height * 2) {
              bga_triple_buffering_enabled = 1; // 1 means Double Buffering (2 pages)
          } else {
              bga_triple_buffering_enabled = 0; // Single Buffering
          }
      }
  }

  bga_write_register(VBE_DISPI_INDEX_X_OFFSET, 0);
  bga_write_register(VBE_DISPI_INDEX_Y_OFFSET, 0);
  bga_write_register(VBE_DISPI_INDEX_BPP, bpp);

  uint16_t enable = VBE_DISPI_ENABLED;
  if (use_linear_framebuffer)
    enable |= VBE_DISPI_LFB_ENABLED;
  if (!clear_video_memory)
    enable |= VBE_DISPI_NOCLEARMEM;

  bga_write_register(VBE_DISPI_INDEX_ENABLE, enable);
}

uint32_t *bga_lfb = 0;
uint32_t bga_width = 0;
uint32_t bga_height = 0;
uint32_t bga_bpp = 0;
int bga_current_page = 0; // The page currently being displayed
int bga_back_page = 1;    // The page currently being rendered to
int bga_third_page = 2;   // Force Single Buffering.
// VirtualBox's Mouse Integration triggers asynchronous host repaints whenever the mouse moves.
// These repaints completely ignore the 60Hz guest VSYNC (port 0x3DA) and read VRAM immediately.
// If hardware double buffering (Y_OFFSET paging) is used, VirtualBox frequently reads the VRAM
// exactly while Y_OFFSET is being flipped, causing massive horizontal tears where the top half 
// is Frame N and the bottom half is Frame N+1.
// By forcing Single Buffering, we composite in system RAM and use dirty-rects to copy only 
// the changed pixels (a fast ~2ms memcpy) to LFB+0. This prevents the Mouse Integration tear.
int bga_triple_buffering_enabled = 0;

#include "pci.h"
extern void print_serial(const char *str);
extern void k_itoa_hex(uint32_t value, char *str);

int bga_init() {
  uint16_t bga_id = bga_read_register(VBE_DISPI_INDEX_ID);
  char id_str[16];
  k_itoa_hex(bga_id, id_str);
  print_serial("BGA: Checking availability... ID: 0x");
  print_serial(id_str);
  print_serial("\n");

  if (!bga_is_available()) {
    print_serial("BGA: Bochs Graphics Adapter NOT found via VBE ports.\n");
    return 0;
  }
  print_serial("BGA: Adapter found. Setting resolution...\n");

  // Set 32-bit mode
  bga_set_video_mode(SCREEN_WIDTH, SCREEN_HEIGHT, 32, 1, 1);
  print_serial("BGA: Mode set. Initializing VRAM...\n");

  bga_width = SCREEN_WIDTH;
  bga_height = SCREEN_HEIGHT;
  bga_bpp = 32;
  bga_current_page = 0;

  // VirtualBox may align the pitch to a hardware boundary. We MUST read it back!
  uint16_t actual_virt_width = bga_read_register(VBE_DISPI_INDEX_VIRT_WIDTH);
  uint16_t actual_width = bga_read_register(VBE_DISPI_INDEX_XRES);
  uint16_t actual_height = bga_read_register(VBE_DISPI_INDEX_YRES);
  
  extern int screen_pitch;
  extern int screen_width;
  extern int screen_height;
  
  screen_width = actual_width;
  screen_height = actual_height;
  screen_pitch = actual_virt_width * 4;
  
  bga_width = screen_width;
  bga_height = screen_height;
  
  print_serial("BGA: Actual Resolution: ");
  char wstr[10]; k_itoa_hex(actual_width, wstr); print_serial(wstr); print_serial(" x ");
  char hstr[10]; k_itoa_hex(actual_height, hstr); print_serial(hstr); print_serial("\n");
  print_serial("BGA: Actual Pitch (Virt Width): ");
  char pstr[10]; k_itoa_hex(actual_virt_width, pstr); print_serial(pstr); print_serial("\n");

  // Try PCI for LFB address (Bochs, QEMU, VirtualBox)
  uint8_t bus, slot, func;
  int found = 0;

  // PCI Scan Disabled for Safe Mode Testing (Freezes some real laptops)
  // if (pci_find_device(0x1234, 0x1111, &bus, &slot, &func)) {
  //   print_serial("BGA: Found Bochs/QEMU PCI Device 0x1234:0x1111\n");
  //   found = 1;
  // } else if (pci_find_device(0x80EE, 0xBEEF, &bus, &slot, &func)) {
  //   print_serial("BGA: Found VirtualBox PCI Device 0x80EE:0xBEEF\n");
  //   found = 1;
  // }

  uint64_t bga_phys = 0;
  uint64_t vram_map_bytes = (uint64_t)screen_pitch * actual_height * 3ULL;
  if (vram_map_bytes < 0x2000000ULL) vram_map_bytes = 0x2000000ULL; // At least 32MB
  if (vram_map_bytes > 0x8000000ULL) vram_map_bytes = 0x8000000ULL; // Cap at 128MB

  if (found) {
    uint32_t bar0 = pci_config_read_dword(bus, slot, func, 0x10);
    bga_phys = (uint64_t)(bar0 & 0xFFFFFFF0U);
    bga_lfb = (uint32_t *)paging_map_wc(bga_phys, vram_map_bytes);
    if (!bga_lfb) {
      if (bga_phys >= 0xC0000000ULL && bga_phys < 0xC8000000ULL) {
        bga_lfb = (uint32_t *)0xE0000000;
      } else {
        bga_lfb = (uint32_t *)(uintptr_t)bga_phys;
      }
    }
    print_serial("BGA: PCI LFB mapped WC at 0x");
    char l_str[16];
    k_itoa_hex((uintptr_t)bga_lfb, l_str);
    print_serial(l_str);
    print_serial("\n");

    // Enable bus mastering for the GPU device
    uint16_t cmd = pci_config_read_word(bus, slot, func, 0x04);
    cmd |= 0x07; // I/O + Memory + Bus Master
    pci_config_write_word(bus, slot, func, 0x04, cmd);
  } else {
    boot_info_t *binfo = get_boot_info();
    if (binfo && binfo->magic == BOOT_INFO_MAGIC) {
      bga_phys = ((uint64_t)binfo->fb_addr_hi << 32) | binfo->fb_addr_lo;
    }
    if (bga_phys != 0 && bga_phys != 0xFFFFFFFFULL) {
      bga_lfb = (uint32_t *)paging_map_wc(bga_phys, vram_map_bytes);
    }
    if (!bga_lfb) {
      print_serial(
          "BGA: WARNING - PCI Graphics Device NOT found!\n");
      print_serial(
          "BGA: Falling back to 0xE0000000 - this may not work on all VMs!\n");
      bga_lfb = (uint32_t *)0xE0000000;
    }
  }

  // Clear all 3 potential pages to Black via WC streaming stores
  if (bga_lfb) {
    mmio_memset_wc(bga_lfb, 0, (size_t)actual_height * 3 * actual_virt_width);
  }

  // bga_triple_buffering_enabled is now determined by bga_set_video_mode based on the hypervisor.
  // Ensure display shows LFB+0 (page 0) — reset any Y_OFFSET from previous
  // multi-buffer initialization.
  if (bga_triple_buffering_enabled == 0) {
    bga_current_page = 0;
    bga_back_page = 0;
    bga_third_page = 0;
  } else {
    bga_current_page = 0;
    bga_back_page = 1;
    bga_third_page = 2;
  }
  bga_write_register(VBE_DISPI_INDEX_Y_OFFSET, 0);

  char buf[16];
  print_serial("BGA: Linear Framebuffer at 0x");
  k_itoa_hex((uint32_t)((uint64_t)(uintptr_t)bga_lfb >> 32), buf);
  print_serial(buf);
  print_serial("_");
  k_itoa_hex((uint32_t)(uintptr_t)bga_lfb, buf);
  print_serial(buf);
  print_serial("\n");

  static graphics_device_t bga_dev;
  bga_dev.width = bga_width;
  bga_dev.height = bga_height;
  bga_dev.bpp = bga_bpp;
  extern int screen_pitch;
  bga_dev.pitch = screen_pitch / 4; // in pixels
  bga_dev.lfb_base = bga_lfb;
  bga_dev.vram_size = (uint32_t)vram_map_bytes;
  bga_dev.lfb_phys = bga_phys;
  bga_dev.is_iomem = 1;
  bga_dev.is_wc = 1;
  bga_dev.has_triple_buffer = bga_triple_buffering_enabled;
  bga_dev.flip = bga_flip;
  bga_dev.get_render_buffer = bga_get_render_buffer;
  bga_dev.set_mode = 0; // Not fully mapped yet
  bga_dev.wait_vsync = 0; // Virtual CRTC VBlank clock handled by gfx_device
  bga_dev.get_vblank_status = 0;
  gfx_device_register(&bga_dev);

  return 1;
}

void bga_flip() {
  if (!bga_lfb)
    return;
  if (!bga_triple_buffering_enabled)
    return;

  if (bga_triple_buffering_enabled == 2) {
      // Triple buffer swap
      int next_front = bga_back_page;
      int next_back = bga_third_page;
      int next_third = bga_current_page;
    
      bga_current_page = next_front;
      bga_back_page = next_back;
      bga_third_page = next_third;
  } else if (bga_triple_buffering_enabled == 1) {
      // Double buffer swap
      int next_front = bga_back_page;
      bga_back_page = bga_current_page;
      bga_current_page = next_front;
  }

  // Synchronize with VBlank to eliminate tearing on page flip
  bga_wait_vsync();

  // Memory barrier ensures all framebuffer writes are visible before flip
  __asm__ volatile("sfence" ::: "memory");
  bga_write_register(VBE_DISPI_INDEX_Y_OFFSET, bga_current_page * bga_height);
  __asm__ volatile("sfence" ::: "memory");
}

uint32_t *bga_get_render_buffer() {
  if (!bga_lfb)
    return 0;

  if (!bga_triple_buffering_enabled)
    return bga_lfb;

  // Safety: validate page index is within bounds
  if (bga_triple_buffering_enabled == 2) {
      if (bga_back_page < 0 || bga_back_page > 2)
          bga_back_page = 0;
  } else {
      if (bga_back_page < 0 || bga_back_page > 1)
          bga_back_page = 0;
  }

  // Return the BACK buffer
  return bga_lfb + (bga_back_page * (uintptr_t)bga_width * bga_height);
}

int bga_get_vblank_status(void) {
  return 0;
}

void bga_wait_vsync(void) {
  // Emulated BGA framebuffer has no hardware vertical retrace register.
  // Frame cadence is locked to 60 FPS by the desktop compositor loop.
}
