#pragma once
// Which satellite image source the cloud mode uses for the home position. Pure logic, so
// tests/sat_select_test.cpp drives it on the host.
//
// The cloud mode asks EUMETSAT for a Meteosat image. Meteosat sits over 0 deg longitude,
// so for a home on the far side of the planet EUMETSAT answers every request with an
// all-black image: the mode shows nothing while still downloading and decoding a frame
// every refresh. pick() chooses the geostationary satellite that can see home instead:
//   1. Meteosat (EUMETSAT, unchanged) whenever it sees home, so current users keep
//      exactly the image they have today;
//   2. otherwise the nearest of GOES-East, GOES-West and Himawari that sees home;
//   3. otherwise, if the caller allows it, a global mosaic (up to CLOUD_GLOBAL_MAX_LAT);
//   4. otherwise none: the cloud mode has nothing to show here (the polar caps, or the
//      gap between Meteosat and Himawari when no fallback is offered).
// "Sees home" means home is within CLOUD_SAT_MAX_VIEW_DEG of the point straight below the
// satellite (great-circle angle). Bad input (NaN, latitude beyond +-90) gives none.
#include <math.h>
#include <stdint.h>
#include "config.h"

enum CloudSat : uint8_t {
    CLOUD_SAT_NONE = 0,
    CLOUD_SAT_METEOSAT,
    CLOUD_SAT_GOES_EAST,
    CLOUD_SAT_GOES_WEST,
    CLOUD_SAT_HIMAWARI,
    CLOUD_SAT_GLOBAL,
};

namespace sat_select {

// Great-circle angle, in degrees, between home and the point on the equator straight
// below a geostationary satellite at subLon. Longitudes may be outside [-180, 180].
inline double viewAngleDeg(double lat, double lon, double subLon) {
    const double rad = M_PI / 180.0;
    double dLon = fmod(lon - subLon, 360.0);
    if (dLon > 180.0) dLon -= 360.0;
    if (dLon < -180.0) dLon += 360.0;
    double c = cos(lat * rad) * cos(dLon * rad);
    if (c > 1.0) c = 1.0;
    if (c < -1.0) c = -1.0;
    return acos(c) / rad;
}

inline CloudSat pick(double lat, double lon, bool allowGlobal) {
    if (isnan(lat) || isnan(lon) || isinf(lon) || lat < -90.0 || lat > 90.0)
        return CLOUD_SAT_NONE;

    if (viewAngleDeg(lat, lon, CLOUD_SAT_LON_METEOSAT) <= CLOUD_SAT_MAX_VIEW_DEG)
        return CLOUD_SAT_METEOSAT;

    struct Sat { CloudSat id; double lon; };
    static const Sat others[] = {
        { CLOUD_SAT_GOES_EAST, CLOUD_SAT_LON_GOES_EAST },
        { CLOUD_SAT_GOES_WEST, CLOUD_SAT_LON_GOES_WEST },
        { CLOUD_SAT_HIMAWARI,  CLOUD_SAT_LON_HIMAWARI  },
    };
    CloudSat best = CLOUD_SAT_NONE;
    double bestAngle = CLOUD_SAT_MAX_VIEW_DEG;
    for (const Sat &s : others) {
        const double a = viewAngleDeg(lat, lon, s.lon);
        if (a <= bestAngle) { best = s.id; bestAngle = a; }
    }
    if (best != CLOUD_SAT_NONE) return best;

    if (allowGlobal && fabs(lat) <= CLOUD_GLOBAL_MAX_LAT) return CLOUD_SAT_GLOBAL;
    return CLOUD_SAT_NONE;
}

inline const char *name(CloudSat s) {
    switch (s) {
        case CLOUD_SAT_METEOSAT:  return "Meteosat";
        case CLOUD_SAT_GOES_EAST: return "GOES-East";
        case CLOUD_SAT_GOES_WEST: return "GOES-West";
        case CLOUD_SAT_HIMAWARI:  return "Himawari";
        case CLOUD_SAT_GLOBAL:    return "global mosaic";
        default:                  return "none";
    }
}

// True when a newly fetched GIBS frame is probably still being published: much darker than
// the frame on screen (see CLOUD_GIBS_PARTIAL_RATIO) while a retry is still allowed.
// litPct and shownLitPct are the share of the round view that is not black; a shownLitPct of
// 0 means there is nothing comparable on screen, so the frame is taken as it is.
inline bool looks_partial(float litPct, float shownLitPct, bool canRetry) {
    return canRetry && shownLitPct > 0.0f && litPct < shownLitPct * CLOUD_GIBS_PARTIAL_RATIO;
}

}  // namespace sat_select
