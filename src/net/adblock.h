// adblock.h - Ad, Tracker, and Telemetry Domain Filter for PureOS
#ifndef ADBLOCK_H
#define ADBLOCK_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Checks whether a given URL or hostname belongs to an advertising,
 * analytics, tracking, or telemetry network.
 *
 * @param url_or_host A URL (e.g. "https://www.google-analytics.com/analytics.js")
 *                    or a domain (e.g. "doubleclick.net").
 * @return 1 if blocked (ad/tracker), 0 if allowed (safe).
 */
int is_ad_tracker_domain(const char *url_or_host);

#ifdef __cplusplus
}
#endif

#endif // ADBLOCK_H
