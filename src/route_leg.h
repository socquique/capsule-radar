#pragma once
// Which leg of a flight's route the aircraft is flying now. Pure and host-tested
// (tests/route_leg_test.cpp).
//
// Route services answer per flight NUMBER. One number can stand for a whole day of hops
// ("ALC-MAD-AMS"), and a stored route can be stale (airlines reuse numbers). So the device
// checks every leg against the aircraft's own position and shows a route only when one leg
// fits.
#include <math.h>
#include "config.h"
#include "geo.h"

struct RoutePoint { double lat, lon; };

struct RoutePlane {
    double lat, lon;
    float  altFt;      // barometric altitude, ft (the feed's missing altitude arrives as 0; NAN = unknown)
    bool   onGround;
    float  vrateFpm;   // vertical rate, ft/min, positive = climbing (NAN when unknown)
    float  trackDeg;   // ground track, degrees (NAN when unknown)
};

namespace route_leg {

inline double angle_diff_deg(double a, double b) {
    return fabs(fmod(a - b + 540.0, 360.0) - 180.0);
}

// How far p is from the great circle a->b (km, unsigned), and how far along it, from a, the
// closest point lies (km; negative = behind a).
inline void track_km(const RoutePoint &a, const RoutePoint &b, double plat, double plon,
                     double *crossKm, double *alongKm) {
    const double R   = 6371.0088;   // the Earth radius geo::haversineKm uses
    const double d13 = geo::haversineKm(a.lat, a.lon, plat, plon) / R;
    const double t13 = geo::deg2rad(geo::bearingDeg(a.lat, a.lon, plat, plon));
    const double t12 = geo::deg2rad(geo::bearingDeg(a.lat, a.lon, b.lat, b.lon));
    const double x   = asin(sin(d13) * sin(t13 - t12));
    const double c   = cos(d13) / cos(x);
    double along = acos(c > 1.0 ? 1.0 : (c < -1.0 ? -1.0 : c));
    if (cos(t13 - t12) < 0) along = -along;
    *crossKm = fabs(x) * R;
    *alongKm = along * R;
}

}  // namespace route_leg

// Index i of the leg ap[i] -> ap[i+1] that the plane is flying, or -1 when no leg fits.
//  - On the ground: the leg that departs the airport it is at (a stop in the middle counts
//    as departing), else the last leg when it is at the final airport.
//  - Airborne: near the leg's great circle, and not far before its start or past its end.
//    Below ROUTE_LOW_FT it must also be near the airport it climbs out of or descends into
//    (either end when it is level). Higher up, its track must point toward the leg's end.
//  Among the legs that fit, the one closest to the plane wins.
inline int route_pick_leg(const RoutePoint *ap, int n, const RoutePlane &p) {
    if (!ap || n < 2) return -1;
    if (p.onGround) {
        for (int i = 0; i + 1 < n; ++i)
            if (geo::haversineKm(p.lat, p.lon, ap[i].lat, ap[i].lon) <= ROUTE_GROUND_KM) return i;
        if (geo::haversineKm(p.lat, p.lon, ap[n - 1].lat, ap[n - 1].lon) <= ROUTE_GROUND_KM) return n - 2;
        return -1;
    }
    const bool low      = isfinite(p.altFt) && p.altFt < ROUTE_LOW_FT;
    const bool climbing = isfinite(p.vrateFpm) && p.vrateFpm > ROUTE_VRATE_FPM;
    const bool sinking  = isfinite(p.vrateFpm) && p.vrateFpm < -ROUTE_VRATE_FPM;
    int best = -1;
    double bestCross = 0;
    for (int i = 0; i + 1 < n; ++i) {
        const RoutePoint &a = ap[i], &b = ap[i + 1];
        const double len = geo::haversineKm(a.lat, a.lon, b.lat, b.lon);
        if (len < 1.0) continue;                                    // same airport twice: no leg
        double cross, along;
        route_leg::track_km(a, b, p.lat, p.lon, &cross, &along);
        if (cross > ROUTE_XTRACK_KM) continue;
        if (along < -ROUTE_ALONG_SLACK_KM || along > len + ROUTE_ALONG_SLACK_KM) continue;
        if (low) {
            const double dA = geo::haversineKm(p.lat, p.lon, a.lat, a.lon);
            const double dB = geo::haversineKm(p.lat, p.lon, b.lat, b.lon);
            const bool near = climbing ? dA <= ROUTE_LOW_KM
                            : sinking  ? dB <= ROUTE_LOW_KM
                                       : (dA <= ROUTE_LOW_KM || dB <= ROUTE_LOW_KM);
            if (!near) continue;
        } else if (isfinite(p.trackDeg) &&
                   route_leg::angle_diff_deg(p.trackDeg, geo::bearingDeg(p.lat, p.lon, b.lat, b.lon))
                       > ROUTE_TRACK_TOL_DEG) {
            continue;                                               // flying away from this leg's end
        }
        if (best < 0 || cross < bestCross) { best = i; bestCross = cross; }
    }
    return best;
}
