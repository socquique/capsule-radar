#pragma once

// One cloud-image refresh for the home position. The source is chosen by sat_select.h.
enum CloudFetchResult {
    CLOUD_FETCH_OK,         // a new frame was committed
    CLOUD_FETCH_FAILED,     // network or decode error: retry soon
    CLOUD_FETCH_SAME,       // the newest frame is already on screen: try again at the normal refresh
    CLOUD_FETCH_BLANK,      // the source answered with an empty frame: the last good frame
                            // stays on screen, try again at the normal refresh
    CLOUD_FETCH_NO_SOURCE,  // no satellite we use can see home: nothing to fetch
    CLOUD_FETCH_NOT_READY,  // the newest frame is not published yet and the older ones are
                            // no newer than the one on screen: ask again in a few minutes
};
CloudFetchResult cloud_image_fetch(double lat, double lon);
// True after the last refresh found no satellite we use that can see home (the cloud view
// says so instead of waiting for data that will not come).
bool cloud_image_no_source(void);
