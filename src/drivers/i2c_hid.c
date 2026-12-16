// i2c_hid.c - Intel Serial IO I2C & Microsoft I2C-HID Touchpad Driver
#include "i2c_hid.h"
#include "ports.h"
#include "pci.h"
#include "mouse.h"
#include "../kernel/bootlog.h"
#include "../kernel/hal/paging.h"
#include "../kernel/string.h"

extern void print_serial(const char *str);
extern void k_itoa(int n, char *s);
extern void k_itoa_hex(uint32_t val, char *buf);

// Synopsys DesignWare I2C Controller Registers (Intel Serial IO / LPSS / AMD FCH)
#define DW_IC_CON                0x00
#define DW_IC_TAR                0x04
#define DW_IC_DATA_CMD           0x10
#define DW_IC_SS_SCL_HCNT        0x14
#define DW_IC_SS_SCL_LCNT        0x18
#define DW_IC_FS_SCL_HCNT        0x1C
#define DW_IC_FS_SCL_LCNT        0x20
#define DW_IC_INTR_STAT          0x2C
#define DW_IC_INTR_MASK          0x30
#define DW_IC_RAW_INTR_STAT      0x34
#define DW_IC_RX_TL              0x38
#define DW_IC_TX_TL              0x3C
#define DW_IC_CLR_INTR           0x40
#define DW_IC_CLR_TX_ABRT        0x54
#define DW_IC_ENABLE             0x6C
#define DW_IC_STATUS             0x70
#define DW_IC_TXFLR              0x74
#define DW_IC_RXFLR              0x78
#define DW_IC_SDA_HOLD           0x7C
#define DW_IC_TX_ABRT_SOURCE     0x80
#define DW_IC_ENABLE_STATUS      0x9C
#define DW_IC_COMP_PARAM1        0xF4
#define DW_IC_COMP_VERSION       0xF8

// Control bits
#define DW_IC_CON_MASTER         (1 << 0)
#define DW_IC_CON_SPEED_FAST     (2 << 1) // Fast mode 400kHz
#define DW_IC_CON_RESTART_EN     (1 << 5)
#define DW_IC_CON_SLAVE_DISABLE  (1 << 6)

#define DW_IC_CMD_READ           (1 << 8)
#define DW_IC_CMD_STOP           (1 << 9)
#define DW_IC_CMD_RESTART        (1 << 10)

#define DW_IC_STATUS_ACTIVITY    (1 << 0)
#define DW_IC_STATUS_TFNF        (1 << 1) // TX FIFO Not Full
#define DW_IC_STATUS_TFE         (1 << 2) // TX FIFO Empty
#define DW_IC_STATUS_RFNE        (1 << 3) // RX FIFO Not Empty

// Microsoft I2C-HID Descriptor Structure (30 bytes)
typedef struct __attribute__((packed)) {
  uint16_t wHIDDescLength;
  uint16_t bcdVersion;
  uint16_t wReportDescLength;
  uint16_t wReportDescRegister;
  uint16_t wInputRegister;
  uint16_t wMaxInputLength;
  uint16_t wOutputRegister;
  uint16_t wMaxOutputLength;
  uint16_t wCommandRegister;
  uint16_t wDataRegister;
  uint16_t wVendorID;
  uint16_t wProductID;
  uint16_t wVersionID;
  uint32_t reserved;
} i2c_hid_desc_t;

// Global driver state
volatile int g_i2c_touchpad_active = 0;
volatile uint8_t g_i2c_touchpad_addr = 0;
volatile uint16_t g_i2c_touchpad_vid = 0;
volatile uint16_t g_i2c_touchpad_pid = 0;
volatile uint32_t g_i2c_packet_count = 0;
volatile uint32_t g_i2c_status_code = 0;

volatile int g_i2c_controllers_found = 0;
volatile uint32_t g_i2c_last_pci_bdf = 0;
volatile uint32_t g_i2c_last_pci_id = 0;
volatile uint32_t g_i2c_last_bar0 = 0;
volatile uint32_t g_i2c_comp_ver = 0;
volatile uint8_t g_i2c_probe_ack = 0;
volatile uint32_t g_i2c_last_abrt = 0;

volatile uint32_t g_i2c_h0_bar = 0;
volatile uint32_t g_i2c_h1_bar = 0;
volatile uint8_t g_i2c_h0_ack = 0;
volatile uint8_t g_i2c_h1_ack = 0;
volatile uint32_t g_i2c_h0_abrt = 0;
volatile uint32_t g_i2c_h1_abrt = 0;

pci_i2c_host_t g_pci_i2c_hosts[MAX_I2C_HOSTS] = {0};
volatile int g_pci_i2c_host_count = 0;
volatile uint16_t g_d21_vid = 0;
volatile uint16_t g_d21_did = 0;
volatile uint16_t g_d21_cls = 0;
volatile uint32_t g_d21_bar = 0;

static uint64_t g_i2c_touchpad_base = 0;
volatile uint16_t g_i2c_input_reg = 0;
volatile uint8_t g_i2c_poll_ok = 0;
volatile uint16_t g_i2c_poll_len = 0;
static uint16_t g_i2c_cmd_reg = 0;
static uint16_t g_i2c_max_len = 0;

static inline void dw_delay(void) {
  outb(0x80, 0);
}

static inline uint32_t dw_read(uint64_t base, uint32_t offset) {
  return *(volatile uint32_t *)(uintptr_t)(base + offset);
}

static inline void dw_write_reg(uint64_t base, uint32_t offset, uint32_t val) {
  *(volatile uint32_t *)(uintptr_t)(base + offset) = val;
}

static int dw_set_enable(uint64_t base, int enable) {
  uint32_t target = enable ? 1 : 0;
  uint32_t en_stat = dw_read(base, DW_IC_ENABLE_STATUS);
  if ((en_stat & 1) == target) return 1;

  if (!enable) {
    // If controller is active or holding lines, issue abort first
    uint32_t st = dw_read(base, DW_IC_STATUS);
    uint32_t raw = dw_read(base, DW_IC_RAW_INTR_STAT);
    if ((st & DW_IC_STATUS_ACTIVITY) || (raw & (1 << 6))) {
      dw_write_reg(base, DW_IC_ENABLE, (1 << 1)); // DW_IC_ENABLE_ABORT (bit 1)
      for (int i = 0; i < 500; i++) {
        if (!(dw_read(base, DW_IC_ENABLE) & (1 << 1))) break;
        dw_delay();
      }
    }
    // Flush/drain RX FIFO
    while (dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_RFNE) {
      (void)dw_read(base, DW_IC_DATA_CMD);
    }
    dw_read(base, DW_IC_CLR_TX_ABRT);
    dw_read(base, DW_IC_CLR_INTR);
  }

  // Write desired enable state
  dw_write_reg(base, DW_IC_ENABLE, target);

  // Poll DW_IC_ENABLE_STATUS for up to 15ms (600 iterations x 25 µs)
  for (int tries = 600; tries >= 0; tries--) {
    en_stat = dw_read(base, DW_IC_ENABLE_STATUS);
    if ((en_stat & 1) == target)
      return 1;
    for (int d = 0; d < 25; d++) dw_delay();
  }

  uint32_t en_reg = dw_read(base, DW_IC_ENABLE);
  return ((en_reg & 1) == target);
}

static int dw_set_target(uint64_t base, uint8_t addr) {
  uint32_t cur = dw_read(base, DW_IC_TAR) & 0x7F;
  uint32_t en = dw_read(base, DW_IC_ENABLE_STATUS) & 1;
  if (cur == (addr & 0x7F) && en) return 1;

  // Controller must be disabled to change target address in DW_IC_TAR
  if (!dw_set_enable(base, 0)) {
    // Force abort if standard disable timed out
    dw_write_reg(base, DW_IC_ENABLE, (1 << 1)); // ABORT
    for (int i = 0; i < 200; i++) dw_delay();
    dw_read(base, DW_IC_CLR_TX_ABRT);
    dw_write_reg(base, DW_IC_ENABLE, 0);
    for (int i = 0; i < 400; i++) {
      if (!(dw_read(base, DW_IC_ENABLE_STATUS) & 1)) break;
      for (int d = 0; d < 25; d++) dw_delay();
    }
  }

  // Program 7-bit target address (bits 9:0 = addr, bit 12 = 0 for 7-bit)
  dw_write_reg(base, DW_IC_TAR, (uint32_t)(addr & 0x7F));
  dw_set_enable(base, 1);

  uint32_t readback = dw_read(base, DW_IC_TAR) & 0x7F;
  return (readback == (addr & 0x7F));
}

static int dw_probe_addr(uint64_t base, uint8_t addr) {
  if (!dw_set_target(base, addr)) return 0;
  dw_read(base, DW_IC_CLR_TX_ABRT);

  // 1. Try a Quick Write probe (byte 0x00 with STOP)
  int to = 3000;
  while (!(dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_TFNF) && --to > 0) dw_delay();
  if (to > 0) {
    dw_write_reg(base, DW_IC_DATA_CMD, DW_IC_CMD_STOP | 0x00);
    to = 5000;
    while (--to > 0) {
      uint32_t raw = dw_read(base, DW_IC_RAW_INTR_STAT);
      if (raw & (1 << 6)) { // TX_ABRT
        uint32_t abrt = dw_read(base, DW_IC_TX_ABRT_SOURCE);
        g_i2c_last_abrt = abrt;
        dw_read(base, DW_IC_CLR_TX_ABRT);
        if (!(abrt & 1)) {
          g_i2c_probe_ack = addr; // Addr phase was ACKed!
          return 1;
        }
        break; // Addr phase was NACKed
      }
      uint32_t st = dw_read(base, DW_IC_STATUS);
      if ((st & DW_IC_STATUS_TFE) && !(st & DW_IC_STATUS_ACTIVITY)) {
        g_i2c_probe_ack = addr;
        return 1;
      }
      dw_delay();
    }
  }

  // 2. Try a 1-byte Read probe with STOP
  if (!dw_set_target(base, addr)) return 0;
  dw_read(base, DW_IC_CLR_TX_ABRT);

  to = 3000;
  while (!(dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_TFNF) && --to > 0) dw_delay();
  if (to <= 0) return 0;

  dw_write_reg(base, DW_IC_DATA_CMD, DW_IC_CMD_READ | DW_IC_CMD_STOP);

  to = 5000;
  while (--to > 0) {
    uint32_t raw = dw_read(base, DW_IC_RAW_INTR_STAT);
    if (raw & (1 << 6)) { // TX_ABRT
      uint32_t abrt = dw_read(base, DW_IC_TX_ABRT_SOURCE);
      g_i2c_last_abrt = abrt;
      dw_read(base, DW_IC_CLR_TX_ABRT);
      while (dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_RFNE) {
        (void)dw_read(base, DW_IC_DATA_CMD);
      }
      if (!(abrt & 1)) {
        g_i2c_probe_ack = addr;
        return 1; // 7-bit addr was ACKed
      }
      return 0;
    }
    if (dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_RFNE) {
      (void)dw_read(base, DW_IC_DATA_CMD);
      g_i2c_probe_ack = addr;
      return 1;
    }
    dw_delay();
  }
  return 0;
}

static int dw_write_bytes(uint64_t base, uint8_t addr, const uint8_t *data, uint32_t len) {
  if (!dw_set_target(base, addr)) return 0;
  dw_read(base, DW_IC_CLR_TX_ABRT);

  for (uint32_t i = 0; i < len; i++) {
    int to = 3000;
    while (!(dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_TFNF) && --to > 0) {
      if (dw_read(base, DW_IC_RAW_INTR_STAT) & (1 << 6)) {
        g_i2c_last_abrt = dw_read(base, DW_IC_TX_ABRT_SOURCE);
        dw_read(base, DW_IC_CLR_TX_ABRT);
        return 0;
      }
      dw_delay();
    }
    if (to <= 0) return 0;

    uint32_t cmd = data[i];
    if (i == len - 1) cmd |= DW_IC_CMD_STOP;
    dw_write_reg(base, DW_IC_DATA_CMD, cmd);
  }

  int to = 3000;
  while (--to > 0) {
    uint32_t st = dw_read(base, DW_IC_STATUS);
    uint32_t raw = dw_read(base, DW_IC_RAW_INTR_STAT);
    if (raw & (1 << 6)) { // TX_ABRT
      g_i2c_last_abrt = dw_read(base, DW_IC_TX_ABRT_SOURCE);
      dw_read(base, DW_IC_CLR_TX_ABRT);
      return 0;
    }
    if (!(st & DW_IC_STATUS_ACTIVITY) && (st & DW_IC_STATUS_TFE)) break;
    dw_delay();
  }
  return to > 0;
}

static int dw_write_read_bytes(uint64_t base, uint8_t addr,
                               const uint8_t *tx_buf, uint32_t tx_len,
                               uint8_t *rx_buf, uint32_t rx_len) {
  if (!dw_set_target(base, addr)) return 0;
  dw_read(base, DW_IC_CLR_TX_ABRT);

  for (uint32_t i = 0; i < tx_len; i++) {
    int to = 3000;
    while (!(dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_TFNF) && --to > 0) {
      if (dw_read(base, DW_IC_RAW_INTR_STAT) & (1 << 6)) {
        g_i2c_last_abrt = dw_read(base, DW_IC_TX_ABRT_SOURCE);
        dw_read(base, DW_IC_CLR_TX_ABRT);
        while (dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_RFNE) {
          (void)dw_read(base, DW_IC_DATA_CMD);
        }
        return 0;
      }
      dw_delay();
    }
    if (to <= 0) return 0;
    dw_write_reg(base, DW_IC_DATA_CMD, (uint32_t)tx_buf[i]);
  }

  for (uint32_t i = 0; i < rx_len; i++) {
    int to = 3000;
    while (!(dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_TFNF) && --to > 0) dw_delay();
    if (to <= 0) return 0;

    uint32_t cmd = DW_IC_CMD_READ;
    if (i == 0 && tx_len > 0) cmd |= DW_IC_CMD_RESTART;
    if (i == rx_len - 1) cmd |= DW_IC_CMD_STOP;
    dw_write_reg(base, DW_IC_DATA_CMD, cmd);

    to = 3000;
    while (!(dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_RFNE) && --to > 0) {
      uint32_t raw = dw_read(base, DW_IC_RAW_INTR_STAT);
      if (raw & (1 << 6)) { // TX_ABRT
        g_i2c_last_abrt = dw_read(base, DW_IC_TX_ABRT_SOURCE);
        dw_read(base, DW_IC_CLR_TX_ABRT);
        while (dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_RFNE) {
          (void)dw_read(base, DW_IC_DATA_CMD);
        }
        return 0;
      }
      dw_delay();
    }
    if (to <= 0) {
      while (dw_read(base, DW_IC_STATUS) & DW_IC_STATUS_RFNE) {
        (void)dw_read(base, DW_IC_DATA_CMD);
      }
      return 0;
    }

    rx_buf[i] = (uint8_t)(dw_read(base, DW_IC_DATA_CMD) & 0xFF);
  }

  return 1;
}

static int dw_write_then_read_bytes(uint64_t base, uint8_t addr,
                                    const uint8_t *tx_buf, uint32_t tx_len,
                                    uint8_t *rx_buf, uint32_t rx_len) {
  if (tx_len > 0) {
    if (!dw_write_bytes(base, addr, tx_buf, tx_len)) return 0;
    for (int d = 0; d < 500; d++) dw_delay();
  }
  return dw_write_read_bytes(base, addr, NULL, 0, rx_buf, rx_len);
}

void i2c_pci_wake_to_d0(uint8_t bus, uint8_t device, uint8_t function) {
  // 1. Walk PCI capabilities looking for Power Management (Cap ID 0x01)
  uint16_t status = pci_config_read_word(bus, device, function, 0x06);
  if (status & (1 << 4)) {
    uint8_t cap = pci_config_read_byte(bus, device, function, 0x34) & 0xFC;
    int guard = 48;
    while (cap >= 0x40 && cap <= 0xFC && --guard > 0) {
      uint8_t cap_id = pci_config_read_byte(bus, device, function, cap);
      if (cap_id == 0x01) { // Power Management Capability
        uint16_t pmcsr = pci_config_read_word(bus, device, function, cap + 4);
        if ((pmcsr & 0x03) != 0) {
          // Clear power state bits to transition to D0
          pci_config_write_word(bus, device, function, cap + 4, pmcsr & ~0x03);
          for (int d = 0; d < 50000; d++) dw_delay(); // 10ms settling delay
        }
        break;
      }
      cap = pci_config_read_byte(bus, device, function, cap + 1) & 0xFC;
    }
  }

  // 2. Also check standard Intel LPSS PMCSR at offset 0x84 directly
  uint16_t pmcsr84 = pci_config_read_word(bus, device, function, 0x84);
  if ((pmcsr84 & 0x03) != 0 && (pmcsr84 != 0xFFFF)) {
    pci_config_write_word(bus, device, function, 0x84, pmcsr84 & ~0x03);
    for (int d = 0; d < 50000; d++) dw_delay();
  }

  // 3. Enable Bus Master (bit 2), Memory Space (bit 1), and I/O Space (bit 0)
  uint16_t cmd = pci_config_read_word(bus, device, function, 0x04);
  cmd |= 0x07;
  pci_config_write_word(bus, device, function, 0x04, cmd);
}

static void i2c_lpss_unreset_and_clock(uint64_t base) {
  // Intel LPSS private registers at offset 0x200
  // Pulse LPSS_PRIV_RESETS (offset 0x204): ensure resets released (0x07 = FUNC + IDMA)
  uint32_t cur = dw_read(base, 0x204);
  if ((cur & 0x07) != 0x07) {
    dw_write_reg(base, 0x204, cur | 0x07);
    for (int d = 0; d < 500; d++) dw_delay();
  }

  // Offset 0x208: LPSS_PRIV_GENERAL (bit 0 = clock gate disable / run clock)
  uint32_t gen = dw_read(base, 0x208);
  if (gen != 0xFFFFFFFF) {
    dw_write_reg(base, 0x208, gen | 0x01);
  }

  // Some Baytrail / Braswell steppings use offset 0x804
  uint32_t r804 = dw_read(base, 0x804);
  if (r804 != 0xFFFFFFFF && (r804 & 0x3) != 0x3) {
    dw_write_reg(base, 0x804, r804 | 0x07);
  }
  for (int d = 0; d < 2000; d++) dw_delay();
}

// Priority list of known touchpad 7-bit I2C addresses
static const uint8_t s_priority_touchpad_addrs[] = {
  0x15, // Elan / Synaptics (Standard Lenovo LOQ / Legion / IdeaPad)
  0x2C, // Synaptics / Goodix
  0x20, // Synaptics
  0x10, // Alps
  0x14, 0x16, // Elan / Synaptics alternate
  0x18, 0x19, // Goodix / Elan alternate
  0x21, 0x22, 0x28, 0x29,
  0x24, 0x2A, 0x2B, 0x2D, // Goodix / Synaptics
  0x30, 0x31, 0x35, 0x36, 0x38, // Novatek / Focaltech
  0x40, 0x47, 0x4A, 0x4B, 0x5C, 0x60, 0x68, 0x6C
};

// Candidate HID descriptor register offsets
static int g_i2c_use_stop_start = 0;

static int dw_probe_hid_descriptor(uint64_t base, uint8_t addr, uint16_t preferred_reg,
                                   i2c_hid_desc_t *desc_out, int *use_stop_start) {
  uint16_t probe_regs[5];
  int reg_cnt = 0;
  if (preferred_reg != 0) probe_regs[reg_cnt++] = preferred_reg;
  if (preferred_reg != 0x0020) probe_regs[reg_cnt++] = 0x0020;
  if (preferred_reg != 0x0001) probe_regs[reg_cnt++] = 0x0001;
  if (preferred_reg != 0x0000) probe_regs[reg_cnt++] = 0x0000;

  for (int r = 0; r < reg_cnt; r++) {
    uint16_t reg = probe_regs[r];
    uint8_t reg_cmd[2] = { (uint8_t)(reg & 0xFF), (uint8_t)(reg >> 8) };
    i2c_hid_desc_t desc;
    memset(&desc, 0, sizeof(desc));

    // Try 1: Standard Repeated-Start
    int ok = dw_write_read_bytes(base, addr, reg_cmd, 2, (uint8_t *)&desc, sizeof(desc));
    if (ok && (desc.wHIDDescLength == 30 || desc.wHIDDescLength == sizeof(i2c_hid_desc_t) ||
               (desc.wHIDDescLength >= 20 && desc.wHIDDescLength <= 64 && desc.bcdVersion != 0))) {
      if (desc_out) *desc_out = desc;
      if (use_stop_start) *use_stop_start = 0;
      g_i2c_probe_ack = addr;
      return 1;
    }

    // Try 2: Stop-Start (many Elan / Synaptics trackpads require STOP before read)
    memset(&desc, 0, sizeof(desc));
    ok = dw_write_then_read_bytes(base, addr, reg_cmd, 2, (uint8_t *)&desc, sizeof(desc));
    if (ok && (desc.wHIDDescLength == 30 || desc.wHIDDescLength == sizeof(i2c_hid_desc_t) ||
               (desc.wHIDDescLength >= 20 && desc.wHIDDescLength <= 64 && desc.bcdVersion != 0))) {
      if (desc_out) *desc_out = desc;
      if (use_stop_start) *use_stop_start = 1;
      g_i2c_probe_ack = addr;
      return 1;
    }

    // Check if the address responds to a basic probe
    if (dw_probe_addr(base, addr)) {
      g_i2c_probe_ack = addr;
    }

    // If address itself was NACKed on the 7-bit address phase, no device is at this address
    if (g_i2c_last_abrt & 1) {
      return 0;
    }
  }
  return 0;
}

static void dw_activate_touchpad(uint64_t base, uint8_t addr, const i2c_hid_desc_t *desc) {
  g_i2c_touchpad_active = 1;
  g_i2c_touchpad_base = base;
  g_i2c_touchpad_addr = addr;
  g_i2c_touchpad_vid = desc->wVendorID;
  g_i2c_touchpad_pid = desc->wProductID;
  g_i2c_input_reg = desc->wInputRegister;
  g_i2c_cmd_reg = desc->wCommandRegister;
  g_i2c_max_len = desc->wMaxInputLength;
  g_i2c_status_code = ((uint32_t)addr << 16) | desc->wVendorID;

  char hx[16];
  print_serial("I2C-HID: Touchpad Found! Addr 0x");
  k_itoa_hex(addr, hx); print_serial(hx);
  print_serial(" VID: 0x");
  k_itoa_hex(desc->wVendorID, hx); print_serial(hx);
  print_serial(" PID: 0x");
  k_itoa_hex(desc->wProductID, hx); print_serial(hx);
  print_serial(" InReg: 0x");
  k_itoa_hex(desc->wInputRegister, hx); print_serial(hx);
  print_serial("\n");

  bootlogf("I2C: Touchpad Found Addr 0x%x VID 0x%x PID 0x%x InReg 0x%x",
           addr, desc->wVendorID, desc->wProductID, desc->wInputRegister);

  // Power ON: command = [cmd_reg_lo, cmd_reg_hi, 0x00, 0x08]
  uint8_t pwr[4] = {
    (uint8_t)(g_i2c_cmd_reg & 0xFF),
    (uint8_t)(g_i2c_cmd_reg >> 8),
    0x00,
    0x08 // SET_POWER (0x08), power=0 (ON)
  };
  dw_write_bytes(base, addr, pwr, 4);
  for (int d = 0; d < 60000; d++) dw_delay(); // 60ms settling time for FocalTech/Goodix

  // Reset: command = [cmd_reg_lo, cmd_reg_hi, 0x00, 0x01]
  uint8_t rst[4] = {
    (uint8_t)(g_i2c_cmd_reg & 0xFF),
    (uint8_t)(g_i2c_cmd_reg >> 8),
    0x00,
    0x01 // RESET (0x01)
  };
  dw_write_bytes(base, addr, rst, 4);
  for (int d = 0; d < 60000; d++) dw_delay(); // 60ms settling time

  // Drain reset response (2 bytes: 0x0000) from output buffer
  uint8_t flush_buf[8] = {0};
  dw_write_read_bytes(base, addr, NULL, 0, flush_buf, 2);
  if (g_i2c_input_reg != 0) {
    uint8_t in_cmd[2] = {
      (uint8_t)(g_i2c_input_reg & 0xFF),
      (uint8_t)(g_i2c_input_reg >> 8)
    };
    dw_write_read_bytes(base, addr, in_cmd, 2, flush_buf, sizeof(flush_buf));
  }
  for (int d = 0; d < 10000; d++) dw_delay();

  // Re-issue Power ON (ensure device remains active, not in post-reset sleep)
  dw_write_bytes(base, addr, pwr, 4);
  for (int d = 0; d < 20000; d++) dw_delay();

  // SET_PROTOCOL (Report Protocol = 1): [cmd_reg_lo, cmd_reg_hi, 0x01, 0x07]
  uint8_t proto[4] = {
    (uint8_t)(g_i2c_cmd_reg & 0xFF),
    (uint8_t)(g_i2c_cmd_reg >> 8),
    0x01, // Report Protocol
    0x07  // SET_PROTOCOL opcode
  };
  dw_write_bytes(base, addr, proto, 4);
  for (int d = 0; d < 5000; d++) dw_delay();
}

static void i2c_controller_setup_and_probe(uint64_t mmio_phys, uint32_t bdf,
                                           uint32_t pci_id, int is_intel,
                                           uint8_t known_slave_addr,
                                           uint16_t desc_reg) {
  if (mmio_phys == 0) return;
  if (g_i2c_touchpad_active) return; // Already bound to a working touchpad

  // 1. ALWAYS map physical MMIO via paging_map_mmio with PCD=1 (Cache Disabled)
  void *mapped = paging_map_mmio(mmio_phys, 0x1000);
  if (!mapped) {
    print_serial("I2C-HID: Failed to map MMIO, skipping.\n");
    return;
  }
  uint64_t base = (uint64_t)(uintptr_t)mapped;

  // 2. De-assert Intel LPSS private resets and un-gate clocks
  if (is_intel) {
    i2c_lpss_unreset_and_clock(base);
  }

  // 3. Verify DesignWare IP component version and component type
  uint32_t comp_ver = dw_read(base, DW_IC_COMP_VERSION);
  uint32_t comp_type = dw_read(base, 0xFC);
  uint32_t con_reg = dw_read(base, DW_IC_CON);

  // If MMIO reads open-bus (0xFFFFFFFF), controller is not powered or not mapped
  if (comp_ver == 0xFFFFFFFF && comp_type == 0xFFFFFFFF) {
    print_serial("I2C-HID: Controller MMIO open-bus 0xFFFFFFFF, skipping.\n");
    paging_unmap_mmio(mapped, 0x1000);
    return;
  }

  // Record valid controller
  g_i2c_controllers_found++;
  g_i2c_last_pci_bdf = bdf;
  g_i2c_last_bar0 = (uint32_t)mmio_phys;
  g_i2c_last_pci_id = pci_id;

  if (comp_ver != 0 && comp_ver != 0xFFFFFFFF) {
    g_i2c_comp_ver = comp_ver;
  } else if (comp_type != 0 && comp_type != 0xFFFFFFFF) {
    g_i2c_comp_ver = comp_type;
  } else if (con_reg != 0 && con_reg != 0xFFFFFFFF) {
    g_i2c_comp_ver = con_reg;
  } else {
    g_i2c_comp_ver = 0;
  }

  if (comp_ver == 0xFFFFFFFF) {
    print_serial("I2C-HID: Controller MMIO open-bus 0xFFFFFFFF, skipping.\n");
    paging_unmap_mmio(mapped, 0x1000);
    return;
  }

  char hx[16];
  print_serial("I2C-HID: Controller at 0x");
  k_itoa_hex((uint32_t)mmio_phys, hx); print_serial(hx);
  print_serial(" (IP Ver 0x");
  k_itoa_hex(comp_ver ? comp_ver : comp_type, hx); print_serial(hx);
  print_serial(")\n");
  bootlogf("I2C: Host MMIO 0x%x Ver 0x%x BDF 0x%x",
           (uint32_t)mmio_phys, comp_ver ? comp_ver : comp_type, bdf);

  // 4. Disable controller before programming configuration
  dw_set_enable(base, 0);

  // 5. Configure Fast (400kHz) and Standard (100kHz) Mode Clock Dividers
  // CRITICAL: Preserve BIOS-calibrated values if already configured by UEFI firmware!
  uint32_t fs_hcnt = dw_read(base, DW_IC_FS_SCL_HCNT);
  uint32_t fs_lcnt = dw_read(base, DW_IC_FS_SCL_LCNT);
  uint32_t sda_hold = dw_read(base, DW_IC_SDA_HOLD);

  if (fs_hcnt == 0 || fs_lcnt == 0) {
    fs_hcnt = 100;
    fs_lcnt = 180;
    dw_write_reg(base, DW_IC_FS_SCL_HCNT, fs_hcnt);
    dw_write_reg(base, DW_IC_FS_SCL_LCNT, fs_lcnt);
  }
  if (sda_hold == 0) {
    sda_hold = 30;
    dw_write_reg(base, DW_IC_SDA_HOLD, sda_hold);
  }
  if (dw_read(base, DW_IC_SS_SCL_HCNT) == 0) {
    dw_write_reg(base, DW_IC_SS_SCL_HCNT, 430);
    dw_write_reg(base, DW_IC_SS_SCL_LCNT, 540);
  }

  // 6. Set FIFO thresholds and mask all interrupts
  dw_write_reg(base, DW_IC_RX_TL, 0);
  dw_write_reg(base, DW_IC_TX_TL, 0);
  dw_write_reg(base, DW_IC_INTR_MASK, 0);
  dw_read(base, DW_IC_CLR_INTR);
  dw_read(base, DW_IC_CLR_TX_ABRT);

  // 7. Configure Master Mode
  // Preserve BIOS speed configuration if set; default to Fast Mode (400kHz)
  uint32_t orig_con = dw_read(base, DW_IC_CON);
  uint32_t speed_bits = orig_con & (3 << 1);
  if (speed_bits == 0) speed_bits = DW_IC_CON_SPEED_FAST;

  uint32_t con = DW_IC_CON_MASTER | speed_bits |
                 DW_IC_CON_RESTART_EN | DW_IC_CON_SLAVE_DISABLE;
  dw_write_reg(base, DW_IC_CON, con);

  // Enable controller
  dw_set_enable(base, 1);

  // 8. If known_slave_addr was provided (e.g. from ACPI _CRS), probe it first directly!
  if (known_slave_addr >= 0x08 && known_slave_addr <= 0x77) {
    i2c_hid_desc_t desc;
    int use_ss = 0;
    if (dw_probe_hid_descriptor(base, known_slave_addr, desc_reg, &desc, &use_ss)) {
      g_i2c_probe_ack = known_slave_addr;
      g_i2c_use_stop_start = use_ss;
      bootlogf("I2C: ACPI Touchpad Slave ACK at 0x%02x", known_slave_addr);
      dw_activate_touchpad(base, known_slave_addr, &desc);
      return;
    }
  }

  // 9. Probe Priority Touchpad Addresses
  size_t prio_count = sizeof(s_priority_touchpad_addrs)/sizeof(s_priority_touchpad_addrs[0]);
  for (size_t step = 0; step < prio_count; step++) {
    uint8_t addr = s_priority_touchpad_addrs[step];
    if (addr == known_slave_addr) continue;

    i2c_hid_desc_t desc;
    int use_ss = 0;
    if (dw_probe_hid_descriptor(base, addr, desc_reg, &desc, &use_ss)) {
      g_i2c_probe_ack = addr;
      g_i2c_use_stop_start = use_ss;
      dw_activate_touchpad(base, addr, &desc);
      return;
    }
  }

  // 10. Fallback: If no device responded at Fast Mode (400kHz), try Standard Mode (100kHz)
  if (!g_i2c_touchpad_active) {
    dw_set_enable(base, 0);
    uint32_t std_con = (dw_read(base, DW_IC_CON) & ~(3 << 1)) | (1 << 1); // 100kHz standard mode
    dw_write_reg(base, DW_IC_CON, std_con);
    dw_set_enable(base, 1);

    if (known_slave_addr >= 0x08 && known_slave_addr <= 0x77) {
      i2c_hid_desc_t desc;
      int use_ss = 0;
      if (dw_probe_hid_descriptor(base, known_slave_addr, desc_reg, &desc, &use_ss)) {
        g_i2c_probe_ack = known_slave_addr;
        g_i2c_use_stop_start = use_ss;
        bootlogf("I2C: ACPI Touchpad Slave ACK at 0x%02x (100kHz)", known_slave_addr);
        dw_activate_touchpad(base, known_slave_addr, &desc);
        return;
      }
    }

    for (size_t step = 0; step < prio_count; step++) {
      uint8_t addr = s_priority_touchpad_addrs[step];
      if (addr == known_slave_addr) continue;

      i2c_hid_desc_t desc;
      int use_ss = 0;
      if (dw_probe_hid_descriptor(base, addr, desc_reg, &desc, &use_ss)) {
        g_i2c_probe_ack = addr;
        g_i2c_use_stop_start = use_ss;
        dw_activate_touchpad(base, addr, &desc);
        return;
      }
    }
  }

  print_serial("I2C-HID: No touchpad responded on controller 0x");
  k_itoa_hex((uint32_t)mmio_phys, hx); print_serial(hx);
  print_serial("\n");
  if (!g_i2c_touchpad_active) {
    paging_unmap_mmio(mapped, 0x1000);
  }
}

void i2c_hid_pci_init(uint8_t bus, uint8_t device, uint8_t function, uint64_t mmio_phys) {
  if (mmio_phys == 0) return;
  if (g_i2c_touchpad_active) return; // Already bound to a working touchpad

  uint16_t ven = pci_config_read_word(bus, device, function, 0);
  uint16_t dev_id = pci_config_read_word(bus, device, function, 2);

  // Exclude SPI Flash Controller
  if (ven == 0x8086 && dev_id == 0x7A24) {
    return;
  }

  // Transition controller out of D3hot into D0 Full Power and enable bus mastering
  i2c_pci_wake_to_d0(bus, device, function);

  uint32_t bdf = ((uint32_t)bus << 16) | ((uint32_t)device << 8) | function;
  uint32_t pci_id = ((uint32_t)ven << 16) | dev_id;
  i2c_controller_setup_and_probe(mmio_phys, bdf, pci_id, (ven == 0x8086), 0, 0);
}

void i2c_hid_probe_host(pci_i2c_host_t *host, uint8_t known_slave_addr, uint16_t desc_reg) {
  if (!host || host->mmio_phys == 0) return;
  if (g_i2c_touchpad_active) return; // Already bound to a working touchpad

  // Transition controller out of D3hot into D0 and enable bus mastering
  i2c_pci_wake_to_d0(host->bus, host->device, host->function);

  uint32_t bdf = ((uint32_t)host->bus << 16) | ((uint32_t)host->device << 8) | host->function;
  int is_intel = ((host->pci_id >> 16) == 0x8086);
  i2c_controller_setup_and_probe(host->mmio_phys, bdf, host->pci_id, is_intel, known_slave_addr, desc_reg);

  if (g_pci_i2c_host_count > 0 &&
      (host == &g_pci_i2c_hosts[0] ||
       (host->bus == g_pci_i2c_hosts[0].bus && host->device == g_pci_i2c_hosts[0].device && host->function == g_pci_i2c_hosts[0].function))) {
    g_i2c_h0_bar = (uint32_t)host->mmio_phys;
    g_i2c_h0_ack = g_i2c_probe_ack;
    g_i2c_h0_abrt = g_i2c_last_abrt;
  } else if (g_pci_i2c_host_count > 1 &&
             (host == &g_pci_i2c_hosts[1] ||
              (host->bus == g_pci_i2c_hosts[1].bus && host->device == g_pci_i2c_hosts[1].device && host->function == g_pci_i2c_hosts[1].function))) {
    g_i2c_h1_bar = (uint32_t)host->mmio_phys;
    g_i2c_h1_ack = g_i2c_probe_ack;
    g_i2c_h1_abrt = g_i2c_last_abrt;
  }
}

void i2c_hid_acpi_init(uint64_t mmio_phys, uint8_t known_slave_addr, uint16_t desc_reg) {
  if (mmio_phys == 0) return;
  if (g_i2c_touchpad_active) return; // Already bound to a working touchpad

  for (int h = 0; h < g_pci_i2c_host_count; h++) {
    if (g_pci_i2c_hosts[h].mmio_phys == mmio_phys) {
      i2c_hid_probe_host(&g_pci_i2c_hosts[h], known_slave_addr, desc_reg);
      return;
    }
  }

  // BDF 0x00ACF1 indicates ACPI-discovered device
  i2c_controller_setup_and_probe(mmio_phys, 0x00ACF1, 0x8086ACF1, 1, known_slave_addr, desc_reg);
}

int i2c_hid_is_active(void) {
  return g_i2c_touchpad_active;
}

static int i2c_hid_xfer_report(int use_in_cmd, const uint8_t in_cmd[2],
                               uint8_t *buf, uint32_t len) {
  const uint8_t *tx_buf = use_in_cmd ? in_cmd : NULL;
  uint32_t tx_len = use_in_cmd ? 2U : 0U;
  if (g_i2c_use_stop_start) {
    return dw_write_then_read_bytes(g_i2c_touchpad_base, g_i2c_touchpad_addr,
                                    tx_buf, tx_len, buf, len);
  }
  return dw_write_read_bytes(g_i2c_touchpad_base, g_i2c_touchpad_addr,
                             tx_buf, tx_len, buf, len);
}

void i2c_hid_poll(void) {
  if (!g_i2c_touchpad_active || g_i2c_touchpad_base == 0) return;

  // Poll at 125Hz (every 8ms) based on high-resolution timer to match touchpad hardware report rate
  static uint64_t s_last_i2c_poll_ms = 0;
  extern uint64_t get_timer_ms_hires(void);
  uint64_t now_ms = get_timer_ms_hires();
  if (now_ms - s_last_i2c_poll_ms < 8) return;
  s_last_i2c_poll_ms = now_ms;

  uint8_t in_cmd[2] = {
    (uint8_t)(g_i2c_input_reg & 0xFF),
    (uint8_t)(g_i2c_input_reg >> 8)
  };

  uint8_t buf[32];
  memset(buf, 0, sizeof(buf));

  // Remember which read protocol works for this controller/touchpad so idle
  // polls (buf[0]==0 && buf[1]==0, meaning "no report pending") never waste
  // a second synchronous 32-byte I2C transfer.
  // Before the first real packet arrives (g_i2c_packet_count == 0), alternate
  // every 16th poll (~128ms) if g_i2c_input_reg != 0 so touchpads that require
  // wInputRegister (returning 00 00 on direct reads) are still discovered.
  static int s_prefer_in_cmd = 0;
  static uint32_t s_idle_probe_cnt = 0;
  static uint32_t s_idle_streak = 0;
  if (g_i2c_packet_count == 0 && g_i2c_input_reg != 0) {
    if ((++s_idle_probe_cnt & 15U) == 0U) {
      s_prefer_in_cmd = !s_prefer_in_cmd;
    }
  }
  int ok = i2c_hid_xfer_report(s_prefer_in_cmd, in_cmd, buf, sizeof(buf));
  if (!ok && (s_prefer_in_cmd || g_i2c_input_reg != 0)) {
    int alt_mode = !s_prefer_in_cmd;
    ok = i2c_hid_xfer_report(alt_mode, in_cmd, buf, sizeof(buf));
    if (ok) {
      s_prefer_in_cmd = alt_mode;
      s_idle_streak = 0;
    }
  }

  g_i2c_poll_ok = ok ? 1 : 0;
  if (!ok) return;

  uint16_t len = buf[0] | ((uint16_t)buf[1] << 8);
  g_i2c_poll_len = len;

  if (len <= 2 || len > 64 || len == 0xFFFF) {
    // If a fluke byte incremented g_i2c_packet_count and latched the wrong mode,
    // prolonged empty/0x0000 polls (250 polls = ~2s at 125Hz) probe the alternate
    // mode once without slowing down normal 125Hz idle polling.
    if (g_i2c_packet_count > 0 && g_i2c_input_reg != 0) {
      if (++s_idle_streak >= 250U) {
        s_idle_streak = 0;
        int alt_mode = !s_prefer_in_cmd;
        uint8_t alt_buf[32];
        memset(alt_buf, 0, sizeof(alt_buf));
        if (i2c_hid_xfer_report(alt_mode, in_cmd, alt_buf, sizeof(alt_buf))) {
          uint16_t alt_len = alt_buf[0] | ((uint16_t)alt_buf[1] << 8);
          if (alt_len > 2 && alt_len <= 64 && alt_len != 0xFFFF) {
            s_prefer_in_cmd = alt_mode;
            memcpy(buf, alt_buf, sizeof(buf));
            len = alt_len;
            g_i2c_poll_len = len;
          }
        }
      }
    }
    if (len <= 2 || len > 64 || len == 0xFFFF) {
      return; // No new packet or empty
    }
  }

  s_idle_streak = 0;
  g_i2c_packet_count++;

  // Log first few packets to serial for diagnostics
  static int s_logged_pkts = 0;
  if (s_logged_pkts < 8) {
    s_logged_pkts++;
    print_serial("I2C-HID PKT: len=");
    char num[16];
    k_itoa(len, num); print_serial(num);
    print_serial(" bytes: ");
    for (int i = 0; i < (len > 10 ? 10 : len); i++) {
      k_itoa_hex(buf[i], num);
      print_serial(num); print_serial(" ");
    }
    print_serial("\n");
  }

  static int s_last_touch = 0;
  static int s_last_x = 0;
  static int s_last_y = 0;
  static int s_last_btn = 0;

  // Check if standard mouse report (length 5, 6, or 7)
  if (len >= 5 && len <= 7) {
    uint8_t bflags;
    int8_t m_dx, m_dy;
    int scroll = 0;
    // Check if report has Report ID prefix (buf[2] is 1 or 2)
    if (len >= 6 && (buf[2] == 0x01 || buf[2] == 0x02)) {
      bflags = buf[3];
      m_dx = (int8_t)buf[4];
      m_dy = (int8_t)buf[5];
      scroll = (len == 7) ? (int8_t)buf[6] : 0;
    } else {
      bflags = buf[2];
      m_dx = (int8_t)buf[3];
      m_dy = (int8_t)buf[4];
      scroll = (len == 6) ? (int8_t)buf[5] : 0;
    }
    int btn = bflags & 0x07;
    mouse_feed_event((int)m_dx, (int)m_dy, btn, scroll);
    return;
  }

  // Windows Precision Touchpad (PTP) report parsing:
  // buf[0], buf[1] = 16-bit packet length
  // buf[2] = Report ID (typically 0x01 or 0x02)
  // buf[3] = Status flags: bit 0: Tip switch (1 = finger contact), bit 2: Confidence / Button
  // buf[4] = Contact ID
  // buf[5], buf[6] = X (16-bit little endian)
  // buf[7], buf[8] = Y (16-bit little endian)
  uint8_t status_byte = buf[3];
  int tip = status_byte & 0x01; // Tip Switch

  // Check physical clickpad button
  int btn = (status_byte & 0x04) ? 1 : 0;
  if (!btn && len >= 8) {
    if (len >= 11 && (buf[10] & 0x01)) btn = 1;
    else if (len >= 10 && (buf[9] & 0x01)) btn = 1;
  }

  // If button state changed, trigger click immediately
  if (btn != s_last_btn) {
    s_last_btn = btn;
    mouse_feed_event(0, 0, btn, 0);
  }

  uint16_t x = buf[5] | ((uint16_t)buf[6] << 8);
  uint16_t y = buf[7] | ((uint16_t)buf[8] << 8);

  if (tip) {
    if (s_last_touch) {
      int dx = (int)x - s_last_x;
      int dy = (int)y - s_last_y;

      // Filter out glitchy initial jumps
      if (dx > -600 && dx < 600 && dy > -600 && dy < 600) {
        // Smooth adaptive trackpad scaling:
        // Slow precision movements: smooth, accurate 1:1 control
        // Fast swipes: natural ballistic acceleration for crossing high-res laptop screens
        int abs_dx = dx < 0 ? -dx : dx;
        int abs_dy = dy < 0 ? -dy : dy;
        int factor = 1;
        if (abs_dx > 10 || abs_dy > 10) factor = 2;
        if (abs_dx > 25 || abs_dy > 25) factor = 3;
        int scaled_dx = (dx * factor) / 2;
        int scaled_dy = (dy * factor) / 2;
        if (dx != 0 && scaled_dx == 0) scaled_dx = (dx > 0) ? 1 : -1;
        if (dy != 0 && scaled_dy == 0) scaled_dy = (dy > 0) ? 1 : -1;
        if (scaled_dx != 0 || scaled_dy != 0) {
          mouse_feed_event(scaled_dx, scaled_dy, btn, 0);
        }
      }
      s_last_x = (int)x;
      s_last_y = (int)y;
    } else {
      // First contact frame
      s_last_x = (int)x;
      s_last_y = (int)y;
      s_last_touch = 1;
    }
  } else {
    // Finger lifted
    if (s_last_touch) {
      s_last_touch = 0;
    }
  }
}
