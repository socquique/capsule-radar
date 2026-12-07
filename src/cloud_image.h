#pragma once

#include <stdint.h>
#include "wx_radar.h"

void cloud_image_begin(void);
uint16_t *cloud_image_back_buffer(void);
// credit names the image source for the on-screen attribution; it must be a string literal
// (only the pointer is kept).
void cloud_image_commit(uint32_t frameTime, double lat, double lon,
                        const char *credit = "EUMETSAT");
// Attribution for the image cloud_image_front() returns ("EUMETSAT", "NASA GIBS", ...).
const char *cloud_image_credit(void);
bool cloud_image_front(const uint16_t **pixels, uint32_t *frameTime,
                       double *lat, double *lon, uint32_t *version);
