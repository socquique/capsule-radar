#pragma once

// One cloud-image refresh for the home position.
enum CloudFetchResult {
    CLOUD_FETCH_OK,         // a new frame was committed
    CLOUD_FETCH_FAILED,     // network or decode error: retry soon
    CLOUD_FETCH_SAME,       // the newest frame is already on screen: try again at the normal refresh
};
CloudFetchResult cloud_image_fetch(double lat, double lon);
