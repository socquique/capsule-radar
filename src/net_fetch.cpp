// Shared streamed-download helper (see net_fetch.h): the body goes straight into one PSRAM
// buffer, Content-Length or chunked, and only a complete body counts as success.
#include "net_fetch.h"
#include "http_chunked.h"
#include "config.h"
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <esp_heap_caps.h>

bool net_fetch_psram(const char *url, const char *userAgent,
                     uint8_t **out, size_t *outLen, size_t maxLen,
                     int connectTimeoutMs, int totalTimeoutMs) {
    *out = nullptr; *outLen = 0;
    if (WiFi.status() != WL_CONNECTED) return false;

    WiFiClientSecure cli;
    cli.setInsecure();                        // hobby device (matches the other clients)
    cli.setHandshakeTimeout(TLS_HANDSHAKE_S);  // core default is 120 s; see TLS_HANDSHAKE_S
    HTTPClient http;
    http.setReuse(false);
    http.setConnectTimeout(connectTimeoutMs);
    http.setTimeout(totalTimeoutMs);
    if (!http.begin(cli, url)) return false;
    if (userAgent) http.setUserAgent(userAgent);
    static const char *kHeaders[] = { "Transfer-Encoding" };
    http.collectHeaders(kHeaders, 1);

    const int code = http.GET();
    if (code != 200) { Serial.printf("[net] HTTP %d\n", code); http.end(); return false; }

    const int len = http.getSize();           // >0 = Content-Length; -1 = chunked/unknown
    String te = http.header("Transfer-Encoding");
    te.toLowerCase();
    const bool chunked = te.indexOf("chunked") >= 0;
    if (len > 0 && (size_t)len > maxLen) {
        Serial.printf("[net] reply too big (%d bytes, limit %u)\n", len, (unsigned)maxLen);
        http.end(); return false;
    }

    // Stream the body straight into one PSRAM buffer. With Content-Length it is exactly that
    // size; otherwise it is allocated at maxLen (only touched as bytes arrive) and shrunk to
    // fit afterwards.
    const size_t cap = len > 0 ? (size_t)len : maxLen;
    uint8_t *buf = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!buf) { http.end(); return false; }
    WiFiClient *stream = http.getStreamPtr();
    ChunkedDecoder dec(buf, cap);
    uint8_t raw[512];                         // chunked: framing + payload, before decoding
    size_t got = 0;
    bool complete = false;
    const char *why = "";
    uint32_t last = millis();
    while (true) {
        if (!chunked && len > 0 && got == cap) { complete = true; break; }
        if (chunked && dec.done()) { complete = true; break; }
        const int avail = stream->available();
        if (avail > 0) {
            if (chunked) {
                const int r = stream->read(raw, (size_t)avail < sizeof(raw) ? (size_t)avail : sizeof(raw));
                if (r > 0) {
                    last = millis();
                    if (!dec.feed(raw, (size_t)r)) { why = dec.error(); break; }
                    got = dec.length();
                }
            } else {
                const size_t want = (cap - got < (size_t)avail) ? (cap - got) : (size_t)avail;
                if (want == 0) { why = "body too big"; break; }
                const int r = stream->read(buf + got, want);
                if (r > 0) { got += r; last = millis(); }
            }
        } else if (!http.connected()) {
            // No length and not chunked: the server marks the end by closing.
            complete = (len <= 0 && !chunked && got > 0);
            if (!complete) why = "connection closed early";
            break;
        } else if ((millis() - last) >= (uint32_t)totalTimeoutMs) {
            why = "no data in time";
            break;
        } else {
            // A server can pause mid-reply (a GIBS frame still being rendered, 11-20). The
            // core's chunked reader gave up at once and handed back the part it had.
            delay(5);
        }
    }
    http.end();
    if (!complete || got == 0) {
        if (!complete)
            Serial.printf("[net] download incomplete: %s after %u bytes\n", why, (unsigned)got);
        heap_caps_free(buf); return false;
    }
    if (got < cap) {                          // give back the unused part of a maxLen buffer
        uint8_t *fit = (uint8_t *)heap_caps_realloc(buf, got, MALLOC_CAP_SPIRAM);
        if (fit) buf = fit;
    }
    *out = buf; *outLen = got;
    return true;
}
