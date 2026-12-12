#pragma once
// Look up the route a flight is flying now. adsb.im's routeset API (free, no key) answers
// with the flight number's stops and their positions; route_pick_leg() (route_leg.h) keeps
// the leg that fits the aircraft's own position. Device-only (WiFi/HTTP). Names in English.
#include <stddef.h>
#include "route_leg.h"

// true with from/to filled when a leg of the flight's route fits the plane; false when the
// lookup failed or no leg fits (the caller then shows no route).
bool route_fetch(const char *callsign, const RoutePlane &plane, char *from, size_t fn, char *to, size_t tn);

// Earlier versions cached adsbdb routes in NVS (namespace "routes"). Call once at boot to
// give that space back to the settings.
void route_cache_purge();
