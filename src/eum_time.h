#pragma once
// The newest Meteosat frame time EUMETSAT lists for a layer. Pure logic, so
// tests/eum_time_test.cpp drives it on the host.
//
// EUMETSAT's WMS serves a cached image when a GetMap request names no time (or
// time=current): on 11-21 the same image came back for 14+ hours, day and night, while the
// frames it listed kept changing. A request that names a listed frame time gets that frame.
// So the cloud mode first reads the layer's capabilities (about 7 KB) and asks for the
// frame its time dimension gives as the default, which is the newest one:
//   <Dimension name="time" default="2026-11-21T17:30:00Z" units="ISO8601" ...>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace eum_time {

// First occurrence of needle in hay[0, hayLen), or nullptr. The buffer need not end in NUL.
inline const char *find(const char *hay, size_t hayLen, const char *needle) {
    const size_t n = strlen(needle);
    if (n == 0 || hayLen < n) return nullptr;
    for (size_t i = 0; i + n <= hayLen; ++i)
        if (hay[i] == needle[0] && memcmp(hay + i, needle, n) == 0) return hay + i;
    return nullptr;
}

// Days from 1970-01-01 to the given civil date (proleptic Gregorian).
inline int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

inline bool digits(const char *p, int n, int *out) {
    int v = 0;
    for (int i = 0; i < n; ++i) {
        if (p[i] < '0' || p[i] > '9') return false;
        v = v * 10 + (p[i] - '0');
    }
    *out = v;
    return true;
}

// Reads the default time of the time dimension in a GetCapabilities document.
// On success writes "YYYY-MM-DDTHH:MM:SSZ" to iso (isoLen >= 21) and the same moment as
// Unix seconds to *epoch. Fractional seconds (".000Z") are accepted and dropped.
inline bool parse_default(const char *doc, size_t len, char *iso, size_t isoLen, uint32_t *epoch) {
    if (!doc || !iso || isoLen < 21 || !epoch) return false;
    const char *dim = find(doc, len, "<Dimension name=\"time\"");
    if (!dim) return false;
    const size_t rest = len - (size_t)(dim - doc);
    const char *close = find(dim, rest, ">");
    const char *def = find(dim, rest, "default=\"");
    if (!close || !def || def > close) return false;       // the default must be on this tag
    const char *v = def + 9;
    if ((size_t)(close - v) < 20) return false;
    int Y, Mo, D, h, mi, s;
    if (!digits(v, 4, &Y) || v[4] != '-' || !digits(v + 5, 2, &Mo) || v[7] != '-' ||
        !digits(v + 8, 2, &D) || v[10] != 'T' || !digits(v + 11, 2, &h) || v[13] != ':' ||
        !digits(v + 14, 2, &mi) || v[16] != ':' || !digits(v + 17, 2, &s))
        return false;
    const char *z = v + 19;
    if (*z == '.') { ++z; while (z < close && *z >= '0' && *z <= '9') ++z; }
    if (z >= close || *z != 'Z' || z + 1 >= close || z[1] != '"') return false;
    if (Y < 2020 || Mo < 1 || Mo > 12 || D < 1 || D > 31 || h > 23 || mi > 59 || s > 60) return false;
    const int64_t t = days_from_civil(Y, Mo, D) * 86400 + h * 3600 + mi * 60 + s;
    if (t <= 0 || t > (int64_t)UINT32_MAX) return false;
    memcpy(iso, v, 19);
    iso[19] = 'Z';
    iso[20] = '\0';
    *epoch = (uint32_t)t;
    return true;
}

}  // namespace eum_time
