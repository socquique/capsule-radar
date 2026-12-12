#include "cloud_image_client.h"
#include "cloud_image.h"
#include "config.h"
#include "net_fetch.h"
#include "sat_select.h"
#include "eum_time.h"
#include "cloud_box.h"
#include "coastline.h"
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <TJpg_Decoder.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <string.h>
#include <time.h>

static uint16_t *s_dst = nullptr;
static uint32_t s_disc = 0, s_lit = 0;   // pixels inside the round view / of those, not black
static float s_shownGibsLit = 0;         // lit % of the last GIBS frame put on screen
static volatile bool s_noSource = false; // no satellite we use can see home

bool cloud_image_no_source(void) { return s_noSource; }

static bool cloud_jpg_out(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t *bmp) {
    if (!s_dst) return false;
    const int c = WX_RADAR_SIZE / 2;
    for (int j = 0; j < h; ++j) {
        const int yy = y + j;
        if (yy < 0 || yy >= WX_RADAR_SIZE) continue;
        const int dy = yy - c;
        for (int i = 0; i < w; ++i) {
            const int xx = x + i;
            if (xx < 0 || xx >= WX_RADAR_SIZE) continue;
            const int dx = xx - c;
            const bool inside = dx * dx + dy * dy <= (c - 2) * (c - 2);
            const uint16_t px = bmp[j * w + i];
            s_dst[yy * WX_RADAR_SIZE + xx] = inside ? px : 0;
            if (inside) { ++s_disc; if (px) ++s_lit; }
        }
    }
    return true;
}

static bool get_jpeg(const char *url, uint8_t **out, size_t *outLen) {
    // Streamed straight into PSRAM (net_fetch): a satellite JPEG can be 100+ KB, and
    // buffering it in an internal-heap String starves the TLS handshake of the live feed.
    if (!net_fetch_psram(url, ADSB_USER_AGENT, out, outLen, 180000, 4500, 12000)) {
        Serial.println("[clouds] download failed");
        return false;
    }
    if (*outLen < 100) { heap_caps_free(*out); *out = nullptr; *outLen = 0; return false; }
    return true;
}

// For a download that will not decode: its first and last bytes, so the log shows what the
// server really sent (a JPEG starts FF D8 and ends FF D9).
static void log_bytes(const uint8_t *b, size_t n) {
    char head[3 * 16 + 1] = "", tail[3 * 8 + 1] = "";
    for (size_t i = 0; i < 16 && i < n; ++i) snprintf(head + 3 * i, 4, "%02X ", b[i]);
    const size_t t0 = n > 8 ? n - 8 : 0;
    for (size_t i = t0; i < n; ++i) snprintf(tail + 3 * (i - t0), 4, "%02X ", b[i]);
    Serial.printf("[clouds] bad image %u bytes: starts %s... ends %s\n", (unsigned)n, head, tail);
}

// Download and decode one frame into the back buffer. Does not commit it.
enum DecodeResult { DECODE_FAILED, DECODE_BLANK, DECODE_OK };

static DecodeResult fetch_and_decode(const char *url, size_t *bytes, float *litPct) {
    uint8_t *image = nullptr; size_t imageLen = 0;
    *bytes = 0; *litPct = 0;
    if (!get_jpeg(url, &image, &imageLen)) return DECODE_FAILED;
    *bytes = imageLen;
    uint16_t jw = 0, jh = 0;
    if (TJpgDec.getJpgSize(&jw, &jh, image, imageLen) != JDR_OK ||
        jw != WX_RADAR_SIZE || jh != WX_RADAR_SIZE) {
        Serial.printf("[clouds] unexpected JPEG %ux%u\n", jw, jh);
        log_bytes(image, imageLen);
        heap_caps_free(image); return DECODE_FAILED;
    }
    s_dst = cloud_image_back_buffer();
    s_disc = 0; s_lit = 0;
    TJpgDec.setJpgScale(1);
    TJpgDec.setSwapBytes(false);
    TJpgDec.setCallback(cloud_jpg_out);
    const JRESULT result = TJpgDec.drawJpg(0, 0, image, imageLen);
    s_dst = nullptr;
    if (result != JDR_OK) {
        Serial.printf("[clouds] JPEG decode error %d\n", result);
        log_bytes(image, imageLen);
        heap_caps_free(image); return DECODE_FAILED;
    }
    heap_caps_free(image);
    *litPct = s_disc ? 100.0f * (float)s_lit / (float)s_disc : 0.0f;
    // A source with nothing for this area still answers 200 with an all-black (or
    // coastline-only) image. Keep the last good frame rather than showing that.
    return *litPct < (float)CLOUD_BLANK_MAX_LIT_PCT ? DECODE_BLANK : DECODE_OK;
}

// NASA GIBS layer for each satellite it serves (GeoColor: true colour by day, an infrared
// blend at night). GIBS has no GeoColor for Himawari; its Band 13 infrared is greyscale,
// coloured only for cold cloud tops below about -20 C.
static const char *gibs_layer(CloudSat sat) {
    switch (sat) {
        case CLOUD_SAT_GOES_EAST: return "GOES-East_ABI_GeoColor";
        case CLOUD_SAT_GOES_WEST: return "GOES-West_ABI_GeoColor";
        case CLOUD_SAT_HIMAWARI:  return "Himawari_AHI_Band13_Clean_Infrared";
        default:                  return nullptr;
    }
}

// The newest frame time EUMETSAT lists for the layer (its frame list, about 7 KB).
static bool eum_newest(char *iso, size_t isoLen, uint32_t *frame) {
    uint8_t *caps = nullptr; size_t capsLen = 0;
    if (!net_fetch_psram(CLOUD_EUM_CAPS_URL, ADSB_USER_AGENT, &caps, &capsLen,
                         CLOUD_EUM_CAPS_MAX_BYTES, 4500, 12000)) {
        Serial.println("[clouds] EUMETSAT frame list failed");
        return false;
    }
    const bool ok = eum_time::parse_default((const char *)caps, capsLen, iso, isoLen, frame);
    heap_caps_free(caps);
    if (!ok) Serial.printf("[clouds] EUMETSAT frame list has no frame time (%u bytes)\n", (unsigned)capsLen);
    return ok;
}

// That frame is already on screen for this view: nothing to download.
static bool eum_shown(uint32_t frame, double lat, double lon) {
    uint32_t shown = 0; double sLat = 0, sLon = 0;
    if (!cloud_image_front(nullptr, &shown, &sLat, &sLon, nullptr) ||
        strcmp(cloud_image_credit(), "EUMETSAT") != 0 || shown != frame ||
        fabs(sLat - lat) >= CLOUD_SAME_VIEW_DEG || fabs(sLon - lon) >= CLOUD_SAME_VIEW_DEG)
        return false;
    const time_t ft = (time_t)frame; struct tm t; gmtime_r(&ft, &t);
    Serial.printf("[clouds] Meteosat frame %02d:%02dZ already shown\n", t.tm_hour, t.tm_min);
    return true;
}

static void log_frame(const char *what, uint32_t frame, const char *state, size_t bytes, float lit) {
    const time_t ft = (time_t)frame, now = time(nullptr); struct tm t; gmtime_r(&ft, &t);
    Serial.printf("[clouds] %s frame %02d:%02dZ (%ld min old) %s (%u bytes, lit %.0f%%)\n", what,
                  t.tm_hour, t.tm_min, now > ft ? (long)((now - ft) / 60) : 0L, state, (unsigned)bytes, lit);
}

CloudFetchResult cloud_image_fetch(double lat, double lon) {
    if (WiFi.status() != WL_CONNECTED || !cloud_image_back_buffer()) return CLOUD_FETCH_FAILED;

    // The global mosaic is not offered yet: its server sends progressive JPEGs, which
    // TJpgDec cannot decode.
    const CloudSat sat = sat_select::pick(lat, lon, false);
    static CloudSat s_lastSat = (CloudSat)0xFF;
    if (sat != s_lastSat) {
        Serial.printf("[clouds] source for this position: %s\n", sat_select::name(sat));
        s_lastSat = sat;
    }
    s_noSource = sat == CLOUD_SAT_NONE;
    if (s_noSource) return CLOUD_FETCH_NO_SOURCE;

    // About 444 x 444 km around the configured position, square on the ground (cloud_box.h).
    const CloudBox box = cloud_box::around(lat, lon);
    char url[720];
    size_t bytes = 0; float lit = 0;

    if (sat == CLOUD_SAT_METEOSAT) {
        // Ask for the newest listed frame by its time. Without a time (or with time=current)
        // EUMETSAT serves a cached image that stopped changing (11-21: the same picture for
        // 14+ hours), so first read the frame list for the newest time.
        char iso[24]; uint32_t frame = 0;
        if (!eum_newest(iso, sizeof(iso), &frame)) return CLOUD_FETCH_FAILED;
        if (eum_shown(frame, lat, lon)) return CLOUD_FETCH_SAME;

        char stamp[32];   // the ISO time with its colons escaped for the URL
        snprintf(stamp, sizeof(stamp), "%.13s%%3A%.2s%%3A%.3s", iso, iso + 14, iso + 17);
        snprintf(url, sizeof(url),
            "https://view.eumetsat.int/geoserver/wms?service=WMS&version=1.1.1&request=GetMap"
            "&layers=%s&srs=EPSG%%3A4326&bbox=%.5f%%2C%.5f%%2C%.5f%%2C%.5f&width=360&height=360"
            "&styles=&format=image%%2Fjpeg&bgcolor=0x000000&time=%s",
            CLOUD_EUM_LAYER, box.west, box.south, box.east, box.north, stamp);
        const DecodeResult r = fetch_and_decode(url, &bytes, &lit);
        if (r == DECODE_FAILED) { Serial.println("[clouds] image fetch failed"); return CLOUD_FETCH_FAILED; }
        if (r == DECODE_BLANK) {
            log_frame("Meteosat", frame, "blank", bytes, lit);
            Serial.println("[clouds] keeping the last image");
            return CLOUD_FETCH_BLANK;
        }
        // EUMETSAT never draws the coastline layer, so draw ours into the frame, after the
        // blank check (a coastline alone is about 3 % lit) and with the box it was asked for.
        const uint32_t t0 = micros();
        static const coast_raster::Ink kCoastInk = { CLOUD_COAST_RGB565, CLOUD_COAST_DARK_RGB565,
                                                     CLOUD_COAST_DARK_OVER };
        const int coastPx = coastline_draw_into_image(cloud_image_back_buffer(), WX_RADAR_SIZE,
                                                      box, kCoastInk);
        // Stamped with the frame's own time, not the download time.
        cloud_image_commit(frame, lat, lon, "EUMETSAT");
        log_frame("Meteosat", frame, "updated", bytes, lit);
        Serial.printf("[clouds] coastline drawn: %d px in %lu ms\n", coastPx,
                      (unsigned long)((micros() - t0 + 500) / 1000));
        return CLOUD_FETCH_OK;
    }

    // NASA GIBS. It needs an explicit frame time: the clock must be set.
    const time_t now = time(nullptr);
    if (now < 1700000000) {
        Serial.println("[clouds] clock not set yet; GIBS needs a frame time");
        return CLOUD_FETCH_FAILED;
    }
    // The GIBS frame already on screen for this view, if any: never replace it with an older
    // one or download it again.
    uint32_t shownFrame = 0;
    {
        uint32_t ft = 0; double sLat = 0, sLon = 0;
        if (cloud_image_front(nullptr, &ft, &sLat, &sLon, nullptr) &&
            strcmp(cloud_image_credit(), "NASA GIBS") == 0 &&
            fabs(sLat - lat) < CLOUD_SAME_VIEW_DEG && fabs(sLon - lon) < CLOUD_SAME_VIEW_DEG)
            shownFrame = ft;
    }
    const int lags[3] = { CLOUD_GIBS_LAG_MIN, CLOUD_GIBS_RETRY_LAG_MIN, CLOUD_GIBS_LAST_LAG_MIN };
    static uint8_t s_notReadyStreak = 0;
    bool anyAnswer = false, anyTried = false, newestBlank = false, stoppedAtShown = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const time_t frame = ((now - (time_t)lags[attempt] * 60) / 600) * 600;
        if (shownFrame && (uint32_t)frame <= shownFrame) {        // older ones are older still
            stoppedAtShown = true; break;
        }
        anyTried = true;
        struct tm t;
        gmtime_r(&frame, &t);
        char stamp[32];   // "2026-11-20T15%3A40%3A00Z" is 24 characters + the terminator
        if (strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H%%3A%M%%3A00Z", &t) == 0) continue;
        snprintf(url, sizeof(url),
            "https://gibs.earthdata.nasa.gov/wms/epsg4326/best/wms.cgi?SERVICE=WMS&VERSION=1.1.1"
            "&REQUEST=GetMap&LAYERS=%s%%2CCoastlines_15m&SRS=EPSG%%3A4326"
            "&BBOX=%.5f%%2C%.5f%%2C%.5f%%2C%.5f&WIDTH=360&HEIGHT=360&STYLES="
            "&FORMAT=image%%2Fjpeg&TIME=%s",
            gibs_layer(sat), box.west, box.south, box.east, box.north, stamp);
        const DecodeResult r = fetch_and_decode(url, &bytes, &lit);
        if (r == DECODE_OK && shownFrame &&
            sat_select::looks_partial(lit, s_shownGibsLit,
                                      s_notReadyStreak < CLOUD_GIBS_NOT_READY_TRIES)) {
            // Much darker than the frame on screen: most likely only partly published so far.
            // Handled like a blank one, so the shown frame stays and the early retry applies.
            anyAnswer = true;
            if (attempt == 0) newestBlank = true;
            Serial.printf("[clouds] %s frame %02d:%02dZ looks partly published (%u bytes, lit %.0f%%, "
                          "shown %.0f%%)\n", sat_select::name(sat), t.tm_hour, t.tm_min,
                          (unsigned)bytes, lit, s_shownGibsLit);
            continue;
        }
        if (r == DECODE_OK) {
            cloud_image_commit((uint32_t)frame, lat, lon, "NASA GIBS");
            s_shownGibsLit = lit;
            s_notReadyStreak = 0;
            Serial.printf("[clouds] %s frame %02d:%02dZ (%d min old) updated (%u bytes, lit %.0f%%)\n",
                          sat_select::name(sat), t.tm_hour, t.tm_min,
                          (int)((now - frame) / 60), (unsigned)bytes, lit);
            return CLOUD_FETCH_OK;
        }
        if (r == DECODE_BLANK) { anyAnswer = true; if (attempt == 0) newestBlank = true; }
        Serial.printf("[clouds] %s frame %02d:%02dZ %s (%u bytes, lit %.1f%%)\n",
                      sat_select::name(sat), t.tm_hour, t.tm_min,
                      r == DECODE_BLANK ? "blank" : "failed", (unsigned)bytes, lit);
    }
    // The newest frame is not out yet and nothing older is worth having: it usually lands a
    // few minutes later, so ask again soon rather than leave the shown frame to age a full
    // refresh. Bounded, so a source that stops publishing falls back to the normal refresh.
    if (newestBlank && stoppedAtShown && s_notReadyStreak < CLOUD_GIBS_NOT_READY_TRIES) {
        ++s_notReadyStreak;
        Serial.printf("[clouds] newest frame not published yet; asking again in %lu min (%u/%u)\n",
                      (unsigned long)(CLOUD_GIBS_NOT_READY_RETRY_MS / 60000UL),
                      (unsigned)s_notReadyStreak, (unsigned)CLOUD_GIBS_NOT_READY_TRIES);
        return CLOUD_FETCH_NOT_READY;
    }
    s_notReadyStreak = 0;
    if (!anyTried) {
        Serial.println("[clouds] no newer frame yet; keeping the shown one");
        return CLOUD_FETCH_BLANK;
    }
    // With a frame already up, a failed download waits for the next refresh rather than
    // the 60 s retry: a frame the server sends broken stays broken (seen 11-20).
    if (anyAnswer || shownFrame) {
        Serial.println("[clouds] no usable frame; keeping the last image");
        return CLOUD_FETCH_BLANK;
    }
    Serial.println("[clouds] image fetch failed");
    return CLOUD_FETCH_FAILED;
}
