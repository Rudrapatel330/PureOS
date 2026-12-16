#ifndef WPA2_H
#define WPA2_H

#include "../../kernel/types.h"

typedef struct {
  uint8_t bssid[6];
  uint8_t sta_mac[6];
  uint8_t pmk[32];
  uint8_t snonce[32];
  uint8_t anonce[32];
  uint8_t ptk[48]; /* 0..15=KCK, 16..31=KEK, 32..47=TK */
  uint8_t gtk[16];
  uint8_t gtk_id;
  int has_ptk;
  int has_gtk;
  int active;
} wpa2_ctx_t;

void wpa2_init(wpa2_ctx_t *ctx, const char *ssid, const char *passphrase,
               const uint8_t bssid[6], const uint8_t sta_mac[6]);

/* Processes an incoming EAPOL-Key payload (starting at EAPOL version byte).
 * Returns 0 on success, -1 on error/ignored.
 * If *tx_len > 0, caller must send tx_out[0..*tx_len-1] as EtherType 0x888E.
 * Sets *keys_ready = 1 when both PTK and GTK are ready (after Msg 3/4 -> 4/4).
 */
int wpa2_process_eapol(wpa2_ctx_t *ctx, const uint8_t *eapol, uint16_t len,
                       uint8_t *tx_out, uint16_t *tx_len, int *keys_ready);

#endif /* WPA2_H */
