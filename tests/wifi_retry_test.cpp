// Host test for the WiFi reconnect fallback (src/wifi_retry.h), on adsb_task's 250 ms loop.
#include "wifi_retry.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static const uint32_t TICK_MS = 250;

// Link down for `downMs` starting at `startMs`; returns the number of requests.
static int outage(WifiRetry &r, uint32_t startMs, uint32_t downMs, uint32_t *firstAt = nullptr) {
    int asks = 0;
    for (uint32_t t = 0; t < downMs; t += TICK_MS) {
        if (r.due(false, startMs + t)) {
            if (!asks && firstAt) *firstAt = t;
            asks++;
        }
    }
    return asks;
}

int main() {
    const uint32_t starts[] = {1000u, 0xFFFFFFFFu - 90000u};   // the second wraps millis() mid-outage
    for (uint32_t start : starts) {
        WifiRetry r;
        // never asks while the link is up
        for (uint32_t t = 0; t < 600000; t += TICK_MS) assert(!r.due(true, start - 600000 + t));
        assert(r.downMs(start) == 0);

        // a short drop is left to the core's own reconnect
        assert(outage(r, start, WIFI_RETRY_FIRST_MS - TICK_MS) == 0);
        assert(!r.due(true, start + WIFI_RETRY_FIRST_MS));

        // a long one: first request on time, then one per period, for as long as it lasts
        const uint32_t s2 = start + WIFI_RETRY_FIRST_MS + 5000;
        uint32_t first = 0;
        const int n = 80;
        assert(outage(r, s2, WIFI_RETRY_FIRST_MS + n * WIFI_RETRY_PERIOD_MS, &first) == n);
        assert(first == WIFI_RETRY_FIRST_MS);
        assert(r.downMs(s2 + 120000) == 120000);

        // back up, then down again: the wait starts over
        const uint32_t s3 = s2 + WIFI_RETRY_FIRST_MS + n * WIFI_RETRY_PERIOD_MS;
        assert(!r.due(true, s3));
        assert(r.downMs(s3) == 0);
        assert(outage(r, s3 + TICK_MS, WIFI_RETRY_FIRST_MS - TICK_MS) == 0);
    }
    printf("  OK\n");
    return 0;
}
