#pragma once
// Drawing coastline segments into a satellite cloud image. Pure logic, so
// tests/coast_raster_test.cpp checks it on the host.
//
// EUMETSAT draws only the first layer of a multi-layer request, so Meteosat images never
// show the coastline the firmware asks for (NASA GIBS images do). The firmware already
// carries the same Natural Earth 1:10m coastline for the radar scope, so it draws it into
// the decoded image instead of downloading a second one. The image is a plain latitude /
// longitude grid of the request box (EPSG:4326), so a point maps to a pixel linearly from
// the box edges: no scope projection, and it lines up with whatever box was requested.
#include <math.h>
#include <stdint.h>
#include "cloud_box.h"

namespace coast_raster {

struct Map {
    double west, north, pxPerLon, pxPerLat;   // x = (lon - west) * pxPerLon, y = (north - lat) * pxPerLat
    int size;                                 // the image is size x size pixels
    int r2;                                   // squared radius of the round view (as the decoder masks it)
};

inline Map map_for(const CloudBox &b, int size) {
    const int r = size / 2 - 2;               // same disc the JPEG decoder keeps (cloud_jpg_out)
    return { b.west, b.north, size / (b.east - b.west), size / (b.north - b.south), size, r * r };
}

// Continuous image coordinates for a point (pixel (i, j) covers [i, i+1) x [j, j+1)).
inline void to_px(const Map &m, double lat, double lon, double *x, double *y) {
    *x = (lon - m.west) * m.pxPerLon;
    *y = (m.north - lat) * m.pxPerLat;
}

inline bool in_view(const Map &m, int x, int y) {
    if (x < 0 || y < 0 || x >= m.size || y >= m.size) return false;
    const int c = m.size / 2, dx = x - c, dy = y - c;
    return dx * dx + dy * dy <= m.r2;
}

// Brightness 0-255 of an RGB565 pixel (integer BT.601 weights, as for the lit check).
inline int luma(uint16_t c) {
    const int r = ((c >> 11) & 31) * 255 / 31, g = ((c >> 5) & 63) * 255 / 63, b = (c & 31) * 255 / 31;
    return (77 * r + 150 * g + 29 * b) >> 8;
}

// The line's two colours: light over dark ground, sea and night, dark over bright cloud,
// where a light line would vanish. Chosen per pixel from the picture under it.
struct Ink {
    uint16_t light, dark;
    int darkOver;   // brightness above which the dark colour is used
};

inline uint16_t ink_for(uint16_t under, const Ink &k) {
    return luma(under) > k.darkOver ? k.dark : k.light;
}

// Draw one segment (degrees) one pixel wide into img (size x size RGB565). Returns the
// number of pixels written. Segments wholly outside the image cost a few compares. A pixel
// already in either ink colour is left alone, so where segments meet the line does not
// judge its own colour as the picture and flip.
inline int segment(uint16_t *img, const Map &m, double lat0, double lon0, double lat1,
                   double lon1, const Ink &ink) {
    double x0, y0, x1, y1;
    to_px(m, lat0, lon0, &x0, &y0);
    to_px(m, lat1, lon1, &x1, &y1);
    const double n = (double)m.size;
    if ((x0 < 0 && x1 < 0) || (y0 < 0 && y1 < 0) || (x0 >= n && x1 >= n) || (y0 >= n && y1 >= n))
        return 0;
    const double len = fmax(fabs(x1 - x0), fabs(y1 - y0));
    const int steps = (int)ceil(len * 2.0) + 1;    // half-pixel steps: no gaps
    int written = 0, lastX = -1, lastY = -1;
    for (int s = 0; s <= steps; ++s) {
        const double t = (double)s / steps;
        const int x = (int)floor(x0 + (x1 - x0) * t), y = (int)floor(y0 + (y1 - y0) * t);
        if (x == lastX && y == lastY) continue;
        lastX = x; lastY = y;
        if (!in_view(m, x, y)) continue;
        uint16_t &px = img[y * m.size + x];
        if (px == ink.light || px == ink.dark) continue;
        px = ink_for(px, ink);
        ++written;
    }
    return written;
}

}  // namespace coast_raster
