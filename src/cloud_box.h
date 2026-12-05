#pragma once
// The area a satellite cloud image covers around the home position. Pure logic, so
// tests/cloud_box_test.cpp checks it on the host.
//
// Both sources (EUMETSAT and NASA GIBS) are asked for a 360 x 360 image of a latitude /
// longitude box (EPSG:4326). A degree of latitude is about 111 km everywhere, but a degree of
// longitude is 111 km x cos(latitude), so a box with a fixed longitude span is only square on
// the ground at one latitude: features come out squashed sideways nearer the equator and
// stretched further north, and the range rings drawn over the image are right top to bottom
// but not side to side. Widening the longitude span by 1 / cos(latitude) keeps the box the
// same size on the ground both ways, wherever home is.
#include <math.h>
#include "config.h"

struct CloudBox {
    double west, south, east, north;   // degrees; west < east, south < north
};

namespace cloud_box {

// Half the box's longitude span for a home at this latitude: square on the ground, capped
// near the poles where 1 / cos(latitude) grows without limit (no satellite source reaches
// there; the cap only keeps bad input sane).
inline double half_lon_span(double lat) {
    if (!isfinite(lat)) return CLOUD_BOX_MAX_HALF_LON_DEG;
    const double c = cos(fabs(lat) * M_PI / 180.0);
    if (c <= CLOUD_BOX_HALF_LAT_DEG / CLOUD_BOX_MAX_HALF_LON_DEG) return CLOUD_BOX_MAX_HALF_LON_DEG;
    return CLOUD_BOX_HALF_LAT_DEG / c;
}

// The box the image is requested for, centred on home.
inline CloudBox around(double lat, double lon) {
    const double h = half_lon_span(lat);
    return { lon - h, lat - CLOUD_BOX_HALF_LAT_DEG, lon + h, lat + CLOUD_BOX_HALF_LAT_DEG };
}

}  // namespace cloud_box
