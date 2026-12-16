#include "hda.h"
#include "../../kernel/diag/bootlog.h"
#include "../../kernel/hal/paging.h"
#include "../../kernel/mm/heap.h"
#include "../../kernel/string.h"
#include "../bus/pci.h"
#include "../bus/ports.h"
#include "audio.h"
#include "hda_register.h"

extern void print_serial(const char *str);
extern void k_itoa(int n, char *s);
extern void k_itoa_hex(uint32_t n, char *s);

#define HDA_CORB_ENTRIES 256
#define HDA_RIRB_ENTRIES 256
#define HDA_BDL_ENTRIES 32
#define HDA_CHUNK_BYTES 8192U
#define HDA_RING_BYTES                                                         \
  (HDA_BDL_ENTRIES * HDA_CHUNK_BYTES) // 256KB (~1.36s @ 48kHz 16b 2ch)

typedef struct {
  uint64_t addr;
  uint32_t length; // bytes
  uint32_t ioc;    // bit 0: Interrupt On Completion
} __attribute__((packed)) hda_bdl_entry_t;

typedef struct {
  uint32_t response;
  uint32_t ex_flags;
} __attribute__((packed)) hda_rirb_entry_t;

static volatile uint8_t *g_hda_mmio = 0;
static uint32_t g_hda_sd_off = 0; // Output Stream 0 offset
static uint8_t g_hda_use_pio = 0;
static uint8_t g_hda_codec = 0;
static uint8_t g_hda_dac_nid = 0;
static uint8_t g_hda_spkr_pin = 0;
static uint8_t g_hda_hp_pin = 0;
static uint16_t g_hda_stream_fmt = HDA_FMT_48K_16BIT_2CH;

static volatile uint32_t *g_corb = 0;
static volatile hda_rirb_entry_t *g_rirb = 0;
static uint32_t g_rb_phys = 0;
static uint16_t g_corb_wp = 0;
static uint16_t g_rirb_rp = 0;

static hda_bdl_entry_t *g_hda_bdl = 0;
static uint32_t g_hda_bdl_phys = 0;
static uint8_t *g_hda_ring = 0;
static uint32_t g_hda_ring_phys = 0;

// Playback state (static large PCM + streaming ring)
static const uint8_t *g_pcm_src = 0;
static uint8_t *g_pcm_conv_buf = 0;
static uint32_t g_pcm_total_bytes = 0;
static uint32_t g_pcm_fed_bytes = 0;
static uint32_t g_pcm_played_bytes = 0;
static uint32_t g_last_lpib = 0;
static uint32_t g_ring_fill_pos = 0;
static uint32_t g_stream_write_pos = 0;
static int g_hda_running = 0;
static int g_hda_streaming = 0;
static volatile int g_hda_lock = 0;

static inline void hda_udelay(uint32_t us) {
  extern uint64_t get_tsc_freq_ms(void);
  uint64_t freq_ms = get_tsc_freq_ms();
  if (freq_ms == 0)
    freq_ms = 2000000ULL;
  uint64_t cycles = (freq_ms * (uint64_t)us) / 1000ULL;
  if (cycles == 0)
    cycles = 1;
  uint32_t lo, hi;
  __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
  uint64_t start = ((uint64_t)hi << 32) | lo;
  while (1) {
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t now = ((uint64_t)hi << 32) | lo;
    if ((now - start) >= cycles)
      break;
    __asm__ volatile("pause");
  }
}

static void hda_clflush_range(const void *addr, uint32_t bytes) {
  uintptr_t p = (uintptr_t)addr & ~(uintptr_t)63U;
  uintptr_t end = (uintptr_t)addr + bytes;
  while (p < end) {
    __asm__ volatile("clflush (%0)" : : "r"(p) : "memory");
    p += 64;
  }
  __asm__ volatile("sfence" ::: "memory");
}

static inline uint8_t hda_read8(uint32_t reg) {
  return *(volatile uint8_t *)(g_hda_mmio + reg);
}
static inline uint16_t hda_read16(uint32_t reg) {
  return *(volatile uint16_t *)(g_hda_mmio + reg);
}
static inline uint32_t hda_read32(uint32_t reg) {
  return *(volatile uint32_t *)(g_hda_mmio + reg);
}
static inline void hda_write8(uint32_t reg, uint8_t val) {
  *(volatile uint8_t *)(g_hda_mmio + reg) = val;
}
static inline void hda_write16(uint32_t reg, uint16_t val) {
  *(volatile uint16_t *)(g_hda_mmio + reg) = val;
}
static inline void hda_write32(uint32_t reg, uint32_t val) {
  *(volatile uint32_t *)(g_hda_mmio + reg) = val;
}

static uint32_t hda_encode_verb(uint8_t cad, uint8_t nid, uint16_t verb,
                                uint16_t param) {
  if (verb & 0xF00U) {
    // 4-bit verb + 16-bit payload (e.g. 0xF00, 0xF02, 0xF1C) or 12-bit verb +
    // 8-bit payload
    if ((verb & 0xF00U) == 0xF00U || (verb & 0xF00U) == 0x700U) {
      return ((uint32_t)(cad & 0x0FU) << 28) | ((uint32_t)nid << 20) |
             ((uint32_t)(verb & 0xFFFU) << 8) | ((uint32_t)(param & 0xFFU));
    }
    // 4-bit verb (0x200 Set Stream Format, 0x300 Set Amp Gain/Mute)
    return ((uint32_t)(cad & 0x0FU) << 28) | ((uint32_t)nid << 20) |
           ((uint32_t)(verb & 0xF00U) << 8) | ((uint32_t)(param & 0xFFFFU));
  }
  return ((uint32_t)(cad & 0x0FU) << 28) | ((uint32_t)nid << 20) |
         ((uint32_t)verb << 8) | ((uint32_t)(param & 0xFFU));
}

// Mirrors Linux snd_hdac_bus_send_cmd_pio + wait_for_pio_response
static int hda_cmd_pio(uint32_t raw_verb, uint32_t *res_out) {
  for (int to = 0; to < 500; to++) {
    if (!(hda_read16(AZX_REG_IRS) & AZX_IRS_BUSY))
      break;
    hda_udelay(2);
  }
  if (hda_read16(AZX_REG_IRS) & AZX_IRS_BUSY)
    return -1;

  hda_write16(AZX_REG_IRS, (uint16_t)(hda_read16(AZX_REG_IRS) | AZX_IRS_VALID));
  hda_write32(AZX_REG_IC, raw_verb);
  hda_write16(AZX_REG_IRS, (uint16_t)(hda_read16(AZX_REG_IRS) | AZX_IRS_BUSY));

  for (int to = 0; to < 2000; to++) {
    uint16_t irs = hda_read16(AZX_REG_IRS);
    if (irs & AZX_IRS_VALID) {
      uint32_t val = hda_read32(AZX_REG_IR);
      if (res_out)
        *res_out = val;
      return 0;
    }
    hda_udelay(2);
  }
  return -1;
}

// Mirrors Linux snd_hdac_bus_send_cmd_corb + get_response_rirb
static int hda_cmd(uint8_t cad, uint8_t nid, uint16_t verb, uint16_t param,
                   uint32_t *res_out) {
  uint32_t raw = hda_encode_verb(cad, nid, verb, param);
  if (res_out)
    *res_out = 0;

  if (g_hda_use_pio || !g_corb || !g_rirb) {
    return hda_cmd_pio(raw, res_out);
  }

  uint16_t next_wp = (uint16_t)((g_corb_wp + 1U) % HDA_CORB_ENTRIES);
  g_corb[next_wp] = raw;
  hda_clflush_range((const void *)&g_corb[next_wp], sizeof(uint32_t));
  __asm__ volatile("mfence" ::: "memory");
  g_corb_wp = next_wp;
  hda_write16(AZX_REG_CORBWP, g_corb_wp);

  for (int to = 0; to < 10000; to++) {
    uint16_t rirb_wp = hda_read16(AZX_REG_RIRBWP) & 0xFFU;
    while (g_rirb_rp != rirb_wp) {
      g_rirb_rp = (uint16_t)((g_rirb_rp + 1U) % HDA_RIRB_ENTRIES);
      hda_rirb_entry_t ent = g_rirb[g_rirb_rp];
      if (ent.ex_flags & (1U << 4)) {
        continue; // Unsolicited response
      }
      if ((ent.ex_flags & 0x0FU) == (cad & 0x0FU)) {
        if (res_out)
          *res_out = ent.response;
        hda_write8(AZX_REG_RIRBSTS, AZX_RBSTS_IRQ | AZX_RBSTS_OVERRUN);
        return 0;
      }
    }
    hda_udelay(2);
  }

  // Fallback to PIO if RIRB timed out
  return hda_cmd_pio(raw, res_out);
}

static uint32_t hda_param(uint8_t cad, uint8_t nid, uint8_t param_id) {
  uint32_t res = 0;
  if (hda_cmd(cad, nid, AC_VERB_PARAMETERS, param_id, &res) != 0)
    return 0;
  return res;
}

static void hda_unmute_amp(uint8_t cad, uint8_t nid, uint32_t wcap) {
  // Query output amp capabilities
  if (wcap & (1U << 2)) {
    uint32_t amp_cap = hda_param(cad, nid, AC_PAR_AMP_OUT_CAP);
    uint32_t offset = amp_cap & 0x7FU;
    uint32_t steps = (amp_cap >> 8) & 0x7FU;
    uint32_t gain = (offset <= steps) ? offset : steps;
    uint16_t p = (uint16_t)(AC_AMP_SET_OUTPUT | AC_AMP_SET_LEFT |
                            AC_AMP_SET_RIGHT | (gain & 0x7FU));
    hda_cmd(cad, nid, AC_VERB_SET_AMP_GAIN_MUTE, p, NULL);
  }
  // Query input amp capabilities (index 0..3)
  if (wcap & (1U << 1)) {
    uint32_t amp_cap = hda_param(cad, nid, AC_PAR_AMP_IN_CAP);
    uint32_t offset = amp_cap & 0x7FU;
    uint32_t steps = (amp_cap >> 8) & 0x7FU;
    uint32_t gain = (offset <= steps) ? offset : steps;
    uint32_t clen = hda_param(cad, nid, AC_PAR_CONNLIST_LEN) & 0x7FU;
    if (clen == 0)
      clen = 1;
    if (clen > 4)
      clen = 4;
    for (uint32_t idx = 0; idx < clen; idx++) {
      uint16_t p =
          (uint16_t)(AC_AMP_SET_INPUT | AC_AMP_SET_LEFT | AC_AMP_SET_RIGHT |
                     ((idx & 0x0FU) << AC_AMP_SET_INDEX_SHIFT) |
                     (gain & 0x7FU));
      hda_cmd(cad, nid, AC_VERB_SET_AMP_GAIN_MUTE, p, NULL);
    }
  }
}

static uint32_t hda_get_conn_entry(uint8_t cad, uint8_t nid, uint32_t idx,
                                   int long_form) {
  uint32_t val = 0;
  if (long_form) {
    hda_cmd(cad, nid, AC_VERB_GET_CONNECT_LIST, (uint16_t)(idx & ~1U), &val);
    return (val >> ((idx & 1U) * 16U)) & 0x7FFFU;
  }
  hda_cmd(cad, nid, AC_VERB_GET_CONNECT_LIST, (uint16_t)(idx & ~3U), &val);
  return (val >> ((idx & 3U) * 8U)) & 0x7FU;
}

// Trace backwards from an output Pin Complex to an Audio Output (DAC)
static uint8_t hda_trace_path_to_dac(uint8_t cad, uint8_t nid,
                                     uint8_t afg_start, uint8_t afg_end,
                                     int depth) {
  if (depth > 6 || nid < afg_start || nid >= afg_end)
    return 0;

  uint32_t wcap = hda_param(cad, nid, AC_PAR_AUDIO_WIDGET_CAP);
  uint8_t wtype = (uint8_t)((wcap >> 20) & 0x0FU);

  hda_cmd(cad, nid, AC_VERB_SET_POWER_STATE, 0x00, NULL);
  hda_unmute_amp(cad, nid, wcap);

  if (wtype == AC_WID_AUD_OUT) {
    return nid;
  }

  if (!(wcap & (1U << 8)))
    return 0; // No connection list

  uint32_t clen_raw = hda_param(cad, nid, AC_PAR_CONNLIST_LEN);
  int long_form = (clen_raw & (1U << 7)) != 0;
  uint32_t clen = clen_raw & 0x7FU;
  if (clen > 16)
    clen = 16;

  for (uint32_t i = 0; i < clen; i++) {
    uint8_t src = (uint8_t)hda_get_conn_entry(cad, nid, i, long_form);
    if (src == 0)
      continue;
    uint8_t dac =
        hda_trace_path_to_dac(cad, src, afg_start, afg_end, depth + 1);
    if (dac != 0) {
      if (wtype == AC_WID_PIN || wtype == AC_WID_AUD_SEL) {
        hda_cmd(cad, nid, AC_VERB_SET_CONNECT_SEL, (uint16_t)i, NULL);
      }
      return dac;
    }
  }
  return 0;
}

static void hda_activate_pin(uint8_t cad, uint8_t pin_nid, uint8_t is_hp,
                             uint8_t afg_start, uint8_t afg_end,
                             uint8_t *dac_out) {
  uint8_t dac = hda_trace_path_to_dac(cad, pin_nid, afg_start, afg_end, 0);
  if (!dac)
    return;

  uint32_t pincap = hda_param(cad, pin_nid, AC_PAR_PIN_CAP);
  uint8_t pinctl = AC_PINCTL_OUT_EN;
  if (is_hp && (pincap & AC_PINCAP_HP_DRV)) {
    pinctl |= AC_PINCTL_HP_EN;
  }
  hda_cmd(cad, pin_nid, AC_VERB_SET_PIN_WIDGET_CONTROL, pinctl, NULL);

  if (pincap & AC_PINCAP_EAPD) {
    hda_cmd(cad, pin_nid, AC_VERB_SET_EAPD_BTLENABLE, AC_EAPDBTL_EAPD, NULL);
  }

  // Bind DAC to Stream Tag 1, Channel 0, 48kHz 16-bit 2ch
  hda_cmd(cad, dac, AC_VERB_SET_CHANNEL_STREAMID, (1U << 4) | 0U, NULL);
  hda_cmd(cad, dac, AC_VERB_SET_STREAM_FORMAT, g_hda_stream_fmt, NULL);

  if (dac_out && *dac_out == 0)
    *dac_out = dac;
}

// Mirrors Linux sound/hda/common/auto_parser.c pin discovery
static int hda_configure_codec(uint8_t cad) {
  uint32_t vid = hda_param(cad, 0, AC_PAR_VENDOR_ID);
  if (vid == 0 || vid == 0xFFFFFFFFU)
    return -1;

  uint32_t fg_nodes = hda_param(cad, 0, AC_PAR_NODE_COUNT);
  uint8_t fg_start = (uint8_t)((fg_nodes >> 16) & 0xFFU);
  uint8_t fg_cnt = (uint8_t)(fg_nodes & 0xFFU);

  uint8_t afg_nid = 0;
  for (uint8_t i = 0; i < fg_cnt; i++) {
    uint8_t nid = (uint8_t)(fg_start + i);
    uint32_t ftype = hda_param(cad, nid, AC_PAR_FUNCTION_TYPE) & 0xFFU;
    if (ftype == AC_GRP_AUDIO_FUNCTION) {
      afg_nid = nid;
      break;
    }
  }
  if (!afg_nid)
    return -1;

  hda_cmd(cad, afg_nid, AC_VERB_SET_POWER_STATE, 0x00, NULL);
  hda_udelay(1000);

  uint32_t wnodes = hda_param(cad, afg_nid, AC_PAR_NODE_COUNT);
  uint8_t w_start = (uint8_t)((wnodes >> 16) & 0xFFU);
  uint8_t w_cnt = (uint8_t)(wnodes & 0xFFU);
  uint8_t w_end = (uint8_t)(w_start + w_cnt);

  uint8_t line_pin = 0;
  uint8_t spkr_pin = 0;
  uint8_t hp_pin = 0;

  for (uint8_t nid = w_start; nid < w_end; nid++) {
    uint32_t wcap = hda_param(cad, nid, AC_PAR_AUDIO_WIDGET_CAP);
    uint8_t wtype = (uint8_t)((wcap >> 20) & 0x0FU);
    if (wtype != AC_WID_PIN)
      continue;

    uint32_t pincap = hda_param(cad, nid, AC_PAR_PIN_CAP);
    if (!(pincap & AC_PINCAP_OUT))
      continue;

    uint32_t defcfg = 0;
    hda_cmd(cad, nid, AC_VERB_GET_CONFIG_DEFAULT, 0, &defcfg);
    uint8_t conn = (uint8_t)((defcfg >> 30) & 0x03U);
    if (conn == AC_JACK_PORT_NONE)
      continue;

    uint8_t dev = (uint8_t)((defcfg >> 20) & 0x0FU);
    if (dev == AC_JACK_SPEAKER && !spkr_pin)
      spkr_pin = nid;
    else if (dev == AC_JACK_HP_OUT && !hp_pin)
      hp_pin = nid;
    else if (dev == AC_JACK_LINE_OUT && !line_pin)
      line_pin = nid;
  }

  uint8_t primary_dac = 0;
  if (spkr_pin)
    hda_activate_pin(cad, spkr_pin, 0, w_start, w_end, &primary_dac);
  if (hp_pin)
    hda_activate_pin(cad, hp_pin, 1, w_start, w_end, &primary_dac);
  if (!spkr_pin && !hp_pin && line_pin) {
    hda_activate_pin(cad, line_pin, 0, w_start, w_end, &primary_dac);
  }

  if (!primary_dac)
    return -1;

  g_hda_codec = cad;
  g_hda_dac_nid = primary_dac;
  g_hda_spkr_pin = spkr_pin ? spkr_pin : line_pin;
  g_hda_hp_pin = hp_pin;

  bootlogf("HDA: codec=%u VID=0x%x DAC=0x%x SPKR=0x%x HP=0x%x", cad, vid,
           primary_dac, g_hda_spkr_pin, hp_pin);
  return 0;
}

static void hda_stream_reset(void) {
  uint8_t ctl = hda_read8(g_hda_sd_off + AZX_REG_SD_CTL);
  ctl &= (uint8_t)~(SD_CTL_DMA_START | SD_INT_MASK);
  hda_write8(g_hda_sd_off + AZX_REG_SD_CTL, ctl);
  hda_write8(g_hda_sd_off + AZX_REG_SD_STS, (uint8_t)SD_INT_MASK);

  hda_write8(g_hda_sd_off + AZX_REG_SD_CTL,
             (uint8_t)(ctl | SD_CTL_STREAM_RESET));
  for (int to = 0; to < 500; to++) {
    if (hda_read8(g_hda_sd_off + AZX_REG_SD_CTL) & SD_CTL_STREAM_RESET)
      break;
    hda_udelay(3);
  }

  hda_write8(g_hda_sd_off + AZX_REG_SD_CTL,
             (uint8_t)(ctl & ~SD_CTL_STREAM_RESET));
  for (int to = 0; to < 500; to++) {
    if (!(hda_read8(g_hda_sd_off + AZX_REG_SD_CTL) & SD_CTL_STREAM_RESET))
      break;
    hda_udelay(3);
  }
}

static void hda_setup_bdl(void) {
  for (int i = 0; i < HDA_BDL_ENTRIES; i++) {
    g_hda_bdl[i].addr =
        (uint64_t)g_hda_ring_phys + (uint64_t)i * HDA_CHUNK_BYTES;
    g_hda_bdl[i].length = HDA_CHUNK_BYTES;
    g_hda_bdl[i].ioc = 1;
  }
  hda_clflush_range((const void *)g_hda_bdl,
                    HDA_BDL_ENTRIES * sizeof(hda_bdl_entry_t));
}

static void hda_start_stream_dma(void) {
  hda_stream_reset();
  hda_setup_bdl();

  uint32_t ctl = hda_read32(g_hda_sd_off + AZX_REG_SD_CTL);
  ctl = (ctl & ~SD_CTL_STREAM_TAG_MASK) | (1U << SD_CTL_STREAM_TAG_SHIFT);
  hda_write32(g_hda_sd_off + AZX_REG_SD_CTL, ctl);

  hda_write32(g_hda_sd_off + AZX_REG_SD_CBL, HDA_RING_BYTES);
  hda_write16(g_hda_sd_off + AZX_REG_SD_FORMAT, g_hda_stream_fmt);
  hda_write16(g_hda_sd_off + AZX_REG_SD_LVI, HDA_BDL_ENTRIES - 1);
  hda_write32(g_hda_sd_off + AZX_REG_SD_BDLPL, g_hda_bdl_phys);
  hda_write32(g_hda_sd_off + AZX_REG_SD_BDLPU, 0);

  for (int to = 0; to < 300; to++) {
    if (hda_read16(g_hda_sd_off + AZX_REG_SD_FIFOSIZE) != 0)
      break;
    hda_udelay(3);
  }

  __asm__ volatile("mfence" ::: "memory");
  hda_write32(g_hda_sd_off + AZX_REG_SD_CTL, ctl | SD_CTL_DMA_START);
}

static void hda_poll(void) {
  if (!g_hda_mmio || !g_hda_running)
    return;
  if (__sync_lock_test_and_set(&g_hda_lock, 1))
    return;

  uint32_t lpib = hda_read32(g_hda_sd_off + AZX_REG_SD_LPIB);
  if (lpib >= HDA_RING_BYTES)
    lpib %= HDA_RING_BYTES;

  uint32_t delta = (lpib >= g_last_lpib)
                       ? (lpib - g_last_lpib)
                       : (HDA_RING_BYTES - g_last_lpib + lpib);
  g_last_lpib = lpib;

  if (!g_hda_streaming && g_pcm_total_bytes > 0) {
    g_pcm_played_bytes += delta;
    if (g_pcm_played_bytes > g_pcm_total_bytes) {
      g_pcm_played_bytes = g_pcm_total_bytes;
    }

    // Keep cyclic DMA buffer filled ahead of LPIB
    uint32_t queued = (g_ring_fill_pos >= lpib)
                          ? (g_ring_fill_pos - lpib)
                          : (HDA_RING_BYTES - lpib + g_ring_fill_pos);
    uint32_t free_space = (HDA_RING_BYTES > queued + HDA_CHUNK_BYTES)
                              ? (HDA_RING_BYTES - queued - HDA_CHUNK_BYTES)
                              : 0;
    if (free_space > 0) {
      uint32_t remain = g_pcm_total_bytes - g_pcm_fed_bytes;
      uint32_t to_copy = (remain < free_space) ? remain : free_space;
      if (to_copy > 0) {
        uint32_t p1 = HDA_RING_BYTES - g_ring_fill_pos;
        if (p1 > to_copy)
          p1 = to_copy;
        memcpy(g_hda_ring + g_ring_fill_pos, g_pcm_src + g_pcm_fed_bytes, p1);
        hda_clflush_range(g_hda_ring + g_ring_fill_pos, p1);
        if (to_copy > p1) {
          memcpy(g_hda_ring, g_pcm_src + g_pcm_fed_bytes + p1, to_copy - p1);
          hda_clflush_range(g_hda_ring, to_copy - p1);
        }
        g_ring_fill_pos = (g_ring_fill_pos + to_copy) % HDA_RING_BYTES;
        g_pcm_fed_bytes += to_copy;
        free_space -= to_copy;
      }
      // Zero-pad tail after PCM finishes so ring doesn't repeat old audio
      if (g_pcm_fed_bytes >= g_pcm_total_bytes && free_space > 0) {
        uint32_t z = (free_space > HDA_CHUNK_BYTES * 2U)
                         ? (HDA_CHUNK_BYTES * 2U)
                         : free_space;
        uint32_t p1 = HDA_RING_BYTES - g_ring_fill_pos;
        if (p1 > z)
          p1 = z;
        memset(g_hda_ring + g_ring_fill_pos, 0, p1);
        hda_clflush_range(g_hda_ring + g_ring_fill_pos, p1);
        if (z > p1) {
          memset(g_hda_ring, 0, z - p1);
          hda_clflush_range(g_hda_ring, z - p1);
        }
        g_ring_fill_pos = (g_ring_fill_pos + z) % HDA_RING_BYTES;
      }
    }

    if (g_pcm_played_bytes >= g_pcm_total_bytes) {
      hda_stream_reset();
      g_hda_running = 0;
    }
  }

  __sync_lock_release(&g_hda_lock);
}

static void hda_stop_playback(void) {
  if (!g_hda_mmio)
    return;
  hda_stream_reset();
  g_hda_running = 0;
  g_hda_streaming = 0;
  g_pcm_src = 0;
  if (g_pcm_conv_buf) {
    kfree(g_pcm_conv_buf);
    g_pcm_conv_buf = 0;
  }
  g_pcm_total_bytes = 0;
  g_pcm_fed_bytes = 0;
  g_pcm_played_bytes = 0;
  g_last_lpib = 0;
  g_ring_fill_pos = 0;
  g_stream_write_pos = 0;
  if (g_hda_ring) {
    memset(g_hda_ring, 0, HDA_RING_BYTES);
    hda_clflush_range(g_hda_ring, HDA_RING_BYTES);
  }
}

static uint8_t *hda_convert_pcm_to_48k_16_2ch(const void *data, uint32_t size,
                                              uint32_t sample_rate,
                                              uint8_t bits, uint8_t channels,
                                              uint32_t *out_size) {
  if (!data || size == 0 || sample_rate == 0 ||
      (bits != 8 && bits != 16) || (channels != 1 && channels != 2)) {
    return 0;
  }
  uint32_t bytes_per_sample = (bits / 8U);
  uint32_t frame_bytes = bytes_per_sample * channels;
  uint32_t in_frames = size / frame_bytes;
  if (in_frames == 0)
    return 0;

  uint32_t out_frames =
      (sample_rate == 48000U)
          ? in_frames
          : (uint32_t)(((uint64_t)in_frames * 48000ULL) / sample_rate);
  if (out_frames == 0)
    return 0;

  uint32_t buf_bytes = out_frames * 4U; // 16-bit stereo = 4 bytes/frame
  uint8_t *out = (uint8_t *)kmalloc(buf_bytes);
  if (!out)
    return 0;

  const uint8_t *in8 = (const uint8_t *)data;
  const int16_t *in16 = (const int16_t *)data;
  int16_t *dst = (int16_t *)out;

  for (uint32_t i = 0; i < out_frames; i++) {
    uint64_t pos_fp = ((uint64_t)i * sample_rate << 16) / 48000ULL;
    uint32_t idx0 = (uint32_t)(pos_fp >> 16);
    uint32_t frac = (uint32_t)(pos_fp & 0xFFFFU);
    if (idx0 >= in_frames)
      idx0 = in_frames - 1U;
    uint32_t idx1 = (idx0 + 1U < in_frames) ? (idx0 + 1U) : idx0;

    int32_t l0 = 0, r0 = 0, l1 = 0, r1 = 0;
    if (bits == 16) {
      if (channels == 2) {
        l0 = in16[idx0 * 2U];
        r0 = in16[idx0 * 2U + 1U];
        l1 = in16[idx1 * 2U];
        r1 = in16[idx1 * 2U + 1U];
      } else {
        l0 = r0 = in16[idx0];
        l1 = r1 = in16[idx1];
      }
    } else {
      if (channels == 2) {
        l0 = ((int32_t)in8[idx0 * 2U] - 128) << 8;
        r0 = ((int32_t)in8[idx0 * 2U + 1U] - 128) << 8;
        l1 = ((int32_t)in8[idx1 * 2U] - 128) << 8;
        r1 = ((int32_t)in8[idx1 * 2U + 1U] - 128) << 8;
      } else {
        l0 = r0 = ((int32_t)in8[idx0] - 128) << 8;
        l1 = r1 = ((int32_t)in8[idx1] - 128) << 8;
      }
    }

    int32_t l = l0 + (((l1 - l0) * (int32_t)frac) >> 16);
    int32_t r = r0 + (((r1 - r0) * (int32_t)frac) >> 16);
    dst[i * 2U] = (int16_t)l;
    dst[i * 2U + 1U] = (int16_t)r;
  }

  *out_size = buf_bytes;
  return out;
}

static void hda_play_pcm(const void *data, uint32_t size, uint32_t sample_rate,
                         uint8_t bits, uint8_t channels) {
  if (!g_hda_mmio || !g_hda_ring || !data || size == 0)
    return;

  hda_stop_playback();

  const uint8_t *play_ptr = (const uint8_t *)data;
  uint32_t play_size = size;
  if (sample_rate != 0 &&
      (sample_rate != 48000U || bits != 16 || channels != 2)) {
    uint32_t conv_size = 0;
    uint8_t *conv = hda_convert_pcm_to_48k_16_2ch(data, size, sample_rate, bits,
                                                  channels, &conv_size);
    if (conv && conv_size > 0) {
      g_pcm_conv_buf = conv;
      play_ptr = conv;
      play_size = conv_size;
    }
  }

  g_pcm_src = play_ptr;
  g_pcm_total_bytes = play_size;
  g_pcm_fed_bytes = 0;
  g_pcm_played_bytes = 0;
  g_last_lpib = 0;
  g_hda_streaming = 0;

  uint32_t initial = (play_size < HDA_RING_BYTES) ? play_size : HDA_RING_BYTES;
  memcpy(g_hda_ring, g_pcm_src, initial);
  hda_clflush_range(g_hda_ring, initial);
  g_pcm_fed_bytes = initial;
  g_ring_fill_pos = initial % HDA_RING_BYTES;

  hda_start_stream_dma();
  g_hda_running = 1;
  print_serial("HDA: Large PCM playback started\n");
}

static void hda_stream_pcm(const void *data, uint32_t size,
                           uint32_t sample_rate, uint8_t bits,
                           uint8_t channels) {
  if (!g_hda_mmio || !g_hda_ring || !data || size == 0)
    return;

  uint8_t *conv_tmp = 0;
  const uint8_t *src = (const uint8_t *)data;
  uint32_t src_size = size;
  if (sample_rate != 0 &&
      (sample_rate != 48000U || bits != 16 || channels != 2)) {
    uint32_t conv_size = 0;
    conv_tmp = hda_convert_pcm_to_48k_16_2ch(data, size, sample_rate, bits,
                                             channels, &conv_size);
    if (conv_tmp && conv_size > 0) {
      src = conv_tmp;
      src_size = conv_size;
    }
  }

  uint32_t lpib =
      g_hda_running
          ? (hda_read32(g_hda_sd_off + AZX_REG_SD_LPIB) % HDA_RING_BYTES)
          : 0;

  uint32_t free_space = HDA_RING_BYTES - 4096U;
  if (!g_hda_running || !g_hda_streaming) {
    hda_stop_playback();
    g_hda_streaming = 1;
    g_stream_write_pos = (HDA_CHUNK_BYTES * 2U) % HDA_RING_BYTES;
  } else {
    uint32_t ahead = (g_stream_write_pos >= lpib)
                         ? (g_stream_write_pos - lpib)
                         : (HDA_RING_BYTES - lpib + g_stream_write_pos);
    if (ahead == 0 || ahead >= HDA_RING_BYTES - 4096U) {
      g_stream_write_pos = (lpib + 4096U) % HDA_RING_BYTES;
      ahead = 4096U;
    }
    free_space = (HDA_RING_BYTES > ahead + 4096U)
                     ? (HDA_RING_BYTES - ahead - 4096U)
                     : 0;
  }

  uint32_t to_copy = (src_size < free_space) ? src_size : free_space;
  if (to_copy > 0) {
    uint32_t p1 = HDA_RING_BYTES - g_stream_write_pos;
    if (p1 > to_copy)
      p1 = to_copy;
    memcpy(g_hda_ring + g_stream_write_pos, src, p1);
    hda_clflush_range(g_hda_ring + g_stream_write_pos, p1);
    if (to_copy > p1) {
      memcpy(g_hda_ring, src + p1, to_copy - p1);
      hda_clflush_range(g_hda_ring, to_copy - p1);
    }
    g_stream_write_pos = (g_stream_write_pos + to_copy) % HDA_RING_BYTES;

    // Zero-pad 4KB guard after write cursor so brief pauses output silence
    uint32_t z = 4096U;
    uint32_t zp1 = HDA_RING_BYTES - g_stream_write_pos;
    if (zp1 > z)
      zp1 = z;
    memset(g_hda_ring + g_stream_write_pos, 0, zp1);
    hda_clflush_range(g_hda_ring + g_stream_write_pos, zp1);
    if (z > zp1) {
      memset(g_hda_ring, 0, z - zp1);
      hda_clflush_range(g_hda_ring, z - zp1);
    }
  }

  if (conv_tmp)
    kfree(conv_tmp);

  if (!g_hda_running) {
    hda_start_stream_dma();
    g_hda_running = 1;
  }
}

static int hda_is_playback_done(void) {
  if (!g_hda_running || g_hda_streaming || g_pcm_total_bytes == 0)
    return 0;
  hda_poll();
  return g_pcm_played_bytes >= g_pcm_total_bytes;
}

static void hda_get_playback_progress(uint32_t *played_samples_out,
                                      uint32_t *total_samples_out) {
  hda_poll();
  if (played_samples_out)
    *played_samples_out = g_pcm_played_bytes / 2U; // 16-bit samples
  if (total_samples_out)
    *total_samples_out = g_pcm_total_bytes / 2U;
}

int hda_init(uint8_t bus, uint8_t slot, uint8_t func) {
  uint64_t mmio_phys = 0;
  int is_io = 0, is_64 = 0;
  if (pci_decode_bar(bus, slot, func, 0, &mmio_phys, &is_io, &is_64) != 0 ||
      is_io) {
    print_serial("HDA: Invalid BAR0\n");
    return -1;
  }

  pci_enable_bus_master(bus, slot, func, 0, 1);

  uint16_t vendor = pci_config_read_word(bus, slot, func, 0x00);
  if (vendor == 0x8086) {
    // Clear TCSEL[2:0] per Linux sound/hda/controllers/intel.c
    uint8_t tcsel = pci_config_read_byte(bus, slot, func, AZX_PCIREG_TCSEL);
    pci_config_write_byte(bus, slot, func, AZX_PCIREG_TCSEL,
                          (uint8_t)(tcsel & ~0x07U));
  } else if (vendor == 0x1002) {
    uint8_t m = pci_config_read_byte(bus, slot, func, ATI_SB450_MISC_CNTR2);
    pci_config_write_byte(bus, slot, func, ATI_SB450_MISC_CNTR2,
                          (uint8_t)((m & ~0x07U) | ATI_SB450_ENABLE_SNOOP));
  } else if (vendor == 0x10DE) {
    uint8_t r = pci_config_read_byte(bus, slot, func, NVIDIA_TRANSREG);
    pci_config_write_byte(bus, slot, func, NVIDIA_TRANSREG,
                          (uint8_t)(r | 0x0FU));
    pci_config_write_byte(
        bus, slot, func, NVIDIA_ISTRM_COH,
        (uint8_t)(pci_config_read_byte(bus, slot, func, NVIDIA_ISTRM_COH) |
                  0x01U));
    pci_config_write_byte(
        bus, slot, func, NVIDIA_OSTRM_COH,
        (uint8_t)(pci_config_read_byte(bus, slot, func, NVIDIA_OSTRM_COH) |
                  0x01U));
  }

  // Map HDA MMIO uncached
  if (mmio_phys < 0xC0000000ULL) {
    extern pml4_table_t *kernel_pml4;
    if (kernel_pml4) {
      for (uint64_t pa = (mmio_phys & ~0xFFFULL); pa < mmio_phys + 0x4000ULL;
           pa += 0x1000ULL) {
        page_t *p = get_page(pa, 0, kernel_pml4);
        if (p) {
          p->pcd = 1;
          p->pwt = 1;
          __asm__ volatile("invlpg (%0)" : : "r"(pa) : "memory");
        }
      }
    }
    g_hda_mmio = (volatile uint8_t *)(uintptr_t)mmio_phys;
  } else {
    void *mapped = paging_map_mmio(mmio_phys, 0x4000ULL);
    if (!mapped)
      return -1;
    g_hda_mmio = (volatile uint8_t *)mapped;
  }

  uint16_t gcap = hda_read16(AZX_REG_GCAP);
  if (gcap == 0xFFFFU) {
    print_serial("HDA: Open bus on GCAP\n");
    g_hda_mmio = 0;
    return -1;
  }

  uint32_t iss = (gcap >> 8) & 0x0FU;
  uint32_t oss = (gcap >> 12) & 0x0FU;
  if (oss == 0) {
    print_serial("HDA: No output streams!\n");
    g_hda_mmio = 0;
    return -1;
  }
  g_hda_sd_off = 0x80U + iss * 0x20U;

  // Reset controller link (matches snd_hdac_bus_reset_link)
  hda_write16(AZX_REG_STATESTS, 0x7FFFU);
  hda_write32(AZX_REG_GCTL, hda_read32(AZX_REG_GCTL) & ~AZX_GCTL_RESET);
  for (int to = 0; to < 1000; to++) {
    if (!(hda_read32(AZX_REG_GCTL) & AZX_GCTL_RESET))
      break;
    hda_udelay(100);
  }
  hda_udelay(1000);
  hda_write32(AZX_REG_GCTL, hda_read32(AZX_REG_GCTL) | AZX_GCTL_RESET);
  for (int to = 0; to < 1000; to++) {
    if (hda_read32(AZX_REG_GCTL) & AZX_GCTL_RESET)
      break;
    hda_udelay(100);
  }
  hda_udelay(2000);

  if (!(hda_read32(AZX_REG_GCTL) & AZX_GCTL_RESET)) {
    print_serial("HDA: Controller reset failed\n");
    g_hda_mmio = 0;
    return -1;
  }

  uint16_t statests = hda_read16(AZX_REG_STATESTS) & 0x7FFFU;
  if (statests == 0) {
    print_serial("HDA: No codecs detected in STATESTS\n");
    g_hda_mmio = 0;
    return -1;
  }
  print_serial("HDA: STATESTS=0x");
  char hx[16];
  k_itoa_hex(statests, hx);
  print_serial(hx);
  print_serial("\n");

  // Allocate CORB (offset 0) + RIRB (offset 2048) + BDL + DMA ring
  uint8_t *rb = (uint8_t *)kmalloc_ap(4096, &g_rb_phys);
  g_hda_bdl = (hda_bdl_entry_t *)kmalloc_ap(4096, &g_hda_bdl_phys);
  g_hda_ring = (uint8_t *)kmalloc_ap(HDA_RING_BYTES, &g_hda_ring_phys);
  if (!rb || !g_hda_bdl || !g_hda_ring || g_rb_phys == 0 ||
      g_hda_bdl_phys == 0 || g_hda_ring_phys == 0) {
    print_serial("HDA: DMA allocation failed\n");
    g_hda_mmio = 0;
    return -1;
  }
  print_serial("HDA: DMA alloc OK\n");
  memset(rb, 0, 4096);
  memset(g_hda_bdl, 0, 4096);
  memset(g_hda_ring, 0, HDA_RING_BYTES);

  // Stop CORB/RIRB before programming
  hda_write8(AZX_REG_RIRBCTL, 0);
  hda_write8(AZX_REG_CORBCTL, 0);
  for (int to = 0; to < 500; to++) {
    if (!(hda_read8(AZX_REG_RIRBCTL) & AZX_RBCTL_DMA_EN) &&
        !(hda_read8(AZX_REG_CORBCTL) & AZX_CORBCTL_RUN))
      break;
    hda_udelay(10);
  }

  g_corb = (volatile uint32_t *)rb;
  g_rirb = (volatile hda_rirb_entry_t *)(rb + 2048);

  hda_write32(AZX_REG_CORBLBASE, g_rb_phys);
  hda_write32(AZX_REG_CORBUBASE, 0);
  hda_write8(AZX_REG_CORBSIZE, 0x02);
  hda_write16(AZX_REG_CORBWP, 0);
  g_corb_wp = 0;

  hda_write16(AZX_REG_CORBRP, (uint16_t)AZX_CORBRP_RST);
  for (int to = 0; to < 1000; to++) {
    if (hda_read16(AZX_REG_CORBRP) & AZX_CORBRP_RST)
      break;
    hda_udelay(1);
  }
  hda_write16(AZX_REG_CORBRP, 0);
  for (int to = 0; to < 1000; to++) {
    if (hda_read16(AZX_REG_CORBRP) == 0)
      break;
    hda_udelay(1);
  }
  hda_write8(AZX_REG_CORBCTL, AZX_CORBCTL_RUN);

  hda_write32(AZX_REG_RIRBLBASE, g_rb_phys + 2048U);
  hda_write32(AZX_REG_RIRBUBASE, 0);
  hda_write8(AZX_REG_RIRBSIZE, 0x02);
  hda_write16(AZX_REG_RIRBWP, (uint16_t)AZX_RIRBWP_RST);
  g_rirb_rp = 0;
  hda_write16(AZX_REG_RINTCNT, 1);
  hda_write8(AZX_REG_RIRBCTL, AZX_RBCTL_DMA_EN);
  print_serial("HDA: CORB/RIRB started\n");

  int configured = 0;
  for (uint8_t cad = 0; cad < 15; cad++) {
    if (statests & (1U << cad)) {
      if (hda_configure_codec(cad) == 0) {
        configured = 1;
        break;
      }
    }
  }
  if (!configured) {
    print_serial("HDA: No usable output codec path found\n");
    return -1;
  }

  static const audio_ops_t hda_audio_ops = {
      .name = "Intel HD Audio",
      .priority = AUDIO_PRIO_HDA,
      .play_pcm = hda_play_pcm,
      .stream_pcm = hda_stream_pcm,
      .stop_playback = hda_stop_playback,
      .poll = hda_poll,
      .is_playback_done = hda_is_playback_done,
      .get_playback_progress = hda_get_playback_progress,
      .start_capture = 0,
      .read_capture = 0,
      .stop_capture = 0,
      .release_capture = 0,
  };
  audio_register_device(&hda_audio_ops);
  print_serial("HDA: Initialized successfully!\n");
  return 0;
}

void hda_shutdown(void) {
  if (!g_hda_mmio)
    return;
  hda_stop_playback();
  hda_write32(AZX_REG_INTCTL, 0);
  hda_write8(AZX_REG_RIRBCTL, 0);
  hda_write8(AZX_REG_CORBCTL, 0);
  for (int to = 0; to < 500; to++) {
    if (!(hda_read8(AZX_REG_RIRBCTL) & AZX_RBCTL_DMA_EN) &&
        !(hda_read8(AZX_REG_CORBCTL) & AZX_CORBCTL_RUN))
      break;
    hda_udelay(10);
  }
  print_serial("HDA: Clean shutdown complete\n");
}
