// i2c_hid.c - Intel Serial IO I2C & Microsoft I2C-HID Touchpad Driver
#include "i2c_hid.h"
#include "../bus/ports.h"
#include "../bus/pci.h"
#include "mouse.h"
#include "../../kernel/diag/bootlog.h"
#include "../../kernel/hal/paging.h"
#include "../../kernel/string.h"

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
static uint16_t g_i2c_data_reg = 0;
static uint16_t g_i2c_max_len = 0;
static int g_i2c_use_stop_start = 0;

#define PTP_MAX_SLOTS 5
typedef struct {
  uint8_t valid;
  uint8_t report_id;
  uint8_t num_slots;
  uint16_t tip_bit[PTP_MAX_SLOTS];
  uint8_t tip_bits[PTP_MAX_SLOTS];
  uint16_t id_bit[PTP_MAX_SLOTS];
  uint8_t id_bits[PTP_MAX_SLOTS];
  uint16_t x_bit[PTP_MAX_SLOTS];
  uint8_t x_bits[PTP_MAX_SLOTS];
  uint16_t y_bit[PTP_MAX_SLOTS];
  uint8_t y_bits[PTP_MAX_SLOTS];
  uint16_t count_bit;
  uint8_t count_bits;
  uint16_t btn_bit;
  uint8_t btn_bits;
  uint32_t max_x;
  uint32_t max_y;
  uint8_t input_mode_rid;
  uint16_t input_mode_bit;
  uint16_t input_mode_total_bits;
} i2c_ptp_layout_t;

static i2c_ptp_layout_t g_ptp_layout;

static uint32_t hid_extract_bits(const uint8_t *rep, uint32_t rep_len,
                                 uint16_t bit_off, uint8_t bit_len) {
  if (!rep || bit_len == 0 || bit_len > 32)
    return 0;
  uint32_t end_byte = ((uint32_t)bit_off + (uint32_t)bit_len + 7U) >> 3;
  if (end_byte > rep_len)
    return 0;
  uint32_t val = 0;
  for (uint8_t i = 0; i < bit_len; i++) {
    uint32_t b = (uint32_t)bit_off + i;
    if (rep[b >> 3] & (1U << (b & 7U)))
      val |= (1U << i);
  }
  return val;
}

static uint32_t hid_item_udata(const uint8_t *p, uint8_t sz) {
  uint32_t v = 0;
  for (uint8_t i = 0; i < sz; i++)
    v |= ((uint32_t)p[i]) << (8U * i);
  return v;
}

static void i2c_parse_ptp_rdesc(const uint8_t *rdesc, uint32_t rlen) {
  memset(&g_ptp_layout, 0, sizeof(g_ptp_layout));
  if (!rdesc || rlen < 8)
    return;

  uint32_t usage_page = 0;
  int32_t logical_max = 0;
  uint32_t rep_size = 0;
  uint32_t rep_count = 0;
  uint32_t cur_rid = 0;
  uint32_t usages[32];
  int usage_cnt = 0;
  uint32_t umin = 0, umax = 0;
  int has_range = 0;

  /* Track bit offsets per (Report ID, Type: 0=Input, 1=Feature) */
  uint8_t rids[16];
  uint16_t in_bits[16];
  uint16_t feat_bits[16];
  int rid_cnt = 0;

  /* Collection stack to know when we are inside a TouchPad (0x0D/0x05) or Finger (0x0D/0x22) */
  uint32_t col_up[8];
  uint32_t col_u[8];
  int col_sp = 0;
  int in_touchpad = 0;

  typedef struct {
    uint32_t usage_page;
    uint32_t rep_size;
    uint32_t rep_count;
    uint32_t rep_id;
    int32_t logical_max;
  } hid_g_t;
  hid_g_t gstack[4];
  int gsp = 0;

  uint32_t pos = 0;
  while (pos < rlen) {
    uint8_t b0 = rdesc[pos++];
    if (b0 == 0xFE) {
      if (pos + 2 > rlen) break;
      uint8_t dsz = rdesc[pos];
      pos += 2 + dsz;
      continue;
    }
    uint8_t sz = b0 & 0x03U;
    if (sz == 3U) sz = 4U;
    uint8_t type = (b0 >> 2) & 0x03U;
    uint8_t tag = (b0 >> 4) & 0x0FU;
    if (pos + sz > rlen) break;
    uint32_t val = hid_item_udata(rdesc + pos, sz);
    pos += sz;

    if (type == 1U) { /* Global */
      switch (tag) {
      case 0: usage_page = val; break;
      case 2:
        if (sz == 1) logical_max = (int8_t)val;
        else if (sz == 2) logical_max = (int16_t)val;
        else logical_max = (int32_t)val;
        break;
      case 7: rep_size = val; break;
      case 8: cur_rid = val & 0xFFU; break;
      case 9: rep_count = val; break;
      case 10:
        if (gsp < 4) {
          gstack[gsp].usage_page = usage_page;
          gstack[gsp].rep_size = rep_size;
          gstack[gsp].rep_count = rep_count;
          gstack[gsp].rep_id = cur_rid;
          gstack[gsp].logical_max = logical_max;
          gsp++;
        }
        break;
      case 11:
        if (gsp > 0) {
          gsp--;
          usage_page = gstack[gsp].usage_page;
          rep_size = gstack[gsp].rep_size;
          rep_count = gstack[gsp].rep_count;
          cur_rid = gstack[gsp].rep_id;
          logical_max = gstack[gsp].logical_max;
        }
        break;
      default: break;
      }
    } else if (type == 2U) { /* Local */
      if (tag == 0) {
        if (usage_cnt < 32)
          usages[usage_cnt++] = (sz <= 2) ? ((usage_page << 16) | (val & 0xFFFFU)) : val;
      } else if (tag == 1) {
        umin = val;
        has_range = 1;
      } else if (tag == 2) {
        umax = val;
        has_range = 1;
      }
    } else if (type == 0U) { /* Main */
      if (tag == 10) { /* Collection */
        uint32_t cu = (usage_cnt > 0) ? (usages[usage_cnt - 1] & 0xFFFFU) : 0U;
        if (col_sp < 8) {
          col_up[col_sp] = usage_page;
          col_u[col_sp] = cu;
          col_sp++;
        }
        if (usage_page == 0x0DU && cu == 0x05U)
          in_touchpad = 1;
      } else if (tag == 12) { /* End Collection */
        if (col_sp > 0) {
          col_sp--;
          if (col_up[col_sp] == 0x0DU && col_u[col_sp] == 0x05U)
            in_touchpad = 0;
        }
      } else if (tag == 8 || tag == 11) { /* Input (8) or Feature (11) */
        int ridx = -1;
        for (int k = 0; k < rid_cnt; k++) {
          if (rids[k] == (uint8_t)cur_rid) { ridx = k; break; }
        }
        if (ridx < 0 && rid_cnt < 16) {
          ridx = rid_cnt++;
          rids[ridx] = (uint8_t)cur_rid;
          in_bits[ridx] = 0;
          feat_bits[ridx] = 0;
        }
        uint16_t *cur_bit_ptr = (tag == 8) ? &in_bits[ridx] : &feat_bits[ridx];
        uint16_t start_bit = *cur_bit_ptr;
        int is_const = (val & 0x01U) != 0U;
        int in_finger = (col_sp > 0 && col_up[col_sp - 1] == 0x0DU && col_u[col_sp - 1] == 0x22U);

        if (tag == 8 && in_touchpad && !is_const && ridx >= 0) {
          for (uint32_t item = 0; item < rep_count; item++) {
            uint16_t bit_pos = (uint16_t)(start_bit + item * rep_size);
            uint32_t u = 0;
            if (item < (uint32_t)usage_cnt)
              u = usages[item];
            else if (has_range && umin + item <= umax)
              u = (usage_page << 16) | (umin + item);
            else if (usage_cnt > 0)
              u = usages[usage_cnt - 1];

            uint32_t up = (u >> 16) & 0xFFFFU;
            uint32_t uid = u & 0xFFFFU;

            if (g_ptp_layout.report_id == 0U && cur_rid != 0U)
              g_ptp_layout.report_id = (uint8_t)cur_rid;

            if (cur_rid == g_ptp_layout.report_id) {
              if (in_finger && up == 0x0DU && uid == 0x42U) { /* Tip Switch */
                int s = -1;
                for (int k = 0; k < PTP_MAX_SLOTS; k++) {
                  if (g_ptp_layout.tip_bits[k] == 0U) { s = k; break; }
                }
                if (s >= 0) {
                  g_ptp_layout.tip_bit[s] = bit_pos;
                  g_ptp_layout.tip_bits[s] = (uint8_t)rep_size;
                  if (s + 1 > (int)g_ptp_layout.num_slots)
                    g_ptp_layout.num_slots = (uint8_t)(s + 1);
                }
              } else if (in_finger && up == 0x0DU && uid == 0x51U) { /* Contact ID */
                int s = -1;
                for (int k = 0; k < PTP_MAX_SLOTS; k++) {
                  if (g_ptp_layout.id_bits[k] == 0U) { s = k; break; }
                }
                if (s >= 0) {
                  g_ptp_layout.id_bit[s] = bit_pos;
                  g_ptp_layout.id_bits[s] = (uint8_t)rep_size;
                }
              } else if (in_finger && up == 0x01U && uid == 0x30U) { /* X */
                int s = -1;
                for (int k = 0; k < PTP_MAX_SLOTS; k++) {
                  if (g_ptp_layout.x_bits[k] == 0U) { s = k; break; }
                }
                if (s >= 0) {
                  g_ptp_layout.x_bit[s] = bit_pos;
                  g_ptp_layout.x_bits[s] = (uint8_t)rep_size;
                  if (logical_max > 0 && (uint32_t)logical_max > g_ptp_layout.max_x)
                    g_ptp_layout.max_x = (uint32_t)logical_max;
                }
              } else if (in_finger && up == 0x01U && uid == 0x31U) { /* Y */
                int s = -1;
                for (int k = 0; k < PTP_MAX_SLOTS; k++) {
                  if (g_ptp_layout.y_bits[k] == 0U) { s = k; break; }
                }
                if (s >= 0) {
                  g_ptp_layout.y_bit[s] = bit_pos;
                  g_ptp_layout.y_bits[s] = (uint8_t)rep_size;
                  if (logical_max > 0 && (uint32_t)logical_max > g_ptp_layout.max_y)
                    g_ptp_layout.max_y = (uint32_t)logical_max;
                }
              } else if (up == 0x0DU && uid == 0x54U && g_ptp_layout.count_bits == 0U) {
                g_ptp_layout.count_bit = bit_pos;
                g_ptp_layout.count_bits = (uint8_t)rep_size;
              } else if (up == 0x09U && uid == 0x01U && g_ptp_layout.btn_bits == 0U) {
                g_ptp_layout.btn_bit = bit_pos;
                g_ptp_layout.btn_bits = (uint8_t)rep_size;
              }
            }
          }
        } else if (tag == 11 && !is_const && ridx >= 0) { /* Feature Input Mode (0x52) */
          for (uint32_t item = 0; item < rep_count; item++) {
            uint32_t u = (item < (uint32_t)usage_cnt) ? usages[item]
                       : (usage_cnt > 0 ? usages[usage_cnt - 1] : 0U);
            if (((u >> 16) & 0xFFFFU) == 0x0DU && (u & 0xFFFFU) == 0x52U &&
                g_ptp_layout.input_mode_rid == 0U && cur_rid != 0U) {
              g_ptp_layout.input_mode_rid = (uint8_t)cur_rid;
              g_ptp_layout.input_mode_bit = (uint16_t)(start_bit + item * rep_size);
            }
          }
          if (cur_rid == g_ptp_layout.input_mode_rid && g_ptp_layout.input_mode_rid != 0U) {
            g_ptp_layout.input_mode_total_bits = (uint16_t)(start_bit + rep_count * rep_size);
          }
        }

        if (ridx >= 0)
          *cur_bit_ptr = (uint16_t)(start_bit + rep_count * rep_size);
      }
      usage_cnt = 0;
      has_range = 0;
      umin = 0;
      umax = 0;
    }
  }

  if (g_ptp_layout.num_slots > 0 && g_ptp_layout.tip_bits[0] > 0 &&
      g_ptp_layout.x_bits[0] > 0 && g_ptp_layout.y_bits[0] > 0) {
    g_ptp_layout.valid = 1;
    if (g_ptp_layout.max_x == 0U) g_ptp_layout.max_x = 3000U;
    if (g_ptp_layout.max_y == 0U) g_ptp_layout.max_y = 2000U;
    klog_printf("I2C-HID: PTP rdesc parsed rid=0x%x slots=%u max=(%u,%u) feat_mode_rid=0x%x\n",
                g_ptp_layout.report_id, g_ptp_layout.num_slots,
                g_ptp_layout.max_x, g_ptp_layout.max_y,
                g_ptp_layout.input_mode_rid);
  }
}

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
  g_i2c_data_reg = desc->wDataRegister;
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

  // Read and parse HID Report Descriptor to discover multi-finger PTP layout
  memset(&g_ptp_layout, 0, sizeof(g_ptp_layout));
  if (desc->wReportDescLength > 0 && desc->wReportDescLength <= 1024 &&
      desc->wReportDescRegister != 0) {
    static uint8_t s_rdesc[1024];
    memset(s_rdesc, 0, sizeof(s_rdesc));
    uint8_t rcmd[2] = {
      (uint8_t)(desc->wReportDescRegister & 0xFF),
      (uint8_t)(desc->wReportDescRegister >> 8)
    };
    int r_ok = g_i2c_use_stop_start
      ? dw_write_then_read_bytes(base, addr, rcmd, 2, s_rdesc, desc->wReportDescLength)
      : dw_write_read_bytes(base, addr, rcmd, 2, s_rdesc, desc->wReportDescLength);
    if (r_ok) {
      i2c_parse_ptp_rdesc(s_rdesc, desc->wReportDescLength);
    }
  }

  // If Precision Touchpad Input Mode Feature (Usage 0x52) was found alongside
  // a valid multi-finger PTP Input layout, switch touchpad to PTP mode (0x03)
  // so 2-finger reports are sent instead of Mouse Emulation.
  if (g_ptp_layout.valid && g_ptp_layout.input_mode_rid != 0 &&
      g_ptp_layout.input_mode_rid < 15 && g_i2c_data_reg != 0) {
    uint32_t payload_bytes = ((uint32_t)g_ptp_layout.input_mode_total_bits + 7U) >> 3;
    if (payload_bytes < 1U) payload_bytes = 1U;
    if (payload_bytes <= 8U) {
      uint8_t set_feat[20];
      memset(set_feat, 0, sizeof(set_feat));
      uint16_t total_rep_len = (uint16_t)(3U + payload_bytes);
      set_feat[0] = (uint8_t)(g_i2c_cmd_reg & 0xFF);
      set_feat[1] = (uint8_t)(g_i2c_cmd_reg >> 8);
      set_feat[2] = (uint8_t)(0x30U | (g_ptp_layout.input_mode_rid & 0x0FU));
      set_feat[3] = 0x03U; /* SET_REPORT */
      set_feat[4] = (uint8_t)(g_i2c_data_reg & 0xFF);
      set_feat[5] = (uint8_t)(g_i2c_data_reg >> 8);
      set_feat[6] = (uint8_t)(total_rep_len & 0xFF);
      set_feat[7] = (uint8_t)(total_rep_len >> 8);
      set_feat[8] = g_ptp_layout.input_mode_rid;
      uint32_t byte_off = 9U + ((uint32_t)g_ptp_layout.input_mode_bit >> 3);
      if (byte_off < sizeof(set_feat))
        set_feat[byte_off] = 0x03U; /* PTP Mode */
      dw_write_bytes(base, addr, set_feat, (uint32_t)(9U + payload_bytes));
      for (int d = 0; d < 10000; d++) dw_delay();
    }
  }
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

  uint8_t buf[64];
  memset(buf, 0, sizeof(buf));
  uint32_t read_len = (g_i2c_max_len > 2U && g_i2c_max_len <= 64U) ? (uint32_t)g_i2c_max_len : 64U;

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
  int ok = i2c_hid_xfer_report(s_prefer_in_cmd, in_cmd, buf, read_len);
  if (!ok && (s_prefer_in_cmd || g_i2c_input_reg != 0)) {
    int alt_mode = !s_prefer_in_cmd;
    ok = i2c_hid_xfer_report(alt_mode, in_cmd, buf, read_len);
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
        uint8_t alt_buf[64];
        memset(alt_buf, 0, sizeof(alt_buf));
        if (i2c_hid_xfer_report(alt_mode, in_cmd, alt_buf, read_len)) {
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
  static uint32_t s_last_cid = 0xFFFFFFFFU;
  static int s_last_btn = 0;
  static uint64_t s_click_freeze_until = 0;
  static int s_2f_active = 0;
  static int s_2f_last_y = 0;
  static int s_2f_accum_y = 0;
  static uint64_t s_2f_cooldown_until = 0;
  /* Support serial split-packet PTP reports (Contact Count > 1 across packets) */
  static uint16_t s_split_x[PTP_MAX_SLOTS];
  static uint16_t s_split_y[PTP_MAX_SLOTS];
  static uint8_t s_split_tip[PTP_MAX_SLOTS];
  static uint8_t s_split_seen = 0;
  static uint8_t s_split_expected = 0;
  static uint64_t s_split_ts = 0;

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

  /* Extract active finger contacts from Precision Touchpad report */
  uint16_t cx[PTP_MAX_SLOTS];
  uint16_t cy[PTP_MAX_SLOTS];
  uint32_t cids[PTP_MAX_SLOTS];
  int active_cnt = 0;
  int btn = 0;
  uint32_t max_x = g_ptp_layout.valid ? g_ptp_layout.max_x : 3000U;
  uint32_t max_y = g_ptp_layout.valid ? g_ptp_layout.max_y : 2000U;

  if (g_ptp_layout.valid && len >= 4 && buf[2] == g_ptp_layout.report_id) {
    const uint8_t *rep = buf + 3; /* Payload after 2-byte I2C length + 1-byte Report ID */
    uint32_t rep_len = (len > 3) ? (uint32_t)(len - 3) : 0U;

    if (g_ptp_layout.btn_bits > 0) {
      btn = hid_extract_bits(rep, rep_len, g_ptp_layout.btn_bit, g_ptp_layout.btn_bits) ? 1 : 0;
    }
    uint32_t rpt_cnt = 0;
    if (g_ptp_layout.count_bits > 0) {
      rpt_cnt = hid_extract_bits(rep, rep_len, g_ptp_layout.count_bit, g_ptp_layout.count_bits);
    }

    for (uint8_t s = 0; s < g_ptp_layout.num_slots && s < PTP_MAX_SLOTS; s++) {
      uint32_t tip = hid_extract_bits(rep, rep_len, g_ptp_layout.tip_bit[s], g_ptp_layout.tip_bits[s]);
      uint32_t px = hid_extract_bits(rep, rep_len, g_ptp_layout.x_bit[s], g_ptp_layout.x_bits[s]);
      uint32_t py = hid_extract_bits(rep, rep_len, g_ptp_layout.y_bit[s], g_ptp_layout.y_bits[s]);
      uint32_t cid = (g_ptp_layout.id_bits[s] > 0)
        ? hid_extract_bits(rep, rep_len, g_ptp_layout.id_bit[s], g_ptp_layout.id_bits[s])
        : (uint32_t)s;
      if (tip && !(px == 0 && py == 0)) {
        cx[active_cnt] = (uint16_t)px;
        cy[active_cnt] = (uint16_t)py;
        cids[active_cnt] = cid;
        active_cnt++;
      }
    }

    /* Handle hybrid/serial PTP (1 contact per packet when Contact Count > 1) */
    if (g_ptp_layout.num_slots == 1 || (rpt_cnt > 1 && active_cnt == 1)) {
      uint32_t cid = (g_ptp_layout.id_bits[0] > 0)
        ? hid_extract_bits(rep, rep_len, g_ptp_layout.id_bit[0], g_ptp_layout.id_bits[0])
        : 0U;
      if (rpt_cnt > 0) {
        s_split_expected = (uint8_t)(rpt_cnt > PTP_MAX_SLOTS ? PTP_MAX_SLOTS : rpt_cnt);
        s_split_seen = 0;
        memset(s_split_tip, 0, sizeof(s_split_tip));
        s_split_ts = now_ms;
      }
      if (s_split_expected > 1 && (now_ms - s_split_ts) < 24ULL && cid < PTP_MAX_SLOTS) {
        if (active_cnt > 0) {
          s_split_tip[cid] = 1;
          s_split_x[cid] = cx[0];
          s_split_y[cid] = cy[0];
        } else {
          s_split_tip[cid] = 0;
        }
        s_split_seen++;
        if (s_split_seen < s_split_expected) {
          if (btn != s_last_btn) {
            s_last_btn = btn;
            s_click_freeze_until = now_ms + 35ULL;
            mouse_feed_event(0, 0, btn, 0);
          }
          return; /* Wait for remaining finger packets of this scan frame */
        }
        active_cnt = 0;
        for (int k = 0; k < PTP_MAX_SLOTS; k++) {
          if (s_split_tip[k]) {
            cx[active_cnt] = s_split_x[k];
            cy[active_cnt] = s_split_y[k];
            cids[active_cnt] = (uint32_t)k;
            active_cnt++;
          }
        }
        s_split_expected = 0;
      }
    }
  } else {
    /* Fallback Windows PTP report parser (unparsed descriptor) */
    uint8_t status_byte = buf[3];
    int tip = status_byte & 0x01;
    btn = (status_byte & 0x04) ? 1 : 0;
    if (!btn && len >= 8) {
      if (len >= 11 && (buf[10] & 0x01)) btn = 1;
      else if (len >= 10 && (buf[9] & 0x01)) btn = 1;
    }
    if (tip && len >= 9) {
      uint16_t px = buf[5] | ((uint16_t)buf[6] << 8);
      uint16_t py = buf[7] | ((uint16_t)buf[8] << 8);
      if (!(px == 0 && py == 0)) {
        cx[0] = px;
        cy[0] = py;
        cids[0] = buf[4];
        active_cnt = 1;
      }
    }
    /* Check common 6-byte packed 2nd contact at buf[9..14] when len >= 18 */
    if (len >= 18 && (buf[9] & 0x01) && active_cnt == 1) {
      uint16_t px1 = buf[11] | ((uint16_t)buf[12] << 8);
      uint16_t py1 = buf[13] | ((uint16_t)buf[14] << 8);
      if (!(px1 == 0 && py1 == 0)) {
        cx[1] = px1;
        cy[1] = py1;
        cids[1] = buf[10];
        active_cnt = 2;
      }
    }
  }

  // If button state changed, trigger click immediately and freeze cursor briefly
  if (btn != s_last_btn) {
    s_last_btn = btn;
    s_click_freeze_until = now_ms + 35ULL;
    mouse_feed_event(0, 0, btn, 0);
  }

  /* Two-finger gesture -> smooth vertical scroll */
  if (active_cnt >= 2) {
    int avg_y = ((int)cy[0] + (int)cy[1]) / 2;
    s_last_touch = 0;
    s_2f_cooldown_until = now_ms + 140ULL;
    if (s_2f_active) {
      int dy = avg_y - s_2f_last_y;
      int max_jump = (int)(max_y / 3U);
      if (max_jump < 200) max_jump = 200;
      if (dy > -max_jump && dy < max_jump) {
        int step = (int)(max_y / 36U);
        if (step < 24) step = 24;
        if (step > 90) step = 90;
        s_2f_accum_y += dy;
        while (s_2f_accum_y >= step) {
          mouse_feed_event(0, 0, btn, -1); /* Scroll UP (natural down-drag) */
          s_2f_accum_y -= step;
        }
        while (s_2f_accum_y <= -step) {
          mouse_feed_event(0, 0, btn, 1); /* Scroll DOWN */
          s_2f_accum_y += step;
        }
      }
    } else {
      s_2f_active = 1;
      s_2f_accum_y = 0;
    }
    s_2f_last_y = avg_y;
    return;
  }

  if (s_2f_active) {
    s_2f_active = 0;
    s_2f_accum_y = 0;
    s_2f_cooldown_until = now_ms + 140ULL;
  }

  /* Single-finger cursor tracking */
  if (active_cnt == 1) {
    uint16_t x = cx[0];
    uint16_t y = cy[0];
    uint32_t cid = cids[0];
    if (now_ms < s_2f_cooldown_until || now_ms < s_click_freeze_until ||
        !s_last_touch || cid != s_last_cid) {
      s_last_x = (int)x;
      s_last_y = (int)y;
      s_last_cid = cid;
      s_last_touch = 1;
      return;
    }
    int dx = (int)x - s_last_x;
    int dy = (int)y - s_last_y;
    int max_jump_x = (int)(max_x / 12U);
    int max_jump_y = (int)(max_y / 12U);
    if (max_jump_x < 120) max_jump_x = 120;
    if (max_jump_x > 240) max_jump_x = 240;
    if (max_jump_y < 120) max_jump_y = 120;
    if (max_jump_y > 240) max_jump_y = 240;

    // Filter out glitchy single-frame coordinate jumps
    if (dx > -max_jump_x && dx < max_jump_x && dy > -max_jump_y && dy < max_jump_y) {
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
    s_last_touch = 0;
    s_last_cid = 0xFFFFFFFFU;
  }
}
