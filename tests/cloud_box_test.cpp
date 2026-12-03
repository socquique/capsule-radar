// Host test for cloud_box (src/cloud_box.h): the cloud image box is square on the ground.
// Build: g++ -std=gnu++17 -Isrc tests/cloud_box_test.cpp (run_host_tests.sh does this).
#include "cloud_box.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

static const double KM_PER_DEG = 111.32;   // a degree of latitude (and of longitude at the equator)

static bool near(double a, double b, double tol) { return fabs(a - b) <= tol; }

// Width and height of the box on the ground at its centre latitude, in km.
static void ground_km(double lat, const CloudBox &b, double *w, double *h) {
    *h = (b.north - b.south) * KM_PER_DEG;
    *w = (b.east - b.west) * KM_PER_DEG * cos(lat * M_PI / 180.0);
}

int main() {
    // Square on the ground at every latitude a satellite source covers (up to 70 deg),
    // north and south, and about 444 km each way.
    for (double lat = -70.0; lat <= 70.0; lat += 0.5) {
        const CloudBox b = cloud_box::around(lat, 10.0);
        double w, h;
        ground_km(lat, b, &w, &h);
        assert(near(w, h, 0.01));
        assert(near(h, 4 * KM_PER_DEG, 0.01));
        assert(b.west < b.east && b.south < b.north);
        assert(near((b.west + b.east) / 2, 10.0, 1e-9) && near((b.south + b.north) / 2, lat, 1e-9));
    }

    // Values the issue (#87) and the Mac checks used: equator 2.00, Denia 2.57, London 3.21,
    // Oslo 3.99, 70 deg 5.85 (the widest any source needs, under the cap).
    assert(near(cloud_box::half_lon_span(0.0), 2.00, 0.005));
    assert(near(cloud_box::half_lon_span(38.8409), 2.57, 0.005));
    assert(near(cloud_box::half_lon_span(51.5074), 3.21, 0.005));
    assert(near(cloud_box::half_lon_span(59.9139), 3.99, 0.005));
    assert(near(cloud_box::half_lon_span(70.0), 5.85, 0.005));
    assert(near(cloud_box::half_lon_span(-70.0), 5.85, 0.005));
    assert(cloud_box::half_lon_span(70.0) < CLOUD_BOX_MAX_HALF_LON_DEG);

    // Capped near the poles and for bad input, never larger than the cap and never NaN.
    const double extreme[] = {75.0, 80.0, 89.0, 90.0, -90.0, 120.0};
    for (double lat : extreme) {
        const double h = cloud_box::half_lon_span(lat);
        assert(h <= CLOUD_BOX_MAX_HALF_LON_DEG && h > 0 && !isnan(h));
    }
    assert(cloud_box::half_lon_span(90.0) == CLOUD_BOX_MAX_HALF_LON_DEG);
    assert(cloud_box::half_lon_span(NAN) == CLOUD_BOX_MAX_HALF_LON_DEG);
    assert(cloud_box::half_lon_span(INFINITY) == CLOUD_BOX_MAX_HALF_LON_DEG);

    // Wider (more longitude) the further from the equator, never narrower.
    for (double lat = 0.0; lat < 70.0; lat += 1.0)
        assert(cloud_box::half_lon_span(lat + 1.0) >= cloud_box::half_lon_span(lat));

    printf("cloud_box: all checks passed\n");
    return 0;
}
