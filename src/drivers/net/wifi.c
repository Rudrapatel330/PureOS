#include "wifi.h"
#include "../../fs/vfs.h"
#include "../../kernel/diag/bootlog.h"
#include "../../kernel/hal/paging.h"
#include "../../kernel/mm/heap.h"
#include "../../kernel/string.h"
#include "../../net/security/wpa2.h"
#include "../bus/pci.h"
#include "../bus/ports.h"
#include "../bus/timer.h"

extern void net_receive(const uint8_t *packet, uint16_t len);
extern void net_on_wifi_connected(const uint8_t mac[6]);
static int wifi_send_80211_assoc(const uint8_t *bssid, const char *ssid);
static int wifi_alloc_data_txq(void);
static volatile int g_pending_auth_ok = 0;
static volatile int g_pending_assoc_ok = 0;
static wpa2_ctx_t g_wpa2;
static int g_conn_is_wpa2 = 0;
static int g_wpa2_keys_installed = 0;
static uint8_t g_pending_eapol_tx[256];
static uint16_t g_pending_eapol_len = 0;
static volatile int g_pending_eapol_keys_ready = 0;
static volatile int g_session_prot_started = 0;
static uint64_t g_conn_start_ms = 0;
static uint16_t g_tx_seq_num = 0;
static volatile uint32_t g_wait_status = 0;
static volatile uint32_t g_wait_rx_len = 0;
static uint32_t g_logged_ue = 0;
static uint32_t g_logged_le = 0;

typedef struct {
  uint8_t cmd;
  uint8_t group;
  uint8_t cmd_ver;
  uint8_t notif_ver;
} __attribute__((packed)) iwl_fw_cmd_ver_t;

#define IWL_MAX_CMD_VERS 256U
static iwl_fw_cmd_ver_t g_cmd_vers[IWL_MAX_CMD_VERS];
static uint32_t g_cmd_ver_cnt = 0;

/* Linux fw/img.c:9-28: map group 0 -> LONG_GROUP (0x01) and lookup cmd_ver */
static uint8_t wifi_lookup_cmd_ver(uint8_t grp, uint8_t cmd, uint8_t def) {
  uint8_t g = (grp != 0U) ? grp : 0x01U; /* IWL_CMD_GROUP_LONG */
  for (uint32_t i = 0; i < g_cmd_ver_cnt; i++) {
    if (g_cmd_vers[i].group == g && g_cmd_vers[i].cmd == cmd) {
      if (g_cmd_vers[i].cmd_ver != 99U)
        return g_cmd_vers[i].cmd_ver;
      return def;
    }
  }
  return def;
}
static int wifi_send_tx_frame_opt(uint8_t sta_id, const uint8_t *frame,
                                  uint16_t len, int force_no_enc);

/* Intel iwlwifi CSR offsets (Linux
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h) */
#define IWL_CSR_INT 0x008U
#define IWL_CSR_INT_MASK 0x00CU
#define IWL_CSR_GP_CNTRL 0x024U
#define IWL_CSR_HW_REV 0x028U
#define IWL_CSR_UCODE_DRV_GP1_CLR 0x05CU
#define IWL_CSR_HW_RF_ID 0x09CU
#define IWL_CSR_MAC_SHADOW_REG_CTRL 0x0A8U
#define IWL_CSR_CTXT_INFO_BOOT_CTRL 0x000U /* Gen3 auto-boot control */
#define IWL_CSR_CTXT_INFO_ADDR 0x118U
#define IWL_CSR_IML_DATA_ADDR 0x120U
#define IWL_CSR_IML_SIZE_ADDR 0x128U
#define IWL_HBUS_TARG_MEM_RADDR 0x40CU
#define IWL_HBUS_TARG_MEM_RDAT 0x41CU
#define IWL_HBUS_TARG_PRPH_WADDR 0x444U
#define IWL_HBUS_TARG_PRPH_WDAT 0x44CU
#define IWL_HBUS_TARG_WRPTR 0x460U
#define IWL_RFH_Q0_FRBDCB_WIDX_TRG 0x1C80U
#define IWL_CSR_MAC_ADDR0_OTP 0x380U
#define IWL_CSR_MAC_ADDR1_OTP 0x384U
#define IWL_CSR_MAC_ADDR0_STRAP 0x388U
#define IWL_CSR_MAC_ADDR1_STRAP 0x38CU
#define IWL_UREG_CPU_INIT_RUN 0x00A05C44U
#define IWL_UMAC_PRPH_OFFSET 0x00300000U

#define IWL_CMD_MVM_ALIVE 0x01U
#define IWL_CMD_INIT_COMPLETE_NOTIF 0x04U
#define IWL_CMD_GROUP_LEGACY 0x00U
#define IWL_CMD_GROUP_LONG 0x01U
#define IWL_CMD_GROUP_SYSTEM 0x02U
#define IWL_CMD_GROUP_MAC_CONF 0x03U
#define IWL_CMD_GROUP_DATA_PATH 0x05U
#define IWL_CMD_GROUP_REG_NVM 0x0CU
#define IWL_CMD_NVM_GET_INFO 0x02U
#define IWL_CMD_SOC_CONFIGURATION 0x01U
#define IWL_CMD_INIT_EXTENDED_CFG 0x03U
#define IWL_CMD_PHY_CFG 0x6AU
#define IWL_CMD_POWER_TABLE 0x77U
#define IWL_CMD_MAC_PM_POWER_TABLE 0xA9U
#define IWL_CMD_TX_ANT_CFG 0x98U
#define IWL_CMD_BT_CONFIG 0x9BU
#define IWL_CMD_REDUCE_TX_POWER 0x9FU
#define IWL_CMD_RSS_CONFIG 0xB3U
#define IWL_CMD_DQA_ENABLE 0x00U
#define IWL_CMD_SCAN_CFG 0x0CU
#define IWL_CMD_SCAN_REQ_UMAC 0x0DU
#define IWL_CMD_SCAN_COMPLETE_UMAC 0x0FU
#define IWL_CMD_MCC_UPDATE 0xC8U
#define IWL_CMD_SF_CFG 0xD1U
#define IWL_CMD_MAC_CONFIG 0x08U
#define IWL_CMD_LINK_CONFIG 0x09U
#define IWL_CMD_PHY_CONTEXT 0x08U
#define IWL_CMD_TX 0x1CU
#define IWL_CMD_SCD_QUEUE_CFG_LEGACY 0x1DU
#define IWL_CMD_SESSION_PROTECTION 0x05U
#define IWL_CMD_STA_CONFIG 0x0AU
#define IWL_CMD_AUX_STA 0x0BU
#define IWL_CMD_STA_REMOVE 0x0CU
#define IWL_CMD_RLC_CONFIG 0x08U
#define IWL_CMD_SCD_QUEUE_CFG 0x17U
#define IWL_CMD_SEC_KEY 0x18U
#define IWL_CMD_TLC_MNG_CONFIG 0x0FU
#define IWL_CMD_SESSION_PROT_NOTIF 0xFBU
#define IWL_CMD_REPLY_RX_MPDU 0xC1U
#define IWL_RX_RING_SIZE 64U
#define IWL_RX_RESTOCK_CNT 56U
#define IWL_MTR_RING_SIZE 32U
#define IWL_MAX_SCAN_APS 32U

#define IWL_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY 0x00000001U
#define IWL_GP_CNTRL_REG_FLAG_INIT_DONE 0x00000004U
#define IWL_GP_CNTRL_HW_RF_KILL_SW 0x08000000U
#define IWL_CSR_INT_BIT_ALIVE (1U << 0)
#define IWL_CSR_INT_BIT_FH_RX (1U << 31)
#define IWL_CSR_UCODE_SW_BIT_RFKILL 0x00000002U
#define IWL_CSR_UCODE_DRV_GP1_BIT_CMD_BLOCKED 0x00000004U
#define IWL_AUTO_FUNC_BOOT_ENA                                                 \
  0x00000002U /* BIT(1) per iwl-context-info-v2.h */

/* Intel TLV firmware container constants */
#define IWL_UCODE_TLV_MAGIC 0x0A4C5749U /* "IWL\n" LE */
#define IWL_UCODE_TLV_SEC_RT 19U
#define IWL_UCODE_TLV_DEF_CALIB 22U
#define IWL_UCODE_TLV_PHY_SKU 23U
#define IWL_UCODE_TLV_SECURE_SEC_RT 24U
#define IWL_UCODE_TLV_CMD_VERSIONS 48U
#define IWL_UCODE_TLV_IML 52U
#define IWL_CPU1_CPU2_SEPARATOR 0xFFFFCCCCU
#define IWL_PAGING_SEPARATOR 0xAAAABBBBU
#define IWL_MAX_DRAM_ENTRY 64U

typedef struct {
  uint32_t zero_magic; /* 0 */
  uint32_t magic;      /* 0x0A4C5749 */
  uint8_t human_readable[64];
  uint32_t ver;
  uint32_t build;
  uint64_t ignore;
} __attribute__((packed)) iwl_tlv_header_t;

typedef struct {
  uint32_t type;
  uint32_t length;
} __attribute__((packed)) iwl_tlv_t;

/* Exact Linux iwl-context-info-v2.h structs */
typedef struct {
  uint16_t mac_id;
  uint16_t version;
  uint16_t size;
  uint16_t reserved;
} __attribute__((packed)) iwl_prph_scratch_ver_t;

typedef struct {
  uint32_t control_flags;
  uint32_t control_flags_ext;
} __attribute__((packed)) iwl_prph_scratch_ctrl_t;

typedef struct {
  uint64_t pnvm_base_addr;
  uint32_t pnvm_size;
  uint32_t reserved;
} __attribute__((packed)) iwl_prph_scratch_pnvm_t;

typedef struct {
  uint64_t hwm_base_addr;
  uint32_t hwm_size;
  uint32_t debug_token_config;
} __attribute__((packed)) iwl_prph_scratch_hwm_t;

typedef struct {
  uint64_t free_rbd_addr;
  uint32_t reserved;
} __attribute__((packed)) iwl_prph_scratch_rbd_t;

typedef struct {
  uint64_t base_addr;
  uint32_t size;
  uint32_t reserved;
} __attribute__((packed)) iwl_prph_scratch_uefi_t;

typedef struct {
  uint32_t mbx_addr_0;
  uint32_t mbx_addr_1;
} __attribute__((packed)) iwl_prph_scratch_step_t;

typedef struct {
  iwl_prph_scratch_ver_t version;
  iwl_prph_scratch_ctrl_t control;
  iwl_prph_scratch_pnvm_t pnvm_cfg;
  iwl_prph_scratch_hwm_t hwm_cfg;
  iwl_prph_scratch_rbd_t rbd_cfg;
  iwl_prph_scratch_uefi_t reduce_power_cfg;
  iwl_prph_scratch_step_t step_cfg;
} __attribute__((packed)) iwl_prph_scratch_ctrl_cfg_t;

typedef struct {
  uint64_t umac_img[IWL_MAX_DRAM_ENTRY];
  uint64_t lmac_img[IWL_MAX_DRAM_ENTRY];
  uint64_t virtual_img[IWL_MAX_DRAM_ENTRY];
} __attribute__((packed)) iwl_context_info_dram_nonfseq_t;

typedef struct {
  iwl_prph_scratch_ctrl_cfg_t ctrl_cfg;
  uint32_t fseq_override;
  uint32_t step_analog_params;
  uint32_t reserved[8];
  iwl_context_info_dram_nonfseq_t dram;
  uint64_t fseq_img[8];
} __attribute__((packed)) iwl_prph_scratch_t;

typedef struct {
  uint16_t version;
  uint16_t size;
  uint32_t config;
  uint64_t prph_info_base_addr;
  uint64_t cr_head_idx_arr_base_addr;
  uint64_t tr_tail_idx_arr_base_addr;
  uint64_t cr_tail_idx_arr_base_addr;
  uint64_t tr_head_idx_arr_base_addr;
  uint16_t cr_idx_arr_size;
  uint16_t tr_idx_arr_size;
  uint64_t mtr_base_addr;
  uint64_t mcr_base_addr;
  uint16_t mtr_size;
  uint16_t mcr_size;
  uint16_t mtr_doorbell_vec;
  uint16_t mcr_doorbell_vec;
  uint16_t mtr_msi_vec;
  uint16_t mcr_msi_vec;
  uint8_t mtr_opt_header_size;
  uint8_t mtr_opt_footer_size;
  uint8_t mcr_opt_header_size;
  uint8_t mcr_opt_footer_size;
  uint16_t msg_rings_ctrl_flags;
  uint16_t prph_info_msi_vec;
  uint64_t prph_scratch_base_addr;
  uint32_t prph_scratch_size;
  uint32_t reserved;
} __attribute__((packed)) iwl_context_info_v2_t;

static wifi_pci_info_t g_wifi_info = {0};
static volatile uint8_t *g_wifi_mmio = 0;

/* Phase 2A: Gen3 MTR command ring & RFH Q0 RX ring state (RAM-only DMA) */
typedef struct {
  uint16_t tb_len;
  uint64_t addr;
} __attribute__((packed)) iwl_tfh_tb_t;

typedef struct {
  uint16_t num_tbs;
  iwl_tfh_tb_t tbs[25];
  uint32_t pad;
} __attribute__((packed)) iwl_tfh_tfd_t;

typedef struct {
  uint16_t rbid;
  uint16_t reserved[3];
  uint64_t addr;
} __attribute__((packed)) iwl_rx_transfer_desc_t;

typedef struct {
  uint16_t closed_rb_num;
  uint16_t closed_fr_num;
  uint16_t finished_rb_num;
  uint16_t finished_fr_num;
  uint32_t spare;
} __attribute__((packed)) iwl_rb_status_t;

typedef struct {
  uint8_t cmd;
  uint8_t group_id;
  uint16_t sequence;
} __attribute__((packed)) iwl_cmd_header_t;

typedef struct {
  uint8_t cmd;
  uint8_t group_id;
  uint16_t sequence;
  uint16_t length;
  uint8_t reserved;
  uint8_t version;
} __attribute__((packed)) iwl_cmd_header_wide_t;

typedef struct {
  uint32_t flags;
  uint16_t nvm_version;
  uint8_t board_type;
  uint8_t n_hw_addrs;
} __attribute__((packed)) iwl_nvm_get_info_general_t;

/* Phase 2B: Scan & RX MPDU structs (scan.h / rx.h) */
typedef struct {
  uint32_t init_flags;
} __attribute__((packed)) iwl_init_extended_cfg_cmd_t;

typedef struct {
  uint32_t phy_cfg;
  uint32_t flow_trigger;
  uint32_t event_trigger;
  uint32_t filter_cfg_chains[4];
} __attribute__((packed)) iwl_phy_cfg_cmd_v3_t;

typedef struct {
  uint16_t flags;
  uint16_t reserved;
} __attribute__((packed)) iwl_device_power_cmd_t;

typedef struct {
  uint32_t valid_tx_ant;
} __attribute__((packed)) iwl_tx_ant_cfg_cmd_t;

typedef struct {
  uint32_t mode;
  uint32_t enabled_modules;
} __attribute__((packed)) iwl_bt_coex_cmd_t;

typedef struct {
  uint32_t flags;
  uint8_t hash_mask;
  uint8_t reserved[3];
  uint32_t secret_key[10];
  uint8_t indirection_table[128];
} __attribute__((packed)) iwl_rss_config_cmd_t;

typedef struct {
  uint32_t cmd_queue;
} __attribute__((packed)) iwl_dqa_enable_cmd_t;

typedef struct {
  uint16_t mcc;
  uint8_t source_id;
  uint8_t reserved;
  uint32_t key;
  uint8_t reserved2[20];
} __attribute__((packed)) iwl_mcc_update_cmd_t;

typedef struct {
  uint32_t id_and_color;
  uint32_t action;
  uint32_t mac_type;
  uint8_t local_mld_addr[6];
  uint16_t reserved_for_local_mld_addr;
  uint32_t filter_flags;
  uint16_t he_support;
  uint16_t he_ap_support;
  uint32_t eht_support;
  uint32_t nic_not_ack_enabled;
  uint8_t client_data[16];
} __attribute__((packed)) iwl_mac_config_cmd_v2_t;

typedef struct {
  uint16_t cw_min;
  uint16_t cw_max;
  uint8_t aifsn;
  uint8_t fifos_mask;
  uint16_t edca_txop;
} __attribute__((packed)) iwl_ac_qos_t;

typedef struct {
  uint32_t action;
  uint32_t link_id;
  uint32_t mac_id;
  uint32_t phy_id;
  uint8_t local_link_addr[6];
  uint16_t reserved_for_local_link_addr;
  uint32_t modify_mask;
  uint32_t active;
  uint32_t listen_lmac;
  uint32_t cck_rates;
  uint32_t ofdm_rates;
  uint32_t cck_short_preamble;
  uint32_t short_slot;
  uint32_t protection_flags;
  uint32_t qos_flags;
  iwl_ac_qos_t ac[5];
  uint8_t htc_trig_based_pkt_ext;
  uint8_t rand_alloc_ecwmin;
  uint8_t rand_alloc_ecwmax;
  uint8_t ndp_fdbk_buff_th_exp;
  uint8_t trig_based_txf[32];
  uint32_t bi;
  uint32_t dtim_interval;
  uint16_t puncture_mask;
  uint16_t frame_time_rts_th;
  uint32_t flags;
  uint32_t flags_mask;
  uint8_t ref_bssid_addr[6];
  uint16_t reserved_for_ref_bssid_addr;
  uint8_t bssid_index;
  uint8_t bss_color;
  uint8_t spec_link_id;
  uint8_t ul_mu_data_disable;
  uint8_t ibss_bssid_addr[6];
  uint16_t reserved_for_ibss_bssid_addr;
  uint8_t npca_params[8];
  uint8_t prio_edca_params[8];
  uint32_t reserved3[4];
} __attribute__((packed)) iwl_link_config_cmd_v2_t;

/* CHANNEL_CONFIG_API_S_VER_2 (phy-ctxt.h:65) */
typedef struct {
  uint32_t channel;
  uint8_t band; /* 0=5GHz, 1=2.4GHz, 2=6GHz */
  uint8_t width;
  uint8_t ctrl_pos;
  uint8_t reserved;
} __attribute__((packed)) iwl_fw_channel_info_t;

/* PHY_CONTEXT_CMD (0x00/0x08, phy-ctxt.h:152) */
typedef struct {
  uint32_t id_and_color;
  uint32_t action; /* 1=ADD, 2=MODIFY, 3=REMOVE */
  iwl_fw_channel_info_t ci;
  uint32_t lmac_id;
  uint32_t rxchain_info;
  uint32_t dsp_cfg_flags;
  uint8_t secondary_ctrl_chnl_loc;
  uint8_t reserved[3];
} __attribute__((packed)) iwl_phy_context_cmd_t;

/* SESSION_PROTECTION_CMD (0x03/0x05, ver 2, time-event.h:485) */
typedef struct {
  uint32_t id_and_color;
  uint32_t action; /* 1=ADD, 3=REMOVE */
  uint32_t conf_id;
  uint32_t duration_tu;
  uint32_t repetition_count;
  uint32_t interval;
} __attribute__((packed)) iwl_session_prot_cmd_v2_t;

/* PKT_EXT_DOT11AX_API_S_VER_2 (mac.h:489) */
typedef struct {
  uint8_t pkt_ext_qam_th[2][5][2];
} __attribute__((packed)) iwl_he_pkt_ext_v2_t;

/* SOC_CONFIGURATION_CMD (0x02/0x01, ver 2, system.h:27) */
typedef struct {
  uint32_t flags;
  uint32_t latency;
} __attribute__((packed)) iwl_soc_configuration_cmd_t;

/* MAC_PM_POWER_TABLE (0x01/0xA9, ver 1, power.h:220) */
typedef struct {
  uint32_t id_and_color;
  uint16_t flags;
  uint16_t keep_alive_seconds;
  uint32_t rx_data_timeout;
  uint32_t tx_data_timeout;
  uint32_t rx_data_timeout_uapsd;
  uint32_t tx_data_timeout_uapsd;
  uint8_t lprx_rssi_threshold;
  uint8_t skip_dtim_periods;
  uint16_t snooze_interval;
  uint16_t snooze_window;
  uint8_t snooze_step;
  uint8_t qndp_tid;
  uint8_t uapsd_ac_flags;
  uint8_t uapsd_max_sp;
  uint8_t heavy_tx_thld_packets;
  uint8_t heavy_rx_thld_packets;
  uint8_t heavy_tx_thld_percentage;
  uint8_t heavy_rx_thld_percentage;
  uint8_t limited_ps_threshold;
  uint8_t reserved;
} __attribute__((packed)) iwl_mac_power_cmd_v2_t;

/* REPLY_SF_CFG_CMD (0x01/0xD1, ver 3, sf.h:75) */
typedef struct {
  uint32_t state;
  uint32_t watermark[2];
  uint32_t long_delay_timeouts[5][2];
  uint32_t full_on_timeouts[5][2];
} __attribute__((packed)) iwl_sf_cfg_cmd_t;

/* REDUCE_TX_POWER_CMD (0x01/0x9F, ver 5, power.h:319-424) */
typedef struct {
  uint32_t set_mode;
  uint32_t link_id;
  uint16_t pwr_restriction;
  uint16_t dev_24;
  uint16_t dev_52_low;
  uint16_t dev_52_high;
  uint16_t per_chain[1][2][5];
  uint8_t enable_ack_reduction;
  uint8_t per_chain_restriction_changed;
  uint8_t reserved[2];
  uint32_t timer_period;
} __attribute__((packed)) iwl_dev_tx_power_cmd_v5_t;

/* STA_CONFIG_CMD (0x03/0x0A, mac-cfg.h:745) */
typedef struct {
  uint32_t sta_id;
  uint32_t link_id;
  uint8_t peer_mld_address[6];
  uint16_t reserved_for_peer_mld_address;
  uint8_t peer_link_address[6];
  uint16_t reserved_for_peer_link_address;
  uint32_t station_type;
  uint32_t assoc_id;
  uint32_t beamform_flags;
  uint32_t mfp;
  uint32_t mimo;
  uint32_t mimo_protection;
  uint32_t ack_enabled;
  uint32_t trig_rnd_alloc;
  uint32_t tx_ampdu_spacing;
  uint32_t tx_ampdu_max_size;
  uint32_t sp_length;
  uint32_t uapsd_acs;
  iwl_he_pkt_ext_v2_t pkt_ext;
  uint32_t htc_flags;
} __attribute__((packed)) iwl_sta_cfg_cmd_t;

/* AUX_STA_CMD (0x03/0x0B, mac-cfg.h:784) */
typedef struct {
  uint32_t sta_id;
  uint32_t lmac_id;
  uint8_t mac_addr[6];
  uint16_t reserved_for_mac_addr;
} __attribute__((packed)) iwl_aux_sta_cmd_t;

/* STA_REMOVE_CMD (0x03/0x0C) */
typedef struct {
  uint32_t sta_id;
} __attribute__((packed)) iwl_sta_remove_cmd_t;

/* SCD_QUEUE_CONFIG_CMD (0x05/0x17, ver 3, datapath.h:597) */
typedef struct {
  uint32_t operation; /* 0=ADD, 1=REMOVE, 2=MODIFY */
  uint32_t sta_mask;
  uint8_t tid;
  uint8_t reserved[3];
  uint32_t flags;
  uint32_t cb_size;
  uint64_t bc_dram_addr;
  uint64_t tfdq_dram_addr;
} __attribute__((packed)) iwl_scd_queue_cfg_cmd_t;

typedef struct {
  uint16_t queue_number;
  uint16_t flags;
  uint16_t write_pointer;
  uint16_t reserved;
} __attribute__((packed)) iwl_tx_queue_cfg_rsp_t;

/* TLC_MNG_CONFIG_CMD_API_S_VER_4 (0x05/0x0F, rs.h:193-205) */
typedef struct {
  uint8_t sta_id;
  uint8_t reserved1[3];
  uint8_t max_ch_width;
  uint8_t mode;
  uint8_t chains;
  uint8_t sgi_ch_width_supp;
  uint16_t flags;
  uint16_t non_ht_rates;
  uint16_t ht_rates[2][3];
  uint16_t max_mpdu_len;
  uint16_t max_tx_op;
} __attribute__((packed)) iwl_tlc_config_cmd_v4_t;

/* SEC_KEY_CMD (0x05/0x18, datapath.h:669) */
typedef struct {
  uint32_t action; /* 1=ADD, 2=MODIFY, 3=REMOVE */
  uint32_t sta_mask;
  uint32_t key_id;
  uint32_t key_flags; /* 0x02=CCMP, 0x42=CCMP|MCAST */
  uint8_t key[32];
  uint8_t tkip_mic_rx_key[8];
  uint8_t tkip_mic_tx_key[8];
  uint64_t rx_seq;
  uint64_t tx_seq;
} __attribute__((packed)) iwl_sec_key_cmd_t;

/* DRAM_SEC_INFO_API_S_VER_1 + TX_CMD (0x00/0x1C, tx.h:298) */
typedef struct {
  uint32_t pn_low;
  uint16_t pn_high;
  uint16_t aux_info;
} __attribute__((packed)) iwl_dram_sec_info_t;

typedef struct {
  uint16_t len;
  uint16_t flags;
  uint32_t offload_assist;
  iwl_dram_sec_info_t dram_info;
  uint32_t rate_n_flags;
  uint8_t reserved[8];
  uint8_t payload[0];
} __attribute__((packed)) iwl_tx_cmd_gen3_t;

typedef struct {
  uint8_t enable_cam_mode;
  uint8_t enable_promiscuous_mode;
  uint8_t bcast_sta_id;
  uint8_t reserved;
  uint32_t tx_chains;
  uint32_t rx_chains;
} __attribute__((packed)) iwl_scan_config_v5_t;

typedef struct {
  uint16_t offset;
  uint16_t len;
} __attribute__((packed)) iwl_scan_probe_seg_t;

typedef struct {
  iwl_scan_probe_seg_t mac_header;
  iwl_scan_probe_seg_t band_data[3];
  iwl_scan_probe_seg_t common_data;
  uint8_t buf[512];
} __attribute__((packed)) iwl_scan_probe_req_t;

typedef struct {
  uint8_t id;
  uint8_t len;
  uint8_t ssid[32];
} __attribute__((packed)) iwl_ssid_ie_t;

typedef struct {
  uint32_t flags;
  uint8_t channel_num;
  uint8_t psd_20;
  uint8_t iter_count;
  uint8_t iter_interval;
} __attribute__((packed)) iwl_scan_channel_cfg_umac_t;

typedef struct {
  uint16_t interval;
  uint8_t iter_count;
  uint8_t reserved;
} __attribute__((packed)) iwl_scan_umac_schedule_t;

typedef struct {
  uint16_t flags;
  uint8_t reserved;
  uint8_t scan_start_mac_or_link_id;
  uint8_t active_dwell[2];
  uint8_t adwell_default_2g;
  uint8_t adwell_default_5g;
  uint8_t adwell_default_social_chn;
  uint8_t flags2;
  uint16_t adwell_max_budget;
  uint32_t max_out_of_time[2];
  uint32_t suspend_time[2];
  uint32_t scan_priority;
  uint8_t passive_dwell[2];
  uint8_t num_of_fragments[2];
} __attribute__((packed)) iwl_scan_general_params_v11_t;

typedef struct {
  uint8_t flags;
  uint8_t count;
  uint8_t n_aps_override[2];
  iwl_scan_channel_cfg_umac_t channel_config[67];
} __attribute__((packed)) iwl_scan_channel_params_v7_t;

typedef struct {
  iwl_scan_umac_schedule_t schedule[2];
  uint16_t delay;
  uint16_t reserved;
} __attribute__((packed)) iwl_scan_periodic_parms_v1_t;

typedef struct {
  iwl_scan_probe_req_t preq;
  uint8_t short_ssid_num;
  uint8_t bssid_num;
  uint16_t reserved;
  iwl_ssid_ie_t direct_scan[20];
  uint32_t short_ssid[8];
  uint8_t bssid_array[16][6];
} __attribute__((packed)) iwl_scan_probe_params_v4_t;

typedef struct {
  uint32_t uid;
  uint32_t ooc_priority;
  iwl_scan_general_params_v11_t general_params;
  iwl_scan_channel_params_v7_t channel_params;
  iwl_scan_periodic_parms_v1_t periodic_params;
  iwl_scan_probe_params_v4_t probe_params;
} __attribute__((packed)) iwl_scan_req_umac_v17_t;

typedef struct {
  uint16_t mpdu_len;
  uint8_t mac_flags1;
  uint8_t mac_flags2;
  uint8_t amsdu_info;
  uint16_t phy_info;
  uint8_t mac_phy_band;
  uint16_t raw_csum;
  uint16_t l3l4_flags;
  uint32_t status;
  uint32_t reorder_data;
  /* v3 (DW7..DW17 = 44 bytes) */
  uint32_t phy_data3;
  uint32_t phy_data2;
  uint32_t partial_hash;
  uint16_t raw_xsum;
  uint16_t reserved_xsum;
  uint32_t rate_n_flags;
  uint8_t energy_a;
  uint8_t energy_b;
  uint8_t channel;
  uint8_t mac_context;
  uint32_t gp2_on_air_rise;
  uint64_t tsf_on_air_rise;
  uint32_t phy_data5;
  uint32_t reserved;
} __attribute__((packed)) iwl_rx_mpdu_desc_v3_t;

static wifi_ap_info_t g_ap_list[IWL_MAX_SCAN_APS];
static uint16_t g_rx_wr_idx = 0;
static uint32_t g_umac_err_addr = 0;
static uint32_t g_lmac_err_addr = 0;
static uint32_t g_fw_phy_cfg = 0x00330018U;
static uint32_t g_fw_calib_flow = 0x5F1601D3U;
static uint32_t g_fw_calib_event = 0x5B06958BU;
static volatile int g_init_complete_ok = 0;

static iwl_tfh_tfd_t *g_mtr_ring = 0;
static iwl_rx_transfer_desc_t *g_rbd_ring = 0;
static volatile iwl_rb_status_t *g_rb_stts = 0;
static uint8_t *g_rx_pages[IWL_RX_RING_SIZE];
static uint32_t g_rx_pages_phys[IWL_RX_RING_SIZE];
static uint8_t *g_cmd_dma_buf = 0;
static uint32_t g_cmd_dma_phys = 0;
static uint16_t g_mtr_wr_idx = 0;
static uint16_t g_rx_rd_idx = 0;
static uint16_t g_cmd_seq = 1;
static int g_rings_ready = 0;

/* Sync command capture */
static int g_wait_cmd_active = 0;
static uint8_t g_wait_group = 0;
static uint8_t g_wait_cmd = 0;
static uint16_t g_wait_seq = 0;
static int g_wait_cmd_done = 0;
static uint8_t *g_wait_resp_buf = 0;
static uint32_t *g_wait_resp_len = 0;
static uint32_t g_wait_max_resp = 0;

static inline uint32_t iwl_read32(uint32_t reg) {
  return *(volatile uint32_t *)(g_wifi_mmio + reg);
}

static inline void iwl_write32(uint32_t reg, uint32_t val) {
  *(volatile uint32_t *)(g_wifi_mmio + reg) = val;
}

static inline void iwl_write64(uint32_t reg, uint64_t val) {
  *(volatile uint32_t *)(g_wifi_mmio + reg) = (uint32_t)(val & 0xFFFFFFFFULL);
  *(volatile uint32_t *)(g_wifi_mmio + reg + 4U) = (uint32_t)(val >> 32);
}

static inline void iwl_write_umac_prph(uint32_t ofs, uint32_t val) {
  uint32_t addr = (ofs + IWL_UMAC_PRPH_OFFSET) & 0x00FFFFFFU;
  iwl_write32(IWL_HBUS_TARG_PRPH_WADDR, addr | (3U << 24));
  iwl_write32(IWL_HBUS_TARG_PRPH_WDAT, val);
}

static inline uint32_t iwl_read_sram32(uint32_t addr) {
  iwl_write32(IWL_HBUS_TARG_MEM_RADDR, addr);
  return iwl_read32(IWL_HBUS_TARG_MEM_RDAT);
}

static void wifi_capture_fw_err_tables(void) {
  if (g_umac_err_addr != 0) {
    uint32_t valid = iwl_read_sram32(g_umac_err_addr);
    if (valid != 0 && valid != 0xFFFFFFFFU) {
      g_wifi_info.umac_err_id = iwl_read_sram32(g_umac_err_addr + 4U);
      uint32_t blink1 = iwl_read_sram32(g_umac_err_addr + 8U);
      uint32_t ilink1 = iwl_read_sram32(g_umac_err_addr + 16U);
      g_wifi_info.umac_err_pc = blink1 ? blink1 : ilink1;
      g_wifi_info.umac_err_data1 = iwl_read_sram32(g_umac_err_addr + 24U);
      g_wifi_info.dbg_umac_d2 = iwl_read_sram32(g_umac_err_addr + 28U);
      g_wifi_info.dbg_umac_d3 = iwl_read_sram32(g_umac_err_addr + 32U);
    }
  }
  if (g_lmac_err_addr != 0) {
    uint32_t lvalid = iwl_read_sram32(g_lmac_err_addr);
    if (lvalid != 0 && lvalid != 0xFFFFFFFFU) {
      g_wifi_info.lmac_err_id = iwl_read_sram32(g_lmac_err_addr + 4U);
      uint32_t lblink1 = iwl_read_sram32(g_lmac_err_addr + 8U);
      uint32_t lilink1 = iwl_read_sram32(g_lmac_err_addr + 16U);
      g_wifi_info.lmac_err_pc = lblink1 ? lblink1 : lilink1;
      g_wifi_info.lmac_err_ilink1 = iwl_read_sram32(g_lmac_err_addr + 20U);
      g_wifi_info.lmac_err_data1 = iwl_read_sram32(g_lmac_err_addr + 24U);
      g_wifi_info.lmac_err_data2 = iwl_read_sram32(g_lmac_err_addr + 28U);
      g_wifi_info.lmac_err_data3 = iwl_read_sram32(g_lmac_err_addr + 32U);
      g_wifi_info.lmac_err_data4 = iwl_read_sram32(g_lmac_err_addr + 36U);
    }
  }
  if ((g_wifi_info.umac_err_id != 0U && g_wifi_info.umac_err_id != g_logged_ue) ||
      (g_wifi_info.lmac_err_id != 0U && g_wifi_info.lmac_err_id != g_logged_le)) {
    g_logged_ue = g_wifi_info.umac_err_id;
    g_logged_le = g_wifi_info.lmac_err_id;
    klog_printf("[WIFI] FW_ERR ue=0x%x upc=0x%x ud1=0x%x ud2=0x%x le=0x%x lpc=0x%x ld1=0x%x ld2=0x%x ld3=0x%x init=0x%x\n",
                g_wifi_info.umac_err_id, g_wifi_info.umac_err_pc,
                g_wifi_info.umac_err_data1, g_wifi_info.dbg_umac_d2,
                g_wifi_info.lmac_err_id, g_wifi_info.lmac_err_pc,
                g_wifi_info.lmac_err_data1, g_wifi_info.lmac_err_data2,
                g_wifi_info.lmac_err_data3, g_wifi_info.lmac_err_data4);
  }
}

static void wifi_set_stage(const char *stage) {
  strncpy(g_wifi_info.fw_stage, stage, sizeof(g_wifi_info.fw_stage) - 1);
  g_wifi_info.fw_stage[sizeof(g_wifi_info.fw_stage) - 1] = '\0';
}

static void wifi_clflush_range(const void *addr, uint32_t bytes) {
  uintptr_t p = (uintptr_t)addr & ~(uintptr_t)63U;
  uintptr_t end = (uintptr_t)addr + bytes;
  while (p < end) {
    __asm__ volatile("clflush (%0)" : : "r"(p) : "memory");
    p += 64;
  }
  __asm__ volatile("sfence" ::: "memory");
}

static void append_hex16(char *dst, uint16_t v) {
  static const char hex[] = "0123456789ABCDEF";
  size_t len = strlen(dst);
  if (len + 4 >= 63)
    return;
  dst[len++] = hex[(v >> 12) & 0xF];
  dst[len++] = hex[(v >> 8) & 0xF];
  dst[len++] = hex[(v >> 4) & 0xF];
  dst[len++] = hex[v & 0xF];
  dst[len] = '\0';
}

static const char *wifi_vendor_name(uint16_t vid) {
  switch (vid) {
  case 0x8086:
    return "Intel Wi-Fi";
  case 0x10EC:
    return "Realtek Wi-Fi";
  case 0x14C3:
    return "MediaTek Wi-Fi";
  case 0x17CB:
  case 0x168C:
    return "Qualcomm Atheros Wi-Fi";
  case 0x14E4:
    return "Broadcom Wi-Fi";
  default:
    return "PCIe Wi-Fi";
  }
}

static void append_hex32(char *dst, size_t max_len, uint32_t v) {
  static const char hex[] = "0123456789ABCDEF";
  size_t len = strlen(dst);
  if (len + 8 >= max_len)
    return;
  for (int shift = 28; shift >= 0; shift -= 4) {
    dst[len++] = hex[(v >> shift) & 0xF];
  }
  dst[len] = '\0';
}

static void decode_intel_rf_and_fw(uint32_t hw_rev, uint32_t rf_id,
                                   uint16_t did) {
  /* Matches Linux iwl-csr.h CSR_HW_REV_TYPE and CSR_HW_RFID_TYPE */
  uint32_t mac_type = (hw_rev & 0x000FFF0U) >> 4;
  uint32_t rf_type = (rf_id & 0x00FFF000U) >> 12;
  const char *mac_str = (mac_type == 0x370U)   ? "so-a0"
                        : (mac_type == 0x420U) ? "ty-a0"
                                               : "so-a0";
  const char *rf_tag = "gf-a0";

  if (rf_type == 0x10DU) {
    strncpy(g_wifi_info.rf_name, "GF (AX211)", sizeof(g_wifi_info.rf_name) - 1);
    rf_tag = "gf-a0";
  } else if (rf_type == 0x10EU) {
    strncpy(g_wifi_info.rf_name, "GF4 (AX411)",
            sizeof(g_wifi_info.rf_name) - 1);
    rf_tag = "gf4-a0";
  } else if (rf_type == 0x10AU || rf_type == 0x10CU) {
    strncpy(g_wifi_info.rf_name, "HR (AX201)", sizeof(g_wifi_info.rf_name) - 1);
    rf_tag = "hr-b0";
  } else if (rf_type == 0x109U) {
    strncpy(g_wifi_info.rf_name, "HR-CDB", sizeof(g_wifi_info.rf_name) - 1);
    rf_tag = "hr-b0";
  } else if (rf_type == 0x105U) {
    strncpy(g_wifi_info.rf_name, "JF (AC9560)",
            sizeof(g_wifi_info.rf_name) - 1);
    rf_tag = "jf-b0";
  } else if (rf_type == 0x112U) {
    strncpy(g_wifi_info.rf_name, "FM (BE201)", sizeof(g_wifi_info.rf_name) - 1);
    rf_tag = "fm-c0";
  } else if (did == 0x2725U) {
    strncpy(g_wifi_info.rf_name, "TY (AX210)", sizeof(g_wifi_info.rf_name) - 1);
    mac_str = "ty-a0";
    rf_tag = "gf-a0";
  } else {
    strncpy(g_wifi_info.rf_name, "RF:", sizeof(g_wifi_info.rf_name) - 1);
    g_wifi_info.rf_name[sizeof(g_wifi_info.rf_name) - 1] = '\0';
    append_hex32(g_wifi_info.rf_name, sizeof(g_wifi_info.rf_name), rf_id);
  }

  g_wifi_info.fw_filename[0] = '\0';
  strncpy(g_wifi_info.fw_filename, "/firmware/iwlwifi-",
          sizeof(g_wifi_info.fw_filename) - 1);
  strcat(g_wifi_info.fw_filename, mac_str);
  strcat(g_wifi_info.fw_filename, "-");
  strcat(g_wifi_info.fw_filename, rf_tag);
  strcat(g_wifi_info.fw_filename, ".ucode");
}

void wifi_pci_probe(uint8_t bus, uint8_t device, uint8_t function,
                    uint16_t vendor_id, uint16_t device_id) {
  /* Phase 1A: 100% Read-Only PCI & BAR0 CSR discovery */
  if (g_wifi_info.detected)
    return;

  uint16_t subsys_vid = pci_config_read_word(bus, device, function, 0x2C);
  uint16_t subsys_did = pci_config_read_word(bus, device, function, 0x2E);
  uint8_t rev = pci_config_read_byte(bus, device, function, 0x08);

  memset(&g_wifi_info, 0, sizeof(g_wifi_info));
  g_wifi_info.detected = 1;
  g_wifi_info.bus = bus;
  g_wifi_info.device = device;
  g_wifi_info.function = function;
  g_wifi_info.vendor_id = vendor_id;
  g_wifi_info.device_id = device_id;
  g_wifi_info.subsys_vendor_id = subsys_vid;
  g_wifi_info.subsys_device_id = subsys_did;
  g_wifi_info.rev_id = rev;

  strncpy(g_wifi_info.label, wifi_vendor_name(vendor_id),
          sizeof(g_wifi_info.label) - 1);
  strcat(g_wifi_info.label, " [");
  append_hex16(g_wifi_info.label, vendor_id);
  strcat(g_wifi_info.label, ":");
  append_hex16(g_wifi_info.label, device_id);
  strcat(g_wifi_info.label, "]");

  if (vendor_id == 0x8086) {
    uint64_t bar0_phys = 0;
    int is_io = 0, is_64 = 0;
    if (pci_decode_bar(bus, device, function, 0, &bar0_phys, &is_io, &is_64) ==
            0 &&
        !is_io && bar0_phys != 0) {
      /* Enable PCI Memory Space (bit 1) only so BAR0 reads succeed */
      uint16_t cmd = pci_config_read_word(bus, device, function, 0x04);
      if (!(cmd & 0x0002U)) {
        pci_config_write_word(bus, device, function, 0x04,
                              (uint16_t)(cmd | 0x0002U));
      }

      void *mapped = paging_map_mmio(bar0_phys, 0x4000ULL);
      if (mapped) {
        g_wifi_mmio = (volatile uint8_t *)mapped;
        uint32_t hw_rev = iwl_read32(IWL_CSR_HW_REV);
        if (hw_rev != 0xFFFFFFFFU) {
          uint32_t rf_id = iwl_read32(IWL_CSR_HW_RF_ID);
          uint32_t gp = iwl_read32(IWL_CSR_GP_CNTRL);
          g_wifi_info.bar0_mapped = 1;
          g_wifi_info.bar0_phys = bar0_phys;
          g_wifi_info.csr_hw_rev = hw_rev;
          g_wifi_info.csr_hw_rf_id = rf_id;
          g_wifi_info.csr_gp_cntrl = gp;
          g_wifi_info.rf_killed = (gp & IWL_GP_CNTRL_HW_RF_KILL_SW) ? 0 : 1;
          decode_intel_rf_and_fw(hw_rev, rf_id, device_id);
        }
      }
    }
  }

  bootlogf("WIFI: %s HW_REV=0x%x RF_ID=0x%x RF_KILL=%d FW=%s",
           g_wifi_info.label, g_wifi_info.csr_hw_rev, g_wifi_info.csr_hw_rf_id,
           g_wifi_info.rf_killed,
           g_wifi_info.fw_filename[0] ? g_wifi_info.fw_filename : "none");
  print_serial("WIFI: Probed ");
  print_serial(g_wifi_info.label);
  print_serial("\n");
}

const wifi_pci_info_t *wifi_get_pci_info(void) { return &g_wifi_info; }

static void wifi_read_mac_from_csr(void) {
  if (!g_wifi_mmio)
    return;
  uint32_t m0 = iwl_read32(IWL_CSR_MAC_ADDR0_STRAP);
  uint32_t m1 = iwl_read32(IWL_CSR_MAC_ADDR1_STRAP);
  uint8_t mac[6];
  mac[0] = (uint8_t)((m0 >> 24) & 0xFFU);
  mac[1] = (uint8_t)((m0 >> 16) & 0xFFU);
  mac[2] = (uint8_t)((m0 >> 8) & 0xFFU);
  mac[3] = (uint8_t)(m0 & 0xFFU);
  mac[4] = (uint8_t)((m1 >> 8) & 0xFFU);
  mac[5] = (uint8_t)(m1 & 0xFFU);

  int valid = ((mac[0] & 0x01U) == 0) &&
              (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) != 0 &&
              !(mac[0] == 0xFFU && mac[1] == 0xFFU && mac[2] == 0xFFU);
  if (!valid) {
    m0 = iwl_read32(IWL_CSR_MAC_ADDR0_OTP);
    m1 = iwl_read32(IWL_CSR_MAC_ADDR1_OTP);
    mac[0] = (uint8_t)((m0 >> 24) & 0xFFU);
    mac[1] = (uint8_t)((m0 >> 16) & 0xFFU);
    mac[2] = (uint8_t)((m0 >> 8) & 0xFFU);
    mac[3] = (uint8_t)(m0 & 0xFFU);
    mac[4] = (uint8_t)((m1 >> 8) & 0xFFU);
    mac[5] = (uint8_t)(m1 & 0xFFU);
    valid = ((mac[0] & 0x01U) == 0) &&
            (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) != 0 &&
            !(mac[0] == 0xFFU && mac[1] == 0xFFU && mac[2] == 0xFFU);
  }
  if (valid) {
    memcpy(g_wifi_info.mac_addr, mac, 6);
    g_wifi_info.mac_valid = 1;
  }
}

static int iwl_rfh_restock_init(void) {
  if (!g_rbd_ring || !g_rb_stts || !g_mtr_ring)
    return -1;
  g_cmd_dma_buf = (uint8_t *)kmalloc_ap(4096, &g_cmd_dma_phys);
  if (!g_cmd_dma_buf)
    return -1;
  memset(g_cmd_dma_buf, 0, 4096);

  for (uint32_t i = 0; i < IWL_RX_RING_SIZE; i++) {
    uint32_t p = 0;
    uint8_t *buf = (uint8_t *)kmalloc_ap(4096, &p);
    if (!buf)
      return -1;
    memset(buf, 0, 4096);
    wifi_clflush_range(buf, 4096);
    g_rx_pages[i] = buf;
    g_rx_pages_phys[i] = p;
    g_rbd_ring[i].rbid = (uint16_t)i;
    g_rbd_ring[i].reserved[0] = 0;
    g_rbd_ring[i].reserved[1] = 0;
    g_rbd_ring[i].reserved[2] = 0;
    g_rbd_ring[i].addr = (uint64_t)p;
  }
  wifi_clflush_range(g_rbd_ring,
                     IWL_RX_RING_SIZE * sizeof(iwl_rx_transfer_desc_t));
  g_rx_wr_idx = IWL_RX_RESTOCK_CNT;
  iwl_write32(IWL_RFH_Q0_FRBDCB_WIDX_TRG, g_rx_wr_idx);
  g_rx_rd_idx = 0;
  g_mtr_wr_idx = 0;
  g_rings_ready = 1;
  return 0;
}

static void wifi_parse_rx_mpdu(const uint8_t *payload, uint32_t payload_len) {
  if (payload_len < sizeof(iwl_rx_mpdu_desc_v3_t) + 24U)
    return;
  const iwl_rx_mpdu_desc_v3_t *desc = (const iwl_rx_mpdu_desc_v3_t *)payload;
  uint32_t mpdu_len = desc->mpdu_len;
  const uint8_t *frame = payload + sizeof(iwl_rx_mpdu_desc_v3_t);
  uint32_t avail = payload_len - (uint32_t)sizeof(iwl_rx_mpdu_desc_v3_t);
  if (mpdu_len > avail)
    mpdu_len = avail;
  if (mpdu_len < 24U)
    return;

  uint16_t fc = (uint16_t)frame[0] | ((uint16_t)frame[1] << 8);
  uint16_t ftype = fc & 0x00FCU;

  /* Auth Response (0x00B0) */
  if (ftype == 0x00B0U && mpdu_len >= 30U && g_wifi_info.conn_state == 1 &&
      memcmp(frame + 16, g_wifi_info.conn_bssid, 6) == 0) {
    uint16_t status = (uint16_t)frame[28] | ((uint16_t)frame[29] << 8);
    klog_printf("[WIFI] AUTH_RX status=%u\n", status);
    if (status == 0U) {
      g_wifi_info.conn_state = 2; /* ASSOC */
      g_pending_auth_ok = 1;
    } else {
      g_wifi_info.conn_state = -1;
      g_wifi_info.conn_err = (int)status;
    }
    return;
  }

  /* Assoc Response (0x0010) */
  if (ftype == 0x0010U && mpdu_len >= 30U && g_wifi_info.conn_state == 2 &&
      memcmp(frame + 16, g_wifi_info.conn_bssid, 6) == 0) {
    uint16_t status = (uint16_t)frame[26] | ((uint16_t)frame[27] << 8);
    klog_printf("[WIFI] ASSOC_RX status=%u\n", status);
    if (status == 0U) {
      g_wifi_info.conn_aid =
          ((uint16_t)frame[28] | ((uint16_t)frame[29] << 8)) & 0x3FFFU;
      g_pending_assoc_ok = 1;
    } else {
      g_wifi_info.conn_state = -1;
      g_wifi_info.conn_err = (int)status;
    }
    return;
  }

  /* Data frame (Type == 2 -> 0x0008; QoS Data subtype 8 -> 0x0088 has 26B hdr)
   */
  if ((fc & 0x000CU) == 0x0008U &&
      (g_wifi_info.conn_state == 3 || g_wifi_info.conn_state == 4)) {
    uint32_t hdr_len = (ftype == 0x0088U) ? 26U : 24U;
    uint32_t llc_off = hdr_len;
    if (llc_off + 8U <= mpdu_len &&
        !(frame[llc_off] == 0xAA && frame[llc_off + 1] == 0xAA &&
          frame[llc_off + 2] == 0x03)) {
      /* Protected CCMP frame with 8-byte IV header before LLC/SNAP */
      if ((fc & 0x4000U) && llc_off + 16U <= mpdu_len)
        llc_off += 8U;
    }
    if (mpdu_len >= llc_off + 8U) {
      const uint8_t *llc = frame + llc_off;
      if (llc[0] == 0xAA && llc[1] == 0xAA && llc[2] == 0x03 &&
          llc[3] == 0x00 && llc[4] == 0x00 && llc[5] == 0x00) {
        uint16_t pay_len = (uint16_t)(mpdu_len - llc_off - 8U);
        uint16_t etype = ((uint16_t)llc[6] << 8) | (uint16_t)llc[7];
        if (etype == 0x888EU && g_conn_is_wpa2 && pay_len <= 512U) {
          uint16_t tx_l = 0;
          int keys_ok = 0;
          if (wpa2_process_eapol(&g_wpa2, frame + llc_off + 8U, pay_len,
                                 g_pending_eapol_tx, &tx_l, &keys_ok) == 0) {
            if (tx_l > 0 && tx_l <= sizeof(g_pending_eapol_tx))
              g_pending_eapol_len = tx_l;
            if (keys_ok)
              g_pending_eapol_keys_ready = 1;
          }
          return;
        }
        if (g_wifi_info.conn_state == 4 && pay_len <= 1500U) {
          uint8_t eth[1518];
          memcpy(eth, frame + 4, 6);      /* DA = Addr1 */
          memcpy(eth + 6, frame + 16, 6); /* SA = Addr3 */
          eth[12] = llc[6];
          eth[13] = llc[7];
          memcpy(eth + 14, frame + llc_off + 8U, pay_len);
          net_receive(eth, (uint16_t)(pay_len + 14U));
        }
      }
    }
    return;
  }

  /* 0x0080 = Beacon, 0x0050 = Probe Response */
  if ((ftype != 0x0080U && ftype != 0x0050U) || mpdu_len < 36U)
    return;

  const uint8_t *bssid = frame + 16; /* addr3 */
  char ssid[33];
  ssid[0] = '\0';
  uint8_t ch = desc->channel;
  uint8_t is_wpa2 = 0;

  uint32_t off = 36U; /* 24B 802.11 hdr + 12B fixed beacon/proberesp body */
  while (off + 2U <= mpdu_len) {
    uint8_t tag = frame[off];
    uint8_t tlen = frame[off + 1U];
    off += 2U;
    if (off + tlen > mpdu_len)
      break;
    if (tag == 0U && tlen > 0U && tlen <= 32U) {
      memcpy(ssid, frame + off, tlen);
      ssid[tlen] = '\0';
    } else if (tag == 3U && tlen >= 1U) {
      ch = frame[off];
    } else if (tag == 48U) {
      is_wpa2 = 1;
    }
    off += tlen;
  }

  if (ssid[0] == '\0')
    return;

  int ea = (desc->energy_a > 0U && desc->energy_a < 120U) ? -(int)desc->energy_a
                                                          : -127;
  int eb = (desc->energy_b > 0U && desc->energy_b < 120U) ? -(int)desc->energy_b
                                                          : -127;
  int best = (ea > eb) ? ea : eb;
  int8_t rssi = (best > -127) ? (int8_t)best : -70;
  int slot = -1;
  for (int i = 0; i < g_wifi_info.ap_count; i++) {
    if (strcmp(g_ap_list[i].ssid, ssid) == 0) {
      if (rssi <= g_ap_list[i].rssi)
        return; /* Keep stronger AP for this SSID */
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    if (g_wifi_info.ap_count >= (int)IWL_MAX_SCAN_APS)
      return;
    slot = g_wifi_info.ap_count++;
  }
  strncpy(g_ap_list[slot].ssid, ssid, 32);
  g_ap_list[slot].ssid[32] = '\0';
  memcpy(g_ap_list[slot].bssid, bssid, 6);
  g_ap_list[slot].channel = ch;
  g_ap_list[slot].rssi = rssi;
  g_ap_list[slot].is_wpa2 = is_wpa2;
  g_ap_list[slot].valid = 1;
}

void wifi_poll(void) {
  if (!g_wifi_mmio || !g_rings_ready || !g_rb_stts)
    return;

  uint32_t intr = iwl_read32(IWL_CSR_INT);
  if (intr != 0 && intr != 0xFFFFFFFFU) {
    g_wifi_info.csr_int_status |= intr;
    iwl_write32(IWL_CSR_INT, intr);
    if (intr & (1U << 25)) {
      g_wifi_info.scan_err = -4; /* SW_ERR */
      klog_printf("[WIFI] CSR_INT SW_ERR=0x%x stage=%s\n", intr,
                  g_wifi_info.conn_diag);
      wifi_capture_fw_err_tables();
    } else if (intr & (1U << 29)) {
      g_wifi_info.scan_err = -5; /* HW_ERR */
      klog_printf("[WIFI] CSR_INT HW_ERR=0x%x stage=%s\n", intr,
                  g_wifi_info.conn_diag);
      wifi_capture_fw_err_tables();
    }
  }

  wifi_clflush_range((const void *)g_rb_stts, 64);
  uint16_t closed =
      (uint16_t)(g_rb_stts->closed_rb_num & (IWL_RX_RING_SIZE - 1U));
  while (g_rx_rd_idx != closed) {
    uint8_t *page = g_rx_pages[g_rx_rd_idx];
    if (page) {
      wifi_clflush_range(page, 4096);
      uint32_t len_n_flags = *(const uint32_t *)page;
      uint32_t pkt_len = len_n_flags & 0x3FFFU;
      if (pkt_len >= 4U && pkt_len <= 4092U) {
        const iwl_cmd_header_t *hdr = (const iwl_cmd_header_t *)(page + 4);
        /* Linux iwl-trans.h:90-101: RX packets always use 4-byte iwl_cmd_header
         */
        uint32_t hdr_sz = 4U;
        const uint8_t *payload = page + 4 + hdr_sz;
        uint32_t payload_len = (pkt_len > hdr_sz) ? (pkt_len - hdr_sz) : 0U;

        g_wifi_info.rx_pkt_cnt++;
        if (!(hdr->group_id == IWL_CMD_GROUP_LEGACY &&
              hdr->cmd == IWL_CMD_REPLY_RX_MPDU)) {
          klog_printf("[WIFI] RX grp=0x%x cmd=0x%x seq=0x%x len=%u\n",
                      hdr->group_id, hdr->cmd, hdr->sequence, payload_len);
        }
        if (hdr->group_id == IWL_CMD_GROUP_LEGACY &&
            hdr->cmd == IWL_CMD_MVM_ALIVE) {
          g_wifi_info.alive_rx_ok = 1;
          if (payload_len >= 112U) {
            g_lmac_err_addr = *(const uint32_t *)(payload + 20U);
            g_umac_err_addr = *(const uint32_t *)(payload + 108U);
          }
        } else if (hdr->cmd == IWL_CMD_INIT_COMPLETE_NOTIF &&
                   (hdr->group_id == IWL_CMD_GROUP_LEGACY ||
                    hdr->group_id == IWL_CMD_GROUP_LONG ||
                    hdr->group_id == IWL_CMD_GROUP_SYSTEM)) {
          g_init_complete_ok = 1;
        } else if (hdr->group_id == IWL_CMD_GROUP_LEGACY &&
                   hdr->cmd == IWL_CMD_REPLY_RX_MPDU) {
          wifi_parse_rx_mpdu(payload, payload_len);
        } else if (hdr->group_id == IWL_CMD_GROUP_MAC_CONF &&
                   hdr->cmd == IWL_CMD_SESSION_PROT_NOTIF) {
          if (payload_len >= 16U) {
            uint32_t st = *(const uint32_t *)(payload + 4U);
            uint32_t start = *(const uint32_t *)(payload + 8U);
            klog_printf("[WIFI] SESS_PROT_NOTIF st=%u start=%u\n", st, start);
            if (st != 0U && start != 0U)
              g_session_prot_started = 1;
          }
        } else if (hdr->cmd == IWL_CMD_SCAN_COMPLETE_UMAC &&
                   (hdr->group_id == IWL_CMD_GROUP_LEGACY ||
                    hdr->group_id == IWL_CMD_GROUP_LONG)) {
          if (payload_len >= 8U) {
            uint32_t last_iter = payload[5];
            uint32_t status = payload[6];
            uint32_t ebs_status = payload[7];
            g_wifi_info.scan_status = (last_iter << 24) | (ebs_status << 16) |
                                      (status << 8) |
                                      (g_wifi_info.scan_status & 0xFFU);
          }
          g_wifi_info.scan_running = 0;
          g_wifi_info.scan_done = 1;
        }
        if (g_wait_cmd_active && hdr->group_id == g_wait_group &&
            hdr->cmd == g_wait_cmd && hdr->sequence == g_wait_seq) {
          g_wait_rx_len = payload_len;
          g_wait_status = (payload_len >= 4U) ? *(const uint32_t *)payload : 0U;
          if (g_wait_resp_buf && g_wait_max_resp > 0 && payload_len > 0) {
            uint32_t cp =
                payload_len < g_wait_max_resp ? payload_len : g_wait_max_resp;
            memcpy(g_wait_resp_buf, payload, cp);
            if (g_wait_resp_len)
              *g_wait_resp_len = cp;
          } else if (g_wait_resp_len) {
            *g_wait_resp_len = 0;
          }
          g_wait_cmd_done = 1;
        }
      }
      g_rbd_ring[g_rx_rd_idx].rbid = g_rx_rd_idx;
      g_rbd_ring[g_rx_rd_idx].addr = (uint64_t)g_rx_pages_phys[g_rx_rd_idx];
      wifi_clflush_range(&g_rbd_ring[g_rx_rd_idx],
                         sizeof(iwl_rx_transfer_desc_t));
    }
    g_rx_rd_idx = (uint16_t)((g_rx_rd_idx + 1U) & (IWL_RX_RING_SIZE - 1U));
    /* Keep ~56 free RX buffers ahead of read index, updating in multiples of 8
     */
    uint16_t target_wr = (uint16_t)((g_rx_rd_idx + IWL_RX_RESTOCK_CNT) &
                                    (IWL_RX_RING_SIZE - 1U));
    target_wr &= (uint16_t)~0x7U;
    if (target_wr != g_rx_wr_idx) {
      g_rx_wr_idx = target_wr;
      iwl_write32(IWL_RFH_Q0_FRBDCB_WIDX_TRG, g_rx_wr_idx);
    }
  }

  /* Run deferred connection transitions outside the RX ring loop */
  if (g_pending_auth_ok) {
    g_pending_auth_ok = 0;
    strncpy(g_wifi_info.conn_diag, "ASSOC_TX", 47);
    g_conn_start_ms = get_timer_ms_hires();
    wifi_send_80211_assoc(g_wifi_info.conn_bssid, g_wifi_info.conn_ssid);
  }
  if (g_pending_assoc_ok) {
    g_pending_assoc_ok = 0;
    strncpy(g_wifi_info.conn_diag, "STA_CFG", 47);
    g_conn_start_ms = get_timer_ms_hires();
    iwl_sta_cfg_cmd_t sta;
    memset(&sta, 0, sizeof(sta));
    sta.sta_id = 0U;
    sta.link_id = 0U;
    memcpy(sta.peer_mld_address, g_wifi_info.conn_bssid, 6);
    memcpy(sta.peer_link_address, g_wifi_info.conn_bssid, 6);
    sta.assoc_id = g_wifi_info.conn_aid;
    sta.ack_enabled = 1U;
    wifi_send_cmd_sync(IWL_CMD_GROUP_MAC_CONF, IWL_CMD_STA_CONFIG, &sta,
                       sizeof(sta), 0, 0, 0);

    iwl_mac_config_cmd_v2_t mac;
    memset(&mac, 0, sizeof(mac));
    mac.id_and_color = 0U;
    mac.action = 2U; /* MODIFY */
    mac.mac_type = 5U;
    memcpy(mac.local_mld_addr, g_wifi_info.mac_addr, 6);
    mac.filter_flags = (1U << 2);
    mac.client_data[0] = 1U; /* is_assoc = 1 (mac-cfg.h:268) */
    mac.client_data[4] = (uint8_t)(g_wifi_info.conn_aid & 0xFFU);
    mac.client_data[5] = (uint8_t)(g_wifi_info.conn_aid >> 8);
    wifi_send_cmd_sync_ver(IWL_CMD_GROUP_MAC_CONF, IWL_CMD_MAC_CONFIG, 2, &mac,
                           sizeof(mac), 0, 0, 0);

    g_wifi_info.conn_state = g_conn_is_wpa2 ? 3 : 4; /* 3=EAPOL, 4=CONNECTED */
    strncpy(g_wifi_info.conn_diag, g_conn_is_wpa2 ? "EAPOL_WAIT" : "CONNECTED",
            47);
    g_conn_start_ms = get_timer_ms_hires();
    if (g_wifi_info.conn_state == 4)
      net_on_wifi_connected(g_wifi_info.mac_addr);
  }
  if (g_pending_eapol_len > 0) {
    uint16_t elen = g_pending_eapol_len;
    g_pending_eapol_len = 0;
    strncpy(g_wifi_info.conn_diag, "EAPOL_TX", 47);
    g_conn_start_ms = get_timer_ms_hires();
    uint8_t frame[320];
    frame[0] = 0x08;
    frame[1] = 0x01; /* ToDS=1, unencrypted */
    frame[2] = 0x00;
    frame[3] = 0x00;
    memcpy(frame + 4, g_wifi_info.conn_bssid, 6);
    memcpy(frame + 10, g_wifi_info.mac_addr, 6);
    memcpy(frame + 16, g_wifi_info.conn_bssid, 6);
    uint16_t eseq = (uint16_t)((g_tx_seq_num++ & 0x0FFFU) << 4);
    frame[22] = (uint8_t)(eseq & 0xFFU);
    frame[23] = (uint8_t)(eseq >> 8);
    frame[24] = 0xAA;
    frame[25] = 0xAA;
    frame[26] = 0x03;
    frame[27] = 0x00;
    frame[28] = 0x00;
    frame[29] = 0x00;
    frame[30] = 0x88;
    frame[31] = 0x8E;
    memcpy(frame + 32, g_pending_eapol_tx, elen);
    wifi_send_tx_frame_opt(0U, frame, (uint16_t)(32U + elen), 1);
  }
  if (g_pending_eapol_keys_ready) {
    g_pending_eapol_keys_ready = 0;
    /* Install PTK (unicast CCMP) */
    iwl_sec_key_cmd_t ptk_cmd;
    memset(&ptk_cmd, 0, sizeof(ptk_cmd));
    ptk_cmd.action = 1U;
    ptk_cmd.sta_mask = 1U;
    ptk_cmd.key_id = 0U;
    ptk_cmd.key_flags = 0x02U; /* IWL_SEC_KEY_FLAG_CIPHER_CCMP */
    memcpy(ptk_cmd.key, g_wpa2.ptk + 32, 16);
    wifi_send_cmd_sync_ver(IWL_CMD_GROUP_DATA_PATH, IWL_CMD_SEC_KEY, 1,
                           &ptk_cmd, sizeof(ptk_cmd), 0, 0, 0);
    /* Install GTK (multicast CCMP) */
    if (g_wpa2.has_gtk) {
      iwl_sec_key_cmd_t gtk_cmd;
      memset(&gtk_cmd, 0, sizeof(gtk_cmd));
      gtk_cmd.action = 1U;
      gtk_cmd.sta_mask = 1U;
      gtk_cmd.key_id = g_wpa2.gtk_id;
      gtk_cmd.key_flags = 0x42U; /* CCMP | MCAST_KEY */
      memcpy(gtk_cmd.key, g_wpa2.gtk, 16);
      wifi_send_cmd_sync_ver(IWL_CMD_GROUP_DATA_PATH, IWL_CMD_SEC_KEY, 1,
                             &gtk_cmd, sizeof(gtk_cmd), 0, 0, 0);
    }
    g_wpa2_keys_installed = 1;
    g_wifi_info.conn_state = 4; /* CONNECTED */
    strncpy(g_wifi_info.conn_diag, "CONNECTED", 47);
    net_on_wifi_connected(g_wifi_info.mac_addr);
  }
  if (g_wifi_info.conn_state >= 1 && g_wifi_info.conn_state <= 3 &&
      g_conn_start_ms != 0ULL &&
      (get_timer_ms_hires() - g_conn_start_ms) > 10000ULL) {
    g_wifi_info.conn_state = -1;
    g_wifi_info.conn_err = -4;
  }
}

int wifi_send_cmd_sync_ver(uint8_t group_id, uint8_t cmd_id, uint8_t version,
                           const void *payload, uint16_t len, uint8_t *resp_buf,
                           uint32_t *resp_len, uint32_t max_resp) {
  if (!g_wifi_mmio || !g_rings_ready || !g_mtr_ring || !g_cmd_dma_buf)
    return -1;
  if (len > 4088U)
    return -1;

  uint16_t seq = g_mtr_wr_idx;
  (void)g_cmd_seq;

  uint32_t hdr_sz = 8U; /* Linux tx-gen2.c:1311-1322: always wide header */
  uint8_t eff_group = (group_id != 0U) ? group_id : IWL_CMD_GROUP_LONG;
  uint8_t eff_ver = wifi_lookup_cmd_ver(eff_group, cmd_id, version);
  memset(g_cmd_dma_buf, 0, hdr_sz + len);
  iwl_cmd_header_wide_t *hw = (iwl_cmd_header_wide_t *)g_cmd_dma_buf;
  hw->cmd = cmd_id;
  hw->group_id = eff_group;
  hw->sequence = seq;
  hw->length = len;
  hw->reserved = 0;
  hw->version = eff_ver;
  group_id = eff_group;
  if (payload && len > 0) {
    memcpy(g_cmd_dma_buf + hdr_sz, payload, len);
  }
  wifi_clflush_range(g_cmd_dma_buf, hdr_sz + len);

  uint32_t total_len = hdr_sz + len;
  iwl_tfh_tfd_t *tfd = &g_mtr_ring[g_mtr_wr_idx];
  memset(tfd, 0, sizeof(*tfd));
  if (total_len <= 20U) {
    tfd->num_tbs = 1U;
    tfd->tbs[0].tb_len = (uint16_t)total_len;
    tfd->tbs[0].addr = (uint64_t)g_cmd_dma_phys;
  } else {
    /* Linux tx-gen2.c:1369-1387: TB0 is IWL_FIRST_TB_SIZE (20B), TB1 is rest */
    tfd->num_tbs = 2U;
    tfd->tbs[0].tb_len = 20U;
    tfd->tbs[0].addr = (uint64_t)g_cmd_dma_phys;
    tfd->tbs[1].tb_len = (uint16_t)(total_len - 20U);
    tfd->tbs[1].addr = (uint64_t)(g_cmd_dma_phys + 20U);
  }
  wifi_clflush_range(tfd, sizeof(*tfd));

  g_wait_group = group_id;
  g_wait_cmd = cmd_id;
  g_wait_seq = seq;
  g_wait_resp_buf = resp_buf;
  g_wait_resp_len = resp_len;
  g_wait_max_resp = max_resp;
  g_wait_cmd_done = 0;
  g_wait_status = 0;
  g_wait_rx_len = 0;
  g_wait_cmd_active = 1;

  g_mtr_wr_idx = (uint16_t)((g_mtr_wr_idx + 1U) & (IWL_MTR_RING_SIZE - 1U));
  iwl_write32(IWL_HBUS_TARG_WRPTR, (uint32_t)g_mtr_wr_idx);

  uint64_t t0 = get_timer_ms_hires();
  while ((get_timer_ms_hires() - t0) < 200ULL) {
    wifi_poll();
    if (g_wait_cmd_done) {
      g_wait_cmd_active = 0;
      klog_printf("[WIFI] HCMD 0x%x.0x%x v%u len=%u -> ok rlen=%u st=0x%x\n",
                  group_id, cmd_id, eff_ver, len, g_wait_rx_len, g_wait_status);
      return 0;
    }
    for (volatile int d = 0; d < 2000; d++)
      __asm__ volatile("pause");
  }
  g_wait_cmd_active = 0;
  klog_printf("[WIFI] HCMD 0x%x.0x%x v%u len=%u -> TIMEOUT\n",
              group_id, cmd_id, eff_ver, len);
  return -1;
}

int wifi_send_cmd_sync(uint8_t group_id, uint8_t cmd_id, const void *payload,
                       uint16_t len, uint8_t *resp_buf, uint32_t *resp_len,
                       uint32_t max_resp) {
  return wifi_send_cmd_sync_ver(group_id, cmd_id, 0, payload, len, resp_buf,
                                resp_len, max_resp);
}

static void wifi_run_init_phy_calib(void) {
  g_init_complete_ok = 0;

  iwl_init_extended_cfg_cmd_t icfg;
  icfg.init_flags = (1U << 2); /* BIT(IWL_INIT_PHY) */
  if (wifi_send_cmd_sync(IWL_CMD_GROUP_SYSTEM, IWL_CMD_INIT_EXTENDED_CFG, &icfg,
                         sizeof(icfg), 0, 0, 0) == 0)
    g_wifi_info.pre_init_mask |= 0x100;

  iwl_phy_cfg_cmd_v3_t pcfg;
  memset(&pcfg, 0, sizeof(pcfg));
  pcfg.phy_cfg = g_fw_phy_cfg;
  pcfg.flow_trigger = g_fw_calib_flow;
  pcfg.event_trigger = g_fw_calib_event;
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_LONG, IWL_CMD_PHY_CFG, 3, &pcfg,
                             sizeof(pcfg), 0, 0, 0) == 0)
    g_wifi_info.pre_init_mask |= 0x200;

  uint64_t t0 = get_timer_ms_hires();
  while ((get_timer_ms_hires() - t0) < 500ULL && !g_init_complete_ok) {
    wifi_poll();
    for (volatile int d = 0; d < 2000; d++)
      __asm__ volatile("pause");
  }
  if (g_init_complete_ok)
    g_wifi_info.pre_init_mask |= 0x400;
}

static int wifi_configure_scan_pre(void) {
  iwl_tx_ant_cfg_cmd_t ant;
  ant.valid_tx_ant = 0x3U; /* Chain A | Chain B */
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_LONG, IWL_CMD_TX_ANT_CFG, 1, &ant,
                             sizeof(ant), 0, 0, 0) == 0)
    g_wifi_info.pre_init_mask |= 0x01;

  iwl_bt_coex_cmd_t bt;
  bt.mode = 1U; /* BT_COEX_NW */
  bt.enabled_modules = 0U;
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_LONG, IWL_CMD_BT_CONFIG, 6, &bt,
                             sizeof(bt), 0, 0, 0) == 0)
    g_wifi_info.pre_init_mask |= 0x02;

  /* Linux mvm/fw.c:1425 -> fw/init.c:59: SOC_CONFIGURATION_CMD (0x02/0x01, ver 2)
   * for AX201 [8086:7A70] (iwl_so_long_latency_imr_mac_cfg: integrated,
   * ltr_delay=2500us (2<<2), low_latency_xtal (BIT(1)), xtal_latency=12000). */
  iwl_soc_configuration_cmd_t soc;
  soc.flags = (2U << 2) | (1U << 1);
  soc.latency = 12000U;
  uint32_t soc_st = 0, soc_rlen = 0;
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_SYSTEM, IWL_CMD_SOC_CONFIGURATION, 2,
                             &soc, sizeof(soc), (uint8_t *)&soc_st, &soc_rlen,
                             sizeof(soc_st)) != 0)
    g_wifi_info.dbg_cmd_mask |= (1U << 0);
  else if (soc_rlen >= 4U && soc_st != 0U)
    g_wifi_info.dbg_cmd_mask |= (1U << 16);

  /* Linux mvm/fw.c:1393 -> REPLY_SF_CFG_CMD (0x01/0xD1, ver 3): SF_INIT_OFF */
  iwl_sf_cfg_cmd_t sf;
  memset(&sf, 0, sizeof(sf));
  sf.state = 3U; /* SF_INIT_OFF */
  uint32_t sf_st = 0, sf_rlen = 0;
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_LONG, IWL_CMD_SF_CFG, 3, &sf,
                             sizeof(sf), (uint8_t *)&sf_st, &sf_rlen,
                             sizeof(sf_st)) != 0)
    g_wifi_info.dbg_cmd_mask |= (1U << 2);
  else if (sf_rlen >= 4U && sf_st != 0U)
    g_wifi_info.dbg_cmd_mask |= (1U << 18);

  iwl_device_power_cmd_t pwr;
  memset(&pwr, 0, sizeof(pwr)); /* CAM mode (power_save disabled) */
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_LONG, IWL_CMD_POWER_TABLE, 7, &pwr,
                             sizeof(pwr), 0, 0, 0) == 0)
    g_wifi_info.pre_init_mask |= 0x04;

  /* Per Linux mvm/fw.c:60 & fw/init.c:119 & iwlsohr.uco TLV 48:
   * single RXQ skips RSS_CONFIG_CMD, and Gen3 -89.ucode omits DQA_ENABLE_CMD.
   */
  iwl_scan_config_v5_t scfg;
  memset(&scfg, 0, sizeof(scfg));
  scfg.enable_cam_mode = 0;
  scfg.enable_promiscuous_mode = 0;
  scfg.bcast_sta_id = 0xFFU;
  scfg.tx_chains = 0x3U;
  scfg.rx_chains = 0x3U;
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_LONG, IWL_CMD_SCAN_CFG, 5, &scfg,
                             sizeof(scfg), 0, 0, 0) == 0) {
    g_wifi_info.pre_init_mask |= 0x10;
    g_wifi_info.scan_cfg_ok = 1;
  }

  /* Linux mld/fw.c:545 -> mld/mcc.c: MCC_UPDATE_CMD (0x01/0xC8, ver 1) */
  iwl_mcc_update_cmd_t mcc;
  memset(&mcc, 0, sizeof(mcc));
  mcc.mcc = (uint16_t)(('0' << 8) | '0');
  mcc.source_id = 0U; /* MCC_SOURCE_OLD_FW */
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_LONG, IWL_CMD_MCC_UPDATE, 1, &mcc,
                             sizeof(mcc), 0, 0, 0) == 0)
    g_wifi_info.pre_init_mask |= 0x20;

  /* Linux mld/iface.c:370 -> MAC_CONFIG_CMD (0x03/0x08, ver 2) */
  iwl_mac_config_cmd_v2_t mac;
  memset(&mac, 0, sizeof(mac));
  mac.id_and_color = 0U;
  mac.action = 1U;   /* FW_CTXT_ACTION_ADD */
  mac.mac_type = 5U; /* FW_MAC_TYPE_BSS_STA */
  memcpy(mac.local_mld_addr, g_wifi_info.mac_addr, 6);
  mac.filter_flags = (1U << 1) | (1U << 2); /* ACCEPT_BEACON | ACCEPT_GRP (mld/iface.c:227,242) */
  mac.nic_not_ack_enabled = 1U;             /* mld/iface.c:206-207 */
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_MAC_CONF, IWL_CMD_MAC_CONFIG, 2,
                             &mac, sizeof(mac), 0, 0, 0) == 0)
    g_wifi_info.pre_init_mask |= 0x40;

  /* Linux mld/link.c:37 -> LINK_CONFIG_CMD (0x03/0x09, ver 2) */
  iwl_link_config_cmd_v2_t lnk;
  memset(&lnk, 0, sizeof(lnk));
  lnk.action = 1U; /* FW_CTXT_ACTION_ADD */
  lnk.link_id = 0U;
  lnk.mac_id = 0U;
  lnk.phy_id = 0xFFU; /* FW_CTXT_ID_INVALID */
  memcpy(lnk.local_link_addr, g_wifi_info.mac_addr, 6);
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_MAC_CONF, IWL_CMD_LINK_CONFIG, 2,
                             &lnk, sizeof(lnk), 0, 0, 0) == 0)
    g_wifi_info.pre_init_mask |= 0x80;

  return g_wifi_info.scan_cfg_ok ? 0 : -1;
}

int wifi_start_scan(void) {
  g_wifi_info.scan_clicks++;
  if (!g_wifi_info.fw_alive || !g_rings_ready) {
    g_wifi_info.scan_err = -2;
    return -1;
  }
  if (!g_wifi_info.scan_cfg_ok)
    wifi_configure_scan_pre();

  static const uint8_t ch_2g[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
  static const uint8_t ch_5g[] = {36, 40, 44, 48, 149, 153, 157, 161, 165};

  iwl_scan_req_umac_v17_t *req =
      (iwl_scan_req_umac_v17_t *)kmalloc(sizeof(iwl_scan_req_umac_v17_t));
  if (!req) {
    g_wifi_info.scan_err = -3;
    return -1;
  }
  memset(req, 0, sizeof(*req));

  req->uid = 0U;
  req->ooc_priority = 6U; /* IWL_SCAN_PRIORITY_EXT_6 */
  /* PASS_ALL (BIT 1) | ADAPTIVE_DWELL (BIT 7) per mld/scan.c:447,482 */
  req->general_params.flags = 0x0002U | 0x0080U;
  req->general_params.active_dwell[0] = 10; /* IWL_SCAN_DWELL_ACTIVE */
  req->general_params.active_dwell[1] = 10;
  req->general_params.adwell_default_2g = 2;
  req->general_params.adwell_default_5g =
      8; /* IWL_SCAN_ADWELL_DEFAULT_HB_N_APS */
  req->general_params.adwell_default_social_chn = 10;
  req->general_params.adwell_max_budget = 300;
  req->general_params.passive_dwell[0] = 110;
  req->general_params.passive_dwell[1] = 110;
  req->general_params.num_of_fragments[0] = 0;
  req->general_params.num_of_fragments[1] = 0;
  req->general_params.scan_priority = 6U; /* IWL_SCAN_PRIORITY_EXT_6 */

  /* Build 802.11 broadcast Probe Request template for fast active scan */
  uint8_t *pbuf = req->probe_params.preq.buf;
  pbuf[0] = 0x40U; /* Probe Request */
  pbuf[1] = 0x00U;
  memset(pbuf + 4, 0xFF, 6);                  /* DA = broadcast */
  memcpy(pbuf + 10, g_wifi_info.mac_addr, 6); /* SA */
  memset(pbuf + 16, 0xFF, 6);                 /* BSSID = broadcast */
  req->probe_params.preq.mac_header.offset = 0U;
  req->probe_params.preq.mac_header.len = 24U;

  /* band_data[0] = PHY_BAND_5 (5 GHz OFDM rates) */
  static const uint8_t rates_5g[10] = {0x01, 0x08, 0x8C, 0x12, 0x98,
                                       0x24, 0xB0, 0x48, 0x60, 0x6C};
  memcpy(pbuf + 24, rates_5g, sizeof(rates_5g));
  req->probe_params.preq.band_data[0].offset = 24U;
  req->probe_params.preq.band_data[0].len = sizeof(rates_5g);

  /* band_data[1] = PHY_BAND_24 (2.4 GHz CCK + OFDM rates) */
  static const uint8_t rates_2g[16] = {0x01, 0x08, 0x82, 0x84, 0x8B, 0x96,
                                       0x0C, 0x12, 0x18, 0x24, 0x32, 0x04,
                                       0x30, 0x48, 0x60, 0x6C};
  memcpy(pbuf + 34, rates_2g, sizeof(rates_2g));
  req->probe_params.preq.band_data[1].offset = 34U;
  req->probe_params.preq.band_data[1].len = sizeof(rates_2g);

  /* common_data = Wildcard SSID IE (0x00, 0x00) */
  pbuf[50] = 0x00U;
  pbuf[51] = 0x00U;
  req->probe_params.preq.common_data.offset = 50U;
  req->probe_params.preq.common_data.len = 2U;

  req->channel_params.flags =
      (1U << 5); /* IWL_SCAN_CHANNEL_FLAG_ENABLE_CHAN_ORDER */
  req->channel_params.n_aps_override[0] = 2;
  req->channel_params.n_aps_override[1] = 4;

  uint8_t idx = 0;
  for (uint32_t i = 0; i < sizeof(ch_2g); i++) {
    /* Linux phy-ctxt.h:11-12: PHY_BAND_5 = 0, PHY_BAND_24 = 1 */
    req->channel_params.channel_config[idx].flags =
        (1U << 30); /* PHY_BAND_24 */
    req->channel_params.channel_config[idx].channel_num = ch_2g[i];
    req->channel_params.channel_config[idx].iter_count = 1;
    idx++;
  }
  for (uint32_t i = 0; i < sizeof(ch_5g); i++) {
    req->channel_params.channel_config[idx].flags = 0U; /* PHY_BAND_5 */
    req->channel_params.channel_config[idx].channel_num = ch_5g[i];
    req->channel_params.channel_config[idx].iter_count = 1;
    idx++;
  }
  req->channel_params.count = idx;
  req->periodic_params.schedule[0].iter_count = 1;

  memset(g_ap_list, 0, sizeof(g_ap_list));
  g_wifi_info.ap_count = 0;
  g_wifi_info.scan_done = 0;
  g_wifi_info.scan_err = 0;
  g_wifi_info.scan_status = 0;
  g_wifi_info.scan_running = 1;

  uint32_t rsp = 0, rlen = 0;
  int rc = wifi_send_cmd_sync_ver(IWL_CMD_GROUP_LONG, IWL_CMD_SCAN_REQ_UMAC, 17,
                                  req, (uint16_t)sizeof(*req), (uint8_t *)&rsp,
                                  &rlen, sizeof(rsp));
  kfree(req);
  if (rc != 0) {
    if (g_wifi_info.scan_err == 0)
      g_wifi_info.scan_err = -1;
    g_wifi_info.scan_running = 0;
    return -1;
  }
  g_wifi_info.scan_status = (rlen >= 4U) ? rsp : 0U;
  return 0;
}

int wifi_get_scan_results(wifi_ap_info_t *out, int max_aps) {
  if (!out || max_aps <= 0)
    return 0;
  int n = g_wifi_info.ap_count < max_aps ? g_wifi_info.ap_count : max_aps;
  for (int i = 0; i < n; i++)
    out[i] = g_ap_list[i];
  return n;
}

static int iwl_try_boot_ucode(const uint8_t *fw_buf, uint32_t fw_size) {
  if (!g_wifi_mmio || !fw_buf || fw_size < sizeof(iwl_tlv_header_t))
    return -1;

  const iwl_tlv_header_t *hdr = (const iwl_tlv_header_t *)fw_buf;
  if (hdr->zero_magic != 0 || hdr->magic != IWL_UCODE_TLV_MAGIC) {
    wifi_set_stage("BAD_MAGIC");
    print_serial("WIFI: Invalid Intel TLV firmware magic\n");
    return -1;
  }

  const uint8_t *iml_ptr = 0;
  uint32_t iml_len = 0;
  uint32_t off = sizeof(iwl_tlv_header_t);
  while (off + sizeof(iwl_tlv_t) <= fw_size) {
    const iwl_tlv_t *tlv = (const iwl_tlv_t *)(fw_buf + off);
    off += sizeof(iwl_tlv_t);
    if (tlv->length > fw_size - off)
      break;
    if (tlv->type == IWL_UCODE_TLV_IML) {
      iml_ptr = fw_buf + off;
      iml_len = tlv->length;
    } else if (tlv->type == IWL_UCODE_TLV_PHY_SKU && tlv->length >= 4U) {
      g_fw_phy_cfg = *(const uint32_t *)(fw_buf + off);
    } else if (tlv->type == IWL_UCODE_TLV_DEF_CALIB && tlv->length >= 12U) {
      uint32_t ucode_type = *(const uint32_t *)(fw_buf + off);
      if (ucode_type == 0U) {
        g_fw_calib_flow = *(const uint32_t *)(fw_buf + off + 4U);
        g_fw_calib_event = *(const uint32_t *)(fw_buf + off + 8U);
      }
    } else if (tlv->type == IWL_UCODE_TLV_CMD_VERSIONS && tlv->length >= 4U) {
      uint32_t n = tlv->length / 4U;
      for (uint32_t i = 0; i < n && g_cmd_ver_cnt < IWL_MAX_CMD_VERS; i++) {
        memcpy(&g_cmd_vers[g_cmd_ver_cnt++], fw_buf + off + i * 4U, 4U);
      }
    }
    off += (tlv->length + 3U) & ~3U; /* 4-byte aligned TLV payload */
  }

  if (!iml_ptr || iml_len == 0 || iml_len > 262144U) {
    wifi_set_stage("NO_IML");
    print_serial("WIFI: Missing/invalid IML TLV section\n");
    return -1;
  }

  /* Allocate 4KB-aligned volatile DMA buffers (RAM-only, zero NVM writes) */
  uint32_t ctxt_phys = 0, scratch_phys = 0, info_phys = 0, iml_phys = 0;
  uint32_t mtr_phys = 0, mcr_phys = 0, rbd_phys = 0, rb_stts_phys = 0;
  iwl_context_info_v2_t *ctxt =
      (iwl_context_info_v2_t *)kmalloc_ap(4096, &ctxt_phys);
  iwl_prph_scratch_t *scratch =
      (iwl_prph_scratch_t *)kmalloc_ap(4096, &scratch_phys);
  uint8_t *info = (uint8_t *)kmalloc_ap(4096, &info_phys);
  uint8_t *iml_dma = (uint8_t *)kmalloc_ap(iml_len, &iml_phys);
  uint8_t *mtr = (uint8_t *)kmalloc_ap(8192, &mtr_phys);
  uint8_t *mcr = (uint8_t *)kmalloc_ap(4096, &mcr_phys);
  uint8_t *rbd = (uint8_t *)kmalloc_ap(4096, &rbd_phys);
  uint8_t *rb_stts = (uint8_t *)kmalloc_ap(4096, &rb_stts_phys);
  if (!ctxt || !scratch || !info || !iml_dma || !mtr || !mcr || !rbd ||
      !rb_stts) {
    wifi_set_stage("DMA_OOM");
    return -1;
  }

  memset(ctxt, 0, 4096);
  memset(scratch, 0, 4096);
  memset(info, 0, 4096);
  memset(mtr, 0, 8192);
  memset(mcr, 0, 4096);
  memset(rbd, 0, 4096);
  memset(rb_stts, 0, 4096);
  memcpy(iml_dma, iml_ptr, iml_len);

  /* Second pass: parse SEC_RT / SECURE_SEC_RT into LMAC, UMAC, and Paging DRAM
   * maps */
  int sec_group = 0; /* 0 = LMAC, 1 = UMAC, 2 = Paging */
  uint32_t lmac_idx = 0, umac_idx = 0, paging_idx = 0;
  off = sizeof(iwl_tlv_header_t);
  while (off + sizeof(iwl_tlv_t) <= fw_size) {
    const iwl_tlv_t *tlv = (const iwl_tlv_t *)(fw_buf + off);
    off += sizeof(iwl_tlv_t);
    if (tlv->length > fw_size - off)
      break;
    if ((tlv->type == IWL_UCODE_TLV_SEC_RT ||
         tlv->type == IWL_UCODE_TLV_SECURE_SEC_RT) &&
        tlv->length >= 4U) {
      uint32_t sec_off = *(const uint32_t *)(fw_buf + off);
      uint32_t sec_len = tlv->length - 4U;
      const uint8_t *sec_data = fw_buf + off + 4U;
      if (sec_off == IWL_CPU1_CPU2_SEPARATOR) {
        sec_group = 1;
      } else if (sec_off == IWL_PAGING_SEPARATOR) {
        sec_group = 2;
      } else if (sec_len > 0 && sec_len <= 1024U * 1024U) {
        uint32_t sec_phys = 0;
        uint8_t *sec_dma = (uint8_t *)kmalloc_ap(sec_len, &sec_phys);
        if (sec_dma && sec_phys != 0) {
          memcpy(sec_dma, sec_data, sec_len);
          wifi_clflush_range(sec_dma, sec_len);
          if (sec_group == 0 && lmac_idx < IWL_MAX_DRAM_ENTRY) {
            scratch->dram.lmac_img[lmac_idx++] = (uint64_t)sec_phys;
          } else if (sec_group == 1 && umac_idx < IWL_MAX_DRAM_ENTRY) {
            scratch->dram.umac_img[umac_idx++] = (uint64_t)sec_phys;
          } else if (sec_group == 2 && paging_idx < IWL_MAX_DRAM_ENTRY) {
            scratch->dram.virtual_img[paging_idx++] = (uint64_t)sec_phys;
          }
        }
      }
    }
    off += (tlv->length + 3U) & ~3U;
  }

  /* Populate iwl_prph_scratch (ctxt-info-v2.c:153-184) */
  scratch->ctrl_cfg.version.mac_id = (uint16_t)g_wifi_info.csr_hw_rev;
  scratch->ctrl_cfg.version.version = 0;
  scratch->ctrl_cfg.version.size = (uint16_t)(sizeof(iwl_prph_scratch_t) / 4U);
  scratch->ctrl_cfg.version.reserved = 0;
  scratch->ctrl_cfg.control.control_flags =
      0x00000002U /* IWL_PRPH_SCRATCH_IMR_DEBUG_EN (BIT(1), cfg/ax210.c:114) */ |
      0x00010000U /* IWL_PRPH_SCRATCH_RB_SIZE_4K (BIT(16)) */ |
      0x00020000U /* IWL_PRPH_SCRATCH_MTR_MODE (BIT(17)) */ |
      0x000C0000U /* IWL_PRPH_MTR_FORMAT_256B */;
  scratch->ctrl_cfg.rbd_cfg.free_rbd_addr = (uint64_t)rbd_phys;

  /* Populate exact iwl_context_info_v2 (ctxt-info-v2.c:225-260) */
  ctxt->version = 2;
  ctxt->size = (uint16_t)(sizeof(iwl_context_info_v2_t) / 4U);
  ctxt->prph_info_base_addr = (uint64_t)info_phys;
  ctxt->cr_head_idx_arr_base_addr = (uint64_t)rb_stts_phys;
  ctxt->tr_tail_idx_arr_base_addr = (uint64_t)info_phys + 2048ULL;
  ctxt->cr_tail_idx_arr_base_addr = (uint64_t)info_phys + 3072ULL;
  ctxt->mtr_base_addr = (uint64_t)mtr_phys;
  ctxt->mcr_base_addr = (uint64_t)mcr_phys;
  ctxt->mtr_size = 2; /* TFD_QUEUE_CB_SIZE(32) = ilog2(32) - 3 */
  ctxt->mcr_size = 6; /* RX_QUEUE_CB_SIZE(64) = ilog2(64) */
  ctxt->prph_scratch_base_addr = (uint64_t)scratch_phys;
  ctxt->prph_scratch_size =
      (uint32_t)(sizeof(iwl_prph_scratch_t) - sizeof(scratch->fseq_img));

  wifi_clflush_range(ctxt, 4096);
  wifi_clflush_range(scratch, 4096);
  wifi_clflush_range(info, 4096);
  wifi_clflush_range(mtr, 8192);
  wifi_clflush_range(mcr, 4096);
  wifi_clflush_range(rbd, 4096);
  wifi_clflush_range(rb_stts, 4096);
  wifi_clflush_range(iml_dma, iml_len);

  g_mtr_ring = (iwl_tfh_tfd_t *)mtr;
  g_rbd_ring = (iwl_rx_transfer_desc_t *)rbd;
  g_rb_stts = (volatile iwl_rb_status_t *)rb_stts;

  /* Enable PCI Bus Master only when DMA bootstrap is actually ready */
  pci_enable_bus_master(g_wifi_info.bus, g_wifi_info.device,
                        g_wifi_info.function, 0, 1);

  g_wifi_info.fw_lmac_cnt = lmac_idx;
  g_wifi_info.fw_umac_cnt = umac_idx;
  g_wifi_info.fw_paging_cnt = paging_idx;

  /* Safe Gen2/Gen3 NIC activation (trans-gen2.c / trans.c:4356-4369) */
  iwl_write32(IWL_CSR_INT, 0xFFFFFFFFU);
  iwl_write32(IWL_CSR_UCODE_DRV_GP1_CLR, IWL_CSR_UCODE_SW_BIT_RFKILL);
  iwl_write32(IWL_CSR_UCODE_DRV_GP1_CLR, IWL_CSR_UCODE_DRV_GP1_BIT_CMD_BLOCKED);
  iwl_write32(IWL_CSR_GP_CNTRL,
              iwl_read32(IWL_CSR_GP_CNTRL) | IWL_GP_CNTRL_REG_FLAG_INIT_DONE);

  uint64_t t_clk = get_timer_ms_hires();
  int clk_ready = 0;
  while ((get_timer_ms_hires() - t_clk) < 25ULL) {
    if (iwl_read32(IWL_CSR_GP_CNTRL) & IWL_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY) {
      clk_ready = 1;
      break;
    }
    for (volatile int d = 0; d < 1000; d++)
      __asm__ volatile("pause");
  }
  g_wifi_info.csr_gp_cntrl_after = iwl_read32(IWL_CSR_GP_CNTRL);
  if (!clk_ready) {
    wifi_set_stage("CLK_TIMEOUT");
    print_serial("WIFI: MAC clock ready timeout (non-fatal)\n");
    return -1;
  }

  /* Enable ALIVE + FH_RX interrupt causes and kick Context-Info v2 */
  iwl_write32(IWL_CSR_MAC_SHADOW_REG_CTRL,
              iwl_read32(IWL_CSR_MAC_SHADOW_REG_CTRL) | 0x800FFFFFU);
  iwl_write32(IWL_CSR_INT, 0xFFFFFFFFU);
  iwl_write32(IWL_CSR_INT_MASK, IWL_CSR_INT_BIT_ALIVE | IWL_CSR_INT_BIT_FH_RX);
  iwl_write64(IWL_CSR_CTXT_INFO_ADDR, (uint64_t)ctxt_phys);
  iwl_write64(IWL_CSR_IML_DATA_ADDR, (uint64_t)iml_phys);
  iwl_write32(IWL_CSR_IML_SIZE_ADDR, iml_len);
  iwl_write32(IWL_CSR_CTXT_INFO_BOOT_CTRL,
              iwl_read32(IWL_CSR_CTXT_INFO_BOOT_CTRL) | IWL_AUTO_FUNC_BOOT_ENA);
  iwl_write_umac_prph(IWL_UREG_CPU_INIT_RUN, 1U);

  /* Bounded 500ms poll for true ALIVE / FH_RX interrupt (ack WAKEUP etc.) */
  uint32_t seen_int = 0;
  uint64_t t0 = get_timer_ms_hires();
  while ((get_timer_ms_hires() - t0) < 500ULL) {
    uint32_t intr = iwl_read32(IWL_CSR_INT);
    if (intr != 0 && intr != 0xFFFFFFFFU) {
      seen_int |= intr;
      iwl_write32(IWL_CSR_INT, intr);
      if (intr & ((1U << 29) | (1U << 25))) { /* HW_ERR | SW_ERR */
        g_wifi_info.csr_int_status = seen_int;
        g_wifi_info.csr_boot_ctrl = iwl_read32(IWL_CSR_CTXT_INFO_BOOT_CTRL);
        g_wifi_info.csr_gp_cntrl_after = iwl_read32(IWL_CSR_GP_CNTRL);
        wifi_set_stage("FW_ERR");
        print_serial("WIFI: Firmware boot error interrupt!\n");
        return -1;
      }
      if (intr & (IWL_CSR_INT_BIT_ALIVE | IWL_CSR_INT_BIT_FH_RX)) {
        g_wifi_info.csr_int_status = seen_int;
        g_wifi_info.csr_boot_ctrl = iwl_read32(IWL_CSR_CTXT_INFO_BOOT_CTRL);
        g_wifi_info.csr_gp_cntrl_after = iwl_read32(IWL_CSR_GP_CNTRL);
        g_wifi_info.fw_alive = 1;
        wifi_set_stage("ALIVE");
        print_serial("WIFI: Firmware ALIVE interrupt received!\n");

        /* Phase 2A: Read MAC from CSR + restock RFH Q0 + read-only NVM_GET_INFO
         */
        wifi_read_mac_from_csr();
        if (iwl_rfh_restock_init() == 0) {
          uint64_t tr = get_timer_ms_hires();
          while ((get_timer_ms_hires() - tr) < 60ULL &&
                 !g_wifi_info.alive_rx_ok) {
            wifi_poll();
            for (volatile int d = 0; d < 2000; d++)
              __asm__ volatile("pause");
          }
          uint32_t nvm_req = 0;
          uint8_t nvm_rsp[64];
          uint32_t nvm_rlen = 0;
          if (wifi_send_cmd_sync(IWL_CMD_GROUP_REG_NVM, IWL_CMD_NVM_GET_INFO,
                                 &nvm_req, sizeof(nvm_req), nvm_rsp, &nvm_rlen,
                                 sizeof(nvm_rsp)) == 0 &&
              nvm_rlen >= sizeof(iwl_nvm_get_info_general_t)) {
            const iwl_nvm_get_info_general_t *gen =
                (const iwl_nvm_get_info_general_t *)nvm_rsp;
            g_wifi_info.nvm_ok = 1;
            g_wifi_info.nvm_version = gen->nvm_version;
          }
          wifi_run_init_phy_calib();
          wifi_configure_scan_pre();
        }
        return 0;
      }
    }
    for (volatile int d = 0; d < 5000; d++)
      __asm__ volatile("pause");
  }

  g_wifi_info.csr_int_status = seen_int;
  g_wifi_info.csr_boot_ctrl = iwl_read32(IWL_CSR_CTXT_INFO_BOOT_CTRL);
  g_wifi_info.csr_gp_cntrl_after = iwl_read32(IWL_CSR_GP_CNTRL);
  wifi_set_stage("BOOT_TIMEOUT");
  print_serial("WIFI: Firmware bootstrap timed out (non-fatal)\n");
  return -1;
}

void wifi_init(void) {
  if (!g_wifi_info.detected || !g_wifi_info.bar0_mapped ||
      g_wifi_info.fw_filename[0] == '\0') {
    print_serial("WIFI: No Intel BAR0 Wi-Fi device ready.\n");
    return;
  }

  if (g_wifi_info.rf_killed) {
    wifi_set_stage("RF_KILLED");
    print_serial("WIFI: Hardware RF-Kill switch is active.\n");
    return;
  }

  int fd = vfs_open(g_wifi_info.fw_filename, O_RDONLY);
  if (fd < 0) {
    fd = vfs_open("/iwlsohr.uco", O_RDONLY);
    if (fd >= 0) {
      strncpy(g_wifi_info.fw_filename, "/iwlsohr.uco",
              sizeof(g_wifi_info.fw_filename) - 1);
      g_wifi_info.fw_filename[sizeof(g_wifi_info.fw_filename) - 1] = '\0';
    }
  }
  if (fd < 0) {
    wifi_set_stage("NOT_FOUND");
    print_serial("WIFI: Firmware file not bundled yet: ");
    print_serial(g_wifi_info.fw_filename);
    print_serial("\n");
    return;
  }

  uint64_t fsize = vfs_lseek(fd, 0, SEEK_END);
  vfs_lseek(fd, 0, SEEK_SET);
  if (fsize == 0 || fsize > 8ULL * 1024ULL * 1024ULL) {
    vfs_close(fd);
    return;
  }

  uint32_t sz = (uint32_t)fsize;
  uint8_t *fw_buf = (uint8_t *)kmalloc(sz);
  if (!fw_buf) {
    vfs_close(fd);
    return;
  }

  uint32_t total = 0;
  while (total < sz) {
    int rd = vfs_read(fd, fw_buf + total, sz - total);
    if (rd <= 0)
      break;
    total += (uint32_t)rd;
  }
  vfs_close(fd);

  if (total == sz) {
    g_wifi_info.fw_found = 1;
    g_wifi_info.fw_size = total;
    iwl_try_boot_ucode(fw_buf, total);
  } else {
    wifi_set_stage("SHORT_READ");
  }
  kfree(fw_buf);
}

typedef struct {
  iwl_tfh_tfd_t *tfdq;
  uint32_t tfdq_phys;
  uint16_t *bc_tbl;
  uint32_t bc_phys;
  uint8_t *bufs;
  uint32_t bufs_phys;
  uint16_t qid;
  uint16_t wr_idx;
  uint16_t init_flags;
  uint16_t init_wp;
  int ready;
} wifi_txq_t;

static wifi_txq_t g_aux_txq;
static wifi_txq_t g_data_txq;
static wifi_txq_t g_mgmt_txq;
static int g_phy_ctx_added = 0;

static int wifi_alloc_txq(wifi_txq_t *q, uint32_t sta_mask, uint8_t tid) {
  if (q->ready)
    return 0;
  /* AX210-family (7A70) cfg/ax210.c:49: min_txq_size = 128 -> 128 * 256B =
   * 32768B */
  q->tfdq = (iwl_tfh_tfd_t *)kmalloc_ap(128 * 256, &q->tfdq_phys);
  q->bc_tbl = (uint16_t *)kmalloc_ap(4096, &q->bc_phys);
  q->bufs = (uint8_t *)kmalloc_ap(32 * 2048, &q->bufs_phys);
  if (!q->tfdq || !q->bc_tbl || !q->bufs)
    return -11;
  memset(q->tfdq, 0, 128 * 256);
  memset(q->bc_tbl, 0, 4096);
  memset(q->bufs, 0, 32 * 2048);
  wifi_clflush_range(q->tfdq, 128 * 256);
  wifi_clflush_range(q->bc_tbl, 4096);
  wifi_clflush_range(q->bufs, 32 * 2048);

  iwl_scd_queue_cfg_cmd_t scd;
  memset(&scd, 0, sizeof(scd));
  scd.operation = 0U; /* IWL_SCD_QUEUE_ADD */
  scd.sta_mask = sta_mask;
  scd.tid = tid;
  scd.flags = 0U;
  scd.cb_size = 4U; /* TFD_QUEUE_CB_SIZE(128) = ilog2(128) - 3 */
  scd.bc_dram_addr = (uint64_t)q->bc_phys;
  scd.tfdq_dram_addr = (uint64_t)q->tfdq_phys;

  iwl_tx_queue_cfg_rsp_t rsp;
  uint32_t rlen = 0;
  memset(&rsp, 0, sizeof(rsp));
  int cmd_rc = wifi_send_cmd_sync_ver(
      IWL_CMD_GROUP_DATA_PATH, IWL_CMD_SCD_QUEUE_CFG, 3, &scd, sizeof(scd),
      (uint8_t *)&rsp, &rlen, sizeof(rsp));
  klog_printf("[WIFI] TXQ_ALLOC sta=0x%x tid=%u rc=%d rlen=%u qid=%u wp=%u fl=0x%x\n",
              sta_mask, tid, cmd_rc, rlen, rsp.queue_number, rsp.write_pointer,
              rsp.flags);
  if (cmd_rc != 0)
    return -13;
  if (rlen < sizeof(rsp))
    return -(100 + (int)rlen);
  q->qid = rsp.queue_number;
  q->init_flags = rsp.flags;
  q->init_wp = rsp.write_pointer;
  q->wr_idx = (uint16_t)(rsp.write_pointer & 127U);
  q->ready = 1;
  return 0;
}

static int wifi_send_tlc_config(uint8_t sta_id, uint8_t channel) {
  iwl_tlc_config_cmd_v4_t tlc;
  memset(&tlc, 0, sizeof(tlc));
  tlc.sta_id = sta_id;
  tlc.max_ch_width = 0U; /* IWL_TLC_MNG_CH_WIDTH_20MHZ */
  tlc.mode = 0U;         /* IWL_TLC_MNG_MODE_NON_HT */
  tlc.chains = 0x03U;    /* IWL_TLC_MNG_CHAIN_A_MSK | CHAIN_B_MSK */
  /* 2.4 GHz: CCK (bits 0..3) + OFDM (bits 4..11) = 0x0FFF; 5 GHz: OFDM = 0x0FF0
   */
  tlc.non_ht_rates = (channel > 14U) ? 0x0FF0U : 0x0FFFU;
  return wifi_send_cmd_sync_ver(IWL_CMD_GROUP_DATA_PATH, IWL_CMD_TLC_MNG_CONFIG,
                                4, &tlc, sizeof(tlc), 0, 0, 0);
}

static int wifi_alloc_data_txq(void) {
  /* Linux mld/tx.c: mgmt frames use IWL_MGMT_TID (15), data uses tid 0. */
  strncpy(g_wifi_info.conn_diag, "MGMT_TXQ", 47);
  int rc = wifi_alloc_txq(&g_mgmt_txq, 1U, 15U);
  if (rc != 0)
    return rc;
  strncpy(g_wifi_info.conn_diag, "DATA_TXQ", 47);
  return wifi_alloc_txq(&g_data_txq, 1U, 0U);
}

static int wifi_send_tx_frame_opt(uint8_t sta_id, const uint8_t *frame,
                                  uint16_t len, int force_no_enc) {
  if (!g_wifi_info.fw_alive || !g_rings_ready || !frame || len < 24U ||
      len > 1800U)
    return -1;

  uint8_t ftype = (uint8_t)((frame[0] >> 2) & 0x3U);
  uint8_t fsub = (uint8_t)((frame[0] >> 4) & 0xFU);
  uint16_t mac_hdr_len = 24U;
  if (ftype == 2U && (fsub & 0x8U))
    mac_hdr_len = 26U;
  if (len < mac_hdr_len)
    return -1;
  uint16_t pad2 = (mac_hdr_len & 3U) ? 2U : 0U;

  wifi_txq_t *q =
      (sta_id == 1U)
          ? &g_aux_txq
          : ((ftype == 0U && g_mgmt_txq.ready) ? &g_mgmt_txq : &g_data_txq);
  if (!q->ready)
    return -1;

  uint16_t slot = (uint16_t)(q->wr_idx & 127U);
  uint8_t *slot_buf = q->bufs + ((uint32_t)(slot & 31U) * 2048U);
  uint32_t slot_phys = q->bufs_phys + ((uint32_t)(slot & 31U) * 2048U);

  uint32_t hdr_sz = 4U; /* iwl_cmd_header_t */
  uint32_t total = hdr_sz + (uint32_t)sizeof(iwl_tx_cmd_gen3_t) + len + pad2;
  memset(slot_buf, 0, total);
  slot_buf[0] = IWL_CMD_TX;
  slot_buf[1] = IWL_CMD_GROUP_LEGACY;
  uint16_t seq = (uint16_t)(((q->qid & 0x7FU) << 8) | (slot & 0xFFU));
  slot_buf[2] = (uint8_t)(seq & 0xFFU);
  slot_buf[3] = (uint8_t)(seq >> 8);

  iwl_tx_cmd_gen3_t *tx = (iwl_tx_cmd_gen3_t *)(slot_buf + hdr_sz);
  tx->len = len;
  /* Linux mld/tx.c: offload_assist carries MAC header length in words (bit 8)
   * and TX_CMD_OFFLD_PAD (bit 13) when 2-byte alignment padding is inserted. */
  tx->offload_assist =
      (uint32_t)(((mac_hdr_len / 2U) << 8) | (pad2 ? (1U << 13) : 0U));
  uint16_t enc_dis =
      (force_no_enc || !g_wpa2_keys_installed) ? (uint16_t)(1U << 1) : 0U;
  if (sta_id == 1U) {
    tx->flags = (uint16_t)((1U << 0) | enc_dis | (1U << 2));
    tx->rate_n_flags =
        (1U << 14) | ((g_wifi_info.conn_channel > 14) ? (1U << 8) : 0U);
  } else {
    /* Linux mld/tx.c & mvm/tx.c: when sta is registered, do not set
     * IWL_TX_FLAGS_CMD_RATE; use HIGH_PRI for mgmt/pre-auth and rate=0. */
    uint16_t high_pri =
        (ftype == 0U || !g_wpa2_keys_installed) ? (uint16_t)(1U << 2) : 0U;
    tx->flags = (uint16_t)(enc_dis | high_pri);
    tx->rate_n_flags = 0U;
  }
  memcpy(tx->payload, frame, mac_hdr_len);
  if (len > mac_hdr_len)
    memcpy(tx->payload + mac_hdr_len + pad2, frame + mac_hdr_len,
           len - mac_hdr_len);
  wifi_clflush_range(slot_buf, total);

  /* AX210-family (7A70): bc_tbl entry is byte count (len | num_fetch_chunks <<
   * 14). */
  q->bc_tbl[slot] = (uint16_t)(len & 0x3FFFU);
  wifi_clflush_range(&q->bc_tbl[slot], sizeof(uint16_t));

  /* Linux tx-gen2.c:418-450: TB0=20B, TB1=remainder of TX_CMD+MAC_HDR, TB2=body */
  uint32_t tb1_len =
      hdr_sz + (uint32_t)sizeof(iwl_tx_cmd_gen3_t) + mac_hdr_len + pad2 - 20U;
  uint32_t tb2_len = (len > mac_hdr_len) ? (uint32_t)(len - mac_hdr_len) : 0U;

  iwl_tfh_tfd_t *tfd = &q->tfdq[slot];
  memset(tfd, 0, sizeof(*tfd));
  if (tb2_len > 0U) {
    tfd->num_tbs = 3U;
    tfd->tbs[0].tb_len = 20U;
    tfd->tbs[0].addr = (uint64_t)slot_phys;
    tfd->tbs[1].tb_len = (uint16_t)tb1_len;
    tfd->tbs[1].addr = (uint64_t)(slot_phys + 20U);
    tfd->tbs[2].tb_len = (uint16_t)tb2_len;
    tfd->tbs[2].addr = (uint64_t)(slot_phys + 20U + tb1_len);
  } else {
    tfd->num_tbs = 2U;
    tfd->tbs[0].tb_len = 20U;
    tfd->tbs[0].addr = (uint64_t)slot_phys;
    tfd->tbs[1].tb_len = (uint16_t)(total - 20U);
    tfd->tbs[1].addr = (uint64_t)(slot_phys + 20U);
  }
  wifi_clflush_range(tfd, sizeof(*tfd));

  g_wifi_info.dbg_tx_info =
      (uint32_t)tfd->tbs[0].tb_len | ((uint32_t)tfd->tbs[1].tb_len << 8) |
      ((uint32_t)tfd->tbs[2].tb_len << 16) | ((uint32_t)tfd->num_tbs << 24);
  g_wifi_info.dbg_tx_info2 =
      (uint32_t)q->bc_tbl[slot] | ((uint32_t)tx->flags << 16);

  klog_printf("[WIFI] TX_FRAME sta=%u qid=%u slot=%u len=%u pad=%u fl=0x%x off=0x%x\n",
              sta_id, q->qid, slot, len, pad2, tx->flags, tx->offload_assist);

  q->wr_idx = (uint16_t)((slot + 1U) & 127U);
  iwl_write32(IWL_HBUS_TARG_WRPTR,
              (uint32_t)q->wr_idx | ((uint32_t)q->qid << 16));
  return 0;
}

static int wifi_send_tx_frame(uint8_t sta_id, const uint8_t *frame,
                              uint16_t len) {
  return wifi_send_tx_frame_opt(sta_id, frame, len, 0);
}

static int wifi_send_80211_auth(const uint8_t *bssid) {
  uint8_t frame[30];
  memset(frame, 0, sizeof(frame));
  /* Frame Control: Management (0), Auth (11 -> 0xB0) */
  frame[0] = 0xB0;
  frame[1] = 0x00;
  /* Duration */
  frame[2] = 0x3A;
  frame[3] = 0x01;
  /* DA = BSSID */
  memcpy(frame + 4, bssid, 6);
  /* SA = our MAC */
  memcpy(frame + 10, g_wifi_info.mac_addr, 6);
  /* BSSID */
  memcpy(frame + 16, bssid, 6);
  /* Seq Ctrl */
  uint16_t seq = (uint16_t)((g_tx_seq_num++ & 0x0FFFU) << 4);
  frame[22] = (uint8_t)(seq & 0xFF);
  frame[23] = (uint8_t)(seq >> 8);
  /* Auth Algo: Open System (0), Seq: 1, Status: 0 */
  frame[24] = 0x00;
  frame[25] = 0x00;
  frame[26] = 0x01;
  frame[27] = 0x00;
  frame[28] = 0x00;
  frame[29] = 0x00;
  return wifi_send_tx_frame(0U, frame, sizeof(frame));
}

static int wifi_send_80211_assoc(const uint8_t *bssid, const char *ssid) {
  uint8_t frame[128];
  memset(frame, 0, sizeof(frame));
  /* Frame Control: Management (0), Assoc Req (0 -> 0x00) */
  frame[0] = 0x00;
  frame[1] = 0x00;
  frame[2] = 0x3A;
  frame[3] = 0x01;
  memcpy(frame + 4, bssid, 6);
  memcpy(frame + 10, g_wifi_info.mac_addr, 6);
  memcpy(frame + 16, bssid, 6);
  uint16_t seq = (uint16_t)((g_tx_seq_num++ & 0x0FFFU) << 4);
  frame[22] = (uint8_t)(seq & 0xFF);
  frame[23] = (uint8_t)(seq >> 8);
  /* Capability Info: ESS (0x0001) | Short Preamble (0x0020) */
  frame[24] = 0x21;
  frame[25] = 0x00;
  /* Listen Interval: 10 */
  frame[26] = 0x0A;
  frame[27] = 0x00;
  uint16_t pos = 28;
  /* SSID IE (0) */
  uint8_t slen = 0;
  while (ssid[slen] && slen < 32)
    slen++;
  frame[pos++] = 0;
  frame[pos++] = slen;
  memcpy(frame + pos, ssid, slen);
  pos += slen;
  /* Supported Rates IE (1): 1, 2, 5.5, 11 Mbps */
  frame[pos++] = 1;
  frame[pos++] = 4;
  frame[pos++] = 0x82;
  frame[pos++] = 0x84;
  frame[pos++] = 0x8B;
  frame[pos++] = 0x96;
  if (g_conn_is_wpa2) {
    static const uint8_t rsn[22] = {
        0x30, 0x14, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, 0x01, 0x00, 0x00,
        0x0F, 0xAC, 0x04, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02, 0x00, 0x00};
    memcpy(frame + pos, rsn, sizeof(rsn));
    pos += sizeof(rsn);
  }
  return wifi_send_tx_frame(0U, frame, pos);
}

int wifi_connect(const char *ssid, const char *password) {
  if (!g_wifi_info.fw_alive || !g_rings_ready || !ssid || !ssid[0])
    return -1;
  wifi_ap_info_t aps[IWL_MAX_SCAN_APS];
  int n_aps = wifi_get_scan_results(aps, IWL_MAX_SCAN_APS);
  int found = -1;
  for (int i = 0; i < n_aps; i++) {
    if (aps[i].valid && strcmp(aps[i].ssid, ssid) == 0) {
      found = i;
      break;
    }
  }
  if (found < 0) {
    g_wifi_info.conn_state = -1;
    g_wifi_info.conn_err = -2;
    return -1;
  }

  g_conn_is_wpa2 = aps[found].is_wpa2 ? 1 : 0;
  g_wpa2_keys_installed = 0;
  g_pending_eapol_len = 0;
  g_pending_eapol_keys_ready = 0;
  if (g_conn_is_wpa2) {
    if (!password || !password[0]) {
      g_wifi_info.conn_state = -1;
      g_wifi_info.conn_err = -3;
      return -1;
    }
    wpa2_init(&g_wpa2, ssid, password, aps[found].bssid, g_wifi_info.mac_addr);
  }

  g_wifi_info.conn_state = 1; /* AUTH */
  g_wifi_info.conn_err = 0;
  g_wifi_info.conn_channel = aps[found].channel;
  memcpy(g_wifi_info.conn_bssid, aps[found].bssid, 6);
  strncpy(g_wifi_info.conn_ssid, ssid, 32);
  g_wifi_info.conn_ssid[32] = '\0';
  g_conn_start_ms = get_timer_ms_hires();
  strncpy(g_wifi_info.conn_diag, "PHY_CTX", 47);

  /* 1. PHY_CONTEXT_CMD (0x00/0x08) ADD or MODIFY */
  iwl_phy_context_cmd_t phy;
  memset(&phy, 0, sizeof(phy));
  phy.id_and_color = 0U;
  phy.action =
      g_phy_ctx_added ? 2U : 1U; /* MODIFY if already added, else ADD */
  phy.ci.channel = g_wifi_info.conn_channel;
  phy.ci.band =
      (g_wifi_info.conn_channel > 14) ? 0U : 1U; /* 0=5GHz, 1=2.4GHz */
  phy.ci.width = 0U;                             /* 20 MHz */
  /* Linux mvm/phy-ctxt.c:102-106: valid_rx_ant (A|B=0x3) | idle_cnt(2)<<4 |
   * active_cnt(2)<<8 */
  phy.rxchain_info = 0x223U;
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_LONG, IWL_CMD_PHY_CONTEXT, 4, &phy,
                             sizeof(phy), 0, 0, 0) != 0) {
    wifi_capture_fw_err_tables();
    g_wifi_info.conn_state = -1;
    g_wifi_info.conn_err = -10;
    strncpy(g_wifi_info.conn_diag, "PHY_CTX_ERR", 47);
    return -1;
  }
  g_phy_ctx_added = 1;

  /* Linux mvm/phy-ctxt.c:155-194 -> RLC_CONFIG_CMD (0x05/0x08, ver 2) */
  struct {
    uint32_t phy_id;
    uint32_t rx_chain_info;
    uint32_t rlc_reserved;
    uint32_t chain_a_sad_mode;
    uint32_t chain_b_sad_mode;
    uint32_t sad_mac_id;
    uint32_t sad_reserved;
    uint8_t flags;
    uint8_t reserved[3];
  } __attribute__((packed)) rlc;
  memset(&rlc, 0, sizeof(rlc));
  rlc.phy_id = 0U;
  rlc.rx_chain_info = 0x2806U; /* valid=0x3<<1 | cnt=2<<10 | mimo_cnt=2<<12 */
  wifi_send_cmd_sync_ver(IWL_CMD_GROUP_DATA_PATH, IWL_CMD_RLC_CONFIG, 2,
                         &rlc, sizeof(rlc), 0, 0, 0);

  /* 2. LINK_CONFIG_CMD (0x03/0x09, ver 2) MODIFY: bind phy_id=0 + RATES_INFO |
   * QOS_PARAMS (0x0A), then ACTIVE (0x01) */
  strncpy(g_wifi_info.conn_diag, "LINK_RATE", 47);
  iwl_link_config_cmd_v2_t lnk;
  memset(&lnk, 0, sizeof(lnk));
  lnk.action = 2U; /* MODIFY */
  lnk.link_id = 0U;
  lnk.mac_id = 0U;
  lnk.phy_id = 0U;
  lnk.modify_mask = 0x5AU; /* RATES_INFO | QOS_PARAMS | BEACON_TIMING | BSS_COLOR_DIS */
  lnk.active = 0U;
  lnk.cck_rates = 0x0FU;  /* 1, 2, 5.5, 11 Mbps */
  lnk.ofdm_rates = 0xFFU; /* 6..54 Mbps */
  lnk.cck_short_preamble = 1U;
  lnk.short_slot = 1U;
  lnk.qos_flags = 0x01U; /* MAC_QOS_FLG_UPDATE_EDCA */
  lnk.ac[0].cw_min = 15U;
  lnk.ac[0].cw_max = 1023U;
  lnk.ac[0].aifsn = 7U;
  lnk.ac[0].fifos_mask = (1U << 1);
  lnk.ac[0].edca_txop = 0U;
  lnk.ac[1].cw_min = 15U;
  lnk.ac[1].cw_max = 1023U;
  lnk.ac[1].aifsn = 3U;
  lnk.ac[1].fifos_mask = (1U << 2);
  lnk.ac[1].edca_txop = 0U;
  lnk.ac[2].cw_min = 7U;
  lnk.ac[2].cw_max = 15U;
  lnk.ac[2].aifsn = 2U;
  lnk.ac[2].fifos_mask = (1U << 3);
  lnk.ac[2].edca_txop = 94U * 32U;
  lnk.ac[3].cw_min = 3U;
  lnk.ac[3].cw_max = 7U;
  lnk.ac[3].aifsn = 2U;
  lnk.ac[3].fifos_mask = (1U << 4);
  lnk.ac[3].edca_txop = 47U * 32U;
  lnk.bi = 100U;
  lnk.dtim_interval = 100U;
  lnk.flags = 0x01U; /* LINK_FLG_BSS_COLOR_DIS (BIT 0) */
  lnk.flags_mask = 0x01U;
  memcpy(lnk.local_link_addr, g_wifi_info.mac_addr, 6);
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_MAC_CONF, IWL_CMD_LINK_CONFIG, 2,
                             &lnk, sizeof(lnk), 0, 0, 0) != 0) {
    wifi_capture_fw_err_tables();
    g_wifi_info.conn_state = -1;
    g_wifi_info.conn_err = -11;
    strncpy(g_wifi_info.conn_diag, "LINK_RATE_ERR", 47);
    return -1;
  }
  strncpy(g_wifi_info.conn_diag, "LINK_CFG", 47);
  lnk.modify_mask = 0x01U; /* LINK_CONTEXT_MODIFY_ACTIVE */
  lnk.active = 1U;
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_MAC_CONF, IWL_CMD_LINK_CONFIG, 2,
                             &lnk, sizeof(lnk), 0, 0, 0) != 0) {
    wifi_capture_fw_err_tables();
    g_wifi_info.conn_state = -1;
    g_wifi_info.conn_err = -11;
    strncpy(g_wifi_info.conn_diag, "LINK_CFG_ERR", 47);
    return -1;
  }

  /* Linux mvm/mld-mac80211.c:317 -> MAC_PM_POWER_TABLE (0x01/0xA9, ver 1) */
  iwl_mac_power_cmd_v2_t mpwr;
  memset(&mpwr, 0, sizeof(mpwr));
  mpwr.id_and_color = 0U;
  mpwr.keep_alive_seconds = 25U;
  uint32_t mpwr_st = 0, mpwr_rlen = 0;
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_LONG, IWL_CMD_MAC_PM_POWER_TABLE, 1,
                             &mpwr, sizeof(mpwr), (uint8_t *)&mpwr_st,
                             &mpwr_rlen, sizeof(mpwr_st)) != 0)
    g_wifi_info.dbg_cmd_mask |= (1U << 1);
  else if (mpwr_rlen >= 4U && mpwr_st != 0U)
    g_wifi_info.dbg_cmd_mask |= (1U << 17);

  /* Linux trace 317.303909: REDUCE_TX_POWER_CMD (0x01/0x9F, ver 5) */
  iwl_dev_tx_power_cmd_v5_t tpwr;
  memset(&tpwr, 0, sizeof(tpwr));
  tpwr.set_mode = 0U; /* IWL_TX_POWER_MODE_SET_LINK */
  tpwr.link_id = 0U;
  tpwr.pwr_restriction = 0x7FFFU;
  tpwr.dev_24 = 0x7FFFU;
  tpwr.dev_52_low = 0x7FFFU;
  tpwr.dev_52_high = 0x7FFFU;
  for (int c = 0; c < 2; c++)
    for (int sb = 0; sb < 5; sb++)
      tpwr.per_chain[0][c][sb] = 0x7FFFU;
  uint32_t tpwr_st = 0, tpwr_rlen = 0;
  if (wifi_send_cmd_sync_ver(IWL_CMD_GROUP_LONG, IWL_CMD_REDUCE_TX_POWER, 5,
                             &tpwr, sizeof(tpwr), (uint8_t *)&tpwr_st,
                             &tpwr_rlen, sizeof(tpwr_st)) != 0)
    g_wifi_info.dbg_cmd_mask |= (1U << 3);
  else if (tpwr_rlen >= 4U && tpwr_st != 0U)
    g_wifi_info.dbg_cmd_mask |= (1U << 19);

  /* 3. Register AP Peer STA (STA_CONFIG_CMD 0x03/0x0A) + TX queue (sta_mask=1,
   * tid=0) */
  strncpy(g_wifi_info.conn_diag, "AP_STA", 47);
  iwl_sta_cfg_cmd_t sta;
  memset(&sta, 0, sizeof(sta));
  sta.sta_id = 0U;
  sta.link_id = 0U;
  memcpy(sta.peer_mld_address, g_wifi_info.conn_bssid, 6);
  memcpy(sta.peer_link_address, g_wifi_info.conn_bssid, 6);
  sta.station_type = 0U; /* STATION_TYPE_PEER */
  sta.mfp = 1U;          /* mld/sta.c:443-444: MFP enabled before authorized */
  if (wifi_send_cmd_sync(IWL_CMD_GROUP_MAC_CONF, IWL_CMD_STA_CONFIG, &sta,
                         sizeof(sta), 0, 0, 0) != 0) {
    g_wifi_info.conn_state = -1;
    g_wifi_info.conn_err = -12;
    strncpy(g_wifi_info.conn_diag, "STA_CFG_ERR", 47);
    return -1;
  }
  /* Linux mld/mac80211.c:1683 -> TLC_MNG_CONFIG_CMD (0x05/0x0F, ver 4) */
  strncpy(g_wifi_info.conn_diag, "TLC_CFG", 47);
  if (wifi_send_tlc_config(0U, g_wifi_info.conn_channel) != 0) {
    g_wifi_info.conn_state = -1;
    g_wifi_info.conn_err = -14;
    strncpy(g_wifi_info.conn_diag, "TLC_CFG_ERR", 47);
    return -1;
  }

  /* 4. SESSION_PROTECTION_CMD (0x03/0x05, ver 2) ADD + wait for NOTIF */
  strncpy(g_wifi_info.conn_diag, "SESS_PROT", 47);
  g_session_prot_started = 0;
  iwl_session_prot_cmd_v2_t sp;
  memset(&sp, 0, sizeof(sp));
  sp.id_and_color = 0U;
  sp.action = 1U;  /* ADD */
  sp.conf_id = 0U; /* SESSION_PROTECT_CONF_ASSOC */
  sp.duration_tu = 4000U;
  sp.repetition_count = 1U;
  sp.interval = 0U;
  int sp_rc =
      wifi_send_cmd_sync_ver(IWL_CMD_GROUP_MAC_CONF, IWL_CMD_SESSION_PROTECTION,
                             2, &sp, sizeof(sp), 0, 0, 0);
  uint64_t t_sp = get_timer_ms_hires();
  while (!g_session_prot_started && (get_timer_ms_hires() - t_sp) < 1500ULL) {
    wifi_poll();
    for (volatile int d = 0; d < 2000; d++)
      __asm__ volatile("pause");
  }
  wifi_capture_fw_err_tables();
  if (g_wifi_info.lmac_err_id != 0U || g_wifi_info.umac_err_id != 0U) {
    g_wifi_info.conn_state = -1;
    g_wifi_info.conn_err = -16;
    strncpy(g_wifi_info.conn_diag, "SP_CRASH", 47);
    return -1;
  }

  /* Linux trace 317.307206: allocate TXQ right after SESSION_PROTECTION */
  strncpy(g_wifi_info.conn_diag, "DATA_TXQ", 47);
  int txq_rc = wifi_alloc_data_txq();
  if (txq_rc != 0) {
    g_wifi_info.conn_state = -1;
    g_wifi_info.conn_err = txq_rc;
    strncpy(g_wifi_info.conn_diag, "TXQ_ERR", 47);
    return -1;
  }

  /* 5. Send 802.11 Auth on MGMT TX queue (sta_id=0, q=1, tid=15) */
  {
    wifi_txq_t *aq = g_mgmt_txq.ready ? &g_mgmt_txq : &g_data_txq;
    uint16_t qid = aq->qid;
    uint16_t wp = aq->init_wp;
    uint16_t fl = aq->init_flags;
    char *p = g_wifi_info.conn_diag;
    const char *pfx = "AUTH_TX q=";
    while (*pfx)
      *p++ = *pfx++;
    if (qid >= 10U)
      *p++ = (char)('0' + (qid / 10U) % 10U);
    *p++ = (char)('0' + (qid % 10U));
    *p++ = ' ';
    *p++ = 'w';
    *p++ = '=';
    if (wp >= 10U)
      *p++ = (char)('0' + (wp / 10U) % 10U);
    *p++ = (char)('0' + (wp % 10U));
    *p++ = ' ';
    *p++ = 'f';
    *p++ = '=';
    *p++ = (char)('0' + (fl % 10U));
    *p++ = ' ';
    *p++ = 's';
    *p++ = 'p';
    *p++ = '=';
    *p++ = (sp_rc != 0) ? 'E' : (g_session_prot_started ? '1' : '0');
    *p = '\0';
  }
  g_conn_start_ms = get_timer_ms_hires();
  return wifi_send_80211_auth(g_wifi_info.conn_bssid);
}

void wifi_disconnect(void) {
  if (g_wifi_info.conn_state == 4) {
    iwl_sta_remove_cmd_t rm;
    rm.sta_id = 0U;
    wifi_send_cmd_sync(IWL_CMD_GROUP_MAC_CONF, IWL_CMD_STA_REMOVE, &rm,
                       sizeof(rm), 0, 0, 0);
  }
  g_wifi_info.conn_state = 0;
  g_wifi_info.conn_aid = 0;
  g_wifi_info.conn_ssid[0] = '\0';
  g_conn_is_wpa2 = 0;
  g_wpa2_keys_installed = 0;
}

int wifi_is_connected(void) { return g_wifi_info.conn_state == 4; }

int wifi_tx_eth(const uint8_t *eth_frame, uint16_t len) {
  if (g_wifi_info.conn_state != 4 || !eth_frame || len < 14 || len > 1518)
    return -1;
  uint8_t frame[1600];
  uint16_t pos = 0;
  /* 802.11 Data frame: Type=2, Subtype=0, ToDS=1 (+Protected if WPA2 keys) */
  frame[0] = 0x08;
  frame[1] = g_wpa2_keys_installed ? 0x41 : 0x01;
  frame[2] = 0x00;
  frame[3] = 0x00;
  /* Addr1 = BSSID, Addr2 = SA (us), Addr3 = DA (eth dst) */
  memcpy(frame + 4, g_wifi_info.conn_bssid, 6);
  memcpy(frame + 10, eth_frame + 6, 6);
  memcpy(frame + 16, eth_frame, 6);
  uint16_t seq = (uint16_t)((g_tx_seq_num++ & 0x0FFFU) << 4);
  frame[22] = (uint8_t)(seq & 0xFF);
  frame[23] = (uint8_t)(seq >> 8);
  pos = 24;
  /* LLC/SNAP header: AA AA 03 00 00 00 + EtherType(2) */
  frame[pos++] = 0xAA;
  frame[pos++] = 0xAA;
  frame[pos++] = 0x03;
  frame[pos++] = 0x00;
  frame[pos++] = 0x00;
  frame[pos++] = 0x00;
  frame[pos++] = eth_frame[12];
  frame[pos++] = eth_frame[13];
  uint16_t pay_len = (uint16_t)(len - 14);
  memcpy(frame + pos, eth_frame + 14, pay_len);
  pos += pay_len;
  return wifi_send_tx_frame(0U, frame, pos);
}
