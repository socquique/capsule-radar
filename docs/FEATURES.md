# Features — Capsule Radar

Visual target: `assets/plane_radar_2.0_mockup.html`.

## Look (the "prettier")
- True-black AMOLED background; phosphor-green scope, glow on the sweep edge.
- Concentric range rings + crosshair + N/E/S/W rose; outer-ring range label (e.g. "15 km").
- Rotating sweep with a trailing alpha gradient.
- Aircraft as **plane glyphs rotated by track/heading** (not dots).
- **Altitude color map**: ≤3k ft red → 3–10k amber → 10–20k lime → 20–30k green → 30k+ cyan.
- **Fading trail** behind each aircraft (last N positions / direction tail).
- Center "you" dot with a soft pulse.
- Top HUD: WiFi strength, aircraft count, clock.

## Functions (the "more")
1. **Touch to inspect** — tap nearest glyph → detail card: callsign, type, altitude, ground speed, vertical speed, distance, heading (the aircraft's ground track), squawk, and origin → destination. The X in the card's corner closes it, as does a tap just outside the card or on empty scope. Registration on the card is *not built yet*.
2. **Views** (swipe): Radar · List (sorted by distance) · Stats (count, closest, max altitude and range) · Weather. Tap an aircraft to open its detail card.
3. **Range zoom** — the on-screen zoom button cycles 10 / 20 / 30 / 50 / 100 km and re-queries the aircraft feed accordingly. The web page offers 10 / 15 / 25 / 30 / 50 / 100 / 150 km.
4. **Orientation** — north-up ↔ track-up toggle. *Not built yet: the scope is north-up only.*
5. **Alerts** — highlight + speaker **ping** (a buzzer beep on the LCD 2.1). The web page's "Alert on" picks what beeps: Off, Emergencies only (squawk 7500/7600/7700), New military aircraft (`dbFlags`) + emergencies, or New aircraft + emergencies. An emergency squawk has its own sound (three rising beeps; three short beeps on the 2.1) and is always drawn while in range; an aircraft back in range within 15 minutes doesn't beep again. When one poll brings more than one alert, only the most urgent sounds: an emergency, then military or proximity, then a new aircraft. The proximity alert can be limited to a watch list of callsigns, as the radar labels show them (UAL*, N45091, G-ARZB; a * stands for any letters or digits, so UAL* starts with UAL and *12 ends with 12); left blank, every aircraft counts. Card flashes red (see RESCUE51 in the mockup). A user watch-list of types (A380, B52…) is *not built yet*.
6. **Idle clock** — after the "Clock or dim after" wait (web page) the radar animates into an analog clock (12/3/6/9 face): the sweep becomes the second hand, hour and minute hands grow out, the planes stay visible behind it, dimmed, at 70 % panel brightness. A touch (swallowed) or an in-range emergency squawk brings the radar back; a web switch falls back to the plain idle dim. Shown only on the radar view and once the time is known (RTC or NTP). **Night auto-dim** after dusk is *not built yet*.
7. **IMU gestures** (QMI8658) — face-down → screen sleep; face-up or a touch → wake (a touch on the dark screen only wakes it). Shake-to-force-refresh is *not built yet*.
8. **Setup & maintenance** — first-boot **captive portal** (WiFi credentials only; centre lat/lon, range and everything else are set on the web page); settings in NVS; **OTA** updates. On boards with a PMIC (the 1.75), the Stats view has a hold-to-power-off button and the web server answers `POST /poweroff`.
9. **Three-day weather forecast** — a round-display layout with current temperature and condition, apparent temperature, humidity and wind, followed by three aligned daily columns for condition, high/low temperature and rain probability. Data comes from [Open-Meteo](https://open-meteo.com/), uses the saved or GPS-derived radar centre, follows the selected unit preset (the temperature can also be set to °C or °F on its own) and refreshes every 30 minutes.
10. **WX precipitation radar** — a north-up, nearly fullscreen circular precipitation view centred on the saved/GPS position. Aviation-style range rings, centre marker, nearest-IATA context, current-weather footer and source timestamp are rendered as overlays. The approximately 75 km-radius image is cached in PSRAM and refreshed every five minutes from [RainViewer](https://www.rainviewer.com/api.html) (personal/educational use; availability is not guaranteed). This layer shows rain, snow and hail echoes—not ordinary cloud cover.
11. **Satellite cloud imagery** — a location-centred satellite view about 444 km across, square on the ground wherever home is, from the satellite that can see home. Where Meteosat can (Europe, Africa, the Middle East, the Atlantic and eastern South America) it is the official [EUMETSAT EUMETView WMS](https://user.eumetsat.int/data-access/eumetview) GeoColour product beneath the same aviation overlays: natural colour by day, clouds over city lights at night. It shows the newest frame EUMETSAT lists, stamped with that frame's time, with the coastline drawn in from the firmware's own map data (EUMETSAT does not send one). Elsewhere it comes from [NASA GIBS](https://nasa-gibs.github.io/gibs-api-docs/): GOES-East or GOES-West GeoColor over the Americas and the Pacific (true colour by day, an infrared blend at night), and Himawari infrared over Asia and Oceania (greyscale, coloured only for cold cloud tops). GIBS frames are about 70 minutes old when published; an all-black or not yet complete frame is skipped and the shown one kept. Near the poles, and in a band over central Asia between Meteosat's and Himawari's views, no satellite sees home: the view says "No satellite coverage here". The image carries a separate satellite timestamp and its source's attribution. Images require no API key, are decoded directly into PSRAM and refresh every ten minutes. Cloud colours describe satellite-derived cloud properties; they do not directly indicate precipitation severity.
12. **Weather-mode control** — the on-screen control cycles **WX Radar → Sat Clouds → 3-Day Forecast**. The imagery itself can also be tapped to advance to the next mode.
13. **Graceful network handling** — weather products load independently after WiFi connects, retain their last valid image during transient failures and retry failed requests without blocking the display. Status text distinguishes forecast, precipitation-radar and satellite-data waits. On a mesh network, the radar moves to a clearly stronger node when it has joined a far one (for example after a mesh restart), without a reboot.
14. **Desktop simulator** — the same 466×466 LVGL interface runs locally through SDL2. It includes mock aircraft, forecast data, precipitation cells and Meteosat-style cloud bands, allowing all three weather modes and round-screen layouts to be reviewed without flashing hardware. Live network imagery is fetched only by the ESP32 firmware.

## Weather data at a glance

| Mode | What it shows | Coverage | Provider | Refresh |
|---|---|---:|---|---:|
| WX Radar | Measured precipitation echoes | ~75 km radius | RainViewer | 5 min |
| Sat Clouds | Satellite cloud imagery | ~444 km square | EUMETSAT or NASA GIBS | 10 min |
| 3-Day Forecast | Current conditions and daily outlook | Configured/GPS point | Open-Meteo | 30 min |

## Nice-to-have / later
- Route enrichment (origin→destination) via a secondary lookup.
- Sound themes / mute.
- Multiple saved home locations.
- microSD logging of seen aircraft.

## MakerWorld packaging
- Parametric printable enclosure for the round board (bezel + stand), à la the original radar.
- Publish firmware + STLs; include a looping GIF of the live sweep. The original radar earned MakerWorld "featured/boost" badges — same formula here for points toward the P2S.
