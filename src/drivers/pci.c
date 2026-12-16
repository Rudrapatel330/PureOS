#include "pci.h"
#include "../kernel/string.h"
#include "../kernel/bootlog.h"
#include "ahci.h"
#include "nvme.h"
#include "ac97.h"
#include "wifi.h"
#include "sound/hda.h"
#include "es1370.h"
#include "ports.h"
#include "usb/uhci.h"
#include "virtio/virtio_net.h"
#include "../kernel/hal/ioapic_rust.h"
#include "../kernel/spinlock.h"
#include "paging.h"
#define __PUREOS__
#define ACPI_USE_LOCAL_CACHE
#include "../kernel/acpica_clean/source/include/acpi.h"
#include "i2c_hid.h"

extern void print_serial(const char *str);
#include "../boot/boot_info.h"
extern void kernel_diag_band(uint32_t y_start, uint32_t height, uint32_t color);

uint64_t g_xhci_mmio_base = 0;
int g_xhci_detected = 0;

#if defined(PUREOS_OS_OWNS_XHCI) && defined(PUREOS_XHCI_HW_IRQ)
static uint64_t xhci_irq_count_wrapper(void *regs) {
  extern volatile uint32_t g_xhci_irq_count;
  g_xhci_irq_count++;
  extern uint64_t rust_xhci_handle_irq(void *regs);
  return rust_xhci_handle_irq(regs);
}
#endif

static spinlock_irq_t pci_config_lock = {{0}, 0};

static inline uint32_t pci_cfg_addr(uint8_t bus, uint8_t slot, uint8_t func,
                                    uint8_t offset) {
  return (uint32_t)(((uint32_t)bus << 16) | ((uint32_t)slot << 11) |
                    ((uint32_t)func << 8) | (offset & 0xFCU) | 0x80000000U);
}

static inline uint32_t pci_cfg_read32_unlocked(uint8_t bus, uint8_t slot,
                                               uint8_t func, uint8_t offset) {
  outl(PCI_CONFIG_ADDRESS, pci_cfg_addr(bus, slot, func, offset));
  return inl(PCI_CONFIG_DATA);
}

static inline void pci_cfg_write32_unlocked(uint8_t bus, uint8_t slot,
                                            uint8_t func, uint8_t offset,
                                            uint32_t data) {
  outl(PCI_CONFIG_ADDRESS, pci_cfg_addr(bus, slot, func, offset));
  outl(PCI_CONFIG_DATA, data);
}

uint32_t pci_config_read_dword(uint8_t bus, uint8_t slot, uint8_t func,
                               uint8_t offset) {
  spinlock_irq_acquire(&pci_config_lock);
  uint32_t tmp = pci_cfg_read32_unlocked(bus, slot, func, offset);
  spinlock_irq_release(&pci_config_lock);
  return tmp;
}

void pci_config_write_dword(uint8_t bus, uint8_t slot, uint8_t func,
                            uint8_t offset, uint32_t data) {
  spinlock_irq_acquire(&pci_config_lock);
  pci_cfg_write32_unlocked(bus, slot, func, offset, data);
  spinlock_irq_release(&pci_config_lock);
}

void pci_config_write_word(uint8_t bus, uint8_t slot, uint8_t func,
                           uint8_t offset, uint16_t data) {
  spinlock_irq_acquire(&pci_config_lock);
  uint32_t cur = pci_cfg_read32_unlocked(bus, slot, func, offset);
  uint32_t shift = (offset & 2U) * 8U;
  uint32_t new_val = (cur & ~(0xFFFFU << shift)) | (((uint32_t)data & 0xFFFFU) << shift);
  pci_cfg_write32_unlocked(bus, slot, func, offset, new_val);
  spinlock_irq_release(&pci_config_lock);
}

void pci_config_write_byte(uint8_t bus, uint8_t slot, uint8_t func,
                           uint8_t offset, uint8_t data) {
  spinlock_irq_acquire(&pci_config_lock);
  uint32_t cur = pci_cfg_read32_unlocked(bus, slot, func, offset);
  uint32_t shift = (offset & 3U) * 8U;
  uint32_t new_val = (cur & ~(0xFFU << shift)) | (((uint32_t)data & 0xFFU) << shift);
  pci_cfg_write32_unlocked(bus, slot, func, offset, new_val);
  spinlock_irq_release(&pci_config_lock);
}

uint16_t pci_config_read_word(uint8_t bus, uint8_t slot, uint8_t func,
                              uint8_t offset) {
  spinlock_irq_acquire(&pci_config_lock);
  uint32_t raw = pci_cfg_read32_unlocked(bus, slot, func, offset);
  spinlock_irq_release(&pci_config_lock);
  return (uint16_t)((raw >> ((offset & 2U) * 8U)) & 0xFFFFU);
}

uint8_t pci_config_read_byte(uint8_t bus, uint8_t slot, uint8_t func,
                             uint8_t offset) {
  spinlock_irq_acquire(&pci_config_lock);
  uint32_t raw = pci_cfg_read32_unlocked(bus, slot, func, offset);
  spinlock_irq_release(&pci_config_lock);
  return (uint8_t)((raw >> ((offset & 3U) * 8U)) & 0xFFU);
}

int pci_decode_bar(uint8_t bus, uint8_t slot, uint8_t func, uint8_t bar_idx,
                   uint64_t *base_out, int *is_io_out, int *is_64_out) {
  if (bar_idx >= 6 || !base_out) return -1;
  uint16_t ven = pci_config_read_word(bus, slot, func, 0x00);
  if (ven == 0xFFFFU) return -1;

  uint8_t hdr = pci_config_read_byte(bus, slot, func, 0x0E) & 0x7FU;
  if (hdr == 0x01U && bar_idx >= 2) return -1;
  if (hdr > 0x01U) return -1;

  uint8_t bar_off = (uint8_t)(0x10U + bar_idx * 4U);
  uint32_t bar = pci_config_read_dword(bus, slot, func, bar_off);
  if (bar == 0 || bar == 0xFFFFFFFFU) return -1;

  if (bar & 0x01U) {
    uint64_t base = (uint64_t)(bar & 0xFFFFFFFCU);
    if (base == 0) return -1;
    *base_out = base;
    if (is_io_out) *is_io_out = 1;
    if (is_64_out) *is_64_out = 0;
    return 0;
  }

  int is_64 = ((bar & 0x06U) == 0x04U);
  if (is_64 && ((hdr == 0x00U && bar_idx >= 5) || (hdr == 0x01U && bar_idx >= 1))) {
    return -1;
  }
  uint64_t base = (uint64_t)(bar & 0xFFFFFFF0U);
  if (is_64) {
    uint32_t hi = pci_config_read_dword(bus, slot, func, (uint8_t)(bar_off + 4U));
    base |= ((uint64_t)hi << 32);
  }
  if (base == 0) return -1;

  *base_out = base;
  if (is_io_out) *is_io_out = 0;
  if (is_64_out) *is_64_out = is_64;
  return 0;
}

uint64_t pci_probe_bar_size(uint8_t bus, uint8_t slot, uint8_t func,
                            uint8_t bar_idx) {
  if (bar_idx >= 6) return 0;
  uint16_t ven = pci_config_read_word(bus, slot, func, 0x00);
  if (ven == 0xFFFFU) return 0;

  uint8_t hdr = pci_config_read_byte(bus, slot, func, 0x0E) & 0x7FU;
  if (hdr == 0x01U && bar_idx >= 2) return 0;
  if (hdr > 0x01U) return 0;

  uint8_t bar_off = (uint8_t)(0x10U + bar_idx * 4U);
  uint32_t orig_lo = pci_config_read_dword(bus, slot, func, bar_off);
  int is_io = (orig_lo & 0x01U) != 0;
  int is_64 = !is_io && ((orig_lo & 0x06U) == 0x04U);
  if (is_64 && ((hdr == 0x00U && bar_idx >= 5) || (hdr == 0x01U && bar_idx >= 1))) {
    return 0;
  }

  uint16_t orig_cmd = pci_config_read_word(bus, slot, func, 0x04);
  pci_config_write_word(bus, slot, func, 0x04, (uint16_t)(orig_cmd & ~0x0003U));

  pci_config_write_dword(bus, slot, func, bar_off, 0xFFFFFFFFU);
  uint32_t sz_lo = pci_config_read_dword(bus, slot, func, bar_off);
  pci_config_write_dword(bus, slot, func, bar_off, orig_lo);

  uint64_t size = 0;
  if (is_64) {
    uint32_t orig_hi = pci_config_read_dword(bus, slot, func, (uint8_t)(bar_off + 4U));
    pci_config_write_dword(bus, slot, func, (uint8_t)(bar_off + 4U), 0xFFFFFFFFU);
    uint32_t sz_hi = pci_config_read_dword(bus, slot, func, (uint8_t)(bar_off + 4U));
    pci_config_write_dword(bus, slot, func, (uint8_t)(bar_off + 4U), orig_hi);
    uint64_t m64 = ((uint64_t)sz_hi << 32) | (sz_lo & 0xFFFFFFF0U);
    if (m64 != 0 && !(sz_lo == 0xFFFFFFFFU && sz_hi == 0xFFFFFFFFU)) {
      size = (~m64) + 1ULL;
    }
  } else if (is_io) {
    uint32_t m32 = sz_lo & 0xFFFFFFFCU;
    if (m32 != 0 && sz_lo != 0xFFFFFFFFU) {
      if ((m32 & 0xFFFF0000U) == 0) m32 |= 0xFFFF0000U;
      size = (uint64_t)((~m32) + 1U);
    }
  } else {
    uint32_t m32 = sz_lo & 0xFFFFFFF0U;
    if (m32 != 0 && sz_lo != 0xFFFFFFFFU) {
      size = (uint64_t)((~m32) + 1U);
    }
  }

  pci_config_write_word(bus, slot, func, 0x04, orig_cmd);
  return size;
}

int pci_find_capability(uint8_t bus, uint8_t slot, uint8_t func,
                        uint8_t cap_id, uint8_t *offset_out) {
  uint16_t ven = pci_config_read_word(bus, slot, func, 0x00);
  if (ven == 0xFFFFU) return -1;

  uint16_t pci_status = pci_config_read_word(bus, slot, func, 0x06);
  if (!(pci_status & (1U << 4))) return -1;

  uint8_t cap_ptr = pci_config_read_byte(bus, slot, func, 0x34);
  int cap_guard = 48;
  while (cap_ptr >= 0x40U && (cap_ptr & 3U) == 0 && --cap_guard >= 0) {
    uint8_t cur_id = pci_config_read_byte(bus, slot, func, cap_ptr);
    if (cur_id == cap_id) {
      if (offset_out) *offset_out = cap_ptr;
      return 0;
    }
    uint8_t next_ptr = pci_config_read_byte(bus, slot, func, (uint8_t)(cap_ptr + 1U));
    if (next_ptr == cap_ptr) break;
    cap_ptr = next_ptr;
  }
  return -1;
}

void pci_enable_bus_master(uint8_t bus, uint8_t slot, uint8_t func,
                           int enable_io, int enable_mem) {
  uint16_t cmd = pci_config_read_word(bus, slot, func, 0x04);
  cmd |= 0x0004U; // Bus Master
  if (enable_io) cmd |= 0x0001U;
  if (enable_mem) cmd |= 0x0002U;
  pci_config_write_word(bus, slot, func, 0x04, cmd);
}

void pci_check_device(uint8_t bus, uint8_t device, uint8_t function) {
  uint16_t vendorID = pci_config_read_word(bus, device, function, 0);
  if (vendorID == 0xFFFF)
    return; // Device/Function doesn't exist

  char buf[16];
  print_serial("PCI: Found device - Bus: ");
  k_itoa(bus, buf);
  print_serial(buf);
  print_serial(" Slot: ");
  k_itoa(device, buf);
  print_serial(buf);
  print_serial(" Func: ");
  k_itoa(function, buf);
  print_serial(buf);

  print_serial(" Vendor: 0x");
  k_itoa_hex(vendorID, buf);
  print_serial(buf);

  uint16_t deviceID = pci_config_read_word(bus, device, function, 2);
  print_serial(" Device: 0x");
  k_itoa_hex(deviceID, buf);
  print_serial(buf);

  uint16_t classCode = pci_config_read_word(bus, device, function, 10);
  uint8_t headerType = pci_config_read_byte(bus, device, function, 0x0E) & 0x7FU;
  print_serial(" Class: 0x");
  k_itoa_hex(classCode, buf);
  print_serial(buf);

  boot_info_t *binfo = (boot_info_t *)BOOT_INFO_ADDR;
  int live_ram_boot = (binfo && binfo->magic == BOOT_INFO_MAGIC &&
                       binfo->boot_method == BOOT_METHOD_UEFI && binfo->data_present);

  if (classCode == 0x0101 && headerType == 0x00U) {
    print_serial(" [IDE DETECTED]\n");
    if (!live_ram_boot) {
      extern void ata_init(void);
      ata_init();
    }
  }
  if (classCode == 0x0106 && headerType == 0x00U) {
    print_serial(" [AHCI DETECTED]\n");
    if (!live_ram_boot) {
      uint64_t bar5_base = 0;
      int bar5_io = 0, bar5_64 = 0;
      if (pci_decode_bar(bus, device, function, 5, &bar5_base, &bar5_io, &bar5_64) == 0 &&
          !bar5_io) {
        pci_enable_bus_master(bus, device, function, 0, 1);
        ahci_init((uint32_t)bar5_base);
      } else {
        print_serial(" [AHCI INVALID BAR5]\n");
      }
    }
  }
  if (classCode == 0x0108 && headerType == 0x00U) {
    print_serial(" [NVMe DETECTED]\n");
    if (!live_ram_boot) {
      nvme_init(bus, device, function);
    }
  }
  if (classCode == 0x0280 && headerType == 0x00U) {
    print_serial(" [WI-FI CONTROLLER DETECTED]\n");
    wifi_pci_probe(bus, device, function, vendorID, deviceID);
  }
  if (classCode == 0x0403 && headerType == 0x00U) {
    print_serial(" [HD AUDIO DETECTED]\n");
    bootlogf("PCI: HDA found B%u D%u F%u Ven 0x%x Dev 0x%x", bus, device, function, vendorID, deviceID);
    hda_init(bus, device, function);
  }
  if (classCode == 0x0401 || (vendorID == 0x8086 && (deviceID == 0x2415 || deviceID == 0x2425 || deviceID == 0x2445 || deviceID == 0x2485 || deviceID == 0x24C5 || deviceID == 0x24D5))) {
    uint32_t bar0 = pci_config_read_dword(bus, device, function, 0x10);
    if ((bar0 & 0x01U) == 0 && vendorID == 0x8086) {
      print_serial(" [INTEL MMIO AUDIO / HDA FALLBACK]\n");
      bootlogf("PCI: Intel Audio 0x0401 MMIO B%u D%u F%u Dev 0x%x", bus, device, function, deviceID);
      hda_init(bus, device, function);
    } else {
      print_serial(" [AC97 AUDIO DETECTED]\n");
      // Enable Bus Master (bit 2) and I/O Space (bit 0)
      uint16_t cmd = pci_config_read_word(bus, device, function, 0x04);
      cmd |= 0x05;
      pci_config_write_word(bus, device, function, 0x04, cmd);

      uint32_t bar1 = pci_config_read_dword(bus, device, function, 0x14);
      uint8_t irq = pci_config_read_byte(bus, device, function, 0x3C);

      char hx[16];
      print_serial("  AC97 BAR0: 0x");
      k_itoa_hex(bar0 & 0xFFFFFFFC, hx); print_serial(hx);
      print_serial(" BAR1: 0x");
      k_itoa_hex(bar1 & 0xFFFFFFFC, hx); print_serial(hx);
      print_serial(" IRQ: ");
      k_itoa(irq, hx); print_serial(hx);
      print_serial("\n");

      extern void ac97_init(uint32_t nambar, uint32_t nabmbar, uint8_t irq);
      ac97_init(bar0 & 0xFFFFFFFC, bar1 & 0xFFFFFFFC, irq);
    }
  }
  // Comprehensive Intel Serial IO / LPSS / AMD FCH I2C Controller Detection
  int is_i2c_controller = 0;

  // Never treat SPI flash, UART, or SPI controllers as I2C
  int is_known_non_i2c = 0;
  if (vendorID == 0x8086) {
    if (deviceID == 0x7A24 || deviceID == 0x7AA4 || deviceID == 0x51A4 || deviceID == 0x54A4 ||
        deviceID == 0xA324 || deviceID == 0x02A4 || deviceID == 0x06A4 || deviceID == 0x9D24 ||
        deviceID == 0x7A28 || deviceID == 0x7A29 || deviceID == 0x7A2A || deviceID == 0x7A2B ||
        deviceID == 0x7A5C || deviceID == 0x7A79 || deviceID == 0x7A7B || deviceID == 0x7A7E ||
        deviceID == 0x7AA8 || deviceID == 0x7AA9 || deviceID == 0x7AAA || deviceID == 0x7AAB ||
        deviceID == 0x7ADC || deviceID == 0x7AF9 || deviceID == 0x7AFB || deviceID == 0x7AFE ||
        deviceID == 0x51A8 || deviceID == 0x51A9 || deviceID == 0x51AA || deviceID == 0x51AB ||
        deviceID == 0x51FB || deviceID == 0x51C7 || deviceID == 0x54A8 || deviceID == 0x54A9 ||
        deviceID == 0x54AA || deviceID == 0x54AB || deviceID == 0x54FB || deviceID == 0x54C7) {
      is_known_non_i2c = 1;
    }
  }

  // Intel Serial IO I2C Device IDs (Alder Lake, Raptor Lake, Meteor Lake, Tiger Lake, Ice Lake, Comet Lake, Coffee Lake, Skylake, Apollo/Gemini Lake, Elkhart/Jasper Lake, Arrow/Lunar Lake)
  if (vendorID == 0x8086 && !is_known_non_i2c) {
    if ((deviceID >= 0x7A4C && deviceID <= 0x7A4F) || // Alder Lake-S / Raptor Lake-S I2C0-3
        (deviceID >= 0x7A7C && deviceID <= 0x7A7D) || // Alder Lake-S / Raptor Lake-S I2C4-5
        (deviceID >= 0x51E8 && deviceID <= 0x51EB) || // Alder Lake-P / Raptor Lake-P I2C0-3
        (deviceID >= 0x54E8 && deviceID <= 0x54EB) || // Alder Lake-N I2C0-3
        (deviceID >= 0x7ACC && deviceID <= 0x7ACF) || // Alder Lake-M I2C0-3
        (deviceID >= 0x51C5 && deviceID <= 0x51C8) || // Alder Lake I2C
        (deviceID >= 0x51D8 && deviceID <= 0x51D9) || // Alder Lake I2C
        (deviceID >= 0x7E78 && deviceID <= 0x7E7B) || // Meteor Lake I2C0-3
        (deviceID >= 0x7F78 && deviceID <= 0x7F79) || // Meteor Lake
        (deviceID >= 0x7E50 && deviceID <= 0x7E51) || // Meteor Lake
        (deviceID >= 0x7F4C && deviceID <= 0x7F4F) || // Meteor Lake
        (deviceID >= 0xA0E8 && deviceID <= 0xA0EB) || // Tiger Lake-LP I2C0-3
        (deviceID >= 0x43E8 && deviceID <= 0x43EB) || // Tiger Lake-H I2C0-3
        (deviceID >= 0x34E8 && deviceID <= 0x34EB) || // Ice Lake I2C0-3
        (deviceID >= 0x02E8 && deviceID <= 0x02EB) || // Comet Lake-LP I2C0-3
        (deviceID >= 0x06E8 && deviceID <= 0x06EB) || // Comet Lake-H I2C0-3
        (deviceID >= 0xA368 && deviceID <= 0xA36B) || // Cannon/Coffee Lake I2C0-3
        (deviceID >= 0x9DE8 && deviceID <= 0x9DEB) || // Whiskey Lake I2C0-3
        (deviceID >= 0x9D60 && deviceID <= 0x9D65) || // Skylake/Kaby Lake I2C0-5
        (deviceID >= 0xA160 && deviceID <= 0xA162) || // Skylake-H I2C0-2
        (deviceID >= 0x31AC && deviceID <= 0x31B2) || // Gemini Lake I2C
        (deviceID >= 0x5AAC && deviceID <= 0x5AB2) || // Apollo Lake I2C
        (deviceID >= 0x4B78 && deviceID <= 0x4B7B) || // Elkhart Lake I2C
        (deviceID >= 0x4DC8 && deviceID <= 0x4DC9) || // Jasper Lake I2C
        (deviceID == 0x7778 || deviceID == 0x7779 || deviceID == 0xA878 || deviceID == 0xA879 || deviceID == 0x5778)) {
      is_i2c_controller = 1;
    } else if (bus == 0 && (device == 21 || device == 25) && (classCode == 0x0C80 || classCode == 0x1180)) {
      is_i2c_controller = 1;
    }
  }

  // AMD FCH / Promontory I2C Device IDs
  if (vendorID == 0x1022) {
    if (deviceID == 0x1579 || deviceID == 0x1453 || deviceID == 0x15E6 ||
        deviceID == 0x145C || deviceID == 0x15E5 || deviceID == 0x1634 ||
        deviceID == 0x790B || deviceID == 0x14E8 || deviceID == 0x14E9) {
      is_i2c_controller = 1;
    }
  }

  if (is_i2c_controller) {
    uint32_t bar0 = pci_config_read_dword(bus, device, function, 0x10);
    uint32_t bar1 = pci_config_read_dword(bus, device, function, 0x14);
    if ((bar0 & 0x01) == 0) { // Memory BAR
      uint64_t i2c_mmio = (uint64_t)(bar0 & 0xFFFFFFF0UL);
      if ((bar0 & 0x6) == 0x4) i2c_mmio |= ((uint64_t)bar1 << 32);

      // If BIOS left BAR0 unassigned (base address 0), assign standard Intel PCH MMIO
      if (i2c_mmio == 0 && vendorID == 0x8086) {
        uint32_t assigned = 0;
        if (bus == 0 && device == 21) {
          assigned = 0xFE020000UL + ((uint32_t)function * 0x2000UL);
        } else if (bus == 0 && device == 25) {
          assigned = 0xFE028000UL + ((uint32_t)function * 0x2000UL);
        } else {
          assigned = 0xFE020000UL;
        }
        if (assigned != 0) {
          pci_config_write_dword(bus, device, function, 0x10, assigned | (bar0 & 0x0FUL));
          pci_config_write_dword(bus, device, function, 0x14, 0);
          uint16_t cmd = pci_config_read_word(bus, device, function, 0x04);
          cmd |= 0x06; // Memory Space + Bus Master
          pci_config_write_word(bus, device, function, 0x04, cmd);
          bar0 = pci_config_read_dword(bus, device, function, 0x10);
          bar1 = pci_config_read_dword(bus, device, function, 0x14);
          if (bus == 0 && device == 21 && function == 0) {
            g_d21_bar = bar0;
          }
          if ((bar0 & 0xFFFFFFF0UL) != 0) {
            i2c_mmio = (uint64_t)(bar0 & 0xFFFFFFF0UL);
            if ((bar0 & 0x6) == 0x4) i2c_mmio |= ((uint64_t)bar1 << 32);
          } else {
            i2c_mmio = (uint64_t)assigned;
          }
        }
      }

      if (i2c_mmio != 0) {
        print_serial(" [SERIAL IO I2C (TOUCHPAD HOST) DETECTED]\n");
        bootlogf("PCI: I2C Host (Touchpad) B%u D%u F%u Ven 0x%x Dev 0x%x", bus, device, function, vendorID, deviceID);
        uint16_t cmd = pci_config_read_word(bus, device, function, 0x04);
        pci_config_write_word(bus, device, function, 0x04, cmd | 0x06);
        bootlogf("  I2C BAR0: 0x%x", (uint32_t)i2c_mmio);
        if (g_pci_i2c_host_count < MAX_I2C_HOSTS) {
          g_pci_i2c_hosts[g_pci_i2c_host_count].bus = bus;
          g_pci_i2c_hosts[g_pci_i2c_host_count].device = device;
          g_pci_i2c_hosts[g_pci_i2c_host_count].function = function;
          g_pci_i2c_hosts[g_pci_i2c_host_count].mmio_phys = i2c_mmio;
          g_pci_i2c_hosts[g_pci_i2c_host_count].pci_id = ((uint32_t)vendorID << 16) | deviceID;
          if (g_pci_i2c_host_count == 0) g_i2c_h0_bar = (uint32_t)i2c_mmio;
          if (g_pci_i2c_host_count == 1) g_i2c_h1_bar = (uint32_t)i2c_mmio;
          g_pci_i2c_host_count++;
        }
        i2c_hid_pci_init(bus, device, function, i2c_mmio);
      }
    }
  }
  if ((classCode >> 8) == 0x0C && (classCode & 0xFF) == 0x03) {
    uint8_t progIF = (uint8_t)((pci_config_read_word(bus, device, function, 8) >> 8) & 0xFF);
    if (progIF == 0x00) {
      print_serial(" [USB UHCI - SKIPPED]");
    } else if (progIF == 0x10) {
      print_serial(" [USB OHCI - SKIPPED]");
    } else if (progIF == 0x20) {
      print_serial(" [USB EHCI - SKIPPED]");
    } else if (progIF == 0x30) {
      print_serial(" [USB xHCI (USB 3.0) DETECTED]\n");
      bootlogf("PCI: xHCI found B%u D%u F%u", bus, device, function);
      char hx[16];

      // Read original BARs
      uint32_t bar0 = pci_config_read_dword(bus, device, function, 0x10);
      uint32_t bar1 = pci_config_read_dword(bus, device, function, 0x14);
      int is_64bit = ((bar0 & 0x6) == 0x4); // Type bits = 10 → 64-bit BAR
      uint64_t orig_addr = (bar0 & 0xFFFFFFF0);
      if (is_64bit) orig_addr |= ((uint64_t)bar1 << 32);

      bootlogf("xHCI: BAR0=0x%x%s", (uint32_t)orig_addr,
               is_64bit ? " (64-bit)" : "");
      print_serial("  Original BAR0: 0x");
      k_itoa_hex(bar0, hx); print_serial(hx);
      if (is_64bit) {
        print_serial(" BAR1: 0x");
        k_itoa_hex(bar1, hx); print_serial(hx);
      }
      print_serial("\n");

#ifdef PUREOS_OS_OWNS_XHCI
      kernel_diag_band(315, 1, 0xFFFF00); // Yellow: xHCI detected
      static int s_xhci_initialized = 0;
      if (s_xhci_initialized) {
        print_serial("  xHCI: Primary controller already initialized, skipping secondary.\n");
        return;
      }
      s_xhci_initialized = 1;

      // DO NOT reprogram the BAR on real hardware! The PCI root bridge might not
      // route our arbitrarily chosen address. Instead, map the BIOS-assigned
      // physical address into our virtual address space.
      extern uint32_t *framebuffer;
      extern uint16_t screen_width;
      extern void fast_fill(uint32_t *dest, uint32_t color, uint32_t count);

      if (framebuffer) fast_fill(framebuffer + (screen_width * 156), 0xFFFFFFFF, screen_width * 3); // White: Pre-mapping

      // Use standard 2MB window (covers capability, operational, runtime, doorbells, and ext caps)
      // without writing 0xFFFFFFFF to BAR0 on live hardware while BIOS SMM is active.
      uint64_t bar_size = 0x200000;

      uint64_t mmio_base;
      if (orig_addr == 0) {
        print_serial("  xHCI BAR is 0! Cannot initialize.\n");
        bootlog("xHCI: BAR is 0, aborting");
        return;
      }

      extern pml4_table_t *kernel_pml4;

      if (kernel_pml4) {
        for (uint64_t pa = (orig_addr & ~0xFFFULL);
             pa < orig_addr + bar_size;
             pa += 0x1000) {
          page_t *p = get_page(pa, 0, kernel_pml4);
          if (p) {
            p->pcd = 1; // Cache Disable (UC) for MMIO
            p->pwt = 1; // Write-Through
            __asm__ volatile("invlpg (%0)" : : "r"(pa) : "memory");
          }
        }
      }

      if (orig_addr < 0xC0000000ULL) {
        // Physical address is directly accessible within kernel's 0-3GB identity map
        mmio_base = orig_addr;
        print_serial("  xHCI: Using uncached identity-mapped MMIO address: 0x");
        char sz_buf[16];
        k_itoa_hex((uint32_t)orig_addr, sz_buf);
        print_serial(sz_buf);
        print_serial("\n");
        bootlog("xHCI: Using 3GB uncached identity-mapped BAR");
      } else {
        extern void *paging_map_mmio(uint64_t physical_addr, uint64_t size);
        void *mapped = paging_map_mmio(orig_addr, bar_size);
        mmio_base = mapped ? (uint64_t)(uintptr_t)mapped : orig_addr;
        bootlog("xHCI: Mapped BAR via paging_map_mmio");
      }
      kernel_diag_band(316, 1, 0xFFA500); // Orange: MMIO mapped

      print_serial("  MMIO VBase: 0x");
      k_itoa_hex((uint32_t)(mmio_base >> 32), hx); print_serial(hx); print_serial("_");
      k_itoa_hex((uint32_t)mmio_base, hx); print_serial(hx);
      print_serial(" -> Evaluating _OSC...\n");
      
      ACPI_HANDLE pci0_handle;
      if (ACPI_SUCCESS(AcpiGetHandle(NULL, "\\_SB.PCI0", &pci0_handle))) {
          // UUID for PCI/PCIe _OSC: 33DB4D5B-1FF7-401C-9657-7441C03DD766
          uint8_t pci_osc_uuid[16] = {
              0x5B, 0x4D, 0xDB, 0x33, 0xF7, 0x1F, 0x1C, 0x40, 
              0x96, 0x57, 0x74, 0x41, 0xC0, 0x3D, 0xD7, 0x66
          };

          uint32_t caps[3] = {
              0x00000000, // Query Support (Bit 0) and reserved
              0x0000001F, // Support Field (Native Hot Plug, PME, AER, etc.)
              0x0000001F  // Control Field
          };

          ACPI_OBJECT osc_args[4];
          osc_args[0].Type = ACPI_TYPE_BUFFER;
          osc_args[0].Buffer.Length = 16;
          osc_args[0].Buffer.Pointer = pci_osc_uuid;
          osc_args[1].Type = ACPI_TYPE_INTEGER;
          osc_args[1].Integer.Value = 1; // Revision
          osc_args[2].Type = ACPI_TYPE_INTEGER;
          osc_args[2].Integer.Value = 3; // Count
          osc_args[3].Type = ACPI_TYPE_BUFFER;
          osc_args[3].Buffer.Length = sizeof(caps);
          osc_args[3].Buffer.Pointer = (UINT8*)caps;

          ACPI_OBJECT_LIST input;
          input.Count = 4;
          input.Pointer = osc_args;

          ACPI_BUFFER output;
          output.Length = ACPI_ALLOCATE_BUFFER;
          output.Pointer = NULL;

          ACPI_STATUS status = AcpiEvaluateObject(pci0_handle, "_OSC", &input, &output);
          if (ACPI_SUCCESS(status)) {
              bootlog("xHCI: ACPI _OSC evaluated successfully (ownership granted)");
              if (output.Pointer) AcpiOsFree(output.Pointer);
          } else {
              bootlogf("xHCI: ACPI _OSC failed: %s", AcpiFormatException(status));
          }
      } else {
          bootlog("xHCI: _OSC failed: \\_SB.PCI0 not found");
      }
      kernel_diag_band(317, 1, 0xFF00FF); // Magenta: _OSC evaluated

      // Enable Bus Mastering + Memory Space. Keep INTx DISABLED (bit 10 SET).
      uint16_t cmd2 = pci_config_read_word(bus, device, function, 0x04);
      cmd2 |= 0x06;      // Bit 1 (Mem) + Bit 2 (Master)
      cmd2 |= (1 << 10); // Bit 10 (Interrupt Disable) = 1: no pin IRQs
      pci_config_write_word(bus, device, function, 0x04, cmd2);
      kernel_diag_band(318, 1, 0x00FFFF); // Cyan: PCI cmd updated

      // Ensure the xHCI controller is in PCI Power State D0 (fully powered).
      uint8_t pm_cap = 0;
      if (pci_find_capability(bus, device, function, 0x01, &pm_cap) == 0) {
        uint16_t pmcsr = pci_config_read_word(bus, device, function, (uint8_t)(pm_cap + 4));
        if ((pmcsr & 0x03) != 0) {
          print_serial("  xHCI: Switching PCI Power State to D0\n");
          bootlog("xHCI: Switching PCI Power State to D0");
          pmcsr &= ~0x03;
          pci_config_write_word(bus, device, function, (uint8_t)(pm_cap + 4), pmcsr);
          for (int ms = 0; ms < 10000; ms++) {
            outb(0x80, 0); // 10ms settling delay
          }
        }
      }
      kernel_diag_band(319, 1, 0xFF1493); // DeepPink: D0 power verified

      uint8_t irq = pci_config_read_byte(bus, device, function, 0x3C);
      if (irq != 255) {
        print_serial("  xHCI IRQ line: 0x");
        char hx[16];
        extern void k_itoa_hex(uint32_t val, char* buf);
        k_itoa_hex(irq, hx);
        print_serial(hx);
        print_serial(" (INTx kept disabled - tick polling services events)\n");
        bootlogf("xHCI: IRQ line=0x%x present but INTx disabled (poll mode)", irq);
#ifdef PUREOS_XHCI_HW_IRQ
        extern void register_interrupt_handler(uint8_t n, void* handler);
        register_interrupt_handler(32 + irq, xhci_irq_count_wrapper);
        bootlogf("xHCI: IRQ line=0x%x registered (vector %u)", irq, 32 + irq);

        // Unmask the IRQ in the PIC
        uint16_t port = (irq < 8) ? 0x21 : 0xA1;
        uint8_t bit = (irq < 8) ? irq : (irq - 8);
        uint8_t val = inb(port);
        outb(port, val & ~(1 << bit));
#endif
      } else {
        print_serial("  xHCI IRQ: None\n");
        bootlog("xHCI: No IRQ line in config space (MSI-only?)");
      }
      // ============================================================
      // USB Legacy Support Handoff (USBLEGSUP)
      // The BIOS owns the xHCI controller via SMM. We MUST ask it
      // to release ownership before touching the controller, or the
      // SMM handler will trap our reset and freeze the CPU.
      // ============================================================
      {
        // Read HCCPARAMS1 (offset 0x10 from cap base) to get Extended Caps pointer
        volatile uint32_t *cap_base = (volatile uint32_t *)(uintptr_t)mmio_base;
        uint32_t hccparams1 = cap_base[0x10 / 4];
        kernel_diag_band(320, 1, 0x00BFFF); // DeepSkyBlue: HCCPARAMS1 read OK

        if (hccparams1 == 0xFFFFFFFF || hccparams1 == 0) {
          print_serial("  xHCI: Controller MMIO returned invalid HCCPARAMS1, skipping handoff.\n");
          bootlogf("xHCI: MMIO invalid HCCPARAMS1 0x%x, skipping handoff", hccparams1);
          goto xhci_launch;
        }

        uint32_t ext_cap_offset = (hccparams1 >> 16) << 2; // bits 31:16, in DWORDs
        if (ext_cap_offset == 0) {
          print_serial("  xHCI: No extended capabilities present, skipping handoff.\n");
          bootlog("xHCI: ExtCapOff is 0, skipping handoff");
          goto xhci_launch;
        }

        print_serial("  xHCI: Looking for USBLEGSUP...\n");
        bootlogf("xHCI: HCCPARAMS1=0x%x ExtCapOff=0x%x", hccparams1, ext_cap_offset);

        int found_legacy = 0;
        int walk_guard = 32;
        while (ext_cap_offset >= 4 && ext_cap_offset < bar_size && --walk_guard >= 0) {
          volatile uint32_t *ext_cap = (volatile uint32_t *)((uintptr_t)mmio_base + ext_cap_offset);
          uint32_t val = *ext_cap;
          if (val == 0xFFFFFFFF || val == 0) {
            print_serial("  xHCI: Extended cap read invalid, aborting walk.\n");
            break;
          }
          uint8_t cap_id = val & 0xFF;
          uint8_t next_offset = (val >> 8) & 0xFF;

          if (cap_id == 1) { // USB Legacy Support Capability
            found_legacy = 1;
            kernel_diag_band(321, 1, 0xFFFFFF); // White: USBLEGSUP found
            bootlogf("xHCI: USBLEGSUP found at offset 0x%x val=0x%x", ext_cap_offset, val);

            int bios_owns = (val >> 16) & 1;  // Bit 16: HC BIOS Owned Semaphore
            int os_owns = (val >> 24) & 1;     // Bit 24: HC OS Owned Semaphore

            if (bios_owns) {
              print_serial("  xHCI: BIOS owns controller, requesting handoff...\n");
              bootlog("xHCI: BIOS owns controller, setting OS semaphore...");
              kernel_diag_band(322, 1, 0x0000FF); // Blue: Setting OS semaphore

              // Set HC OS Owned Semaphore (bit 24)
              *ext_cap = val | (1 << 24);

              // Wait up to 1000ms (1 full second) for BIOS to clear its ownership bit (bit 16).
              // Linux pci-quirks specifies a true 1-second timeout.
              extern uint32_t get_timer_ticks(void);
              uint32_t start_tick = get_timer_ticks();
              int released = 0;

              while ((get_timer_ticks() - start_tick) < 250) { // 250 ticks @ 250Hz = 1000ms
                val = *ext_cap;
                if (val == 0xFFFFFFFF) break;
                if (!((val >> 16) & 1)) {
                  released = 1;
                  break; // BIOS released!
                }
                for (volatile int d = 0; d < 2000; d++) {
                  __asm__ volatile("pause");
                }
              }

              // Fallback if timer ticks are not advancing yet:
              if (!released && get_timer_ticks() == start_tick) {
                for (int ms = 0; ms < 1000; ms++) {
                  val = *ext_cap;
                  if (val == 0xFFFFFFFF) break;
                  if (!((val >> 16) & 1)) {
                    released = 1;
                    break;
                  }
                  for (int u = 0; u < 1000; u++) {
                    outb(0x80, 0); // ~1 microsecond delay per IO write
                  }
                }
              }

              if (released) {
                print_serial("  xHCI: BIOS released ownership!\n");
                bootlog("xHCI: BIOS-to-OS handoff SUCCESS");
                kernel_diag_band(323, 1, 0x9400D3); // DarkViolet: BIOS released

                // Disable all SMI sources in USBLEGCTLSTS (offset + 4) now that BIOS cleanly released
                volatile uint32_t *legctlsts = ext_cap + 1;
                *legctlsts = 0; // Clear all SMI enable bits
                bootlogf("xHCI: USBLEGCTLSTS cleared (SMI disabled)");
              } else {
                print_serial("  xHCI: BIOS handoff TIMEOUT! Leaving controller with BIOS to prevent SMM freeze.\n");
                bootlog("xHCI: BIOS handoff timeout, leaving with BIOS");
                // CRITICAL FOR LAPTOPS: Do NOT force *legctlsts = 0! Doing so while
                // BIOS SMM is still active locks up CPU cores in an unrecoverable SMM freeze.
                // Clear the OS semaphore bit we set, leaving BIOS cleanly in charge:
                *ext_cap = val & ~(1 << 24);
                return; // Boot safely with BIOS legacy keyboard emulation!
              }
            } else if (os_owns) {
              print_serial("  xHCI: OS already owns controller.\n");
              bootlog("xHCI: OS already owns controller");
            } else {
              print_serial("  xHCI: No ownership claimed, taking it.\n");
              bootlog("xHCI: No ownership set, claiming for OS");
              *ext_cap = val | (1 << 24);
            }
            break;
          }

          if (next_offset == 0) break;
          ext_cap_offset += (uint32_t)next_offset << 2;
        }

        if (!found_legacy) {
          print_serial("  xHCI: No USBLEGSUP capability found.\n");
          bootlog("xHCI: No USB Legacy Support capability in ext caps");
        }
      }

xhci_launch:
      g_xhci_mmio_base = mmio_base;
      g_xhci_detected = 1;
      bootlog("xHCI: detected, deferred to post-GUI background task (Haiku style)");
      kernel_diag_band(325, 1, 0x00FF7F); // SpringGreen: xHCI registered OK
#else
      // Leave the controller 100% untouched: on modern laptops (e.g. Lenovo
      // LOQ) the internal keyboard is USB HID behind BIOS SMI legacy
      // emulation, which dies if we take ownership. Build with
      // -DPUREOS_OS_OWNS_XHCI to restore native xHCI driver mode.
      bootlog("xHCI: left with BIOS (legacy keyboard mode)");
#endif
    } else {
      print_serial(" [USB UNKNOWN PROGIF: 0x");
      char hx[16];
      k_itoa_hex(progIF, hx);
      print_serial(hx);
      print_serial("]");
    }
  }

  print_serial("\n");
}


static int pci_scan_bus(uint8_t bus, uint32_t visited[8], int invoke_drivers,
                        uint16_t target_ven, uint16_t target_dev,
                        uint8_t *bus_out, uint8_t *slot_out, uint8_t *func_out) {
  if (visited[bus >> 5] & (1U << (bus & 31U))) {
    return 0;
  }
  visited[bus >> 5] |= (1U << (bus & 31U));

  for (uint8_t device = 0; device < 32; device++) {
    uint16_t vendorID0 = pci_config_read_word(bus, device, 0, 0);
    uint8_t headerType = 0;
    if (vendorID0 != 0xFFFFU) {
      headerType = pci_config_read_byte(bus, device, 0, 0x0E);
    }

    uint8_t max_func = ((headerType & 0x80U) || bus == 0) ? 8 : 1;
    for (uint8_t func = 0; func < max_func; func++) {
      uint16_t v = (func == 0) ? vendorID0 : pci_config_read_word(bus, device, func, 0);
      if (v == 0xFFFFU) {
        if (func == 0 && bus != 0) break;
        continue;
      }

      if (invoke_drivers) {
        pci_check_device(bus, device, func);
      } else if (v == target_ven &&
                 pci_config_read_word(bus, device, func, 2) == target_dev) {
        if (bus_out) *bus_out = bus;
        if (slot_out) *slot_out = device;
        if (func_out) *func_out = func;
        return 1;
      }

      uint8_t fn_hdr = (func == 0) ? (headerType & 0x7FU)
                                   : (pci_config_read_byte(bus, device, func, 0x0E) & 0x7FU);
      if (fn_hdr == 0x01U) { // PCI-to-PCI bridge: recurse into Secondary..Subordinate buses
        uint8_t sec_bus = pci_config_read_byte(bus, device, func, 0x19);
        uint8_t sub_bus = pci_config_read_byte(bus, device, func, 0x1A);
        if (sub_bus < sec_bus) sub_bus = sec_bus;
        if (sec_bus != 0) {
          for (uint16_t b = sec_bus; b <= sub_bus; b++) {
            if (pci_scan_bus((uint8_t)b, visited, invoke_drivers, target_ven,
                             target_dev, bus_out, slot_out, func_out)) {
              return 1;
            }
          }
        }
      }
    }
  }
  return 0;
}

void pci_init() {
  print_serial("PCI: Starting Bridge-Aware Bus Scan...\n");
  kernel_diag_band(314, 1, 0xFF69B4); // HotPink: PCI scan started

  // Unhide Intel PCH Serial IO / P2SB devices if hidden by firmware
  uint16_t p2sb_ven = pci_config_read_word(0, 31, 1, 0);
  if (p2sb_ven == 0x8086) {
    uint32_t p2sbc = pci_config_read_dword(0, 31, 1, 0xE0);
    if (p2sbc & (1 << 8)) {
      print_serial("PCI: P2SB devices hidden! Unhiding Serial IO controllers...\n");
      pci_config_write_dword(0, 31, 1, 0xE0, p2sbc & ~(1U << 8));
    }
  }

  uint32_t visited[8] = {0};
  pci_scan_bus(0, visited, 1, 0, 0, 0, 0, 0);

  bootlog("PCI: Bus scan complete");
  kernel_diag_band(326, 1, 0x32CD32); // Lime: PCI scan finished loop
}

int pci_find_device(uint16_t vendor, uint16_t device, uint8_t *bus_out,
                    uint8_t *slot_out, uint8_t *func_out) {
  if (vendor == 0xFFFFU) return 0;
  uint32_t visited[8] = {0};
  return pci_scan_bus(0, visited, 0, vendor, device, bus_out, slot_out, func_out);
}
