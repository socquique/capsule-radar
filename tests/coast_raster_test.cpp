// Host test for coast_raster (src/coast_raster.h): the coastline drawn into a satellite
// cloud image lands where the image's own latitude / longitude grid puts it.
// Build: g++ -std=gnu++17 -Isrc tests/coast_raster_test.cpp (run_host_tests.sh does this).
// With "--dump LAT LON FILE.pgm" it also writes the coastline it draws for that home as a
// 360 x 360 greyscale image, to compare with EUMETSAT's own coastline layer on a desktop.
#include "coast_raster.h"
#include "coastline_data.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

static const int N = 360;
static const uint16_t INK = 0xDEDB, DARK = 0x39E7;
static const coast_raster::Ink K = { INK, DARK, 140 };   // as config.h

// The whole coastline, as coastline_draw_into_image draws it but without the box culling
// (that only skips work; coastline.cpp needs LVGL, so it is not built here).
static int draw_all(std::vector<uint16_t> &img, const CloudBox &box) {
    const coast_raster::Map m = coast_raster::map_for(box, N);
    const double S = COAST_SCALE;
    const int16_t *p = COAST_PTS;
    int written = 0;
    for (int poly = 0; poly < COAST_NUM_POLYS; ++poly) {
        const int n = COAST_POLY_LEN[poly];
        for (int i = 0; i + 1 < n; ++i)
            written += coast_raster::segment(img.data(), m, p[i * 2] / S, p[i * 2 + 1] / S,
                                             p[i * 2 + 2] / S, p[i * 2 + 3] / S, K);
        p += n * 2;
    }
    return written;
}

// Distance in pixels from (x, y) to the nearest drawn pixel (up to 10).
static double nearest_ink(const std::vector<uint16_t> &img, int x, int y) {
    double best = 10;
    for (int dy = -10; dy <= 10; ++dy)
        for (int dx = -10; dx <= 10; ++dx) {
            const int xx = x + dx, yy = y + dy;
            if (xx >= 0 && yy >= 0 && xx < N && yy < N && img[yy * N + xx] == INK)
                best = fmin(best, hypot(dx, dy));
        }
    return best;
}

int main(int argc, char **argv) {
    if (argc == 5 && strcmp(argv[1], "--dump") == 0) {
        std::vector<uint16_t> img(N * N, 0);
        draw_all(img, cloud_box::around(atof(argv[2]), atof(argv[3])));
        FILE *f = fopen(argv[4], "wb");
        if (!f) return 1;
        fprintf(f, "P5\n%d %d\n255\n", N, N);
        for (uint16_t v : img) fputc(v == INK ? 255 : 0, f);
        fclose(f);
        return 0;
    }

    // The grid: box corners and centre map to the image corners and centre.
    {
        const CloudBox b = cloud_box::around(51.5, 0.0);
        const coast_raster::Map m = coast_raster::map_for(b, N);
        double x, y;
        coast_raster::to_px(m, b.north, b.west, &x, &y); assert(fabs(x) < 1e-9 && fabs(y) < 1e-9);
        coast_raster::to_px(m, b.south, b.east, &x, &y); assert(fabs(x - N) < 1e-9 && fabs(y - N) < 1e-9);
        coast_raster::to_px(m, 51.5, 0.0, &x, &y);       assert(fabs(x - N / 2) < 1e-9 && fabs(y - N / 2) < 1e-9);
    }

    // A segment draws an unbroken line, only inside the round view.
    {
        std::vector<uint16_t> img(N * N, 0);
        const CloudBox b = cloud_box::around(0.0, 0.0);              // +-2 deg square at the equator
        const coast_raster::Map m = coast_raster::map_for(b, N);
        const int w = coast_raster::segment(img.data(), m, 1.5, -1.5, -1.5, 1.5, K);   // a diagonal
        assert(w > 200);
        int lastX = -1, lastY = -1;
        for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x) {
            if (img[y * N + x] != INK) continue;
            assert(coast_raster::in_view(m, x, y));
            if (lastX >= 0) assert(abs(x - lastX) <= 1 || y != lastY);
            lastX = x; lastY = y;
        }
        for (int y = 1; y < N; ++y) {                                  // each row's pixel touches the row above
            int xa = -1, xb = -1;
            for (int x = 0; x < N; ++x) { if (img[(y - 1) * N + x] == INK) xa = x; if (img[y * N + x] == INK) xb = x; }
            if (xa >= 0 && xb >= 0) assert(abs(xa - xb) <= 1);
        }
        // Wholly outside the image: nothing drawn.
        assert(coast_raster::segment(img.data(), m, 10.0, 10.0, 11.0, 11.0, K) == 0);
        // Corners of the square image are outside the round view.
        assert(!coast_raster::in_view(m, 0, 0) && !coast_raster::in_view(m, N - 1, N - 1));
    }

    // The ink follows the picture: light over dark, dark over bright, per pixel.
    {
        assert(coast_raster::luma(0x0000) == 0 && coast_raster::luma(0xFFFF) == 255);
        assert(coast_raster::ink_for(0x0000, K) == INK && coast_raster::ink_for(0xFFFF, K) == DARK);
        assert(coast_raster::ink_for(0x8410, K) == INK);                 // mid grey (128): light
        assert(coast_raster::ink_for(0xC618, K) == DARK);                // light grey (198): dark
        const CloudBox b = cloud_box::around(0.0, 0.0);
        const coast_raster::Map m = coast_raster::map_for(b, N);
        std::vector<uint16_t> img(N * N, 0);
        for (int y = 0; y < N; ++y) for (int x = 0; x < N / 2; ++x) img[y * N + x] = 0xFFFF;   // left half bright
        const int w = coast_raster::segment(img.data(), m, 0.0, -1.5, 0.0, 1.5, K);          // across both halves
        assert(w > 200);
        int light = 0, dark = 0;
        for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x) {
            const uint16_t v = img[y * N + x];
            if (v == DARK) { assert(x < N / 2); ++dark; }
            if (v == INK) { assert(x >= N / 2); ++light; }
        }
        assert(light > 100 && dark > 100 && light + dark == w);
        // Where two segments meet on dark ground, the shared pixel stays light: the line
        // does not read its own light ink as bright cloud.
        std::vector<uint16_t> dk(N * N, 0);
        coast_raster::segment(dk.data(), m, 1.0, -1.0, 0.0, 0.0, K);
        coast_raster::segment(dk.data(), m, 0.0, 0.0, -1.0, 1.0, K);
        for (uint16_t v : dk) assert(v != DARK);
    }

    // Real data, London (a neutral public box): the coast passes through known coastal points
    // and nothing is drawn outside the round view.
    {
        std::vector<uint16_t> img(N * N, 0);
        const CloudBox b = cloud_box::around(51.5074, -0.1278);
        const coast_raster::Map m = coast_raster::map_for(b, N);
        const int w = draw_all(img, b);
        assert(w > 1500 && w < 3000);   // 2,076 pixels in the 11-27 desktop check (square box)
        for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x)
            if (img[y * N + x] == INK) assert(coast_raster::in_view(m, x, y));
        const double pts[][2] = {
            {51.1290, 1.3360},    // Dover harbour
            {50.9513, 1.8587},    // Calais
            {52.4710, 1.7460},    // Lowestoft
            {50.7930, -1.1080},   // Portsmouth harbour mouth
        };
        for (const auto &pt : pts) {
            double x, y;
            coast_raster::to_px(m, pt[0], pt[1], &x, &y);
            assert(nearest_ink(img, (int)x, (int)y) <= 3.0);
        }
        // Inland London (Trafalgar Square) has no coastline under it.
        double x, y;
        coast_raster::to_px(m, 51.5080, -0.1281, &x, &y);
        assert(nearest_ink(img, (int)x, (int)y) >= 5.0);
    }

    printf("coast_raster: all checks passed\n");
    return 0;
}
