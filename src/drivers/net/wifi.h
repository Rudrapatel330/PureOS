#ifndef WIFI_H
#define WIFI_H

#include "../../kernel/types.h"

typedef struct {
  int detected;
  uint8_t bus;
  uint8_t device;
  uint8_t function;
  uint16_t vendor_id;
  uint16_t device_id;
  uint16_t subsys_vendor_id;
  uint16_t subsys_device_id;
  uint8_t rev_id;

  /* Phase 1A: Read-only BAR0 CSR diagnostics */
  int bar0_mapped;
  uint64_t bar0_phys;
  uint32_t csr_hw_rev;
  uint32_t csr_hw_rf_id;
  uint32_t csr_gp_cntrl;
  int rf_killed; /* 1 if HW RF-Kill switch is asserted */

  /* Phase 1B: Firmware status & diagnostics */
  int fw_found;
  int fw_alive;
  uint32_t fw_size;
  uint32_t fw_lmac_cnt;
  uint32_t fw_umac_cnt;
  uint32_t fw_paging_cnt;
  uint32_t csr_int_status;
  uint32_t csr_boot_ctrl;
  uint32_t csr_gp_cntrl_after;
  uint8_t mac_addr[6];
  int mac_valid;
  int alive_rx_ok;
  int nvm_ok;
  uint16_t nvm_version;
  uint32_t rx_pkt_cnt;
  int scan_cfg_ok;
  int pre_init_mask;
  int scan_running;
  int scan_done;
  int scan_clicks;
  int scan_err;
  uint32_t scan_status;
  uint32_t umac_err_id;
  uint32_t umac_err_pc;
  uint32_t umac_err_data1;
  uint32_t lmac_err_id;
  uint32_t lmac_err_pc;
  uint32_t lmac_err_data1;
  uint32_t lmac_err_data2;
  uint32_t lmac_err_ilink1;
  uint32_t lmac_err_data3;
  uint32_t lmac_err_data4;
  uint32_t dbg_cmd_mask;
  uint32_t dbg_tx_info;
  uint32_t dbg_tx_info2;
  uint32_t dbg_umac_d2;
  uint32_t dbg_umac_d3;
  int ap_count;
  int conn_state; /* 0=DISCONNECTED, 1=AUTH, 2=ASSOC, 4=CONNECTED, -1=FAILED */
  int conn_err;
  uint8_t conn_bssid[6];
  uint8_t conn_channel;
  uint16_t conn_aid;
  char conn_ssid[33];
  char conn_diag[48];
  char fw_stage[48];
  char rf_name[24];
  char fw_filename[64];
  char label[64];
} wifi_pci_info_t;

typedef struct {
  char ssid[33];
  uint8_t bssid[6];
  uint8_t channel;
  int8_t rssi;
  uint8_t is_wpa2;
  uint8_t valid;
} wifi_ap_info_t;

void wifi_init(void);
void wifi_poll(void);
int wifi_start_scan(void);
int wifi_get_scan_results(wifi_ap_info_t *out, int max_aps);
int wifi_connect(const char *ssid, const char *password);
void wifi_disconnect(void);
int wifi_is_connected(void);
int wifi_tx_eth(const uint8_t *eth_frame, uint16_t len);
int wifi_send_cmd_sync(uint8_t group_id, uint8_t cmd_id, const void *payload,
                       uint16_t len, uint8_t *resp_buf, uint32_t *resp_len,
                       uint32_t max_resp);
int wifi_send_cmd_sync_ver(uint8_t group_id, uint8_t cmd_id, uint8_t version,
                           const void *payload, uint16_t len, uint8_t *resp_buf,
                           uint32_t *resp_len, uint32_t max_resp);
void wifi_pci_probe(uint8_t bus, uint8_t device, uint8_t function,
                    uint16_t vendor_id, uint16_t device_id);
const wifi_pci_info_t *wifi_get_pci_info(void);

#endif // WIFI_H
