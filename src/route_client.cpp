// Route lookup via adsb.im (free, no API key): POST /api/0/routeset with the aircraft's
// callsign and position, the service tar1090 uses for its route display. The answer is the
// flight number's stop list from the vradarserver standing-data routes, with each airport's
// position. route_pick_leg() keeps only the leg that fits the plane, so a stale or reused
// flight number shows no route instead of a wrong one. Device-only.
#include "route_client.h"
#include "config.h"
#include "text_ascii.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <math.h>
#include <string.h>

void route_cache_purge() {
    Preferences p;
    if (!p.begin("routes", false)) return;
    if (p.isKey("__v")) p.clear();   // the old cache always held its format version here
    p.end();
}

// Most recognizable short airport label: a cleaned-up name ("Teesside", "Palma de
// Mallorca", "London Heathrow"), falling back to the city, then the IATA code.
static void pick_airport(JsonObjectConst ap, char *out, size_t n) {
    String s = (const char *)(ap["name"] | "");
    s.replace(" International Airport", "");
    s.replace(" Regional Airport", "");
    s.replace(" Airport", "");
    s.replace(" International", "");
    s.trim();
    if (s.length() == 0 || s.length() > 18) {           // name missing or too long -> city/IATA
        const char *city = ap["location"] | "";
        const char *iata = ap["iata"] | "";
        text_ascii_fold(city[0] ? city : iata, out, n);   // fonts are ASCII-only
        return;
    }
    text_ascii_fold(s.c_str(), out, n);
}

bool route_fetch(const char *callsign, const RoutePlane &plane, char *from, size_t fn, char *to, size_t tn) {
    if (fn) from[0] = 0;
    if (tn) to[0] = 0;
    if (!callsign || !callsign[0] || WiFi.status() != WL_CONNECTED) return false;

    char body[112];
    snprintf(body, sizeof(body), "{\"planes\":[{\"callsign\":\"%s\",\"lat\":%.4f,\"lng\":%.4f}]}",
             callsign, plane.lat, plane.lon);

    WiFiClient client;
    HTTPClient http;
    http.setReuse(false);
    http.useHTTP10(true);           // no chunked answer: the JSON is read straight off the stream
    http.setConnectTimeout(3000);   // short: runs on the feed task, don't stall the live poll
    http.setTimeout(6000);
    if (!http.begin(client, ROUTE_API_URL)) return false;
    // MUST be setUserAgent(): addHeader() silently drops User-Agent (it is on
    // HTTPClient's "handled by code" list), leaving the default "ESP32HTTPClient".
    http.setUserAgent(ADSB_USER_AGENT);
    http.addHeader("Content-Type", "application/json");
    const int code = http.POST((uint8_t *)body, strlen(body));
    if (code != 200) {
        http.end();
        Serial.printf("[route] %s: HTTP %d\n", callsign, code);
        return false;
    }

    JsonDocument filter;   // the answer is a top-level array, one entry per plane asked about
    filter[0]["callsign"] = true;
    filter[0]["plausible"] = true;
    filter[0]["_airports"][0]["iata"] = true;
    filter[0]["_airports"][0]["name"] = true;
    filter[0]["_airports"][0]["location"] = true;
    filter[0]["_airports"][0]["lat"] = true;
    filter[0]["_airports"][0]["lon"] = true;

    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, http.getStream(),
                                                     DeserializationOption::Filter(filter));
    http.end();
    if (err) {
        Serial.printf("[route] %s: bad answer (%s)\n", callsign, err.c_str());
        return false;
    }

    for (JsonObjectConst r : doc.as<JsonArrayConst>()) {
        if (strcmp(r["callsign"] | "", callsign) != 0) continue;
        JsonArrayConst aps = r["_airports"];
        RoutePoint pts[ROUTE_MAX_STOPS];
        char codes[ROUTE_MAX_STOPS * 5] = "";   // "ALC-MAD-AMS", for the log
        int n = 0;
        bool unplaced = false;
        for (JsonObjectConst ap : aps) {
            if (n == ROUTE_MAX_STOPS) break;
            const double lat = ap["lat"] | NAN, lon = ap["lon"] | NAN;
            if (!isfinite(lat) || !isfinite(lon)) { unplaced = true; break; }   // can't check it
            pts[n++] = { lat, lon };
            const size_t len = strlen(codes);
            snprintf(codes + len, sizeof(codes) - len, "%s%s", len ? "-" : "", ap["iata"] | "?");
        }
        if (unplaced || n < 2) {
            Serial.printf("[route] %s: %s\n", callsign, unplaced ? "an airport has no position" : "unknown flight number");
            return false;
        }
        // Both checks must pass: the server's own plausible flag and the leg check here.
        const int leg = (r["plausible"] | false) ? route_pick_leg(pts, n, plane) : -1;
        if (leg < 0) {
            Serial.printf("[route] %s: %s does not fit the plane's position\n", callsign, codes);
            return false;
        }
        pick_airport(aps[leg], from, fn);
        pick_airport(aps[leg + 1], to, tn);
        return from[0] || to[0];
    }
    Serial.printf("[route] %s: not in the answer\n", callsign);
    return false;
}
