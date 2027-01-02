// Capsule Radar — entry point / glue.
#include <Arduino.h>
#include <WiFi.h>
#include <vector>
#include "config.h"
#include "web_input.h"              // strict parsing of numbers from the config page
#include "aircraft.h"
#include "geo.h"
#include "adsb_client.h"
#include "snapshot_gate.h"
#include "feed_watchdog.h"
#include "wifi_roam.h"                // move to a clearly stronger mesh node while connected
#include "wifi_retry.h"               // ask for WiFi again when it stays down
#include "route.h"
#include "route_client.h"
#include "photo.h"
#include "photo_client.h"
#include "weather.h"
#include "weather_client.h"
#include "wx_radar.h"
#include "wx_radar_client.h"
#include "cloud_image.h"
#include "cloud_image_client.h"
#include "radar_view.h"
#include "ui.h"
#include "display.h"                  // M0: CO5300 + LVGL bring-up
#include "perf.h"                     // render-path timing counters (GET /perf)
#include "imu_qmi8658.h"             // face-down sleep: accelerometer reads
#include "facedown_sleep.h"          // face-down sleep: the decision
#include "gps.h"                     // LC76G GNSS (-G variant only)
#include "battery.h"                 // AXP2101 battery gauge
#include "rtc_pcf85063.h"            // PCF85063 RTC (offline clock + date)
#include "audio.h"                   // ES8311 alert pings
#include "alert_cue.h"               // one alert sound per poll (CuePick)
#include "watch_list.h"              // proximity watch list (callsigns)
#define WL_STR2(x) #x
#define WL_STR(x) WL_STR2(x)          // WATCH_LIST_MAX_CHARS as text, for the page's maxlength
#include "alert_memory.h"            // which aircraft the alerts have seen, and when
#include <string>
#include <WiFiManager.h>             // captive portal
#include <Preferences.h>            // NVS (persist theme/settings)
#include <time.h>                   // NTP/RTC clock + date
#include <esp_sntp.h>               // SNTP sync callback: a REAL NTP fix (not just a plausible epoch)
#include <WebServer.h>              // configuration web page
#include <ESPmDNS.h>                // http://capsuleradar.local
#include <ArduinoOTA.h>             // OTA firmware update over WiFi (PlatformIO/espota)
#include <Update.h>                 // browser OTA: self-flash an uploaded .bin
#include <esp_heap_caps.h>          // largest-free-block metric (heap health)
#include <esp_wifi.h>               // WiFi driver control (reset must survive the reboot)
#include <nvs.h>                    // erase the driver's "nvs.net80211" namespace (WiFi reset)
#include <mbedtls/platform.h>       // route mbedTLS allocations to PSRAM

// mbedTLS allocates from internal RAM by default (the prebuilt core has
// CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC). Its ~16 KB record buffers, allocated and freed on
// every HTTPS fetch, fragment the internal heap until a handshake can't find a
// contiguous block (-32512) and the feed freezes. Put them in PSRAM instead, the same
// as ESP-IDF's CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC; fall back to internal RAM if needed.
static void *tls_calloc(size_t n, size_t size) {
    return heap_caps_calloc_prefer(n, size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                   MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
static void tls_free(void *p) { heap_caps_free(p); }

// ---- shared state ----
static std::vector<Aircraft> g_aircraft;      // latest snapshot
static SemaphoreHandle_t     g_ac_mutex;      // guards g_aircraft
static volatile bool         g_acDirty = false; // set when a new snapshot is ready
static AdsbClient            g_adsb;
static RadarSettings         g_settings;
static WiFiManager           g_wm;
static int                   g_brightnessDay = BRIGHTNESS_DEFAULT;   // user brightness (web/NVS)
static int                   g_volume = 60;                          // alert volume 0..100 (web/NVS)
static bool                  g_muted  = false;                       // mute alert pings
static int                   g_alertMode = 2;                        // 0=off 1=emergencies 2=new+emergencies 3=military+emergencies (web/NVS)
static float                 g_proximityKm = 0.0f;                   // proximity alert radius, km (0=off) (web/NVS)
static char                  g_watchList[WATCH_LIST_MAX_CHARS + 1] = ""; // proximity only for these (empty = all) (web/NVS)
static uint32_t              g_idleDimMs = IDLE_DIM_MS;              // dim after this idle time (0 = never)
static bool                  g_fdSleep = true;                       // face-down sleep (screen off) on/off (web/NVS)
static bool                  g_clockOn = true;                       // idle clock instead of the idle dim (web/NVS)
static bool                  g_showSweep = true;                     // rotating sweep line on/off (web/NVS)
static int                   g_units = 0;                            // 0=Aviation 1=Metric 2=Imperial (web/NVS)
static int                   g_tempUnit = 0;                         // weather temp: 0=follow Units 1=°C 2=°F (web/NVS)
static bool                  g_showAirports = true;                  // airport markers on/off (web/NVS)
static bool                  g_hideGround   = false;                 // skip on-ground aircraft in the feed (web/NVS)
static int                   g_minAltFt     = 0;                     // only show aircraft above this altitude, ft (0 = off) (web/NVS)
static int                   g_maxAltFt     = 0;                     // only show aircraft below this altitude, ft (0 = off) (web/NVS)
static int                   g_lastView     = 0;                     // last active view (0 radar/1 list/2 stats/3 weather) (NVS)
static bool                  g_bootedIntoPortal = false;             // saved WiFi absent at boot (e.g. car hotspot not up yet)
static bool                  g_milOnly      = false;                 // only show military-flagged aircraft (web/NVS)
static int                   g_rotation = 0;                         // clockwise display rotation, 0..359° (web/NVS)
static bool                  g_useGps = false;                       // auto-set home from the LC76G GPS (-G variant) (web/NVS)
static int                   g_trailLen = 2;                         // aircraft trails 0=off 1=short 2=med 3=long (web/NVS)
static int                   g_maxAc = 20;                           // max aircraft drawn on the scope (web/NVS)
static bool                  g_bigText = false;                      // accessibility: large fonts (web/NVS, applied at boot)
static volatile bool         g_onBattery = false;                    // discharging (set on core 1, read on core 0)
static volatile bool         g_rtcSyncPending = false;               // SNTP synced: RTC should be rewritten on core 1
static std::vector<Aircraft> g_snap;                                 // last snapshot (instant re-render on zoom)
static volatile bool         g_requery = false;                      // range changed -> adsb_task re-begins
static float                 g_requeryKm = 0.0f;
static volatile bool         g_feedOk = true;                        // ADS-B feed healthy? (HUD warning)
static volatile uint32_t     g_lastFeedOkMs = 0;                     // millis() of the last good poll (HUD staleness)
static volatile uint32_t     g_powerOffAtMs = 0;                     // !=0: AXP2101 power-off when millis() reaches it
static volatile uint32_t     g_rebootAtMs = 0;                       // !=0: reboot when millis() reaches it (clean start after WiFi config)
static bool                  g_pmicOk = false;                       // AXP2101 answered (powers the power-off paths)
static bool                  g_updateBlocked = false;                // /update: refused at START (cross-site), 403 sent on completion
static bool                  g_updateDone = false;                   // /update: Update.end() succeeded -> the completion handler may reboot
static String                g_tz = TZ_STR;                          // POSIX timezone (web-configurable, NVS); applied via configTzTime
static volatile bool         g_weatherDirty = false;
static volatile bool         g_wxRadarDirty = false;
static volatile bool         g_cloudImageDirty = false;
static volatile uint32_t     g_roamHoldUntilMs = 0;                  // !=0: our own WiFi move is under way; the HUD keeps its pre-move state until then
static volatile bool         g_uiInUse = false;                      // touched in the last WIFI_ROAM_IN_USE_MS or a detail card open (core 1 -> core 0)
static uint32_t              g_updateDarkMs = 0;                     // /update: last data while the screen is held dark (0 = not held)
static volatile bool         g_otaBusy = false;                      // an OTA upload is running: no WiFi moves

// Web-selectable time zones (label + POSIX TZ). The <option> value is the index; the save
// handler maps it back to the POSIX string stored in NVS and used by configTzTime at boot.
// (Index avoids putting POSIX strings with '<>' / ',' into HTML attributes.)
// offMin = standard (winter) UTC offset in minutes; dst = 1 if the zone observes DST.
// The web page uses these to auto-pick the visitor's zone from their browser clock.
static const struct { const char *label; const char *tz; int offMin; int dst; } TZOPTS[] = {
    {"UTC",                      "UTC0",                              0, 0},
    {"London / Lisbon",          "GMT0BST,M3.5.0/1,M10.5.0",          0, 1},
    {"Madrid / Paris / Berlin",  "CET-1CEST,M3.5.0,M10.5.0/3",       60, 1},
    {"Athens / Helsinki",        "EET-2EEST,M3.5.0/3,M10.5.0/4",     120, 1},
    {"Istanbul / Moscow",        "<+03>-3",                          180, 0},
    {"New York (US Eastern)",    "EST5EDT,M3.2.0,M11.1.0",          -300, 1},
    {"Chicago (US Central)",     "CST6CDT,M3.2.0,M11.1.0",          -360, 1},
    {"Denver (US Mountain)",     "MST7MDT,M3.2.0,M11.1.0",          -420, 1},
    {"Phoenix (Arizona)",        "MST7",                            -420, 0},
    {"Los Angeles (US Pacific)", "PST8PDT,M3.2.0,M11.1.0",          -480, 1},
    {"Anchorage (Alaska)",       "AKST9AKDT,M3.2.0,M11.1.0",        -540, 1},
    {"Honolulu (Hawaii)",        "HST10",                           -600, 0},
    {"Argentina / Brazil (E)",   "<-03>3",                          -180, 0},
    {"India (IST)",              "<+0530>-5:30",                     330, 0},
    {"China / Singapore",        "<+08>-8",                          480, 0},
    {"Japan / Korea",            "JST-9",                            540, 0},
    {"Sydney (AU Eastern)",      "AEST-10AEDT,M10.1.0,M4.1.0/3",     600, 1},
    {"Auckland (NZ)",            "NZST-12NZDT,M9.5.0,M4.1.0/3",      720, 1},
};
static const int TZOPTS_N = sizeof(TZOPTS) / sizeof(TZOPTS[0]);

// The tapped aircraft's position for the route lookup: route_fetch() checks each leg of the
// flight number's route against it. The loop's handoff leaves g_snap with the snapshot on
// screen (the one the user tapped) and g_aircraft with the previous or the next one, so a
// plane that just appeared is only in g_snap: search it first, then g_aircraft. Both are
// read under g_ac_mutex; g_snap only changes in the locked swap, the loop just reads it.
static bool aircraft_by_call(const char *call, RoutePlane *out) {
    if (xSemaphoreTake(g_ac_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    bool found = false;
    for (const std::vector<Aircraft> *list : { &g_snap, &g_aircraft }) {
        for (const Aircraft &a : *list) {
            if (a.flight != call) continue;
            *out = { a.lat, a.lon, a.altBaro, a.onGround, a.baroRate, a.track };
            found = true;
            break;
        }
        if (found) break;
    }
    xSemaphoreGive(g_ac_mutex);
    return found;
}

// ---- WiFi: move to a clearly stronger mesh node while connected (wifi_roam.h decides) ----
// Runs in adsb_task between fetches, so a check never lands inside a request. A check is one
// active scan of our SSID on the current channel (~WIFI_ROAM_SCAN_MS_PER_CHAN); a move is
// WiFi.reconnect() with the saved config, which scans every channel and joins the strongest
// node (wifi_prefer_strongest_ap). Nothing is pinned to a node and nothing is written to flash.
static void bssid_str(const uint8_t b[6], char out[18]) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
}

static int roam_collect(int n, const String &ssid, WifiRoam::Seen *out, int max) {
    int k = 0;
    for (int i = 0; i < n && k < max; i++) {
        if (WiFi.SSID(i) != ssid) continue;      // the scan asked for our SSID; belt and braces
        WiFi.BSSID(i, out[k].bssid);
        out[k].rssi = (int)WiFi.RSSI(i);
        k++;
    }
    return k;
}

// One check, if due. Returns true when a move was started.
static bool roam_check(WifiRoam &roam) {
    if (g_bootedIntoPortal || g_otaBusy || g_requery || WiFi.status() != WL_CONNECTED) return false;
    const WifiRoam::Due due = roam.due(millis());
    if (due == WifiRoam::NOT_DUE) return false;
    const String ssid = WiFi.SSID();
    uint8_t cur[6];
    WiFi.BSSID(cur);
    const int curRssi = (int)WiFi.RSSI();
    const uint32_t t0 = millis();
    WifiRoam::Seen seen[8];
    int16_t n = WiFi.scanNetworks(false, false, false, WIFI_ROAM_SCAN_MS_PER_CHAN,
                                  (uint8_t)WiFi.channel(), ssid.c_str());
    int k = n > 0 ? roam_collect(n, ssid, seen, 8) : 0;
    bool wide = false;
    // Every channel takes almost 3 s, so not while someone is using the radar.
    if (n >= 0 && !g_uiInUse && roam.wantWideScan(seen, k, cur, curRssi, millis())) {
        WiFi.scanDelete();
        n = WiFi.scanNetworks(false, false, false, WIFI_ROAM_SCAN_MS_PER_CHAN, 0, ssid.c_str());
        k = n > 0 ? roam_collect(n, ssid, seen, 8) : 0;
        wide = true;
    }
    WiFi.scanDelete();
    const unsigned scanMs = (unsigned)(millis() - t0);
    if (n < 0) {
        roam.scanFailed(millis());
        Serial.printf("[wifi] roam check: scan failed (%d) after %u ms\n", (int)n, scanMs);
        return false;
    }
    int best = -1, here = curRssi;
    const WifiRoam::Verdict v = roam.decide(cur, curRssi, seen, k, millis(), &best, &here);
    char hereS[18], bestS[18], avgS[24] = "", otherS[40] = "best other: none";
    bssid_str(cur, hereS);
    float avg;
    if (roam.averageRssi(&avg))                  // what decides "weak", next to this check's reading
        snprintf(avgS, sizeof avgS, " (avg %.1f%s)", avg, roam.weak() ? " weak" : "");
    if (best >= 0) {
        bssid_str(seen[best].bssid, bestS);
        snprintf(otherS, sizeof otherS, "best other %s %d dBm", bestS, seen[best].rssi);
    }
    static const char *const kVerdict[] = {"stay (no other node)", "stay (other too weak)",
                                           "stay (other not clearly stronger)", "move"};
    Serial.printf("[wifi] roam check (%s%s): here %s %d dBm%s, %s, %d heard, scan %u ms -> %s\n",
                  due == WifiRoam::DUE_WEAK ? "weak signal" : "scheduled", wide ? ", all channels" : "",
                  hereS, here, avgS, otherS, k, scanMs, kVerdict[v]);
    if (v != WifiRoam::MOVE) return false;
    if (g_uiInUse) {                             // someone is using it: never drop WiFi under their finger
        roam.deferMove(millis());
        Serial.printf("[wifi] roam: radar in use -> move waits, looking again in %u s\n",
                      (unsigned)(WIFI_ROAM_DEFER_MS / 1000));
        return false;
    }
    g_roamHoldUntilMs = (millis() + WIFI_ROAM_HUD_HOLD_MS) | 1u;   // HUD: keep the pre-move state
    roam.onMoveStarted(cur, millis());
    Serial.printf("[wifi] roam: leaving %s for the stronger node\n", hereS);
    if (!WiFi.reconnect()) Serial.println("[wifi] roam: reconnect request failed");
    return true;
}


// Why WiFi last dropped (a wifi_err_reason_t; 0 = no disconnect reported since the last join).
// Written by the WiFi event task, printed by adsb_task: a drop makes one log line, not one per
// failed attempt.
static volatile uint8_t g_wifiDownReason = 0;

static void on_wifi_disconnected(arduino_event_id_t, arduino_event_info_t info) {
    g_wifiDownReason = info.wifi_sta_disconnected.reason;
}

static const char *wifi_down_reason_name(uint8_t reason) {
    return reason ? WiFi.disconnectReasonName((wifi_err_reason_t)reason) : "none reported";
}

// ---- networking task (core 0): fetch + parse, never touches the display ----
static void adsb_task(void*) {
    std::vector<Aircraft> fresh;
    AircraftSnapshotGate snapshotGate;
    bool retainingEmptySnapshot = false;
    bool wasConnected = false;
    WifiRetry wifiRetry;                     // WiFi stays down: see wifi_retry.h
    bool outageCleared = false;              // old contacts already cleared in this outage
    uint32_t lastPoll = 0;
    uint32_t nextWeatherAt = UINT32_MAX;       // armed five seconds after WiFi connects
    uint32_t nextWxRadarAt = UINT32_MAX;
    uint32_t nextCloudImageAt = UINT32_MAX;
    FeedWatchdog watchdog(millis());         // self-heal: see feed_watchdog.h
    WifiRoam roam;                           // stronger mesh node: see wifi_roam.h and roam_check()
    uint32_t roamMoveAt = 0;                 // !=0: millis() when our own move started
    bool roamRetried = false;
    uint32_t routePostAt = 0;                // !=0: millis() of the last route POST (ROUTE_MIN_GAP_MS)
    for (;;) {
        const bool conn = (WiFi.status() == WL_CONNECTED);
        if (conn && !wasConnected) {
            // disable WiFi modem power-save: on a mains-powered desk gadget it just adds latency
            // and makes RSSI bounce (feed goes stale -> amber bars) even sitting next to the router.
            WiFi.setSleep(false);
            Serial.printf("[adsb] WiFi up, IP %s (AP %s, ch %d, %d dBm)\n",
                          WiFi.localIP().toString().c_str(), WiFi.BSSIDstr().c_str(),
                          (int)WiFi.channel(), (int)WiFi.RSSI());
            uint8_t bssid[6];
            WiFi.BSSID(bssid);
            const WifiRoam::Rejoin rejoin = roam.onConnected(bssid, millis());
            if (rejoin == WifiRoam::JOINED) {
                configTzTime(g_tz.c_str(), "pool.ntp.org", "time.nist.gov");  // local time (web-configurable TZ)
                Serial.println("[web] config: http://capsuleradar.local/  (or the IP above)");
                nextWeatherAt = millis() + 5000UL; // let the first ADS-B poll complete before weather TLS
                nextCloudImageAt = millis() + 15000UL;
                nextWxRadarAt = millis() + 12000UL;
            } else {
                // Back from our own move: same network and address, so keep the time sync and the
                // weather/radar/cloud schedules (re-arming them would re-download and redraw).
                Serial.printf("[wifi] roam: %s after %u ms\n",
                              rejoin == WifiRoam::MOVED ? "moved" : "back on the same node",
                              (unsigned)(millis() - roamMoveAt));
            }
            g_roamHoldUntilMs = 0;               // the HUD shows the real state again
            roamMoveAt = 0;
            g_wifiDownReason = 0;
            // mDNS + OTA are started on core 1 (loop) to keep all mDNS use on one core
        } else if (!conn && wasConnected) {
            roam.onDisconnected();
            const uint8_t reason = g_wifiDownReason;
            Serial.printf("[wifi] down (reason %u, %s)\n", reason, wifi_down_reason_name(reason));
        }
        wasConnected = conn;
        if (!conn && roamMoveAt && !roamRetried && millis() - roamMoveAt > WIFI_ROAM_RETRY_MS) {
            roamRetried = true;                  // our move hasn't come back: ask once more; after
            Serial.println("[wifi] roam: not back yet, reconnecting again");  // that the core's own
            WiFi.reconnect();                    // auto-reconnect handles it as any other drop
        }
        // The setup page has its own background retry in loop(); asking here too would only
        // get in the way of its network scan.
        if (!g_bootedIntoPortal && wifiRetry.due(conn, millis())) {
            const uint8_t reason = g_wifiDownReason;
            const bool asked = WiFi.reconnect();
            Serial.printf("[wifi] still down after %u s (last reason %u, %s) -> connecting again%s\n",
                          (unsigned)(wifiRetry.downMs(millis()) / 1000), reason,
                          wifi_down_reason_name(reason), asked ? "" : " (request refused)");
        }
        // No data for minutes, whatever the cause: hours-old positions must not pass for live.
        const uint32_t lastDataMs = g_lastFeedOkMs;
        if (lastDataMs && millis() - lastDataMs > AC_OUTAGE_CLEAR_MS) {
            if (!outageCleared && xSemaphoreTake(g_ac_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
                g_aircraft.clear();
                g_acDirty = true;
                xSemaphoreGive(g_ac_mutex);
                outageCleared = true;
                Serial.printf("[adsb] no data for %u s; clearing old contacts\n",
                              (unsigned)(AC_OUTAGE_CLEAR_MS / 1000));
            }
        } else {
            outageCleared = false;
        }
        // Self-heal: reboot at once for a fragmented internal heap starving TLS, and as a
        // last resort after ADSB_STUCK_HARD_MS whatever the heap says. Not for refusals or
        // a short internet outage behind working WiFi (see feed_watchdog.h).
        if (const uint32_t answeredMs = g_adsb.lastResponseMs()) watchdog.onAnswer(answeredMs);
        switch (watchdog.check(conn, millis(), g_adsb.allParked(), [] {
                    return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL); })) {
            case FeedWatchdog::RESTART:
                Serial.printf("[adsb] feed stuck >%us and internal heap fragmented -> restarting to recover\n",
                              (unsigned)(ADSB_STUCK_MS / 1000));
                delay(100);
                ESP.restart();
                break;
            case FeedWatchdog::RESTART_LONG:
                Serial.printf("[adsb] feed stuck >%u min with WiFi up -> restarting as a last resort\n",
                              (unsigned)(ADSB_STUCK_HARD_MS / 60000UL));
                delay(100);
                ESP.restart();
                break;
            case FeedWatchdog::LOG_STUCK:
                Serial.printf("[adsb] feed stuck >%us with WiFi up (no internet?); heap OK, staying up\n",
                              (unsigned)(ADSB_STUCK_MS / 1000));
                break;
            case FeedWatchdog::NONE:
                break;
        }
        if (g_requery) {                          // display range changed (double-tap zoom)
            g_adsb.begin(g_settings.homeLat, g_settings.homeLon, g_requeryKm);
            g_requery = false;
            lastPoll = 0;                         // poll immediately at the new radius
        }
        if (conn) {
            // The live aircraft feed is the primary job, so poll FIRST every cycle. That keeps
            // it refreshing even while the user taps around — a slow route/photo lookup (below)
            // can block this single network task, so it must never get ahead of the feed.
            const uint32_t nowMs = millis();
            const uint32_t pollInterval = g_onBattery ? POLL_INTERVAL_BATTERY_MS : POLL_INTERVAL_MS;
            if (lastPoll == 0 || nowMs - lastPoll >= pollInterval) {  // aircraft feed
                lastPoll = nowMs;
                roam.onPollRssi((int)WiFi.RSSI());   // the weak-signal trigger averages the last 3
                static int failCount = 0;
                // poll() tries the fallback provider after a primary failure; keep the HUD
                // healthy through isolated misses and warn only after a sustained outage.
                if (g_adsb.poll(fresh)) {
                    Serial.printf("[adsb] fetched %u aircraft from %s\n", (unsigned)fresh.size(), g_adsb.lastHost());
                    failCount = 0;
                    g_feedOk = true;
                    const uint32_t receivedMs = millis();
                    watchdog.onPoll(FeedWatchdog::FETCHED, receivedMs);
                    g_lastFeedOkMs = receivedMs;      // HUD: mark data as fresh

                    const bool publish = snapshotGate.shouldPublish(
                        !fresh.empty(), receivedMs, AC_STALE_MS);
                    if (!publish) {
                        if (!retainingEmptySnapshot) {
                            Serial.printf("[adsb] empty snapshot; retaining contacts for %u ms\n",
                                          (unsigned)AC_STALE_MS);
                            retainingEmptySnapshot = true;
                        }
                    } else {
                        if (retainingEmptySnapshot && fresh.empty())
                            Serial.println("[adsb] empty snapshot persisted; clearing stale contacts");
                        retainingEmptySnapshot = false;
                        if (xSemaphoreTake(g_ac_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
                            g_aircraft.swap(fresh);   // O(1) handoff: no per-Aircraft String copies under the lock
                            g_acDirty = true;
                            xSemaphoreGive(g_ac_mutex);
                        }
                    }
                } else if (g_adsb.lastPollSkipped()) {
                    // Every provider is parked or inside its spacing/silence window: we chose
                    // not to ask. Logging this each tick would bury the real errors, and
                    // counting it would show an outage warning for our own politeness.
                    // Prolonged silence still trips the warning, via the time check rather
                    // than a fail count. Not proof of life for the watchdog: nothing was sent.
                    watchdog.onPoll(FeedWatchdog::SKIPPED, nowMs);
                    if ((int32_t)(nowMs - g_adsb.lastOkMs()) > (int32_t)ADSB_FEED_STALE_MS)
                        g_feedOk = false;
                } else {
                    Serial.println("[adsb] poll failed");
                    watchdog.onPoll(FeedWatchdog::FAILED, nowMs);
                    if (++failCount >= 5) g_feedOk = false;   // sustained outage -> HUD warning
                }
            }
            // Forecasts change slowly. Fetch only after the live ADS-B poll has had priority.
            if ((int32_t)(nowMs - nextWeatherAt) >= 0) {
                Serial.printf("[weather] fetching %.5f, %.5f...\n",
                              g_settings.homeLat, g_settings.homeLon);
                WeatherSnapshot forecast;
                if (weather_fetch(g_settings.homeLat, g_settings.homeLon, forecast)) {
                    weather_store(forecast);
                    g_weatherDirty = true;
                    nextWeatherAt = millis() + WEATHER_REFRESH_MS;
                    Serial.println("[weather] forecast updated");
                } else {
                    nextWeatherAt = millis() + 60000UL;
                    Serial.println("[weather] fetch failed; retrying in 60s");
                }
            }
            if ((int32_t)(nowMs - nextWxRadarAt) >= 0) {
                Serial.println("[wxradar] fetching latest frame...");
                if (wx_radar_fetch(g_settings.homeLat, g_settings.homeLon)) {
                    g_wxRadarDirty = true;
                    nextWxRadarAt = millis() + WX_RADAR_REFRESH_MS;
                } else {
                    nextWxRadarAt = millis() + 60000UL;
                    Serial.println("[wxradar] fetch failed; retrying in 60s");
                }
            }
            if ((int32_t)(nowMs - nextCloudImageAt) >= 0) {
                Serial.println("[clouds] fetching satellite frame...");
                const CloudFetchResult cr = cloud_image_fetch(g_settings.homeLat, g_settings.homeLon);
                if (cr == CLOUD_FETCH_FAILED) {
                    nextCloudImageAt = millis() + 60000UL;
                    Serial.println("[clouds] fetch failed; retrying in 60s");
                } else if (cr == CLOUD_FETCH_NOT_READY) {
                    nextCloudImageAt = millis() + CLOUD_GIBS_NOT_READY_RETRY_MS;
                } else {
                    // The frame already on screen, a blank frame or no source is an answer,
                    // not a fault: wait the full refresh rather than asking again every minute.
                    // No source changes what the cloud view says, so it redraws too.
                    if (cr == CLOUD_FETCH_OK || cr == CLOUD_FETCH_NO_SOURCE) g_cloudImageDirty = true;
                    nextCloudImageAt = millis() + CLOUD_IMAGE_REFRESH_MS;
                }
            }
            // Then the on-demand lookups for the selected aircraft. Their timeouts are kept
            // short (see photo_client / route_client) so a slow photo server can't freeze the
            // feed for long; the next loop iteration polls again as soon as they return.
            // Route POSTs stay ROUTE_MIN_GAP_MS apart (adsb.im's terms): a lookup asked for
            // sooner waits, and the card shows "Looking up route..." until then.
            char wantCall[12];
            if ((routePostAt == 0 || millis() - routePostAt >= ROUTE_MIN_GAP_MS) &&
                route_pending(wantCall, sizeof(wantCall))) {
                RoutePlane plane;
                const bool seen = aircraft_by_call(wantCall, &plane);
                char from[40] = "", to[40] = "";
                if (seen) routePostAt = millis() | 1u;   // the POST below starts the next gap
                if (seen && route_fetch(wantCall, plane, from, sizeof(from), to, sizeof(to)))
                    Serial.printf("[route] %s: '%s' -> '%s'\n", wantCall, from, to);
                else if (!seen)
                    Serial.printf("[route] %s: not in the latest snapshot\n", wantCall);
                route_store(wantCall, from, to);   // empty -> "Route unavailable"; no refetch this session
            }
            char wantHex[10];
            if (photo_pending(wantHex, sizeof(wantHex))) photo_fetch(wantHex);
        }
        if (WIFI_ROAM_ENABLED && conn && roam_check(roam)) {   // between fetches, never inside one
            roamMoveAt = millis();
            roamRetried = false;
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

static void loadSettings() {
    Preferences p;
    p.begin("capsuleradar", true);
    g_settings.homeLat = p.getDouble("homeLat", HOME_LAT_DEFAULT);
    g_settings.homeLon = p.getDouble("homeLon", HOME_LON_DEFAULT);
    // Repair a value that can't work: an old install may hold the 250 km the web page once
    // offered (clamped to 150) or even 0 (divides by zero in geo::projectToScreen).
    g_settings.rangeKm = repairRangeKm(p.getFloat("rangeKm", RANGE_KM_DEFAULT));
    // floor of 5: a stored 0 would boot with the panel dark forever, looking like a dead board
    g_brightnessDay    = constrain(p.getInt("bright", BRIGHTNESS_DEFAULT), 5, 255);
    g_volume           = p.getInt("vol", 60);
    g_muted            = p.getBool("mute", false);
    g_alertMode        = constrain(p.getInt("alertmode", 2), 0, 3);
    g_proximityKm      = p.getFloat("proxkm", 0.0f);
    if (p.isKey("watchlist"))   // absent until a list is saved (getString would log an error)
        watchListClean(p.getString("watchlist", "").c_str(), g_watchList, sizeof g_watchList);
    g_useGps           = p.getBool("usegps", false);
    g_trailLen         = p.getInt("traillen", 2);
    g_maxAc            = p.getInt("maxac", 20);
    g_idleDimMs        = p.getUInt("idledim", IDLE_DIM_MS);
    g_fdSleep          = p.getBool("fdsleep", true);
    g_clockOn          = p.getBool("clock", true);
    g_units            = p.getInt("units", 0);
    g_tempUnit         = p.getInt("tempu", 0);
    g_tz               = p.getString("tz", TZ_STR);
    g_bigText          = p.getBool("bigtext", false);
    p.end();
    // fonts are baked into the widgets at creation time, so the large-text flag must be
    // in place before display::begin() builds the UI (loadSettings runs first in setup)
    ui_set_large_text(g_bigText);
    radar::setLargeText(g_bigText);
}

// The alert memory's table (alert_memory.h) goes in PSRAM, so it never touches the internal
// heap TLS needs; internal RAM only if PSRAM is short.
void *alert_memory_calloc(size_t n, size_t size) {
    return heap_caps_calloc_prefer(n, size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                   MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

// Audio alerts. g_alertMode (values kept stable for NVS; the web list shows them in a
// different order): 0 = off, 1 = emergency squawks only, 3 = new military aircraft +
// emergencies, 2 = new aircraft + emergencies (military included).
// g_proximityKm > 0 also pings (once) when an aircraft crosses into that radius: any aircraft,
// or, when the watch list holds entries, only one whose callsign is on it.
// "New" means not in range during the last ALERT_FORGET_MS (and "crosses into the radius"
// likewise): an aircraft that drops out of the feed for a poll or two, such as a low
// helicopter or one flying along the range edge, would otherwise ping every time it came back.
// Pings follow what is DRAWN (radar::isShown: in range and among the nearest aircraft the
// scope shows), so a beep always has a glyph to look at; one that is in range but not drawn
// pings when it first appears. Emergency squawks in range are always drawn (past every cap).
// An emergency squawk (7500/7600/7700) pings when the aircraft enters range squawking it, or
// when one already in range starts squawking it; again only if it wasn't squawking one in the
// last ALERT_EMERG_REPING_MS, so a squawk that flickers in the feed doesn't ping every poll.
// One sound per poll: each event offers its cue and only the most urgent plays, once, after
// the pass (emergency > alert > new; see alert_cue.h).
static void checkAudioEvents() {
    if (!audio_present()) return;
    static AlertMemory seen, seenProx, squawked;
    static bool first = true;
    static uint32_t lastNew = 0;
    if (!seen.ready() || !seenProx.ready() || !squawked.ready()) return;
    const uint32_t nowMs = millis();
    CuePick pick;
    for (const Aircraft &ac : g_snap) {
        const double d = geo::haversineKm(g_settings.homeLat, g_settings.homeLon, ac.lat, ac.lon);
        if (d > g_settings.rangeKm) continue;                 // in-range only
        if (!radar::isShown(ac.hex.c_str())) continue;        // and drawn on the scope
        const uint32_t id = acId(ac.hex.c_str());
        const bool isNew     = !first && !seen.recent(id, nowMs, ALERT_FORGET_MS);
        seen.touch(id, nowMs);
        const bool squawk    = acIsEmergency(ac.squawk);                // ac.military: feed dbFlags

        // emergency squawk: on entry or mid-flight, in any mode but off
        if (squawk) {
            if (!first && g_alertMode != 0 && !squawked.recent(id, nowMs, ALERT_EMERG_REPING_MS))
                pick.offer(AUDIO_EMERGENCY);                    // its own sound: three rising beeps
            squawked.touch(id, nowMs);
        }

        // proximity: fire once, when an aircraft first crosses into the radius (any drawn aircraft,
        // or only a watched one). Every aircraft inside is remembered, watched or not, so adding
        // one to the list later doesn't ping while it is already inside.
        if (g_proximityKm > 0.0f && d <= g_proximityKm) {
            if (!first && !seenProx.recent(id, nowMs, ALERT_FORGET_MS) &&
                watchListMatches(g_watchList, ac.flight.c_str()))
                pick.offer(AUDIO_ALERT);
            seenProx.touch(id, nowMs);
        }

        // new pings (on first appearing on the scope), gated by the alert mode
        if (isNew && !squawk) {                                           // squawks: above
            if (ac.military) { if (g_alertMode >= 2) pick.offer(AUDIO_ALERT); } // military: modes 2 and 3
            else if (g_alertMode == 2 && nowMs - lastNew > 3000)
                pick.offer(AUDIO_NEW);                                          // new contact (rate-limited)
        }
    }
    if (pick.any) {
        audio_play(pick.cue);
        if (pick.cue == AUDIO_NEW) lastNew = nowMs;   // the rate limit counts pings actually played
    }
    first = false;
}

// Feed query radius: wider than the display range (so off-range traffic shows as edge
// arrows) AND wide enough to cover the proximity-alert circle (else an alert radius larger
// than the query would never fire), clamped to keep busy-airspace downloads bounded.
static float queryRadiusKm() {
    float km = g_settings.rangeKm * ADSB_QUERY_MULT;
    if (g_proximityKm > 0.0f && g_proximityKm * 1.2f > km) km = g_proximityKm * 1.2f;
    return constrain(km, ADSB_QUERY_MIN_KM, ADSB_QUERY_MAX_KM);
}

// Move the radar centre (GPS fix, or back to the saved location when GPS is turned off). The
// radar re-projects the coastline and airports by itself; adsb_task re-queries the new area,
// so set the radius too (same formula as boot/zoom), or it would re-begin with a stale/zero
// g_requeryKm and fetch 0 aircraft. RAM only: the saved location is never overwritten.
static void setCentre(double lat, double lon) {
    g_settings.homeLat = lat; g_settings.homeLon = lon;
    g_requeryKm = queryRadiusKm();
    g_requery = true;
}

// Double-tap zoom: change the display range, persist it, and ask adsb_task to
// re-query at a matching radius (safely, on its own core). Re-render immediately.
static void onRangeChange(float km) {
    g_settings.rangeKm = km;
    Preferences p;
    p.begin("capsuleradar", false);
    p.putFloat("rangeKm", km);
    p.end();
    g_requeryKm = queryRadiusKm();
    g_requery = true;
    radar::update(g_snap, g_settings);   // instant visual zoom from the last snapshot
    ui_set_range_km(km);
    ui_on_data_updated();
}

// Persist the visual theme in NVS (called when the user holds the radar to switch it).
static void saveTheme(int t) {
    Preferences p;
    p.begin("capsuleradar", false);
    p.putInt("theme", t);
    p.end();
}

static void onThemeChanged(int t) {
    saveTheme(t);
    ui_apply_theme();   // range button follows the scope colour
}

// Convert a UTC broken-down time to time_t (mktime assumes local TZ, so flip to UTC0).
static time_t utc_to_time(struct tm *utc) {
    setenv("TZ", "UTC0", 1); tzset();
    const time_t t = mktime(utc);
    setenv("TZ", g_tz.c_str(), 1); tzset();   // restore the SAVED zone, not the Spain default
    return t;
}

// Seed the ESP system clock from the RTC so the clock/date are right before NTP.
static void rtc_seed_clock() {
    struct tm utc;
    if (!rtc_read(&utc)) { Serial.println("[rtc] no valid time stored"); return; }
    const time_t t = utc_to_time(&utc);
    struct timeval tv = { t, 0 };
    settimeofday(&tv, nullptr);
    Serial.println("[rtc] system clock seeded from RTC");
}

// Brightness: face-down sleep wins (screen off), then the idle clock, then the idle dim.
// The clock ramps the panel from the day brightness to clockB along with its animation,
// so the loop calls this on every pass; the panel is written only when the value changes.
// While the screen is off or idle-dimmed, a touch only wakes it (the clock takes its own
// wake touch, so it is left out).
static bool g_asleep    = false;   // face-down
static bool g_idle      = false;   // no touch for a while
static bool g_clockHold = false;   // idle with the clock on, but an emergency in range keeps the radar up
static void applyBrightness() {
    const int day = g_brightnessDay;
    int b = day;
    bool wakeOnly = false;
    // p is 0 on the pass that starts the clock (and a full LVGL repaint follows it), so test
    // clockRequested() too: falling through to the idle dim there would blink the panel.
    const float p = radar::clockProgress();
    if (radar::clockRequested() || p > 0) {
        const int clockB = max(day * CLOCK_BRIGHTNESS_PCT / 100, min(day, BRIGHTNESS_IDLE));
        b = day + (int)lroundf((float)(clockB - day) * p);
    } else if (g_idle && !g_clockHold) {
        b = min(day, BRIGHTNESS_IDLE);                           // idle only dims down
        wakeOnly = b < day;                                      // dimmed: a touch only wakes it
    }
    if (g_asleep) { b = 0; wakeOnly = true; }                    // face-down -> screen off
    static int shown = -1, wakeShown = -1;
    if (b != shown) { shown = b; display::setBrightness((uint8_t)b); wakeShown = -1; }   // resets wake-only
    if ((int)wakeOnly != wakeShown) { wakeShown = wakeOnly; display::setTouchWakeOnly(wakeOnly); }
}

// ----------------------------- configuration web --------------------------------
static WebServer g_web(80);

// ---- cross-site request guard (CSRF) ----
// A hostile web page can make the VICTIM's browser send requests to this device, which
// sits on the same LAN. It cannot read any answer (we send no CORS headers), so refusing
// the request defeats it. Two layers:
//  - requestCrossSite() refuses what the browser itself marks as cross-site. Over plain
//    http:// browsers send NO Sec-Fetch-Site (Fetch Metadata only goes to HTTPS and
//    localhost), but every cross-site POST carries Origin. That guards the POSTs (/save,
//    /wifi, /poweroff, /update): plain HTML forms send those, so they cannot carry a
//    custom header. Same-origin requests and header-less clients (curl, the IDE's
//    uploader) pass.
//  - refuseUnlessPageFetch() guards the live-setting GETs (/bright, /vol, ...) as well. A
//    cross-site <img src="http://capsuleradar.local/bright?v=5"> sends neither
//    Sec-Fetch-Site nor Origin, so these also demand the WEB_PAGE_HDR header. Only a script
//    can add a custom header, and a cross-origin fetch() with one needs a CORS preflight
//    this server never approves; <img>, links and forms cannot send it at all. The config
//    page's own fetch() calls (G() in its script) send it; curl needs -H 'X-Radar: 1'.
#define WEB_PAGE_HDR "X-Radar"
static bool requestCrossSite() {
    const String sfs = g_web.header("Sec-Fetch-Site");
    if (sfs.length() && sfs != "same-origin" && sfs != "none") return true;
    const String origin = g_web.header("Origin");
    if (origin.length()) {
        // "http://192.168.4.1" / "https://capsuleradar.local": compare the authority
        // with the Host header, ignoring default ports on either side.
        const int scheme = origin.indexOf("://");
        String auth = (scheme < 0) ? origin : origin.substring(scheme + 3);
        const int slash = auth.indexOf('/');
        if (slash >= 0) auth = auth.substring(0, slash);
        String host = g_web.hostHeader();
        if (auth.endsWith(":80"))  auth = auth.substring(0, auth.length() - 3);
        if (auth.endsWith(":443")) auth = auth.substring(0, auth.length() - 4);
        if (host.endsWith(":80"))  host = host.substring(0, host.length() - 3);
        if (host.endsWith(":443")) host = host.substring(0, host.length() - 4);
        if (!auth.equalsIgnoreCase(host)) return true;
    }
    return false;
}

// First line of every state-changing POST handler: rejects (and answers 403) or passes.
static bool refuseIfCrossSite() {
    if (!requestCrossSite()) return false;
    g_web.send(403, "text/plain", "cross-site request rejected");
    return true;
}

// First line of every live-setting GET handler (see the guard notes above).
static bool refuseUnlessPageFetch() {
    if (g_web.header(WEB_PAGE_HDR) != "1") {
        g_web.send(403, "text/plain", "missing " WEB_PAGE_HDR " header");
        return true;
    }
    return refuseIfCrossSite();
}

// A buzzer has no level (BOARD_HAS_BUZZER ignores the volume), so its page has no slider.
#if BOARD_HAS_BUZZER
#define VOL_HIDE " hidden"
#else
#define VOL_HIDE ""
#endif
// With neither a codec nor a buzzer (the 1.43), every Sound control is a silent no-op: no card.
#if BOARD_HAS_AUDIO || BOARD_HAS_BUZZER
#define SOUND_HIDE ""
#else
#define SOUND_HIDE " hidden"
#endif

static void handleRoot() {
    const int th = radar::theme();
    // The page's own list (WEB_RANGE_KM, config.h) ends at 150 km: it once offered 250,
    // which the feed query clamps to ADSB_QUERY_MAX_KM — the outer rings stayed empty.
    // The value submitted stays in km (the device works in km); only the label is shown in
    // the user's chosen distance unit so the config page matches the screen. A stored
    // range that isn't in the list (20 km from the zoom button) gets its own entry with its
    // exact value, so saving the form with the other fields leaves the range alone.
    const float    ufac  = (g_units == 0) ? 0.539957f : (g_units == 2 ? 0.621371f : 1.0f);
    const char    *uname = (g_units == 0) ? "nm" : (g_units == 2 ? "mi" : "km");
    String ropts;
    bool   rlisted = false;
    for (float rkm : WEB_RANGE_KM) {
        const bool sel = fabsf(rkm - g_settings.rangeKm) < 0.05f;
        if (sel) rlisted = true;
        char o[72];
        snprintf(o, sizeof(o), "<option value=%d%s>%.0f %s</option>",
                 (int)(rkm + 0.5f), sel ? " selected" : "", rkm * ufac, uname);
        ropts += o;
    }
    if (!rlisted) {
        char o[80];
        snprintf(o, sizeof(o), "<option value=%.2f selected>%.0f %s</option>",
                 g_settings.rangeKm, g_settings.rangeKm * ufac, uname);
        ropts += o;
    }
    const char *tnames[] = {"Phosphor", "Orb", "Amber CRT", "Military"};
    String topts;
    for (int i = 0; i < 4; ++i) {
        char o[80];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", i, i == th ? " selected" : "", tnames[i]);
        topts += o;
    }
    const int idleSecs[] = {10, 20, 30, 60, 120, 300, 1800, 3600, 7200, 14400, 28800};
    const int curIdle = (int)(g_idleDimMs / 1000);
    String iopts;
    for (int sV : idleSecs) {
        char lbl[16];
        if      (sV < 60)   snprintf(lbl, sizeof(lbl), "%d s", sV);
        else if (sV < 3600) snprintf(lbl, sizeof(lbl), "%d min", sV / 60);
        else                snprintf(lbl, sizeof(lbl), "%d h", sV / 3600);
        char o[96];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", sV, sV == curIdle ? " selected" : "", lbl);
        iopts += o;
    }
    { char o[64]; snprintf(o, sizeof(o), "<option value=0%s>Never</option>", curIdle == 0 ? " selected" : ""); iopts += o; }
    const char *unames[] = {"Aviation (ft, kt, nm, \xC2\xB0" "C)", "Metric (m, km/h, km, \xC2\xB0" "C)", "Imperial (ft, mph, mi, \xC2\xB0" "F)"};
    String uopts;
    for (int i = 0; i < 3; ++i) {
        char o[96];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", i, i == g_units ? " selected" : "", unames[i]);
        uopts += o;
    }
    const char *tunames[] = {"Same as Units", "\xC2\xB0" "C", "\xC2\xB0" "F"};
    String tuopts;
    for (int i = 0; i < 3; ++i) {
        char o[64];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", i, i == g_tempUnit ? " selected" : "", tunames[i]);
        tuopts += o;
    }
    const char *tlnames[] = {"Off", "Short", "Medium", "Long"};
    String tlopts;
    for (int i = 0; i < 4; ++i) {
        char o[64];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", i, i == g_trailLen ? " selected" : "", tlnames[i]);
        tlopts += o;
    }
    const int mxvals[] = {10, 15, 20, 30, 40, 60};   // max aircraft on the scope (<= feed cap)
    String mxopts;
    for (int mv : mxvals) {
        char o[64];
        snprintf(o, sizeof(o), "<option value=%d%s>%d</option>", mv, mv == g_maxAc ? " selected" : "", mv);
        mxopts += o;
    }
    // minimum-altitude filter options (stored in ft; labels show ft + km for clarity)
    const struct { int ft; const char *lbl; } mavals[] = {
        {0, "Off"}, {5000, "&gt; 5,000 ft (1.5 km)"}, {10000, "&gt; 10,000 ft (3 km)"},
        {20000, "&gt; 20,000 ft (6 km)"}, {33000, "&gt; 33,000 ft (10 km)"},
    };
    String maopts;
    for (auto &mv : mavals) {
        char o[96];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", mv.ft, mv.ft == g_minAltFt ? " selected" : "", mv.lbl);
        maopts += o;
    }
    // maximum-altitude filter (heli / low-traffic spotting): same steps, "below" phrasing
    const struct { int ft; const char *lbl; } mbvals[] = {
        {0, "Off"}, {5000, "&lt; 5,000 ft (1.5 km)"}, {10000, "&lt; 10,000 ft (3 km)"},
        {20000, "&lt; 20,000 ft (6 km)"},
    };
    String mbopts;
    for (auto &mv : mbvals) {
        char o[96];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", mv.ft, mv.ft == g_maxAltFt ? " selected" : "", mv.lbl);
        mbopts += o;
    }
    // Shown in this order; the values are the stored g_alertMode (3 was added later).
    const struct { int v; const char *name; } amodes[] = {
        {0, "Off"}, {1, "Emergencies only"}, {3, "New military aircraft + emergencies"},
        {2, "New aircraft + emergencies"}};
    String aopts;
    for (const auto &am : amodes) {
        char o[96];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", am.v, am.v == g_alertMode ? " selected" : "", am.name);
        aopts += o;
    }
    const int proxUnit[] = {0, 2, 5, 10, 25};   // 0 = off; rest in the user's distance unit
    String popts;
    for (int pv : proxUnit) {
        const float pkm = (pv == 0) ? 0.0f : (pv / ufac);   // user unit -> km (value submitted)
        const bool  sel = (pv == 0) ? (g_proximityKm <= 0.0f) : (fabsf(g_proximityKm - pkm) < 0.4f);
        char lbl[24];
        if (pv == 0) snprintf(lbl, sizeof(lbl), "Off");
        else         snprintf(lbl, sizeof(lbl), "%d %s", pv, uname);
        char o[80];
        snprintf(o, sizeof(o), "<option value=%.3f%s>%s</option>", pkm, sel ? " selected" : "", lbl);
        popts += o;
    }
    String tzopts;   // time-zone dropdown (value = index into TZOPTS; mapped to POSIX TZ on save)
    for (int i = 0; i < TZOPTS_N; ++i) {
        char o[128];
        snprintf(o, sizeof(o), "<option value=%d data-off=%d data-dst=%d%s>%s</option>",
                 i, TZOPTS[i].offMin, TZOPTS[i].dst, g_tz == TZOPTS[i].tz ? " selected" : "", TZOPTS[i].label);
        tzopts += o;
    }
    // The location fields and the map show the SAVED location, not the live centre: a GPS fix
    // may have moved the centre, and Save (for any setting in that form) would store the fix.
    Preferences sp;
    sp.begin("capsuleradar", true);
    const double savedLat = sp.getDouble("homeLat", HOME_LAT_DEFAULT);
    const double savedLon = sp.getDouble("homeLon", HOME_LON_DEFAULT);
    sp.end();
    String gpsRow;   // only on the -G variant: offer to auto-set the centre from GPS
    if (gps_present()) {
        if (g_useGps && (g_settings.homeLat != savedLat || g_settings.homeLon != savedLon)) {
            // "Store this position" saves the GPS centre as the location right away (/gpsstore).
            char note[640];
            snprintf(note, sizeof(note),
                     "<div id=gn style='display:flex;align-items:center;gap:10px;font-size:12px;margin:8px 0 6px;"
                     "padding:8px 10px;border:1px solid #2a4a39;border-radius:8px;background:#0c1a12'>"
                     "<span style='flex:1'>Radar currently centered on the GPS position (%.5f, %.5f), %.1f %s from the "
                     "manually specified location above.</span><button type=button class=sec "
                     "style='flex:none;width:auto;margin:0;padding:6px 10px;font-size:12px' "
                     "onclick='UG()'>Store this position</button></div>",
                     g_settings.homeLat, g_settings.homeLon,
                     geo::haversineKm(savedLat, savedLon, g_settings.homeLat, g_settings.homeLon) * ufac, uname);
            gpsRow += note;
        }
        gpsRow += "<label><input type=checkbox class=ck ";
        gpsRow += g_useGps ? "checked" : "";
        gpsRow += " onchange='gp(this.checked)'>Use GPS for location *</label>";
        gpsRow += "<div style='font-size:12px;opacity:.6;margin:-2px 0 6px'>"
                  "When on, the location above is used until the GPS gets a fix, then it takes over. "
                  "Turning it off goes back to it.<br>"
                  "* Applies immediately; Save &amp; restart not needed.</div>";
    }
    // 16 KB: the page outgrew 10 KB (~10.3 KB with the GPS row), and snprintf silently cut
    // off the closing </script>, so none of the live-setting handlers existed in the browser.
    static const size_t BUFSZ = 16384;
    static char *buf = (char *)ps_malloc(BUFSZ);   // PSRAM: keep this big page buffer off the scarce
    if (!buf) return;                              //   internal heap (the contiguous RAM mbedTLS needs)
    const int len = snprintf(buf, BUFSZ,
        "<!DOCTYPE html><html><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>Capsule Radar</title>"
        "<link rel=stylesheet href='https://unpkg.com/leaflet@1.9.4/dist/leaflet.css'>"
        "<script src='https://unpkg.com/leaflet@1.9.4/dist/leaflet.js'></script>"
        "<style>"
        "*{box-sizing:border-box}"
        "body{background:radial-gradient(circle at 50%% -10%%,#0a1f15,#04100a 70%%);color:#cdd6d1;"
        "font-family:system-ui,-apple-system,sans-serif;margin:0 auto;padding:20px;max-width:480px;min-height:100vh}"
        ".hd{display:flex;align-items:center;gap:12px;margin-bottom:16px}"
        ".dot{width:44px;height:44px;border-radius:50%%;border:2px solid #1dff86;position:relative;"
        "overflow:hidden;flex:0 0 auto;box-shadow:0 0 16px rgba(29,255,134,.4)}"
        ".dot::before{content:'';position:absolute;inset:0;animation:sw 3s linear infinite;"
        "background:conic-gradient(from 0deg,transparent 45%%,rgba(29,255,134,.65))}"
        "@keyframes sw{to{transform:rotate(360deg)}}"
        "h1{color:#1dff86;font-size:20px;margin:0}.sub{color:#6f8c7d;font-size:12px;margin:2px 0 0}"
        ".t{color:#1dff86;font-size:11px;letter-spacing:1.5px;text-transform:uppercase;margin-bottom:10px;opacity:.85}"
        "label{display:block;margin:12px 0 4px;color:#9affc8;font-size:13px}"
        "input,select{width:100%%;box-sizing:border-box;padding:10px;border-radius:8px;border:1px solid #2a4a39;"
        "background:#0c1a12;color:#eafff3;font-size:16px}"
        "input:focus,select:focus{outline:none;border-color:#1dff86;box-shadow:0 0 0 2px rgba(29,255,134,.18)}"
        "button{margin-top:16px;width:100%%;padding:12px;border:0;border-radius:8px;background:#1dff86;"
        "color:#04140b;font-weight:700;font-size:16px}button:active{opacity:.85}"
        ".w{background:#ffb23c}.card{background:rgba(10,20,14,.85);border:1px solid #1f3a2b;border-radius:14px;padding:16px;margin-bottom:14px}"
        ".ft{color:#5f7a6c;font-size:12px;text-align:center;margin-top:6px}.ft code{color:#9affc8}"
        ".ck{width:auto;display:inline;margin-right:8px;vertical-align:middle}"
        ".sec{background:#0c1a12!important;color:#1dff86!important;border:1px solid #2a4a39!important}"
        "#map{height:220px;border-radius:10px;margin:6px 0 8px;border:1px solid #2a4a39;z-index:0}"
        "</style></head><body>"
        "<div class=hd><div class=dot></div><div><h1>Capsule Radar</h1><p class=sub>Live ADS-B radar &middot; configuration</p></div></div>"
        "<div class=card><div class=t>Location &amp; range</div><form method=POST action=/save>"
        "<label>Center point &mdash; tap the map or drag the pin</label>"
        "<div id=map></div>"
        "<label>Center latitude</label><input id=lat name=lat value='%.5f'>"
        "<label>Center longitude</label><input id=lon name=lon value='%.5f'>"
        "%s"
        "<label>Display range</label><select name=range>%s</select>"
        "<label>Theme</label><select name=theme>%s</select>"
        "<label>Time zone</label><select name=tz>%s</select>"
        "<button>Save &amp; restart</button></form></div>"
        "<div class=card><div class=t>Display</div>"
        "<label>Brightness</label>"
        "<input type=range min=5 max=255 value='%d' oninput='b(this.value,0)' onchange='b(this.value,1)'>"
        "<label>Clock or dim after</label><select onchange='d(this.value)'>%s</select>"
        "<label><input type=checkbox class=ck %s onchange='cl(this.checked)'>Show a clock instead of dimming (radar screen)</label>"
        "<label><input type=checkbox class=ck %s onchange='fd(this.checked)'>Screen off when placed face-down</label>"
        "<label><input type=checkbox class=ck %s onchange='sw(this.checked)'>Show radar sweep</label>"
        "<label><input type=checkbox class=ck %s onchange='ap(this.checked)'>Show airports</label>"
        "<label><input type=checkbox class=ck %s onchange='hg(this.checked)'>Hide aircraft on the ground</label>"
        "<label>Minimum altitude</label><select onchange='ma(this.value)'>%s</select>"
        "<label>Maximum altitude</label><select onchange='mb(this.value)'>%s</select>"
        "<label><input type=checkbox class=ck %s onchange='mo(this.checked)'>Military aircraft only</label>"
        "<label>Aircraft trails</label><select onchange='tl(this.value)'>%s</select>"
        "<label>Max aircraft on screen</label><select onchange='mx(this.value)'>%s</select>"
        "<label><input type=checkbox class=ck %s onchange='bt(this.checked)'>Large text (restarts the device)</label>"
        "<label>Screen rotation (degrees clockwise)</label>"
        "<input type=number min=0 max=359 step=1 value='%d' onchange='ro(this.value)'>"
        "<label>Units</label><select onchange='u(this.value)'>%s</select>"
        "<label>Weather temperature</label><select onchange='tu(this.value)'>%s</select></div>"
        "<div class=card" SOUND_HIDE "><div class=t>Sound</div>"
        "<div" VOL_HIDE "><label>Volume</label>"
        "<input type=range min=0 max=100 value='%d' oninput='v(this.value,0)' onchange='v(this.value,1)'></div>"
        "<label><input type=checkbox class=ck %s onchange='m(this.checked)'>Mute alerts</label>"
        "<label>Alert on</label><select onchange='al(this.value)'>%s</select>"
        "<label>Proximity alert</label><select onchange='px(this.value)'>%s</select>"
        "<div id=wl style='%smargin:6px 0 0 4px;padding-left:10px;border-left:2px solid #2a4a39'>"
        "<label style='margin-top:4px'>Proximity alert only for (optional)</label>"
        "<input id=wli maxlength=" WL_STR(WATCH_LIST_MAX_CHARS) " value='%s' placeholder='e.g. UAL*, N45091, G-ARZB' onchange='wl(this.value)'>"
        "<div style='font-size:12px;opacity:.6;margin:4px 0 0'>Limits the proximity alert to these callsigns, as the radar labels show them, "
        "separated by commas or spaces; * stands for any letters or digits (UAL*, N45*). Leave blank for every aircraft.</div></div>"
        "<button type=button class=sec onclick='t()'>Test ping</button></div>"
        "<div class=card><div class=t>Network</div>"
        "<p style='color:#9affc8;font-size:13px;margin:0 0 4px'>Forget the saved WiFi and reopen the setup portal.</p>"
        "<form method=POST action=/wifi onsubmit=\"return confirm('Forget the saved WiFi and reopen the setup portal?')\"><button class=w>Reset WiFi</button></form></div>"
        "<p class=ft>Reach me at <code>capsuleradar.local</code> &middot; <a href=/update style='color:#9affc8'>Firmware update</a> &middot; v" FW_VERSION "</p>"
        "<script>"
        "var C=[%.5f,%.5f];var MAP=L.map('map').setView(C,10);"
        "L.tileLayer('https://tile.openstreetmap.org/{z}/{x}/{y}.png',{maxZoom:19,attribution:'(c) OpenStreetMap'}).addTo(MAP);"
        "var MK=L.marker(C,{draggable:true}).addTo(MAP);"
        "function S(p){document.getElementById('lat').value=p.lat.toFixed(5);document.getElementById('lon').value=p.lng.toFixed(5);}"
        // "Store this position" (GPS note): the board saves its GPS centre and answers "lat,lon";
        // show it in the fields and on the pin, and drop the note (the GPS centre is now saved).
        "function UG(){fetch('/gpsstore',{headers:{'" WEB_PAGE_HDR "':'1'}}).then(function(r){"
        "return r.ok?r.text():null}).then(function(t){if(!t)return;var a=t.split(','),"
        "p=L.latLng(+a[0],+a[1]);MK.setLatLng(p);MAP.panTo(p);S(p);"
        "document.getElementById('gn').style.display='none'})}"
        "MK.on('dragend',function(){S(MK.getLatLng());});"
        "MAP.on('click',function(e){MK.setLatLng(e.latlng);S(e.latlng);});"
        "setTimeout(function(){MAP.invalidateSize();},300);"
        "function G(p){fetch(p,{headers:{'" WEB_PAGE_HDR "':'1'}})}"
        // A slider fires a request per step while it's dragged, and the server answers one at a
        // time, so a fast drag could land out of order and leave an in-between value. SQ sends one
        // request at a time per slider and keeps only the newest waiting one; the release value
        // (with &save=1) comes last, so it is the one that sticks. Test ping waits for it.
        "var Q={};"
        "function SQ(k,p){if(Q[k]){Q[k].n=p;return}Q[k]={};"
        "fetch(p,{headers:{'" WEB_PAGE_HDR "':'1'}}).catch(function(){}).then(function(){"
        "var n=Q[k].n,f=Q[k].f;delete Q[k];if(n){SQ(k,n);Q[k].f=f}else if(f)f()})}"
        "function b(v,s){SQ('b','/bright?v='+v+(s?'&save=1':''))}"
        "function v(x,s){SQ('v','/vol?v='+x+(s?'&save=1':''))}"
        "function m(c){G('/vol?mute='+(c?1:0)+'&save=1')}"
        "function t(){if(Q.v)Q.v.f=function(){G('/vol?test=1')};else G('/vol?test=1')}"
        "function d(v){G('/idle?v='+v+'&save=1')}"
        "function fd(c){G('/fdsleep?v='+(c?1:0)+'&save=1')}"
        "function sw(c){G('/sweep?v='+(c?1:0)+'&save=1')}"
        "function ap(c){G('/airports?v='+(c?1:0)+'&save=1')}"
        "function hg(c){G('/ground?v='+(c?1:0)+'&save=1')}"
        "function ma(v){G('/altmin?v='+v+'&save=1')}"
        "function mb(v){G('/altmax?v='+v+'&save=1')}"
        "function mo(c){G('/milonly?v='+(c?1:0)+'&save=1')}"
        "function tl(v){G('/trail?v='+v+'&save=1')}"
        "function mx(v){G('/maxac?v='+v+'&save=1')}"
        "function bt(c){G('/bigtext?v='+(c?1:0)+'&save=1')}"
        "function ro(v){G('/rotate?v='+v+'&save=1')}"
        "function u(v){G('/units?v='+v+'&save=1')}"
        "function tu(v){G('/tempu?v='+v+'&save=1')}"
        "function al(v){G('/alerts?mode='+v+'&save=1')}"
        "function px(v){G('/alerts?prox='+v+'&save=1');document.getElementById('wl').style.display=+v?'':'none'}"
        "function wl(v){fetch('/alerts?watch='+encodeURIComponent(v)+'&save=1',{headers:{'" WEB_PAGE_HDR "':'1'}})"
        ".then(function(r){return r.text()}).then(function(t){document.getElementById('wli').value=t}).catch(function(){})}"
        "function gp(c){G('/gps?v='+(c?1:0)+'&save=1')}"
        "function cl(c){G('/clock?v='+(c?1:0)+'&save=1')}"
        // auto-pick the visitor's time zone from their browser clock (only if they haven't set one)
        "var TZSET=%d;(function(){if(TZSET)return;"
        "var d=new Date(),j=new Date(d.getFullYear(),0,1).getTimezoneOffset(),"
        "u=new Date(d.getFullYear(),6,1).getTimezoneOffset(),o=-Math.max(j,u),s=(j!=u)?1:0,"
        "e=document.querySelector('select[name=tz]'),b=-1,i;"
        "for(i=0;i<e.options.length;i++){if(+e.options[i].dataset.off===o&&+e.options[i].dataset.dst===s){b=i;break;}}"
        "if(b<0)for(i=0;i<e.options.length;i++){if(+e.options[i].dataset.off===o){b=i;break;}}"
        "if(b>=0)e.selectedIndex=b;})();</script></body></html>",
        savedLat, savedLon, gpsRow.c_str(), ropts.c_str(), topts.c_str(),
        tzopts.c_str(),
        g_brightnessDay, iopts.c_str(), g_clockOn ? "checked" : "", g_fdSleep ? "checked" : "", g_showSweep ? "checked" : "",
        g_showAirports ? "checked" : "", g_hideGround ? "checked" : "", maopts.c_str(), mbopts.c_str(), g_milOnly ? "checked" : "",
        tlopts.c_str(), mxopts.c_str(), g_bigText ? "checked" : "", g_rotation, uopts.c_str(), tuopts.c_str(),
        g_volume, g_muted ? "checked" : "", aopts.c_str(), popts.c_str(),
        g_proximityKm > 0.0f ? "" : "display:none;", g_watchList,
        savedLat, savedLon, (g_tz == TZ_STR ? 0 : 1));
    if (len >= (int)BUFSZ)   // truncated page = broken <script>; make it loud, not silent
        Serial.printf("[web] config page truncated: %d bytes > %u buffer\n", len, (unsigned)BUFSZ);
    g_web.send(200, "text/html", buf);
}

// Nothing saved and no restart when an input is invalid: the browser shows this short
// error page instead of the device rebooting centred on (0,0).
static void sendSaveError(const char *field) {
    String body = "<body style='background:#06100a;color:#ffb23c;font-family:sans-serif;padding:24px'>"
                  "Not saved: <b>";
    body += field;
    body += "</b> must be a number like 38.8409 (dot or comma). "
            "<a href='/' style='color:#1dff86'>Back to settings</a></body>";
    g_web.send(400, "text/html", body);
}

static void handleSave() {
    if (refuseIfCrossSite()) return;
    // Validate EVERYTHING first, write only if all fields pass. String::toDouble() used
    // to accept "" (0) and "38,84" (38) — both inside the valid range, both saved.
    double lat = 0.0, lon = 0.0, range = 0.0;
    if (g_web.hasArg("lat")) {
        if (!parseDoubleStrict(g_web.arg("lat").c_str(), &lat)) return sendSaveError("latitude");
        if (lat < -90.0 || lat > 90.0)          return sendSaveError("latitude (must be -90..90)");
    }
    if (g_web.hasArg("lon")) {
        if (!parseDoubleStrict(g_web.arg("lon").c_str(), &lon)) return sendSaveError("longitude");
        if (lon < -180.0 || lon > 180.0)        return sendSaveError("longitude (must be -180..180)");
    }
    if (g_web.hasArg("range")) {
        if (!parseDoubleStrict(g_web.arg("range").c_str(), &range)) return sendSaveError("display range");
    }
    const int tzIdx = g_web.hasArg("tz") ? g_web.arg("tz").toInt() : -1;

    Preferences p;
    p.begin("capsuleradar", false);
    if (g_web.hasArg("lat"))   p.putDouble("homeLat", lat);
    if (g_web.hasArg("lon"))   p.putDouble("homeLon", lon);
    // range: repaired, not snapped — never 0 (divides by zero in geo::projectToScreen)
    if (g_web.hasArg("range")) p.putFloat("rangeKm", repairRangeKm((float)range));
    if (g_web.hasArg("theme")) p.putInt("theme", g_web.arg("theme").toInt());
    if (tzIdx >= 0 && tzIdx < TZOPTS_N) p.putString("tz", TZOPTS[tzIdx].tz);
    p.end();
    g_web.send(200, "text/html",
        "<meta http-equiv=refresh content='4;url=/'><body style='background:#06100a;color:#1dff86;"
        "font-family:sans-serif;padding:24px'>Saved. Restarting&hellip;</body>");
    delay(400);
    ESP.restart();
}

static void handleWifi() {
    if (refuseIfCrossSite()) return;
    g_web.send(200, "text/html",
        "<title>Capsule Radar - WiFi reset</title>"
        "<body style='background:#06100a;color:#ffb23c;font-family:sans-serif;padding:24px'>"
        "WiFi reset. Join the <b>CapsuleRadar-Setup</b> WiFi network to set it up again; the setup "
        "page usually opens by itself, or go to <a href=http://192.168.4.1/ style='color:#9affc8'>"
        "192.168.4.1</a>. Once it's back on your network, the radar is at "
        "<a href=http://capsuleradar.local/ style='color:#9affc8'>capsuleradar.local</a>."
        // leave /wifi in the address bar and a later reload would send the reset again
        "<script>history.replaceState(null,'','/')</script></body>");
    delay(400);                     // let the response reach the browser
    // The driver stores the saved AP in its own NVS namespace ("nvs.net80211"). On Arduino
    // core 3.x both wm.resetSettings() and WiFi.disconnect(true,true) can silently no-op
    // (they fail once the driver is off), so v1.3.19's reset still reconnected. Erasing that
    // namespace directly is unconditional — it works whatever state the WiFi driver is in.
    g_wm.resetSettings();           // best-effort driver-level erase first...
    WiFi.disconnect(false, true);   // ...keep WiFi up so the erase can actually run
    delay(100);
    nvs_handle_t h;                 // ...then the guaranteed path: wipe the driver's namespace
    if (nvs_open("nvs.net80211", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    delay(300);                     // let NVS finish committing before the reboot
    ESP.restart();
}

static void handleBright() {
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_brightnessDay = constrain((int)g_web.arg("v").toInt(), 5, 255);  // floor 5: 0 looks like a dead board
        applyBrightness();
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("bright", g_brightnessDay);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleVol() {
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v"))    { g_volume = constrain((int)g_web.arg("v").toInt(), 0, 100); audio_set_volume(g_volume); }
    if (g_web.hasArg("mute")) { g_muted = g_web.arg("mute").toInt() != 0; audio_set_muted(g_muted); }
    if (g_web.hasArg("save")) {
        Preferences p;
        p.begin("capsuleradar", false);
        p.putInt("vol", g_volume);
        p.putBool("mute", g_muted);
        p.end();
    }
    if (g_web.hasArg("test")) {
        const int t = g_web.arg("test").toInt();
        if (t == 2)      audio_selftest();              // long tone, ignores mute
        else if (t == 3) audio_play(AUDIO_EMERGENCY);   // check the alert sounds by ear
        else if (t == 4) audio_play(AUDIO_ALERT);
        else             audio_play(AUDIO_NEW);
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleAlerts() {   // what triggers the alert sound (live)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("mode")) g_alertMode   = constrain((int)g_web.arg("mode").toInt(), 0, 3);
    if (g_web.hasArg("prox")) {
        g_proximityKm = g_web.arg("prox").toFloat();   // km (0 = off)
        g_requeryKm = queryRadiusKm();                 // the query must cover the new alert circle
        g_requery = true;
    }
    if (g_web.hasArg("watch"))   // tidied before it is kept, so it is safe to put back into the page
        watchListClean(g_web.arg("watch").c_str(), g_watchList, sizeof g_watchList);
    if (g_web.hasArg("save")) {
        Preferences p;
        p.begin("capsuleradar", false);
        p.putInt("alertmode", g_alertMode);
        p.putFloat("proxkm", g_proximityKm);
        if (g_web.hasArg("watch")) p.putString("watchlist", g_watchList);
        p.end();
    }
    g_web.send(200, "text/plain", g_web.hasArg("watch") ? g_watchList : "ok");   // the page shows the tidied list
}

static void handleIdle() {   // idle auto-dim timeout (seconds; 0 = never)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        const long s = g_web.arg("v").toInt();
        g_idleDimMs = (s <= 0) ? 0 : (uint32_t)s * 1000;
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putUInt("idledim", g_idleDimMs);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleUnits() {   // measurement units preset (live re-render)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_units = constrain((int)g_web.arg("v").toInt(), 0, 2);
        ui_set_units(g_units);
        ui_set_range_km(g_settings.rangeKm);   // refresh the zoom-button label
        ui_on_data_updated();                  // re-render card/list/stats in the new units
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("units", g_units);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleTempUnit() {   // weather temperature unit (live re-render)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_tempUnit = constrain((int)g_web.arg("v").toInt(), 0, 2);
        ui_set_temp_unit(g_tempUnit);
        ui_on_data_updated();                  // re-render the weather view if it is on screen
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("tempu", g_tempUnit);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleSweep() {   // show/hide the rotating sweep line (live)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_showSweep = g_web.arg("v").toInt() != 0;
        radar::setSweepEnabled(g_showSweep);          // loop()/core 1: safe to touch LVGL
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putBool("sweep", g_showSweep);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleClock() {   // idle clock on/off (live; off = the plain idle dim)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_clockOn = g_web.arg("v").toInt() != 0;      // loop() starts or ends it on its next pass
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putBool("clock", g_clockOn);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleTrail() {   // aircraft trail length 0/1/2/3 (live)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_trailLen = constrain((int)g_web.arg("v").toInt(), 0, 3);
        radar::setTrailLength(g_trailLen);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("traillen", g_trailLen);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleAltMin() {   // minimum-altitude feed filter, ft (applies from the next poll)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_minAltFt = constrain((int)g_web.arg("v").toInt(), 0, 60000);
        g_adsb.setMinAltFt((float)g_minAltFt);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("minalt", g_minAltFt);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleAltMax() {   // maximum-altitude feed filter, ft (applies from the next poll)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_maxAltFt = constrain((int)g_web.arg("v").toInt(), 0, 60000);
        g_adsb.setMaxAltFt((float)g_maxAltFt);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("maxalt", g_maxAltFt);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleMilOnly() {   // military-only feed filter (applies from the next poll)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_milOnly = g_web.arg("v").toInt() != 0;
        g_adsb.setMilitaryOnly(g_milOnly);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putBool("milonly", g_milOnly);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleBigText() {   // accessibility: large fonts. Fonts are baked at UI creation,
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {    // so persist the flag and reboot cleanly to apply it.
        g_bigText = g_web.arg("v").toInt() != 0;
        Preferences p;
        p.begin("capsuleradar", false);
        p.putBool("bigtext", g_bigText);
        p.end();
        g_rebootAtMs = millis() + 1200;   // let this response reach the browser first
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleMaxAc() {   // max aircraft drawn on the scope (live)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_maxAc = constrain((int)g_web.arg("v").toInt(), 1, ADSB_MAX_AIRCRAFT);
        radar::setMaxOnScreen(g_maxAc);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("maxac", g_maxAc);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleAirports() {   // show/hide airport markers (live)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_showAirports = g_web.arg("v").toInt() != 0;
        radar::setAirportsEnabled(g_showAirports);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putBool("airports", g_showAirports);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleFdSleep() {   // face-down sleep (screen off when flipped over) on/off
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_fdSleep = g_web.arg("v").toInt() != 0;
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putBool("fdsleep", g_fdSleep);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "OK");
}

static void handleGround() {   // hide/show on-ground aircraft (applies from the next feed poll)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_hideGround = g_web.arg("v").toInt() != 0;
        g_adsb.setHideGround(g_hideGround);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putBool("hideground", g_hideGround);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleRotate() {   // arbitrary clockwise display rotation, applied live
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        g_rotation = constrain((int)g_web.arg("v").toInt(), 0, 359);
        display::setRotation((uint16_t)g_rotation);
        g_rotation = display::rotation();
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("rotDeg", g_rotation);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleGps() {   // auto-set the centre point from the LC76G GPS (-G variant)
    if (refuseUnlessPageFetch()) return;
    if (g_web.hasArg("v")) {
        const bool wasOn = g_useGps;
        g_useGps = g_web.arg("v").toInt() != 0;
        Preferences p;
        p.begin("capsuleradar", !g_web.hasArg("save"));
        if (g_web.hasArg("save")) p.putBool("usegps", g_useGps);
        // Turned off: go back to the saved location now (a GPS fix may have moved the centre),
        // rather than keeping the last fix until a restart.
        if (wasOn && !g_useGps) {
            const double lat = p.getDouble("homeLat", HOME_LAT_DEFAULT);
            const double lon = p.getDouble("homeLon", HOME_LON_DEFAULT);
            if (lat != g_settings.homeLat || lon != g_settings.homeLon) {
                setCentre(lat, lon);
                Serial.println("[gps] off: back to the saved location");
            }
        }
        p.end();
    }
    g_web.send(200, "text/plain", "ok");
}

// "Store this position" on the web page: save the GPS centre as the location (no restart; the
// radar is already centred there). Only while GPS is on and has moved the centre.
static void handleGpsStore() {
    if (refuseUnlessPageFetch()) return;
    Preferences p;
    p.begin("capsuleradar", false);
    const bool moved = p.getDouble("homeLat", HOME_LAT_DEFAULT) != g_settings.homeLat ||
                       p.getDouble("homeLon", HOME_LON_DEFAULT) != g_settings.homeLon;
    if (!g_useGps || !moved) {
        p.end();
        g_web.send(409, "text/plain", "no GPS position to store");
        return;
    }
    p.putDouble("homeLat", g_settings.homeLat);
    p.putDouble("homeLon", g_settings.homeLon);
    p.end();
    Serial.println("[gps] GPS position stored as the location");
    char out[40];
    snprintf(out, sizeof(out), "%.5f,%.5f", g_settings.homeLat, g_settings.homeLon);
    g_web.send(200, "text/plain", out);
}

// Render-path timing counters (perf.h). Reading them only resets their maxima; ?bench=1 also
// runs the benchmark, which pages the UI, so it needs the page header like a live setting.
static void handlePerf() {
    const bool bench = g_web.hasArg("bench");
    if (bench && refuseUnlessPageFetch()) return;
    static const size_t BUFSZ = 4096;             // room for the per-task lines after the counters
    static char *buf = (char *)ps_malloc(BUFSZ);   // PSRAM, like the config page buffer
    if (!buf) { g_web.send(500, "text/plain", "no memory"); return; }
    size_t k = perf::report(buf, BUFSZ);
    if (bench) perf::bench(buf + k, BUFSZ - k);
    g_web.send(200, "text/plain", buf);
}

// ---- browser OTA: upload an app .bin over WiFi and self-flash ----
static void handleUpdatePage() {
    g_web.send(200, "text/html",
        "<!DOCTYPE html><html><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>Capsule Radar - Update</title><style>"
        "body{background:radial-gradient(circle at 50% -10%,#0a1f15,#04100a 70%);color:#cdd6d1;"
        "font-family:system-ui,sans-serif;margin:0 auto;padding:20px;max-width:480px;min-height:100vh}"
        "h1{color:#1dff86;font-size:20px}.card{background:rgba(10,20,14,.85);border:1px solid #1f3a2b;border-radius:14px;padding:16px}"
        "input,button{width:100%;box-sizing:border-box;padding:11px;border-radius:8px;margin-top:8px;font-size:16px}"
        "input{background:#0c1a12;color:#eafff3;border:1px solid #2a4a39}"
        "button{border:0;background:#1dff86;color:#04140b;font-weight:700}"
        "#bar{height:12px;background:#0c1a12;border-radius:6px;overflow:hidden;margin-top:14px;display:none}"
        "#fill{height:100%;width:0;background:#1dff86;transition:width .2s}#msg{margin-top:10px;color:#9affc8;font-size:13px}"
        "a{color:#1dff86}p{color:#9affc8;font-size:13px}"
        "</style></head><body><h1>Firmware update (OTA)</h1><div class=card>"
        "<p>Upload the <b>app firmware</b> <code>CapsuleRadar-ota.bin</code> from the GitHub release. "
        "Do NOT use the merged flash image here.</p>"
        "<input type=file id=f accept='.bin'>"
        "<button onclick=u()>Update over WiFi</button>"
        "<div id=bar><div id=fill></div></div><div id=msg></div></div>"
        "<p style='text-align:center;margin-top:14px'><a href=/>&larr; Back to settings</a></p>"
        "<script>function u(){var f=document.getElementById('f').files[0];if(!f){return}"
        "var x=new XMLHttpRequest(),fd=new FormData();fd.append('f',f);"
        "document.getElementById('bar').style.display='block';"
        "x.upload.onprogress=function(e){if(e.lengthComputable)document.getElementById('fill').style.width=(e.loaded/e.total*100)+'%'};"
        "x.onload=function(){var t=x.responseText;document.getElementById('msg').innerText=t=='OK'?t+' - rebooting...':t;};"
        "x.onerror=function(){document.getElementById('msg').innerText='Upload failed'};"
        "x.open('POST','/update');x.send(fd);}</script></body></html>");
}

static void handleUpdateUpload() {
    HTTPUpload &up = g_web.upload();
    if (up.status == UPLOAD_FILE_START) {
        g_updateDone = false;
        g_updateBlocked = requestCrossSite();   // can't answer from here: 403 goes out on completion
        if (g_updateBlocked) { Serial.println("[update] upload refused (cross-site)"); return; }
        g_otaBusy = true;                       // no WiFi moves while an image is coming in
        Serial.printf("[update] start: %s\n", up.filename.c_str());
        display::holdDarkForUpdate(true);       // the 2.1's picture jitters during flash writes
        g_updateDarkMs = millis();
        // An earlier upload that never reached END (page closed, WiFi drop) leaves Update
        // "running"; begin() then fails and EVERY later upload bricks at 0 % until a
        // reboot. Abort any stale session first, then start clean.
        if (Update.isRunning()) Update.abort();
        if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (!g_updateBlocked && Update.isRunning() &&
            Update.write(up.buf, up.currentSize) != up.currentSize) Update.printError(Serial);
        if (g_updateDarkMs) g_updateDarkMs = millis();
    } else if (up.status == UPLOAD_FILE_END) {
        if (g_updateBlocked) return;           // refused above: nothing to finish
        g_otaBusy = false;
        g_updateDone = Update.end(true);
        if (g_updateDone) Serial.printf("[update] done: %u bytes\n", (unsigned)up.totalSize);
        else Update.printError(Serial);
        if (!g_updateDone) { display::holdDarkForUpdate(false); g_updateDarkMs = 0; }   // success: dark until the reboot
    } else if (up.status == UPLOAD_FILE_ABORTED) {
        // The browser gave up mid-stream. Free the writer so the NEXT upload can begin.
        Update.abort();
        g_otaBusy = false;
        display::holdDarkForUpdate(false);
        g_updateDarkMs = 0;
        Serial.println("[update] upload aborted");
    }
}

// ---- WiFi: join the strongest access point, not the first one heard ----
// The core's STA default is a fast scan, which joins the FIRST access point that answers with
// our SSID. On a mesh (several nodes, one SSID, often one 2.4 GHz channel) that can be a far
// node with a weak link while a strong one sits next to the radar. Scan every channel and pick
// by signal instead; it costs a second or two at connect time.
// setScanMethod/setSortMethod only apply when new credentials are entered (WiFi.begin(ssid,
// pass)). Reconnecting with SAVED credentials (WiFiManager's autoConnect, our background
// retry, the driver's auto-reconnect) reuses the stored driver config, so patch that too.
static void wifi_prefer_strongest_ap() {
    WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
    WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
    if (!WiFi.mode(WIFI_STA)) return;             // the driver must be up to read its config
    wifi_config_t conf;
    if (esp_wifi_get_config(WIFI_IF_STA, &conf) != ESP_OK) return;
    if (conf.sta.scan_method == WIFI_ALL_CHANNEL_SCAN &&
        conf.sta.sort_method == WIFI_CONNECT_AP_BY_SIGNAL) return;   // already set: no flash write
    conf.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    conf.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    if (esp_wifi_set_config(WIFI_IF_STA, &conf) == ESP_OK)
        Serial.println("[wifi] saved network set to join the strongest access point");
}

void setup() {
    Serial.begin(115200);
    delay(200);
    Serial.println("\nCapsule Radar boot  fw " FW_VERSION "  board " BOARD_NAME);

    if (PIN_LCD_SCLK < 0 || PIN_I2C_SDA < 0) {
        Serial.println("[!] Pins in config.h are still -1. Copy them from the Waveshare demo.");
    }
    Serial.printf("PSRAM: %u bytes free\n", (unsigned)ESP.getFreePsram());
    mbedtls_platform_set_calloc_free(tls_calloc, tls_free);   // before any TLS use

    loadSettings();
    route_cache_purge();   // free the NVS space of the old adsbdb route cache (once)

    // --- Display + LVGL (M0) ----------------------------------------------
    // CO5300 AMOLED over QSPI + LVGL draw buffers in PSRAM, then a hello screen.
    // The panel is powered from the always-on DC1 rail, so it lights without the
    // PMIC. Touch (CST9217 indev) + AXP2101 come in later milestones.
    if (!display::begin()) {
        Serial.println("[!] display::begin() failed — check QSPI pins / power.");
    } else if (display::sweepAvailable()) {
        radar::setSweepCompositor(display::sweepConfig, display::sweepTick, display::sweepAngleDeg);   // per-pixel sweep (display.cpp)
    }

    // restore the saved theme, then persist any future change
    {
        Preferences p;
        p.begin("capsuleradar", true);
        const int t = p.getInt("theme", THEME_PHOSPHOR);
        g_showSweep = p.getBool("sweep", true);
        g_showAirports = p.getBool("airports", true);
        g_hideGround = p.getBool("hideground", false);
        g_minAltFt = p.getInt("minalt", 0);
        g_maxAltFt = p.getInt("maxalt", 0);
        g_lastView = p.getInt("lastview", 0);
        g_milOnly = p.getBool("milonly", false);
        // Migrate the old quarter-turn setting (rot=0..3) without changing existing
        // installations' orientation. New firmware stores actual degrees separately.
        g_rotation = p.isKey("rotDeg") ? p.getInt("rotDeg", 0) : p.getInt("rot", 0) * 90;
        g_rotation = constrain(g_rotation, 0, 359);
        p.end();
        radar::setTheme(t);
        radar::setSweepEnabled(g_showSweep);
        radar::setAirportsEnabled(g_showAirports);
        g_adsb.setHideGround(g_hideGround);
        g_adsb.setMinAltFt((float)g_minAltFt);
        g_adsb.setMaxAltFt((float)g_maxAltFt);
        g_adsb.setMilitaryOnly(g_milOnly);
        // restore the last active view (car installs power-cycle constantly) and keep
        // remembering it; NVS write only when the view actually changes.
        ui_show_view(g_lastView);
        ui_set_view_changed_cb([](int idx) {
            if (idx == g_lastView) return;
            g_lastView = idx;
            Preferences q;
            q.begin("capsuleradar", false);
            q.putInt("lastview", idx);
            q.end();
        });
        radar::setTrailLength(g_trailLen);
        radar::setMaxOnScreen(g_maxAc);
        display::setRotation((uint16_t)g_rotation);
        g_rotation = display::rotation();
    }
    radar::setThemeChangedCb(onThemeChanged);
    ui_apply_theme();                            // the theme restored above
    ui_set_range_cb(onRangeChange);              // on-screen zoom button
    ui_set_units(g_units);                       // apply saved unit preset
    ui_set_temp_unit(g_tempUnit);                // and the weather temperature unit
    ui_set_range_km(g_settings.rangeKm);         // show the loaded range
    // (power-off button: registered below, only when the PMIC actually answered)

    imu_begin();       // face-down sleep (no-op if the IMU isn't detected)
    g_pmicOk = battery_begin();   // AXP2101 (false if it did not answer)
#if BOARD_HAS_PMIC
    // Power-off drives the AXP2101, so offer the Stats button only when one answered
    // (a null callback keeps it hidden; the web /poweroff also answers 501 below).
    if (g_pmicOk)
        ui_set_poweroff_cb([]() { g_powerOffAtMs = millis() + 600; });   // let 'Powering off' render first
#endif
    gps_begin();       // LC76G GNSS (no-op if not the -G variant)
    gps_set_idle_hook(display::loopWithoutTouch);   // the screen keeps drawing during GPS reads (no I2C)
    gps_set_touch_age_fn(display::inactiveMs);      // ...and a read does not start mid-touch
    battery_enable_codec_rail();   // power the ES8311 analog rail before audio init

    setenv("TZ", g_tz.c_str(), 1); tzset();   // SAVED zone (not the Spain default): right clock before NTP
    rtc_begin();
    rtc_seed_clock();                   // offline clock/date from the PCF85063
    // The system clock may be RTC-seeded (looks valid, might drift). Only a real SNTP
    // sync may write the RTC back — the callback flags each sync, the 5 s tick (core 1)
    // does the I2C write, at most hourly.
    sntp_set_time_sync_notification_cb([](struct timeval *tv) {
        g_rtcSyncPending = true;   // SNTP task context: flag only, no I2C here
    });
    if (audio_begin()) {                // ES8311 alert pings (no-op if codec absent)
        audio_set_volume(g_volume);
        audio_set_muted(g_muted);
    }

    // --- Radar UI ----------------------------------------------------------
    // radar::init() runs inside display::begin() (LVGL must be up first).

    // --- WiFi (captive portal, non-blocking) ------------------------------
    // First boot opens the "CapsuleRadar-Setup" AP to enter WiFi creds. Non-blocking
    // so the radar keeps animating while you configure WiFi from your phone.
    g_wm.setConfigPortalBlocking(false);
    g_wm.setTitle("Capsule Radar");
    // light phosphor-green theme for the captive portal (small CSS, injected into <head>)
    g_wm.setCustomHeadElement(
        "<style>"
        "body{background:#06100a;color:#cdd6d1;font-family:system-ui,sans-serif}"
        "h1,h2,h3{color:#1dff86}"
        "button,input[type=submit],.btn{background:#1dff86!important;color:#04140b!important;"
        "border:0!important;border-radius:8px!important;font-weight:700}"
        "input,select{background:#0c1a12!important;color:#eafff3!important;"
        "border:1px solid #2a4a39!important;border-radius:8px!important}"
        "a{color:#1dff86}.q{filter:hue-rotate(90deg)}"
        "</style>");
    // After the portal saves new credentials, reboot for a clean start: WiFiManager's
    // own port-80 server (and mDNS) don't cleanly hand over to our web server / STA
    // interface in non-blocking mode, so the config page is flaky until a fresh boot.
    g_wm.setSaveConfigCallback([]() {
        Serial.println("[wifi] new credentials saved -> rebooting for a clean web/mDNS start");
        g_rebootAtMs = millis() + 2500;   // let the portal deliver its 'saved' page first
    });
    wifi_prefer_strongest_ap();
    // autoConnect() blocks while it looks for the saved network, for up to 60 s by default, and
    // nothing is drawn until loop() runs. Joining takes about 4 s, and loop() keeps trying in the
    // background, so stop after 30 s, and draw the splash once first: no black screen.
    g_wm.setConnectTimeout(30);
    if (g_wm.getWiFiIsSaved()) ui_splash_text("Connecting to WiFi");
    applyBrightness();   // the saved brightness, not display::begin()'s default
    display::loop();
    if (g_wm.autoConnect("CapsuleRadar-Setup")) {
        Serial.println("[wifi] connected");
    } else {
        Serial.println("[wifi] config portal open - join 'CapsuleRadar-Setup' to set WiFi; UI stays live");
        g_bootedIntoPortal = true;   // saved WiFi may just not be up yet (car hotspot) -> loop() retries it
        // Left on, auto-reconnect keeps the STA scanning for the saved network non-stop, hopping
        // the portal off its channel so phones never see it. loop() retries in short attempts instead.
        WiFi.setAutoReconnect(false);
        WiFi.disconnect(false, false);
    }
    ui_splash_text("");
    WiFi.onEvent(on_wifi_disconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

    // --- OTA ---------------------------------------------------------------
    // ArduinoOTA is started from loop() once WiFi connects (see otaUp there).

    // --- ADS-B client + task ----------------------------------------------
    float queryKm = queryRadiusKm();
    g_adsb.begin(g_settings.homeLat, g_settings.homeLon, queryKm);
    wx_radar_begin();
    cloud_image_begin();
    g_ac_mutex = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(adsb_task, "adsb", ADSB_TASK_STACK_BYTES, nullptr, 1, nullptr, 0);  // TLS needs a big stack

    // configuration web page (http://capsuleradar.local/)
    g_web.on("/", handleRoot);
    g_web.on("/save", HTTP_POST, handleSave);
    g_web.on("/wifi", HTTP_POST, handleWifi);
    g_web.on("/bright", handleBright);
    g_web.on("/vol", handleVol);
    g_web.on("/alerts", handleAlerts);
    g_web.on("/idle", handleIdle);
    g_web.on("/clock", handleClock);
    g_web.on("/fdsleep", handleFdSleep);
    g_web.on("/sweep", handleSweep);
    g_web.on("/airports", handleAirports);
    g_web.on("/ground", handleGround);
    g_web.on("/altmin", handleAltMin);
    g_web.on("/altmax", handleAltMax);
    g_web.on("/milonly", handleMilOnly);
    g_web.on("/trail", handleTrail);
    g_web.on("/maxac", handleMaxAc);
    g_web.on("/bigtext", handleBigText);
    g_web.on("/rotate", handleRotate);
    g_web.on("/poweroff", HTTP_POST, []() {
        if (refuseIfCrossSite()) return;
#if !BOARD_HAS_PMIC
        g_web.send(501, "text/plain", "power off not supported on this board");
#else
        // Registered the Stats button on the same condition (setup): driving the
        // AXP2101 shutdown is the ONLY power-off path this firmware has.
        if (!g_pmicOk) { g_web.send(501, "text/plain", "power off not supported: PMIC not detected"); return; }
        g_web.send(200, "text/plain", "powering off");
        g_powerOffAtMs = millis() + 800;
#endif
    });
    g_web.on("/gps", handleGps);
    g_web.on("/gpsstore", handleGpsStore);
    g_web.on("/perf", handlePerf);
    g_web.on("/units", handleUnits);
    g_web.on("/tempu", handleTempUnit);
    g_web.on("/update", HTTP_GET, handleUpdatePage);
    g_web.on("/update", HTTP_POST,
        []() {
            // Check the request itself too: a POST with no file part never reaches the
            // upload handler, and used to answer "OK" and reboot the device.
            const bool refused = g_updateBlocked || requestCrossSite();
            const bool ok = !refused && g_updateDone;
            g_updateBlocked = g_updateDone = false;
            if (refused) { g_web.send(403, "text/plain", "cross-site request rejected"); return; }
            g_web.send(200, "text/plain", ok ? "OK" : "FAIL");
            delay(800);
            if (ok) ESP.restart();
        },
        handleUpdateUpload);
    // The CSRF guards read Sec-Fetch-Site / Origin / X-Radar; make the server collect them.
    static const char *WEB_GUARD_HDRS[] = {"Sec-Fetch-Site", "Origin", WEB_PAGE_HDR};
    g_web.collectHeaders(WEB_GUARD_HDRS, sizeof(WEB_GUARD_HDRS) / sizeof(WEB_GUARD_HDRS[0]));
    g_web.begin();

    applyBrightness();   // display::begin() opens at BRIGHTNESS_DEFAULT; honour the saved value

    Serial.println("setup done");
}

// One pass of the main loop (timed as perf::LOOP; loop() adds the closing delay).
static void loop_pass() {
    display::loop();                // drive LVGL (render dirty areas + run timers)
    audio_loop();                   // time the buzzer's beeps (boards with one)
    g_wm.process();                 // service the WiFi config portal (non-blocking)
    {
        perf::Scope t(perf::WEB);
        g_web.handleClient();       // serve the configuration web page
    }
    if (g_updateDarkMs && millis() - g_updateDarkMs > UPDATE_DARK_TIMEOUT_MS) {   // upload went quiet
        display::holdDarkForUpdate(false);
        g_updateDarkMs = 0;
        Serial.println("[update] no data for a while: screen back on");
    }
    if (g_useGps) {                 // pull NMEA from the LC76G (only when GPS auto-location is on)
        perf::Scope t(perf::GPS);
        gps_poll();
    }

    // scheduled reboot after a fresh WiFi config (see setSaveConfigCallback)
    if (g_rebootAtMs && (int32_t)(millis() - g_rebootAtMs) >= 0) { delay(50); ESP.restart(); }
    if (g_powerOffAtMs && (int32_t)(millis() - g_powerOffAtMs) >= 0) {
        g_powerOffAtMs = 0;
        // The button lives on the Stats view, so the remembered view would bring the radar
        // back up on Stats every time. A deliberate power-off starts again on the radar.
        if (g_lastView != 0) {
            g_lastView = 0;
            Preferences q;
            q.begin("capsuleradar", false);
            q.putInt("lastview", 0);
            q.end();
        }
        battery_power_off();
    }

    // Car use: the saved WiFi often appears 30-60 s AFTER boot (vehicle hotspot). If we booted
    // into the portal despite having saved credentials, keep retrying them in the background;
    // once the network shows up, reboot for a clean start (same rationale as the post-config
    // reboot: WiFiManager's portal server doesn't hand port 80 / mDNS over cleanly).
    if (g_bootedIntoPortal && !g_rebootAtMs) {
        static uint32_t lastRetry = 0;
        static bool attempting = false;
        // Each WiFi.begin() scans every channel, taking the portal off the air for a moment:
        // never do it while a phone is on the portal.
        static int lastClients = -1;
        const int clients = WiFi.softAPgetStationNum();
        if (clients != lastClients) { Serial.printf("[wifi] portal clients: %d\n", clients); lastClients = clients; }
        if (WiFi.status() == WL_CONNECTED) {
            Serial.println("[wifi] saved network appeared -> restarting for a clean start");
            g_rebootAtMs = millis() + 800;
        } else if (clients == 0 && millis() - lastRetry > 20000UL && g_wm.getWiFiIsSaved()) {
            lastRetry = millis();
            attempting = true;
            Serial.println("[wifi] retrying saved network in the background...");
            WiFi.begin();                     // uses the stored credentials
        } else if (attempting && millis() - lastRetry > 6000UL) {
            // An unanswered begin() keeps the STA scanning forever, hopping the portal's channel
            // so phones never see it. End each attempt, keeping the saved credentials.
            attempting = false;
            WiFi.disconnect(false, false);
        }
    }

    // OTA: set up once WiFi is up, then service it every loop (flash over the air)
    static bool otaUp = false;
    if (!otaUp && WiFi.status() == WL_CONNECTED) {
        ArduinoOTA.setHostname("capsuleradar");        // -> capsuleradar.local (registers mDNS)
        ArduinoOTA.onStart([] { g_otaBusy = true; display::holdDarkForUpdate(true); });  // no WiFi moves; 2.1 dark
        ArduinoOTA.onEnd([] { g_otaBusy = false; });   // ArduinoOTA reboots next: stay dark
        ArduinoOTA.onError([](ota_error_t) { g_otaBusy = false; display::holdDarkForUpdate(false); });
        ArduinoOTA.begin();
        MDNS.addService("http", "tcp", 80);            // advertise the config web page
        otaUp = true;
        Serial.println("[ota] ready: pio run -e " BOARD_PIO_ENV "-ota -t upload");
    }
    if (otaUp) ArduinoOTA.handle();

    // Push a fresh ADS-B snapshot to the radar (copy under the mutex, render outside).
    if (g_acDirty) {
        if (xSemaphoreTake(g_ac_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            g_snap.swap(g_aircraft);   // O(1) handoff under the lock; render on g_snap outside it.
            g_acDirty = false;         // g_aircraft now holds the previous snapshot (overwritten next poll)
            xSemaphoreGive(g_ac_mutex);
            {
                perf::Scope t(perf::FEED);
                radar::update(g_snap, g_settings); // rebuild the glyph/trail layer
                ui_on_data_updated();              // refresh card/list/stats
                checkAudioEvents();                // ping new-in-range / emergency / military
            }
        }
    }
    if (g_weatherDirty) {
        g_weatherDirty = false;
        ui_on_data_updated();
    }
    if (g_wxRadarDirty) {
        g_wxRadarDirty = false;
        ui_on_data_updated();
    }
    if (g_cloudImageDirty) {
        g_cloudImageDirty = false;
        ui_on_data_updated();
    }

    // periodic: HUD clock + wifi/battery indicators
    static uint32_t lastStatus = 0;
    if (millis() - lastStatus > 5000) {
        lastStatus = millis();
#if DEBUG_MEM
        static uint32_t lastFrames = 0;
        const uint32_t fr = display_frames();
        const unsigned fps = (fr - lastFrames) / 5;
        lastFrames = fr;
        Serial.printf("[mem] heap %u (min %u, biggest %u) | psram %u free | up %lus | aircraft %d | fps %u\n",
                      (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                      (unsigned)ESP.getFreePsram(), (unsigned long)(millis() / 1000),
                      (int)g_snap.size(), fps);
#endif
        char clk[8] = "--:--";
        struct tm ti;
        const bool haveTime = getLocalTime(&ti, 0);
        if (haveTime) {
            snprintf(clk, sizeof(clk), "%02d:%02d", ti.tm_hour, ti.tm_min);
            char date[20];
            strftime(date, sizeof(date), "%d %b %Y", &ti);   // e.g. "08 Jun 2026"
            ui_set_date(date);
        }
        // During our own move to a stronger node (a few seconds), keep showing the state from
        // before it, so the HUD and Stats page don't flash "no WiFi" for a planned reconnect.
        // A real outage still shows once the hold (WIFI_ROAM_HUD_HOLD_MS) is over.
        const uint32_t holdUntil = g_roamHoldUntilMs;
        const bool roamHold = holdUntil && (int32_t)(holdUntil - millis()) > 0;
        const bool linkUp = (WiFi.status() == WL_CONNECTED);
        static int lastRssi = -127;
        if (linkUp) lastRssi = (int)WiFi.RSSI();
        const bool wifiUp = linkUp || roamHold;
        const int  rssi   = wifiUp ? lastRssi : -127;
        // "fresh" = we got aircraft data recently. Catches a stalled feed (weak WiFi dropping
        // polls intermittently) that never trips the consecutive-fail counter -> aircraft
        // freeze but the icon would otherwise stay white.
        const bool feedFresh = wifiUp && (millis() - g_lastFeedOkMs < 18000UL);
        ui_set_status(wifiUp, feedFresh, rssi, clk);
        if (!(roamHold && !linkUp)) {           // during the hold, keep the last line
            char net[112];
            if (WiFi.status() == WL_CONNECTED)
                // IP + the active centre point (helps users verify what actually got saved)
                snprintf(net, sizeof(net), "Configure at\ncapsuleradar.local\n%s  |  %.5f, %.5f",
                         WiFi.localIP().toString().c_str(), g_settings.homeLat, g_settings.homeLon);
            else if (g_bootedIntoPortal)     // the setup network only runs when WiFi was missing at boot
                snprintf(net, sizeof(net), "WiFi setup:\njoin CapsuleRadar-Setup");
            else
                snprintf(net, sizeof(net), "WiFi lost\nreconnecting...");
            ui_set_netinfo(net);
        }
        ui_set_feed_source(g_adsb.lastHost());   // Stats "Feed" line: who served the last data
        const bool bpresent = battery_present();
        ui_set_battery(battery_percent(), battery_charging(), bpresent);
        // "On battery" must mean USB is absent, not "not charging": isCharging() goes
        // false once the battery is FULL, which used to slow polling to 5 s on a
        // USB-tethered, fully charged device.
        g_onBattery = bpresent && !battery_vbus_in();
        // GPS HUD/Stats: 0 = off/no module (hidden), 1 = acquiring, 2 = fix
        const int gpsState = (!g_useGps || !gps_present()) ? 0 : (gps_has_fix() ? 2 : 1);
        ui_set_gps(gpsState, gps_satellites(), gps_altitude_m());
        // Write the RTC only after a REAL SNTP sync (flagged by the callback in setup),
        // and at most hourly — the boot clock is RTC-seeded and looks valid too, which
        // used to let the 5 s tick write drift right back over a good time source.
        static uint32_t lastRtcWriteMs = 0;
        if (g_rtcSyncPending &&
            (lastRtcWriteMs == 0 || millis() - lastRtcWriteMs >= 3600000UL)) {
            time_t now = time(nullptr);
            struct tm utc;
            gmtime_r(&now, &utc);
            if (now > 1700000000L && rtc_write(&utc)) {   // sanity: a synced clock is past 2023
                g_rtcSyncPending = false;                 // cleared only on success: retry on I2C error
                lastRtcWriteMs = millis();
                Serial.println("[rtc] saved NTP time");
            }
        }
        // GPS auto-location (-G variant): re-centre the radar when the fix moves enough.
        if (g_useGps) {
            double glat, glon;
            if (gps_location(&glat, &glon) &&
                geo::haversineKm(g_settings.homeLat, g_settings.homeLon, glat, glon) > 1.0) {
                setCentre(glat, glon);
                Serial.printf("[gps] re-centred to %.4f, %.4f\n", glat, glon);
            }
        }
    }

    // face-down -> screen off (IMU); flip face-up or touch to wake (see facedown_sleep.h)
    static uint32_t lastImu = 0;
    static FaceDownSleep faceDown;
    const uint32_t nowImu = millis();
    if (nowImu - lastImu > FACEDOWN_CHECK_MS) {
        const bool touched = touchedSinceLastCheck(display::inactiveMs(), nowImu - lastImu);
        lastImu = nowImu;
        int16_t az = 0;
        const bool haveAz = imu_read_az(&az);
        faceDown.update(haveAz, az, touched, g_fdSleep);   // g_fdSleep: web toggle
        g_asleep = faceDown.asleep();   // applyBrightness() below: dark (0) also makes a touch only wake it
    }

    // Idle: the clock, or the plain dim. Checked on every pass, so the touch that wakes the
    // radar sends the clock away at once. The clock needs the radar view on screen and a
    // known time (radar::setClock refuses without one, and is asked again next pass).
    g_idle = g_idleDimMs > 0 && display::inactiveMs() > g_idleDimMs;
    // adsb_task holds a WiFi move while someone is using the radar (read there, set here: LVGL).
    g_uiInUse = display::inactiveMs() < WIFI_ROAM_IN_USE_MS || ui_detail_open();
    const bool wantClock = g_clockOn && g_idle && ui_sweep_visible();
    g_clockHold = wantClock && radar::emergencyInRange();      // an emergency nearby: radar stays up
    const bool showClock = wantClock && !g_clockHold;
    if (showClock != radar::clockRequested() && radar::setClock(showClock))
        Serial.println(showClock ? "[clock] idle: radar -> clock" : "[clock] radar is back");
    applyBrightness();

}

void loop() {
    {
        perf::Scope t(perf::LOOP);
        loop_pass();
    }
    delay(5);
}
