# Architecture

## Concurrency model
- **`adsb_task` (pinned to core 0)**: maintains WiFi, fetches the feed every `POLL_INTERVAL_MS`, parses it, and atomically swaps the result into a shared `std::vector<Aircraft>` protected by `g_ac_mutex`. Three providers are tried in order — airplanes.live → adsb.fi → adsb.lol (`src/config.h`), each paced independently (403 parks it, 429/timeout/empty-200 backs it off; see `adsb_pacing.h`). Stale entries expire by `seen_pos`.
- **Render loop (core 1 / Arduino `loop()`)**: drives `lv_timer_handler()`, copies the aircraft snapshot under the mutex, and renders the active view. No blocking calls here.

```
[airplanes.live · adsb.fi · adsb.lol] --HTTPS--> adsb_task (core0) --mutex--> g_aircraft[] <--mutex-- render (core1) --> LVGL/co5300 (QSPI, DMA) --> AMOLED
                                                                                  ^ touch (CST9217/FT3168) -> hit test
```

## Memory
- The panel keeps its own GRAM, so there is no scanout framebuffer. LVGL draws into one 466×40 strip buffer in internal DMA RAM (PSRAM if that allocation fails); at 0° and 180° the driver sends strips straight from it when it is DMA-capable (`co5300::pushInPlace`).
- PSRAM holds the sweep compositor's copy of the panel and its bearing map (466×466×2 bytes each), the scope cache (466×466 RGB565) and, for arbitrary rotation angles, a full logical frame.

## Rendering the scope
The scope's static part is one full-screen RGB565 cache in `radar_view.cpp`, shown by one image
at the bottom of the tile: the background, the persistent flow tracks, and the coastline, airports,
rings and crosshair. `cache_render_rect()` re-renders only the rects where flow segments were added
or pruned, and a full re-render happens on a theme, airport, trail-length, clock-dim or scope change.
Each poll invalidates only the boxes the drawn aircraft cover before and after it (glyph and rings,
Orb waves, trail, labels), not the whole layer. Glyphs, trails and labels are drawn on top of the
cache each frame. The animated sweep is
composited per-pixel by `display.cpp` (angular fade over the cache, fixed-point math,
partial-refresh masks) on a 30 ms tick (`SWEEP_FRAME_MS` in `config.h`; about 28 updates per
second measured on a 1.75).
JSON documents are parsed with a PSRAM allocator (`adsb_client.cpp`) and mbedTLS buffers are
routed to PSRAM (`mbedtls_platform_set_calloc_free`, `main.cpp`), so TLS never starves internal RAM.

### Render-path timing (GET /perf)
`perf.cpp` keeps a count, a total and a maximum for each kind of work on the LVGL core: LVGL
timers, flushes, panel pushes, compositor ticks, feed updates, GPS, web and touch sampling. Reading
`GET /perf` prints them and resets the maxima. `GET /perf?bench=1` also repaints the whole screen
and pages radar → list → radar twice; it needs the `X-Radar` page header, like the live settings.
Measure here before and after any render-path change, on the device.

### Idle clock
`clock_face.h` is the animation model (pure, host-tested in `tests/clock_face_test.cpp`): from
the radar's sweep angle and the wall clock it gives, per moment, a `ClockFrame` — the sweep
line / second hand angle and shape, the hour/minute hands' growth, the cap, the trail's
opacity, and a scene step (0-3). `radar_view` owns the clock: `setClock()` starts or ends it,
its LVGL timer applies a scene step when it changes (dim the planes and map, hide labels,
swap N/E/S/W for the 12/3/6/9 dial; one full repaint each, since LVGL renders at ~4-6 fps on
the device), and `ui.cpp` hides the HUD, zoom button and card and puts a transparent touch
catcher on `lv_layer_top()`. Everything that moves is drawn by the compositor every tick
(`radar::clockFrame()`): the lead line becomes the second hand, and the hands and cap are
anti-aliased segments with their own boxes. Without a compositor (the SDL simulator) the
clock layer draws the hands in LVGL. `main.cpp` decides when (idle wait, the radar view
showing, the `clock` switch, no in-range emergency) and ramps the panel brightness with the
animation.

## Input
- Touch → screen coordinates → nearest-glyph hit test (within a tap radius) → select + populate detail card (HDG shows the aircraft's ground track).
- Swipe gestures switch views; a still 1.5 s hold on the radar (`UI_THEME_HOLD_MS`), then the lift, cycles the visual theme; the on-screen zoom button cycles the range preset (10/20/30/50/100 km; the web page also offers 15, 25 and 150 km).
- IMU posture from QMI8658 drives face-down sleep; touch inactivity drives the idle dim; LVGL indev for touch. While the screen is dark or idle-dimmed, a touch only wakes it and never reaches the UI.
- The X in the detail card's top-right corner clears the selection, as a tap on empty scope does. It is a child of the card, so it hides with it and sits under the card's sweep mask. A tap within `UI_CARD_CLOSE_MARGIN` (12 px) outside the open card also clears it, even on a plane.

## Persistence & lifecycle
- `Preferences` (NVS), namespace `capsuleradar`; keys read in `main.cpp`: `homeLat`, `homeLon`,
  `rangeKm`, `bright`, `vol`, `mute`, `alertmode`, `proxkm`, `usegps`, `traillen`, `maxac`,
  `idledim`, `fdsleep`, `clock`, `units`, `tempu`, `tz`, `bigtext`, `theme` (the radar hold or the
  web page), `sweep`, `airports`, `hideground`, `minalt`, `maxalt`, `milonly`, `lastview`, `rotDeg`
  (older installs: `rot`). Older versions cached routes in their own namespace, `routes`;
  `route_cache_purge()` (`route_client.cpp`) clears it at boot.
- First boot without saved credentials opens the WiFiManager captive portal (WiFi only; the
  centre lat/lon and every other setting are configured on the device's web page). A held
  BOOT button is NOT wired up — `PIN_BOOT_BUTTON` is defined in the board headers but unused.
- ArduinoOTA enabled after WiFi is up.
- **Power off**: the Stats view has a hold-1.5 s "Power off" button and the web server answers `POST /poweroff`, both driving the AXP2101 shutdown. The button shows only when the build has a PMIC (`BOARD_HAS_PMIC`, the 1.75) and the PMIC answered at boot; otherwise it stays hidden and `POST /poweroff` answers 501. A power-off stores the radar as the view to show at the next start (other restarts restore the last view).
- **Self-heal watchdog**: `FeedWatchdog` (`feed_watchdog.h`, driven by `adsb_task` in `main.cpp`) restarts the device when the feed has been stuck `ADSB_STUCK_MS` (180 s) with WiFi up and the largest free internal heap block is under `ADSB_STUCK_MIN_LARGEST_BLOCK` — internal-heap fragmentation starving TLS. Only a provider answering (any HTTP status) refreshes it; a poll the pacer skipped does not, because nothing was sent. A feed stuck with a healthy heap (refusals, internet down) keeps running with the amber HUD warning, up to a last-resort restart after 30 minutes without any answer (`ADSB_STUCK_HARD_MS`); that clock pauses while every provider is parked by a 403 or a Retry-After. `tests/feed_watchdog_test.cpp` drives it with the real pacer on the host.
- **Mesh roaming**: the join picks the strongest node, but the ESP32 never looks again once connected, so after a mesh restart it can stay on a far node. `WifiRoam` (`wifi_roam.h`, driven by `adsb_task` between fetches) scans our SSID on the current channel `WIFI_ROAM_FIRST_CHECK_MS` (3 min) after WiFi comes up, then every `WIFI_ROAM_PERIOD_MS` (10 min), and sooner (at most every 2 min) when the average RSSI of the last 3 feed polls is below `WIFI_ROAM_WEAK_DBM`. It moves only when another node is at least `WIFI_ROAM_MARGIN_DB` (10 dB) stronger and at least `WIFI_ROAM_MIN_DBM` (-65 dBm), by reconnecting with the saved config (never a join by BSSID), so the driver still picks the node. A move waits while the radar is in use (touched recently or a detail card open), the HUD keeps its state during the few seconds it takes, and a move that rejoins the same node doubles the period. On a single access point the checks slow to 20, then 40 min. When the average is below `WIFI_ROAM_WIDE_DBM` (-60 dBm) and no node on the current channel is worth a move, the check also scans every channel, since a mesh can put its nodes on different ones: up to 3 times 10 min apart after a join, then at most hourly, and not while the radar is in use. Each check is one serial line. `WIFI_ROAM_ENABLED` 0 in `config.h` turns it off. `tests/wifi_roam_test.cpp` drives the logic on the host.
- **WiFi reconnect fallback**: the Arduino core reconnects by itself after most drops, but not after every disconnect reason. `WifiRetry` (`wifi_retry.h`, host-tested, run by `adsb_task`) asks again after `WIFI_RETRY_FIRST_MS` (60 s) and then every `WIFI_RETRY_PERIOD_MS`. Each drop is logged with its reason code.

## Files
- `geo.h` — pure math: haversine, bearing, project-to-screen.
- `aircraft.h` — `Aircraft` struct + altitude→color + squawk/emergency helpers.
- `adsb_client.h/.cpp` + `adsb_pacing.h` — HTTPS GET + streaming ArduinoJson parse for the three providers, with host-testable per-provider pacing.
- `radar_view.h/.cpp` — scope rendering: rings, glyphs, trails, themes, detail-card data, the idle clock's scene and dial.
- `clock_face.h` — the idle clock's animation model (host-tested).
- `wifi_roam.h` — when to look for a stronger mesh node and whether to move (host-tested).
- `display.cpp` — panel bring-up and the per-pixel compositor (sweep, centre ripple, clock hands).
- `ui.cpp` — LVGL views (radar/list/stats), detail card, HUD, zoom button, power-off button, clock touch catcher.
- `main.cpp` — tasks, WiFi/portal, web config server, NVS settings, self-heal watchdog, idle clock / dim / brightness.
