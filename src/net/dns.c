// dns.c - DNS Client (A record resolution over UDP)
#include "../drivers/pcnet.h"
#include "../kernel/string.h"
#include "net.h"

extern void print_serial(const char *);
extern uint32_t get_timer_ticks(void);
extern int pcnet_poll(uint8_t *, uint16_t *);

// Forward declarations for UDP listen (no longer used, but kept for signature)
extern void udp_listen(uint16_t port);
extern int udp_check_rx(uint8_t **data, int *len);

#include "lwip/api.h"

#define DNS_CACHE_SIZE 32

typedef struct {
  char hostname[64];
  uint32_t ip;
  uint32_t last_used;
  int valid;
} dns_cache_entry_t;

static dns_cache_entry_t dns_cache[DNS_CACHE_SIZE] = {0};
static uint32_t dns_cache_clock = 0;

// Flush all DNS cache entries
void dns_cache_flush(void) {
  for (int i = 0; i < DNS_CACHE_SIZE; i++) {
    dns_cache[i].valid = 0;
  }
  print_serial("DNS: Cache flushed\n");
}

#include "adblock.h"

// Resolve a hostname to an IP address using DNS
uint32_t dns_resolve(const char *hostname) {
  if (!hostname || !hostname[0]) return 0;

  // Ad/Tracker filter: immediately drop queries for advertising and telemetry domains
  if (is_ad_tracker_domain(hostname)) {
    print_serial("ADBLOCK: Dropped DNS lookup for tracker: ");
    print_serial(hostname);
    print_serial("\n");
    return 0;
  }

  // 1. Check in-memory DNS cache
  for (int i = 0; i < DNS_CACHE_SIZE; i++) {
    if (dns_cache[i].valid && strcmp(dns_cache[i].hostname, hostname) == 0) {
      dns_cache[i].last_used = ++dns_cache_clock;
      return dns_cache[i].ip;
    }
  }

  // Static host file to bypass SLIRP emulator DNS timeouts
  if (strcmp(hostname, "frogfind.com") == 0) {
    return make_ip(64, 227, 13, 248);
  }
  if (strcmp(hostname, "wiby.me") == 0) {
    return make_ip(172, 93, 49, 252);
  }
  if (strcmp(hostname, "google.com") == 0 ||
      strcmp(hostname, "www.google.com") == 0) {
    return make_ip(142, 251, 43, 100);
  }
  if (strcmp(hostname, "wikipedia.org") == 0 ||
      strcmp(hostname, "www.wikipedia.org") == 0 ||
      strcmp(hostname, "en.wikipedia.org") == 0) {
    return make_ip(103, 102, 166, 224);
  }
  if (strcmp(hostname, "httpforever.com") == 0) {
    return make_ip(146, 190, 62, 39);
  }
  if (strcmp(hostname, "theoldnet.com") == 0) {
    return make_ip(159, 203, 14, 9);
  }
  if (strcmp(hostname, "patelrudra-pureshare-relay.hf.space") == 0) {
    return make_ip(44, 207, 204, 34);
  }

  // Check if it's already an IP address
  int is_ip = 1;
  int dots = 0;
  for (int i = 0; hostname[i]; i++) {
    if (hostname[i] == '.')
      dots++;
    else if (hostname[i] < '0' || hostname[i] > '9')
      is_ip = 0;
  }
  if (is_ip && dots == 3) {
    uint32_t a = 0, b = 0, c = 0, d = 0;
    const char *p = hostname;
    while (*p >= '0' && *p <= '9') {
      a = a * 10 + (*p - '0');
      p++;
    }
    if (*p == '.')
      p++;
    while (*p >= '0' && *p <= '9') {
      b = b * 10 + (*p - '0');
      p++;
    }
    if (*p == '.')
      p++;
    while (*p >= '0' && *p <= '9') {
      c = c * 10 + (*p - '0');
      p++;
    }
    if (*p == '.')
      p++;
    while (*p >= '0' && *p <= '9') {
      d = d * 10 + (*p - '0');
      p++;
    }
    return make_ip(a, b, c, d);
  }

  print_serial("DNS: Resolving via lwIP: ");
  print_serial(hostname);
  print_serial("...\n");

  ip_addr_t addr;
  err_t err = netconn_gethostbyname(hostname, &addr);
  if (err == ERR_OK) {
    print_serial("DNS: Resolved!\n");

    // Populate LRU cache
    int lru = 0;
    uint32_t oldest = 0xFFFFFFFF;
    for (int i = 0; i < DNS_CACHE_SIZE; i++) {
      if (!dns_cache[i].valid) { lru = i; break; }
      if (dns_cache[i].last_used < oldest) {
        oldest = dns_cache[i].last_used;
        lru = i;
      }
    }
    strncpy(dns_cache[lru].hostname, hostname, sizeof(dns_cache[lru].hostname) - 1);
    dns_cache[lru].hostname[sizeof(dns_cache[lru].hostname) - 1] = 0;
    dns_cache[lru].ip = addr.addr;
    dns_cache[lru].valid = 1;
    dns_cache[lru].last_used = ++dns_cache_clock;

    return addr.addr; // In lwIP IPV4, addr.addr contains the u32 IP in network byte order
  }

  print_serial("DNS: Resolution failed\n");
  return 0;
}
