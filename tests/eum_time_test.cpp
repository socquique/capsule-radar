// Host test for eum_time::parse_default (src/eum_time.h): the newest frame time EUMETSAT
// lists for a layer, read from its GetCapabilities document.
// Build: g++ -std=gnu++17 -Isrc tests/eum_time_test.cpp (run_host_tests.sh does this).
#include "eum_time.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static bool parse(const char *doc, char *iso, uint32_t *epoch) {
    return eum_time::parse_default(doc, strlen(doc), iso, 32, epoch);
}

int main() {
    char iso[32];
    uint32_t t = 0;

    // The shape EUMETSAT sends (per-layer capabilities, 11-21).
    const char *real =
        "<Layer queryable=\"1\"><Name>rgb_cloudtype</Name>"
        "<Dimension name=\"time\" default=\"2026-11-21T17:30:00Z\" units=\"ISO8601\" "
        "nearestValue=\"1\">2025-06-01T17:20:00.000Z/2026-11-21T17:30:00.000Z/PT10M</Dimension>";
    assert(parse(real, iso, &t));
    assert(strcmp(iso, "2026-11-21T17:30:00Z") == 0);
    assert(t == 1795282200u);                       // date -u -r 1795282200 = 2026-11-21 17:30:00

    // Unix epoch arithmetic at known points.
    assert(eum_time::days_from_civil(1970, 1, 1) == 0);
    assert(eum_time::days_from_civil(2000, 3, 1) == 11017);
    assert(eum_time::days_from_civil(2028, 2, 29) == 21243);   // leap day

    // Fractional seconds are accepted and dropped from the string sent back.
    assert(parse("<Dimension name=\"time\" default=\"2026-01-02T03:04:05.000Z\">", iso, &t));
    assert(strcmp(iso, "2026-01-02T03:04:05Z") == 0);

    // The buffer need not end in NUL: only len bytes are read.
    const char *cut = "<Dimension name=\"time\" default=\"2026-11-21T17:30:00Z\">tail";
    assert(eum_time::parse_default(cut, strlen(cut) - 4, iso, sizeof(iso), &t));
    assert(!eum_time::parse_default(cut, 30, iso, sizeof(iso), &t));

    // Not a usable default: no time dimension, a default on a later tag, missing Z,
    // a broken date, a too-small output buffer.
    assert(!parse("<Dimension name=\"elevation\" default=\"0\">", iso, &t));
    assert(!parse("<Dimension name=\"time\" units=\"ISO8601\"><X default=\"2026-11-21T17:30:00Z\">", iso, &t));
    assert(!parse("<Dimension name=\"time\" default=\"2026-11-21T17:30:00\">", iso, &t));
    assert(!parse("<Dimension name=\"time\" default=\"2026-13-21T17:30:00Z\">", iso, &t));
    assert(!parse("<Dimension name=\"time\" default=\"2026-11-21 17:30:00Z\">", iso, &t));
    assert(!parse("<Dimension name=\"time\" default=\"current\">", iso, &t));
    char small[20];
    assert(!eum_time::parse_default(real, strlen(real), small, sizeof(small), &t));

    printf("  OK — eum_time: default frame time parsed, bad input refused\n");
    return 0;
}
