#include "wpa2.h"
#include "../../drivers/bus/timer.h"
#include "../../kernel/string.h"

/* Standard RSN IE for WPA2-PSK + AES-CCMP (22 bytes including tag & len) */
static const uint8_t g_rsn_ie[22] = {
    0x30, 0x14,             /* Tag 48 (RSN), Length 20 */
    0x01, 0x00,             /* Version 1 */
    0x00, 0x0F, 0xAC, 0x04, /* Group Cipher: AES-CCMP */
    0x01, 0x00,             /* Pairwise Cipher Count: 1 */
    0x00, 0x0F, 0xAC, 0x04, /* Pairwise Cipher: AES-CCMP */
    0x01, 0x00,             /* AKM Count: 1 */
    0x00, 0x0F, 0xAC, 0x02, /* AKM: PSK */
    0x00, 0x00              /* RSN Capabilities */
};

/* --- SHA-1 --- */
static uint32_t rol32(uint32_t v, int n) {
  return (v << n) | (v >> (32 - n));
}

static void sha1_transform(uint32_t state[5], const uint8_t block[64]) {
  uint32_t w[80];
  for (int i = 0; i < 16; i++) {
    w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
           ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
  }
  for (int i = 16; i < 80; i++)
    w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

  uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20) {
      f = (b & c) | ((~b) & d);
      k = 0x5A827999U;
    } else if (i < 40) {
      f = b ^ c ^ d;
      k = 0x6ED9EBA1U;
    } else if (i < 60) {
      f = (b & c) | (b & d) | (c & d);
      k = 0x8F1BBCDCU;
    } else {
      f = b ^ c ^ d;
      k = 0xCA62C1D6U;
    }
    uint32_t t = rol32(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = rol32(b, 30);
    b = a;
    a = t;
  }
  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
}

static void sha1_hash(const uint8_t *data, uint32_t len, uint8_t out[20]) {
  uint32_t state[5] = {0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U,
                       0xC3D2E1F0U};
  uint8_t buf[64];
  uint32_t pos = 0;
  while (pos + 64U <= len) {
    sha1_transform(state, data + pos);
    pos += 64U;
  }
  uint32_t rem = len - pos;
  memset(buf, 0, 64);
  if (rem > 0)
    memcpy(buf, data + pos, rem);
  buf[rem] = 0x80;
  if (rem >= 56U) {
    sha1_transform(state, buf);
    memset(buf, 0, 64);
  }
  uint64_t bits = (uint64_t)len * 8ULL;
  for (int i = 0; i < 8; i++)
    buf[56 + i] = (uint8_t)(bits >> (56 - i * 8));
  sha1_transform(state, buf);
  for (int i = 0; i < 5; i++) {
    out[i * 4] = (uint8_t)(state[i] >> 24);
    out[i * 4 + 1] = (uint8_t)(state[i] >> 16);
    out[i * 4 + 2] = (uint8_t)(state[i] >> 8);
    out[i * 4 + 3] = (uint8_t)state[i];
  }
}

static void hmac_sha1(const uint8_t *key, uint32_t klen, const uint8_t *msg,
                      uint32_t mlen, uint8_t out[20]) {
  uint8_t k0[64];
  memset(k0, 0, 64);
  if (klen > 64U)
    sha1_hash(key, klen, k0);
  else
    memcpy(k0, key, klen);

  uint8_t tmp_buf[64 + 512];
  uint8_t inner[20];
  if (mlen <= 512U) {
    for (int i = 0; i < 64; i++)
      tmp_buf[i] = k0[i] ^ 0x36U;
    memcpy(tmp_buf + 64, msg, mlen);
    sha1_hash(tmp_buf, 64U + mlen, inner);
  } else {
    /* Streaming fallback for large messages */
    uint32_t state[5] = {0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U,
                         0xC3D2E1F0U};
    uint8_t ipad[64];
    for (int i = 0; i < 64; i++)
      ipad[i] = k0[i] ^ 0x36U;
    sha1_transform(state, ipad);
    uint32_t pos = 0;
    while (pos + 64U <= mlen) {
      sha1_transform(state, msg + pos);
      pos += 64U;
    }
    uint8_t tail[64];
    uint32_t rem = mlen - pos;
    memset(tail, 0, 64);
    if (rem > 0)
      memcpy(tail, msg + pos, rem);
    tail[rem] = 0x80;
    if (rem >= 56U) {
      sha1_transform(state, tail);
      memset(tail, 0, 64);
    }
    uint64_t bits = (uint64_t)(64U + mlen) * 8ULL;
    for (int i = 0; i < 8; i++)
      tail[56 + i] = (uint8_t)(bits >> (56 - i * 8));
    sha1_transform(state, tail);
    for (int i = 0; i < 5; i++) {
      inner[i * 4] = (uint8_t)(state[i] >> 24);
      inner[i * 4 + 1] = (uint8_t)(state[i] >> 16);
      inner[i * 4 + 2] = (uint8_t)(state[i] >> 8);
      inner[i * 4 + 3] = (uint8_t)state[i];
    }
  }

  uint8_t obuf[64 + 20];
  for (int i = 0; i < 64; i++)
    obuf[i] = k0[i] ^ 0x5CU;
  memcpy(obuf + 64, inner, 20);
  sha1_hash(obuf, 84, out);
}

static void pbkdf2_hmac_sha1(const char *pass, uint32_t plen, const char *ssid,
                             uint32_t slen, uint8_t pmk[32]) {
  uint8_t u[20], t[20], salt[40];
  if (slen > 32U)
    slen = 32U;
  for (uint32_t blk = 1; blk <= 2; blk++) {
    memcpy(salt, ssid, slen);
    salt[slen] = 0;
    salt[slen + 1] = 0;
    salt[slen + 2] = 0;
    salt[slen + 3] = (uint8_t)blk;
    hmac_sha1((const uint8_t *)pass, plen, salt, slen + 4U, u);
    memcpy(t, u, 20);
    for (int iter = 1; iter < 4096; iter++) {
      hmac_sha1((const uint8_t *)pass, plen, u, 20, u);
      for (int j = 0; j < 20; j++)
        t[j] ^= u[j];
    }
    uint32_t cp = (blk == 1) ? 20U : 12U;
    memcpy(pmk + (blk == 1 ? 0 : 20), t, cp);
  }
}

static void wpa2_prf_512(const uint8_t pmk[32], const uint8_t aa[6],
                         const uint8_t spa[6], const uint8_t anonce[32],
                         const uint8_t snonce[32], uint8_t ptk[48]) {
  const char *label = "Pairwise key expansion";
  uint8_t data[128];
  uint32_t pos = 0;
  memcpy(data + pos, label, 23); /* includes NUL terminator */
  pos += 23;
  if (memcmp(aa, spa, 6) < 0) {
    memcpy(data + pos, aa, 6);
    memcpy(data + pos + 6, spa, 6);
  } else {
    memcpy(data + pos, spa, 6);
    memcpy(data + pos + 6, aa, 6);
  }
  pos += 12;
  if (memcmp(anonce, snonce, 32) < 0) {
    memcpy(data + pos, anonce, 32);
    memcpy(data + pos + 32, snonce, 32);
  } else {
    memcpy(data + pos, snonce, 32);
    memcpy(data + pos + 32, anonce, 32);
  }
  pos += 64;

  uint8_t out[60];
  for (uint8_t i = 0; i < 3; i++) {
    data[pos] = i;
    hmac_sha1(pmk, 32, data, pos + 1U, out + i * 20U);
  }
  memcpy(ptk, out, 48);
}

/* --- AES-128 Decrypt + RFC 3394 Key Unwrap (for GTK in Msg 3/4) --- */
static const uint8_t aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16};

static const uint8_t aes_inv_sbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d};

static uint8_t gf_mul(uint8_t a, uint8_t b) {
  uint8_t p = 0;
  for (int i = 0; i < 8; i++) {
    if (b & 1)
      p ^= a;
    uint8_t hi = a & 0x80;
    a <<= 1;
    if (hi)
      a ^= 0x1B;
    b >>= 1;
  }
  return p;
}

static void aes128_key_expand(const uint8_t key[16], uint8_t rk[176]) {
  static const uint8_t rcon[10] = {0x01, 0x02, 0x04, 0x08, 0x10,
                                   0x20, 0x40, 0x80, 0x1B, 0x36};
  memcpy(rk, key, 16);
  for (int i = 4; i < 44; i++) {
    uint8_t t[4];
    memcpy(t, rk + (i - 1) * 4, 4);
    if ((i % 4) == 0) {
      uint8_t x = t[0];
      t[0] = aes_sbox[t[1]] ^ rcon[(i / 4) - 1];
      t[1] = aes_sbox[t[2]];
      t[2] = aes_sbox[t[3]];
      t[3] = aes_sbox[x];
    }
    for (int j = 0; j < 4; j++)
      rk[i * 4 + j] = rk[(i - 4) * 4 + j] ^ t[j];
  }
}

static void aes128_decrypt_block(const uint8_t rk[176], const uint8_t in[16],
                                 uint8_t out[16]) {
  uint8_t s[16];
  for (int i = 0; i < 16; i++)
    s[i] = in[i] ^ rk[160 + i];
  for (int r = 9; r >= 0; r--) {
    /* InvShiftRows */
    uint8_t t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
    t = s[2]; s[2] = s[10]; s[10] = t;
    t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
    for (int i = 0; i < 16; i++)
      s[i] = aes_inv_sbox[s[i]] ^ rk[r * 16 + i];
    if (r > 0) {
      for (int c = 0; c < 4; c++) {
        uint8_t a0 = s[c * 4], a1 = s[c * 4 + 1], a2 = s[c * 4 + 2],
                a3 = s[c * 4 + 3];
        s[c * 4] = gf_mul(a0, 14) ^ gf_mul(a1, 11) ^ gf_mul(a2, 13) ^ gf_mul(a3, 9);
        s[c * 4 + 1] = gf_mul(a0, 9) ^ gf_mul(a1, 14) ^ gf_mul(a2, 11) ^ gf_mul(a3, 13);
        s[c * 4 + 2] = gf_mul(a0, 13) ^ gf_mul(a1, 9) ^ gf_mul(a2, 14) ^ gf_mul(a3, 11);
        s[c * 4 + 3] = gf_mul(a0, 11) ^ gf_mul(a1, 13) ^ gf_mul(a2, 9) ^ gf_mul(a3, 14);
      }
    }
  }
  memcpy(out, s, 16);
}

static int aes_key_unwrap(const uint8_t kek[16], const uint8_t *cipher,
                          uint16_t clen, uint8_t *plain) {
  if (clen < 24 || (clen % 8) != 0 || clen > 136)
    return -1;
  int n = (clen / 8) - 1;
  uint8_t rk[176];
  aes128_key_expand(kek, rk);
  uint8_t a[8];
  memcpy(a, cipher, 8);
  memcpy(plain, cipher + 8, n * 8);
  for (int j = 5; j >= 0; j--) {
    for (int i = n; i >= 1; i--) {
      uint64_t t = (uint64_t)(n * j + i);
      uint8_t b[16], out[16];
      memcpy(b, a, 8);
      for (int k = 0; k < 8; k++)
        b[k] ^= (uint8_t)(t >> (56 - k * 8));
      memcpy(b + 8, plain + (i - 1) * 8, 8);
      aes128_decrypt_block(rk, b, out);
      memcpy(a, out, 8);
      memcpy(plain + (i - 1) * 8, out + 8, 8);
    }
  }
  for (int i = 0; i < 8; i++) {
    if (a[i] != 0xA6U)
      return -1;
  }
  return n * 8;
}

void wpa2_init(wpa2_ctx_t *ctx, const char *ssid, const char *passphrase,
               const uint8_t bssid[6], const uint8_t sta_mac[6]) {
  memset(ctx, 0, sizeof(*ctx));
  memcpy(ctx->bssid, bssid, 6);
  memcpy(ctx->sta_mac, sta_mac, 6);
  uint32_t slen = (uint32_t)strlen(ssid);
  uint32_t plen = (uint32_t)strlen(passphrase);
  pbkdf2_hmac_sha1(passphrase, plen, ssid, slen, ctx->pmk);

  uint32_t seed = (uint32_t)get_timer_ms_hires() ^ 0xA55A1234U;
  for (int i = 0; i < 32; i++) {
    seed = seed * 1664525U + 1013904223U + (uint32_t)sta_mac[i % 6];
    ctx->snonce[i] = (uint8_t)(seed >> 24);
  }
  ctx->active = 1;
}

static void build_eapol_reply(const wpa2_ctx_t *ctx, const uint8_t replay[8],
                              uint16_t key_info, const uint8_t *nonce,
                              const uint8_t *kde, uint16_t kde_len,
                              uint8_t *out, uint16_t *out_len) {
  uint16_t body_len = (uint16_t)(95U + kde_len);
  memset(out, 0, 4U + body_len);
  out[0] = 0x01; /* EAPOL v1 */
  out[1] = 0x03; /* EAPOL-Key */
  out[2] = (uint8_t)(body_len >> 8);
  out[3] = (uint8_t)(body_len & 0xFF);

  uint8_t *k = out + 4;
  k[0] = 0x02; /* Descriptor Type: RSN */
  k[1] = (uint8_t)(key_info >> 8);
  k[2] = (uint8_t)(key_info & 0xFF);
  k[3] = 0x00;
  k[4] = 0x10; /* Key Length = 16 (AES-CCMP) */
  memcpy(k + 5, replay, 8);
  if (nonce)
    memcpy(k + 13, nonce, 32);
  /* Key Data Length at offset 93..94 */
  k[93] = (uint8_t)(kde_len >> 8);
  k[94] = (uint8_t)(kde_len & 0xFF);
  if (kde && kde_len > 0)
    memcpy(k + 95, kde, kde_len);

  /* Compute HMAC-SHA1-128 MIC over entire EAPOL frame (MIC field zeroed) */
  uint8_t mic[20];
  hmac_sha1(ctx->ptk, 16, out, (uint32_t)(4U + body_len), mic);
  memcpy(k + 77, mic, 16);
  *out_len = (uint16_t)(4U + body_len);
}

int wpa2_process_eapol(wpa2_ctx_t *ctx, const uint8_t *eapol, uint16_t len,
                       uint8_t *tx_out, uint16_t *tx_len, int *keys_ready) {
  *tx_len = 0;
  *keys_ready = 0;
  if (!ctx->active || len < 99U || eapol[1] != 0x03U)
    return -1;
  const uint8_t *k = eapol + 4;
  if (k[0] != 0x02U && k[0] != 0xFEU)
    return -1;

  uint16_t key_info = ((uint16_t)k[1] << 8) | (uint16_t)k[2];
  const uint8_t *replay = k + 5;
  const uint8_t *anonce = k + 13;
  uint16_t kdata_len = ((uint16_t)k[93] << 8) | (uint16_t)k[94];
  if (99U + kdata_len > len)
    return -1;

  int has_ack = (key_info & (1U << 7)) != 0;
  int has_mic = (key_info & (1U << 8)) != 0;
  int has_enc = (key_info & (1U << 12)) != 0;

  if (has_ack && !has_mic) {
    /* Msg 1/4: Derive PTK and send Msg 2/4 */
    memcpy(ctx->anonce, anonce, 32);
    wpa2_prf_512(ctx->pmk, ctx->bssid, ctx->sta_mac, ctx->anonce, ctx->snonce,
                 ctx->ptk);
    ctx->has_ptk = 1;
    build_eapol_reply(ctx, replay, 0x010AU, ctx->snonce, g_rsn_ie,
                      sizeof(g_rsn_ie), tx_out, tx_len);
    return 0;
  }

  if (has_ack && has_mic && ctx->has_ptk) {
    /* Msg 3/4: Verify MIC, unwrap Key Data for GTK, send Msg 4/4 */
    uint8_t verify_buf[512];
    uint16_t eapol_len = (uint16_t)(((uint16_t)eapol[2] << 8) | eapol[3]) + 4U;
    if (eapol_len > len || eapol_len > sizeof(verify_buf))
      return -1;
    memcpy(verify_buf, eapol, eapol_len);
    memset(verify_buf + 4 + 77, 0, 16);
    uint8_t mic[20];
    hmac_sha1(ctx->ptk, 16, verify_buf, eapol_len, mic);
    if (memcmp(mic, k + 77, 16) != 0)
      return -1;

    if (has_enc && kdata_len >= 24U) {
      uint8_t plain[128];
      int plen = aes_key_unwrap(ctx->ptk + 16, k + 95, kdata_len, plain);
      if (plen > 0) {
        int off = 0;
        while (off + 2 <= plen) {
          uint8_t tag = plain[off];
          uint8_t tlen = plain[off + 1];
          if (tag == 0xDD && off + 2 + tlen <= plen && tlen >= 22 &&
              plain[off + 2] == 0x00 && plain[off + 3] == 0x0F &&
              plain[off + 4] == 0xAC && plain[off + 5] == 0x01) {
            ctx->gtk_id = plain[off + 6] & 0x03U;
            memcpy(ctx->gtk, plain + off + 8, 16);
            ctx->has_gtk = 1;
            break;
          }
          if (tag == 0xDD && tlen == 0)
            break;
          off += 2 + tlen;
        }
      }
    }

    build_eapol_reply(ctx, replay, 0x030AU, 0, 0, 0, tx_out, tx_len);
    *keys_ready = 1;
    return 0;
  }
  return -1;
}
