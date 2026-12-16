// adblock.c - Fast in-memory Ad & Tracker Domain Filter
#include "adblock.h"
#include "../../kernel/string.h"

extern void print_serial(const char *str);

// Curated list of high-impact advertising, tracking, and telemetry domains
static const char * const s_blocked_domains[] = {
    // Google Advertising & Telemetry
    "google-analytics.com",
    "googletagmanager.com",
    "googletagservices.com",
    "googlesyndication.com",
    "doubleclick.net",
    "adservice.google.com",
    "pagead2.googlesyndication.com",
    "googleadservices.com",
    "tpc.googlesyndication.com",
    "analytics.google.com",
    "stats.g.doubleclick.net",

    // Major Analytics & User Tracking
    "scorecardresearch.com",
    "quantserve.com",
    "hotjar.com",
    "clarity.ms",
    "chartbeat.com",
    "segment.com",
    "segment.io",
    "mixpanel.com",
    "newrelic.com",
    "nr-data.net",
    "statcounter.com",
    "mouseflow.com",
    "crazyegg.com",
    "heapanalytics.com",
    "fullstory.com",

    // Major Commercial Ad Exchanges & Networks
    "adnxs.com",
    "criteo.com",
    "criteo.net",
    "taboola.com",
    "outbrain.com",
    "rubiconproject.com",
    "pubmatic.com",
    "openx.net",
    "casalemedia.com",
    "amazon-adsystem.com",
    "adroll.com",
    "zedo.com",
    "advertising.com",
    "popads.net",
    "popcash.net",
    "exponential.com",
    "smartadserver.com",
    "moatads.com",
    "adform.net",
    "bidswitch.net",
    "media.net",
    "adsafeprotected.com",
    "krxd.net",
    "liadm.com",
    "sharethrough.com",
    "yieldmo.com",
    "teads.tv",
    "adcolony.com",
    "applovin.com",
    "ironsrc.com",
    "unityads.unity3d.com",
    "inmobi.com",
    "revcontent.com",
    "zergnet.com",
    "adtechus.com",
    "serving-sys.com",
    "rlcdn.com",
    "demdex.net",
    "bluekai.com"
};

#define BLOCKED_DOMAINS_COUNT (sizeof(s_blocked_domains) / sizeof(s_blocked_domains[0]))

// Extract lowercased hostname from either a full URL or a raw host string
static void extract_hostname(const char *url_or_host, char *host_out, size_t max_len) {
    if (!url_or_host || !host_out || max_len == 0) return;

    const char *p = url_or_host;
    if (strncmp(p, "http://", 7) == 0) p += 7;
    else if (strncmp(p, "https://", 8) == 0) p += 8;

    size_t i = 0;
    while (*p && *p != '/' && *p != ':' && *p != '?' && *p != '#' && i < max_len - 1) {
        char c = *p++;
        if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
        host_out[i++] = c;
    }
    host_out[i] = '\0';
}

// Checks if host matches suffix (exact match or subdomain with dot)
static int domain_matches_suffix(const char *host, const char *suffix) {
    size_t hlen = strlen(host);
    size_t slen = strlen(suffix);
    if (hlen < slen) return 0;
    if (hlen == slen) {
        return (strcmp(host, suffix) == 0);
    }
    // Must be preceded by a dot so "evilgoogle-analytics.com" doesn't match
    if (host[hlen - slen - 1] == '.') {
        return (strcmp(host + (hlen - slen), suffix) == 0);
    }
    return 0;
}

int is_ad_tracker_domain(const char *url_or_host) {
    if (!url_or_host || !url_or_host[0]) return 0;

    char host[128];
    extract_hostname(url_or_host, host, sizeof(host));
    if (!host[0]) return 0;

    // 1. Check against curated blocked domain suffixes
    for (size_t i = 0; i < BLOCKED_DOMAINS_COUNT; i++) {
        if (domain_matches_suffix(host, s_blocked_domains[i])) {
            return 1;
        }
    }

    // 2. Check for generic high-confidence ad/telemetry subdomains
    // (e.g. ads.example.com, telemetry.example.org)
    int dot_count = 0;
    for (int i = 0; host[i]; i++) {
        if (host[i] == '.') dot_count++;
    }

    // Only apply prefix matching if at least 2 dots exist (subdomain.domain.tld)
    if (dot_count >= 2) {
        if (strncmp(host, "ads.", 4) == 0 ||
            strncmp(host, "ad.", 3) == 0 ||
            strncmp(host, "adserver.", 9) == 0 ||
            strncmp(host, "telemetry.", 10) == 0 ||
            strncmp(host, "analytics.", 10) == 0 ||
            strncmp(host, "track.", 6) == 0 ||
            strncmp(host, "tracker.", 8) == 0) {
            return 1;
        }
    }

    return 0;
}
