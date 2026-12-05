#include "cloud_image_client.h"
#include "cloud_image.h"
#include "config.h"
#include "net_fetch.h"
#include "eum_time.h"
#include "cloud_box.h"
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <TJpg_Decoder.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <time.h>

static uint16_t *s_dst = nullptr;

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
            s_dst[yy * WX_RADAR_SIZE + xx] =
                (dx * dx + dy * dy <= (c - 2) * (c - 2)) ? bmp[j * w + i] : 0;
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
    if (!cloud_image_front(nullptr, &shown, &sLat, &sLon, nullptr) || shown != frame ||
        fabs(sLat - lat) >= CLOUD_SAME_VIEW_DEG || fabs(sLon - lon) >= CLOUD_SAME_VIEW_DEG)
        return false;
    const time_t ft = (time_t)frame; struct tm t; gmtime_r(&ft, &t);
    Serial.printf("[clouds] Meteosat frame %02d:%02dZ already shown\n", t.tm_hour, t.tm_min);
    return true;
}

CloudFetchResult cloud_image_fetch(double lat, double lon) {
    if (WiFi.status() != WL_CONNECTED || !cloud_image_back_buffer()) return CLOUD_FETCH_FAILED;
    // Ask for the newest listed frame by its time. Without a time (or with time=current)
    // EUMETSAT serves a cached image that stopped changing (11-21: the same picture for
    // 14+ hours), so first read the frame list for the newest time.
    char iso[24]; uint32_t frame = 0;
    if (!eum_newest(iso, sizeof(iso), &frame)) return CLOUD_FETCH_FAILED;
    if (eum_shown(frame, lat, lon)) return CLOUD_FETCH_SAME;

    // About 444 x 444 km around the configured position, square on the ground (cloud_box.h).
    const CloudBox box = cloud_box::around(lat, lon);
    char stamp[32];   // the ISO time with its colons escaped for the URL
    snprintf(stamp, sizeof(stamp), "%.13s%%3A%.2s%%3A%.3s", iso, iso + 14, iso + 17);
    char url[720];
    snprintf(url, sizeof(url),
        "https://view.eumetsat.int/geoserver/wms?service=WMS&version=1.1.1&request=GetMap"
        "&layers=%s&srs=EPSG%%3A4326&bbox=%.5f%%2C%.5f%%2C%.5f%%2C%.5f&width=360&height=360"
        "&styles=&format=image%%2Fjpeg&bgcolor=0x000000&time=%s",
        CLOUD_EUM_LAYER, box.west, box.south, box.east, box.north, stamp);

    uint8_t *image = nullptr; size_t imageLen = 0;
    if (!get_jpeg(url, &image, &imageLen)) {
        Serial.println("[clouds] image fetch failed"); return CLOUD_FETCH_FAILED;
    }
    uint16_t jw = 0, jh = 0;
    if (TJpgDec.getJpgSize(&jw, &jh, image, imageLen) != JDR_OK ||
        jw != WX_RADAR_SIZE || jh != WX_RADAR_SIZE) {
        Serial.printf("[clouds] unexpected JPEG %ux%u\n", jw, jh);
        heap_caps_free(image); return CLOUD_FETCH_FAILED;
    }
    s_dst = cloud_image_back_buffer();
    TJpgDec.setJpgScale(1);
    TJpgDec.setSwapBytes(false);
    TJpgDec.setCallback(cloud_jpg_out);
    const JRESULT result = TJpgDec.drawJpg(0, 0, image, imageLen);
    heap_caps_free(image);
    s_dst = nullptr;
    if (result != JDR_OK) {
        Serial.printf("[clouds] JPEG decode error %d\n", result); return CLOUD_FETCH_FAILED;
    }
    // Stamped with the frame's own time, not the download time.
    cloud_image_commit(frame, lat, lon);
    const time_t ft = (time_t)frame, now = time(nullptr); struct tm t; gmtime_r(&ft, &t);
    Serial.printf("[clouds] Meteosat frame %02d:%02dZ (%ld min old) updated (%u bytes)\n",
                  t.tm_hour, t.tm_min, now > ft ? (long)((now - ft) / 60) : 0L, (unsigned)imageLen);
    return CLOUD_FETCH_OK;
}
