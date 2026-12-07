// Host test for sat_select::pick (src/sat_select.h): which satellite image source the
// cloud mode uses for a home position.
// Build: g++ -std=gnu++17 -Isrc tests/sat_select_test.cpp (run_host_tests.sh does this).
#include "sat_select.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

using sat_select::pick;
using sat_select::viewAngleDeg;

static void expect(const char *where, double lat, double lon, bool allowGlobal, CloudSat want) {
    const CloudSat got = pick(lat, lon, allowGlobal);
    if (got != want) {
        printf("  FAIL %s (%.2f, %.2f, global=%d): got %s, want %s\n", where, lat, lon,
               (int)allowGlobal, sat_select::name(got), sat_select::name(want));
    }
    assert(got == want);
}

// Both settings of the global fallback give the same answer where a satellite sees home.
static void expectBoth(const char *where, double lat, double lon, CloudSat want) {
    expect(where, lat, lon, false, want);
    expect(where, lat, lon, true, want);
}

int main() {
    // The angle itself: straight below a satellite is 0, a quarter turn away is 90,
    // and longitudes wrap.
    assert(fabs(viewAngleDeg(0.0, 0.0, 0.0)) < 1e-9);
    assert(fabs(viewAngleDeg(0.0, 90.0, 0.0) - 90.0) < 1e-9);
    assert(fabs(viewAngleDeg(90.0, 0.0, 0.0) - 90.0) < 1e-9);
    assert(fabs(viewAngleDeg(0.0, 170.0, -170.0) - 20.0) < 1e-9);
    assert(fabs(viewAngleDeg(0.0, 190.0, -170.0)) < 1e-9);

    // Meteosat keeps every home it sees today, including the edges of its view.
    expectBoth("firmware default home", HOME_LAT_DEFAULT, HOME_LON_DEFAULT, CLOUD_SAT_METEOSAT);
    expectBoth("London", 51.5, -0.13, CLOUD_SAT_METEOSAT);
    expectBoth("Nairobi", -1.3, 36.8, CLOUD_SAT_METEOSAT);
    expectBoth("Reykjavik", 64.1, -21.9, CLOUD_SAT_METEOSAT);
    expectBoth("Sao Paulo", -23.5, -46.6, CLOUD_SAT_METEOSAT);

    // The Americas: GOES-East or GOES-West, whichever is nearer.
    expectBoth("New York", 40.7, -74.0, CLOUD_SAT_GOES_EAST);
    expectBoth("Denver", 39.7, -105.0, CLOUD_SAT_GOES_EAST);
    expectBoth("Anchorage", 61.2, -149.9, CLOUD_SAT_GOES_WEST);
    expectBoth("Honolulu", 21.3, -157.8, CLOUD_SAT_GOES_WEST);

    // Asia and Australia: Himawari.
    expectBoth("Tokyo", 35.7, 139.7, CLOUD_SAT_HIMAWARI);
    expectBoth("Sydney", -33.9, 151.2, CLOUD_SAT_HIMAWARI);
    expectBoth("Delhi", 28.6, 77.2, CLOUD_SAT_HIMAWARI);

    // Central Asia falls between Meteosat and Himawari: the global mosaic if offered.
    expect("Tashkent", 41.3, 69.2, false, CLOUD_SAT_NONE);
    expect("Tashkent", 41.3, 69.2, true, CLOUD_SAT_GLOBAL);

    // The polar caps: nothing, even with the fallback.
    expectBoth("Longyearbyen", 78.2, 15.6, CLOUD_SAT_NONE);
    expectBoth("McMurdo", -77.8, 166.7, CLOUD_SAT_NONE);
    expectBoth("North Pole", 90.0, 0.0, CLOUD_SAT_NONE);
    expectBoth("South Pole", -90.0, 0.0, CLOUD_SAT_NONE);

    // The same place written with a wrapped longitude gives the same answer.
    expectBoth("Honolulu, lon + 360", 21.3, -157.8 + 360.0, CLOUD_SAT_GOES_WEST);
    assert(pick(10.0, 180.0, false) == pick(10.0, -180.0, false));

    // Exactly at the view limit still counts as seen; just past it does not.
    expectBoth("Meteosat view limit", 0.0, CLOUD_SAT_MAX_VIEW_DEG, CLOUD_SAT_METEOSAT);
    expect("just past Meteosat", 0.0, CLOUD_SAT_MAX_VIEW_DEG + 0.01, false, CLOUD_SAT_NONE);

    // Along the equator every longitude has a satellite except one narrow strip between
    // Meteosat's and Himawari's limits; the global mosaic covers that strip.
    {
        const double gapLo = CLOUD_SAT_LON_METEOSAT + CLOUD_SAT_MAX_VIEW_DEG;
        const double gapHi = CLOUD_SAT_LON_HIMAWARI - CLOUD_SAT_MAX_VIEW_DEG;
        int none = 0;
        for (int i = -3600; i <= 3600; i++) {
            const double lon = i / 20.0;
            if (pick(0.0, lon, false) == CLOUD_SAT_NONE) {
                assert(lon > gapLo && lon < gapHi);
                none++;
            }
            assert(pick(0.0, lon, true) != CLOUD_SAT_NONE);
        }
        assert(none > 0);
    }

    // Bad input gives none, never a guess.
    expectBoth("NaN latitude", NAN, 0.0, CLOUD_SAT_NONE);
    expectBoth("NaN longitude", 0.0, NAN, CLOUD_SAT_NONE);
    expectBoth("infinite longitude", 0.0, INFINITY, CLOUD_SAT_NONE);
    expectBoth("latitude past 90", 91.0, 0.0, CLOUD_SAT_NONE);
    expectBoth("latitude past -90", -91.0, 0.0, CLOUD_SAT_NONE);

    // Every source has a name for the log.
    for (int s = CLOUD_SAT_NONE; s <= CLOUD_SAT_GLOBAL; s++)
        assert(sat_select::name((CloudSat)s)[0] != '\0');

    // A GIBS frame much darker than the shown one waits while a retry is allowed (11-20 log:
    // partly published frames at 48% and 40% lit after full ones at 94-95%).
    assert(sat_select::looks_partial(48.0f, 94.0f, true));
    assert(sat_select::looks_partial(40.0f, 95.0f, true));
    assert(!sat_select::looks_partial(48.0f, 94.0f, false));   // retries used up: show it
    assert(!sat_select::looks_partial(48.0f, 0.0f, true));     // nothing comparable on screen
    assert(!sat_select::looks_partial(78.0f, 83.0f, true));    // dusk dims gradually
    assert(!sat_select::looks_partial(94.0f, 95.0f, true));    // a normal next frame

    printf("  sat select: all checks passed\n");
    return 0;
}
