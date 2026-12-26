#pragma once
// Asks WiFi to connect again when it has been down for a while (adsb_task in main.cpp).
// Pure logic, so tests/wifi_retry_test.cpp can run hours of outage on the host.
//
// The Arduino core reconnects by itself after most disconnects, but not all: some reason
// codes (ASSOC_LEAVE, BSS_TRANSITION_DISASSOC, ...) leave it idle, and a link that comes up
// without ever getting an address raises no disconnect at all. Either way nothing would try
// again until a restart. This is the fallback: WIFI_RETRY_FIRST_MS after the link was lost,
// then every WIFI_RETRY_PERIOD_MS until it is back.
#include <stdint.h>
#include "config.h"

class WifiRetry {
public:
    // Once per task loop. True = ask WiFi to connect now.
    bool due(bool wifiUp, uint32_t nowMs) {
        if (wifiUp) { _down = false; return false; }
        if (!_down) {
            _down = true;
            _downSinceMs = nowMs;
            _nextMs = nowMs + WIFI_RETRY_FIRST_MS;
            return false;
        }
        if ((int32_t)(nowMs - _nextMs) < 0) return false;
        _nextMs = nowMs + WIFI_RETRY_PERIOD_MS;
        return true;
    }

    // How long the link has been down; 0 while it is up.
    uint32_t downMs(uint32_t nowMs) const { return _down ? nowMs - _downSinceMs : 0; }

private:
    bool     _down = false;
    uint32_t _downSinceMs = 0;
    uint32_t _nextMs = 0;
};
