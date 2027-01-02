#pragma once
// Capsule Radar — build & user configuration.

#define FW_VERSION "1.11.0"   // shown on the web config page + Stats screen; bump on release

// ---------- Home location (default: Dénia, Spain) ----------
// Overridable at runtime via the captive portal (stored in NVS).
#define HOME_LAT_DEFAULT   38.8409
#define HOME_LON_DEFAULT    0.1059

// ---------- Radar ----------
#define RANGE_KM_DEFAULT    30.0f          // display range (outer ring). Query is wider, see below.
// Feed query radius = display range × MULT, clamped to [MIN, MAX]. Querying a bit wider than
// the display shows off-range traffic as edge arrows. The floor MUST stay small: the old 50 km
// floor made small display ranges still pull a huge aircraft list in busy airspace, which timed
// out the poll (feed permanently amber near big hubs). Fix contributed by @alexzogh (STLWarehouse).
#define ADSB_QUERY_MULT     1.4f
#define ADSB_QUERY_MIN_KM   12.0f
#define ADSB_QUERY_MAX_KM   150.0f
// Display-range presets. The zoom button on the scope cycles RANGE_STEPS_KM (up to 100 km);
// the web page's <select> offers WEB_RANGE_KM, which goes on to RANGE_KM_MAX (150 km). Nothing
// goes past 150: the feed query clamps to ADSB_QUERY_MAX_KM, so a wider range (the old
// web-only 250 km) promised rings the feed never fills. A stored range outside
// [RANGE_KM_MIN, RANGE_KM_MAX] is clamped at boot and on save; <= 0, NaN or inf becomes
// RANGE_KM_DEFAULT (0 divides by zero in geo::projectToScreen).
static const float RANGE_STEPS_KM[] = {10.0f, 20.0f, 30.0f, 50.0f, 100.0f};
static const float WEB_RANGE_KM[]   = {10.0f, 15.0f, 25.0f, 30.0f, 50.0f, 100.0f, 150.0f};
#define RANGE_KM_MIN        10.0f
#define RANGE_KM_MAX        150.0f
#define POLL_INTERVAL_MS    2000           // be gentle with the free API (>=1000)
#define POLL_INTERVAL_BATTERY_MS 5000      // slower polling when running on battery
#define MOTION_INTERP       1              // 1 = glyphs glide between polls; 0 = snap to new pos
#define AC_STALE_MS         15000          // keep the last contacts through brief empty feed responses
#define AC_OUTAGE_CLEAR_MS  300000UL       // no data at all for this long (WiFi or feed down) -> clear the old contacts
#define ALERT_FORGET_MS     (15UL * 60UL * 1000UL)  // "new" = not in range for this long (no re-ping on dropouts)
#define ALERT_MEMORY_SLOTS  256            // aircraft the alerts remember (8 B each, in PSRAM); oldest reused
#define ALERT_EMERG_REPING_MS (10UL * 60UL * 1000UL) // an emergency squawk pings again only after this long without one
#define WATCH_LIST_MAX_CHARS 128           // proximity watch list (callsigns), stored in NVS

// ---------- Weather forecast (Open-Meteo, no API key) ----------
#define WEATHER_REFRESH_MS  1800000UL      // 30 minutes; forecast data changes slowly
#define WX_RADAR_REFRESH_MS 300000UL       // RainViewer frames update about every 5 minutes
#define CLOUD_IMAGE_REFRESH_MS 600000UL    // EUMETSAT MTG cloud imagery; cache for 10 minutes
// Which geostationary satellite the cloud mode uses for the home position (sat_select.h).
// Sub-satellite longitudes (degrees east) of the satellites behind each image source.
#define CLOUD_SAT_LON_METEOSAT     0.0     // MTG-I (EUMETSAT, the current source)
#define CLOUD_SAT_LON_GOES_EAST  -75.2
#define CLOUD_SAT_LON_GOES_WEST -137.2
#define CLOUD_SAT_LON_HIMAWARI   140.7
// A satellite "sees" home when home is within this great-circle angle of the point under it.
// 70 deg leaves the satellite about 11 deg above the horizon: the image is stretched there,
// but still usable. Further out it is too oblique (and near 81 deg it sees nothing at all).
#define CLOUD_SAT_MAX_VIEW_DEG    70.0
// The global-mosaic fallback is only offered up to this latitude (no geostationary view
// of the polar caps).
#define CLOUD_GLOBAL_MAX_LAT      70.0
// A frame with fewer lit (non-black) pixels than this, inside the round view, is treated as
// blank and the last good frame stays up. Measured 11-20: a source with no data for the area
// gives 0 % (1077-byte JPEG), a GIBS frame missing its satellite layer but still drawing the
// coastline 2.8 %, a real night GeoColor frame ~17 %, daytime ~100 %.
#define CLOUD_BLANK_MAX_LIT_PCT    5
// NASA GIBS publishes geostationary frames every 10 min, about 1 h after capture (measured
// 11-20 midday; 1 h 20 m - 1 h 40 m seen 11-19), and for a frame it does not have yet answers
// with a coastline-only image (about 3.5 KB, treated as blank). Ask for the 10-minute frame
// this many minutes back first, then the two older ones if that is blank or fails. A frame no
// newer than the one already on screen is never fetched.
#define CLOUD_GIBS_LAG_MIN         70
#define CLOUD_GIBS_RETRY_LAG_MIN   90
#define CLOUD_GIBS_LAST_LAG_MIN   120
// When the newest GIBS frame is not published yet (it usually lands a few minutes later)
// and the older ones are no newer than the frame on screen, ask again after this long
// instead of waiting the full refresh, at most this many times in a row.
#define CLOUD_GIBS_NOT_READY_RETRY_MS  (3UL * 60UL * 1000UL)
#define CLOUD_GIBS_NOT_READY_TRIES     3
// A new GIBS frame can stay only partly filled in for several minutes after it first appears
// (seen 11-20: half the usual size, 40-48% of the round view lit where the full frame is about
// 94%). While a retry is still allowed, a frame lit less than this fraction of the shown frame
// counts as not ready; once the retries run out it is shown anyway, so a scene that really is
// darker is only delayed, never refused. Dusk dims frames gradually (78-88% seen), well above it.
#define CLOUD_GIBS_PARTIAL_RATIO       0.70f
// EUMETSAT: the Meteosat layer, and its frame list, read before each image to ask for the
// newest frame by its time (a request without a time returns a cached image that no longer
// changes). GeoColour works day and night: natural colour by day, clouds over city lights at
// night (the same idea as the GOES GeoColor from NASA GIBS).
#define CLOUD_EUM_LAYER     "mtg_fd%3Argb_geocolour"
#define CLOUD_EUM_CAPS_URL \
    "https://view.eumetsat.int/geoserver/mtg_fd/rgb_geocolour/ows?service=WMS&version=1.3.0&request=GetCapabilities"
// The Cloud Type RGB look used before (false colour by cloud type; daytime only, all black at
// night): swap "rgb_geocolour" for "rgb_cloudtype" in both lines above.
#define CLOUD_EUM_CAPS_MAX_BYTES  32768   // 6-7 KB on 11-21
// Treat the shown frame as the same view if home has moved less than this (degrees), so a
// GPS position that jitters does not fetch the same frame again, or let an older frame
// replace a newer one.
#define CLOUD_SAME_VIEW_DEG       0.05
// The cloud image box around home (src/cloud_box.h): 2 deg of latitude each way (about
// 444 km tall); the longitude span is widened by 1 / cos(latitude) so the box is the same
// size on the ground both ways, capped near the poles where no source reaches anyway
// (the widest any source needs is about 5.9 deg, at 70 deg latitude).
#define CLOUD_BOX_HALF_LAT_DEG      2.0
#define CLOUD_BOX_MAX_HALF_LON_DEG  6.0
// Meteosat frames get the firmware's own coastline drawn in (EUMETSAT draws only the first
// layer of a request, so it never sends one). One pixel wide, RGB565 as the JPEG decoder
// stores it: light grey, or dark grey where the picture under it is brighter than
// CLOUD_COAST_DARK_OVER (0-255), such as daytime cloud, where light grey would not show.
#define CLOUD_COAST_RGB565       0xDEDB
#define CLOUD_COAST_DARK_RGB565  0x39E7
#define CLOUD_COAST_DARK_OVER    140

// ---------- Screen geometry (AMOLED defaults; LCD 2.1 overrides below) ----------
#if !defined(BOARD_LCD21)
#define SCREEN_W            466
#define SCREEN_H            466
#define SCREEN_CX           233
#define SCREEN_CY           233
#define RADAR_R_OUTER_PX    218            // outer ring radius in pixels
#endif
// radar sweep (radar_view.cpp draws it in LVGL; display.cpp's compositor draws it per pixel)
#define SWEEP_PERIOD_MS     8000           // one revolution (LVGL sweep)
#define SWEEP_COMP_PERIOD_MS 40000         // one revolution when the compositor draws it (a slower sweep hides the
                                           // brief pauses while LVGL rebuilds the scope after a poll)
#define SWEEP_FRAME_MS      30             // sweep tick
#define SWEEP_TRAIL_DEG     38.0f          // fading trail behind the lead line
#define SWEEP_TRAIL_STEPS   20             // LVGL sweep: lines in the trail
#define SWEEP_TRAIL_OPA     72             // trail opacity at the lead edge (fades to 0)
#define SWEEP_LEAD_OPA      217            // lead line opacity
#define SWEEP_FADE_IN_MS    250            // the radar sweep ramps in over this when the radar comes into view
#define SWEEP_LEAD_W        2.0f           // compositor: lead line width in pixels (anti-aliased, round ends)
#define PULSE_PERIOD_MS     2600           // centre ripple: one expansion
#define PULSE_D_MIN         10             // ring diameter at the start / end of an expansion (px)
#define PULSE_D_MAX         54
#define PULSE_W             2              // ring width (px)
#define PULSE_OPA           220            // ring opacity at the start (fades to 0)
#define LV_COLOR_DEPTH_BITS 16
// LCD_COL_OFFSET / LCD_ROW_OFFSET / LCD_QSPI_HZ are panel-specific -> board header.
#define BRIGHTNESS_DEFAULT  200            // 0..255, panel brightness via cmd 0x51
// Face-down sleep (QMI8658, logic in facedown_sleep.h): the IMU is read every
// FACEDOWN_CHECK_MS, and FACEDOWN_COUNT face-down readings in a row with no touch in between
// turn the screen off (~1.6 s). Accelerometer Z at ±2 g full scale: 16384 LSB/g.
#define FACEDOWN_CHECK_MS   400
#define FACEDOWN_COUNT      4
#define FACEDOWN_THRESHOLD  9000           // ~0.55 g past zero, on the side opposite the resting pose
#define TZ_STR              "CET-1CEST,M3.5.0,M10.5.0/3"  // POSIX TZ (Spain) for local time/date
#define BRIGHTNESS_IDLE     25             // dimmed after no touch for IDLE_DIM_MS
#define IDLE_DIM_MS         20000          // dim the screen after this long without a touch
// Idle clock: instead of dimming, the radar animates into an analog clock (clock_face.h has
// the animation, radar_view.cpp the dial and the dimmed scene, display.cpp's compositor the
// moving hands). Angles 0 = 12 o'clock; lengths are fractions of RADAR_R_OUTER_PX.
#define CLOCK_ENTER_MS        2000      // radar -> clock animation
#define CLOCK_EXIT_MS         1200      // clock -> radar animation
#define CLOCK_LOCK_FRAC       0.75f     // the spinning sweep line is on the second from here on
#define CLOCK_MIN_SPIN_DEG    120.0f    // ...after spinning forward at least this far
#define CLOCK_RADAR_OPA       150       // planes, trails, rings, map behind the clock (255 = as usual)
#define CLOCK_RADAR_OPA_STEP1 200       // ...during the first step of the animation
#define CLOCK_TRAIL_OPA       150       // sweep trail behind the second hand (255 = the radar's)
#define CLOCK_BRIGHTNESS_PCT  70        // panel brightness on the clock, % of the day brightness
#define CLOCK_HOUR_LEN        0.50f     // hands
#define CLOCK_MIN_LEN         0.76f
#define CLOCK_SEC_LEN         0.94f
#define CLOCK_SEC_TAIL        0.14f     // second hand: tail past the centre
#define CLOCK_HOUR_W          8         // hand widths, px
#define CLOCK_MIN_W           5
#define CLOCK_OUTLINE_W       4         // dark outline around the hour/minute hands (extra width, px)
#define CLOCK_OUTLINE_OPA     200
#define CLOCK_CAP_R           7         // centre cap radius, px
#define CLOCK_CAP_DOT_R       3         // lead-coloured dot on the cap, px
#define CLOCK_NUM_R           0.84f     // dial: centre of the 12/3/6/9 numbers
#define CLOCK_HTICK_R0        0.90f     // hour marks run from here to CLOCK_TICK_R1
#define CLOCK_MTICK_R0        0.965f    // minute marks run from here to CLOCK_TICK_R1
#define CLOCK_TICK_R1         0.995f
#define CLOCK_NUM_OPA         190       // the dial never moves, so it stays dim (AMOLED burn-in)
#define CLOCK_HTICK_OPA       170
#define CLOCK_MTICK_OPA       80

// ---------- Touch ----------
// A still hold on the radar this long cycles the theme, on lift (ui.cpp). LVGL's 400 ms long
// press caught firm taps: tapping off a plane card with a half-second press changed the theme.
#define UI_THEME_HOLD_MS        1500
// LVGL reads the touch panel only between frames, and a swipe redraws the whole screen on
// every frame (~150-200 ms on the device). display.cpp also samples the panel between the
// flush strips of a frame and replays the samples to LVGL in order (touch_queue.h).
// At most one panel read per TOUCH_SAMPLE_MS between strips. Keep it at LVGL's read period
// (LV_INDEV_DEF_READ_PERIOD in include/lv_conf.h): LVGL predicts a swipe's throw from the
// movement per read, so denser samples shrink the throw and short flicks snap back.
#define TOUCH_SAMPLE_MS         20
#define TOUCH_NODATA_RELEASE_MS 100  // failed reads for this long while pressed count as a lift
#define TOUCH_QUEUE_LEN         32   // samples held between two LVGL reads (a full frame adds ~10)
// The plane card's X (ui.cpp): its tap area grows this much on every side, inside the card.
// On a 1.43, taps aimed at the X landed up to 32 px below its centre (@h0verin, #57); 21
// reaches 35 px below the centre of the normal-size X.
#define UI_CARD_CLOSE_HIT       21
// A tap this close outside the open card closes it instead of picking a plane (ui.cpp). On
// that 1.43, 12 of the 13 taps that went off the card landed within 11 px of its edge.
#define UI_CARD_CLOSE_MARGIN    12

// ---------- ADS-B API (free, non-commercial) ----------
// Providers are tried in this order; each is paced independently (see AdsbClient).
// All three return the same readsb shape (an "ac" array), but NOT the same URL path,
// so each carries its own template in the provider table in adsb_client.cpp.
#define ADSB_PRIMARY_HOST   "api.airplanes.live"   // GET /v2/point/{lat}/{lon}/{radius_nm}
                                                    //   now requires prior approval by email
#define ADSB_OPENDATA_HOST  "opendata.adsb.fi"     // GET /api/v3/lat/{lat}/lon/{lon}/dist/{nm}
                                                    //   documented 1 req/s; personal use only,
                                                    //   attribution required (see docs/DATA_SOURCE.md)
#define ADSB_FALLBACK_HOST  "api.adsb.lol"          // same readsb format; limits are dynamic
#define ADSB_PROVIDER_COUNT 3
// Sent with setUserAgent(), never addHeader() — see the note in docs/DATA_SOURCE.md.
// Carries FW_VERSION: now that the header actually goes out, and adsb.lol checks it for
// valid contact info, a provider should be able to tell which build is talking to them.
#define ADSB_USER_AGENT     "CapsuleRadar/" FW_VERSION " (ESP32-S3 hobby; +https://github.com/socquique/capsule-radar)"
#define ADSB_HTTPS_INSECURE 1               // 1 = setInsecure() (hobby). 0 = use pinned root CA.
#define TLS_HANDSHAKE_S     10              // TLS handshake timeout for every HTTPS client, seconds (core default is 120)
#define ADSB_MAX_AIRCRAFT   60              // hard cap parsed per poll (protect RAM in busy areas)
// Flight routes for the detail card (route_client.cpp, route_leg.h). adsb.im's routeset API
// answers with the flight number's stop list and airport positions; route_pick_leg() then
// keeps only the leg that fits the aircraft's own position, and a route with no such leg is
// not shown. adsb.im's terms: non-commercial, a User-Agent with a contact (ADSB_USER_AGENT
// names the repo), plain HTTP (HTTPS gets a 403), and callsigns grouped for at least 30 s
// before each routeset POST. Plain HTTP also skips a TLS handshake on the feed task.
#define ROUTE_API_URL         "http://adsb.im/api/0/routeset"
#define ROUTE_MIN_GAP_MS      30000UL   // routeset POSTs at least this far apart (adsb.im's terms)
#define ROUTE_MAX_STOPS       6         // airports kept from one route (multi-stop flight numbers)
#define ROUTE_GROUND_KM       10.0      // on the ground: within this of the airport it is at
#define ROUTE_LOW_FT          10000.0f  // below this, a plane climbs out of / descends into an airport...
#define ROUTE_LOW_KM          80.0      // ...that is at most this far away
#define ROUTE_VRATE_FPM       300.0f    // vertical rate that counts as climbing or descending
#define ROUTE_XTRACK_KM       200.0     // airborne: at most this far from the leg's great circle...
#define ROUTE_ALONG_SLACK_KM  50.0      // ...and at most this far before its start or past its end
#define ROUTE_TRACK_TOL_DEG   100.0     // cruising: the track points within this of the leg's end
// How long to stop asking a provider that refused us. 403 is a policy refusal (needs
// approval, or a User-Agent they reject) and will not clear in seconds; 429 just means
// we were too fast. Without these, a permanently-403 provider is retried every poll,
// which doubles the request rate onto the surviving provider and trips ITS rate limit.
#define ADSB_COOLDOWN_403_MS  900000UL      // first park after a policy refusal (15 min)
#define ADSB_COOLDOWN_403_MAX_MS 21600000UL // cap for the escalating 403 park (6 h) — see AdsbPacer::onRefused
#define ADSB_SPACING_STEP_MS    4000UL      // first extra gap imposed after a 429
#define ADSB_SPACING_MAX_MS    60000UL      // never space a provider out further than this
#define ADSB_SPACING_EASE_OKS       3       // successes needed before easing the gap back down
#define ADSB_SPACING_EASE_QUIET_MS 600000UL // ...and this long without a 429 since the last back-off or ease
                                            // (one step down per quiet spell, so a fixed limit is not re-tripped
                                            // every minute: airplanes.live was 429ing every ~100 s at 2 s polls)
#define ADSB_SPACING_PROBE_MS 3600000UL  // never ease back to a spacing that drew a 429 until this long after it
                                        // (stops one-radar airplanes.live tripping every quiet spell; it holds
                                        // 4 s fine but 2 s trips within seconds)
// While EVERY provider we may ask is silent (parked, or failing at the transport level),
// the silence gap (ADSB_SPACING_STEP_MS doubling up to ADSB_SPACING_MAX_MS) is capped at
// this. A network-wide outage then costs at most this long after the link returns, not a
// minute; a provider that stays dead while another one answers still waits the full gap.
// The 429 spacing is not capped. See AdsbPacer::cooling().
#define ADSB_SILENCE_OUTAGE_MAX_MS 10000UL
#define ADSB_PORT_SKIP      32              // local ports to skip after a request with no answer (adsb_client.cpp)
#define ADSB_FEED_STALE_MS     60000UL      // no successful fetch for this long -> HUD warning
// The feed-stuck watchdog (FeedWatchdog in feed_watchdog.h) calls the feed stuck when WiFi
// is up and no provider has answered for ADSB_STUCK_MS. It may then reboot only when the
// largest free INTERNAL heap block is below ADSB_STUCK_MIN_LARGEST_BLOCK: a TLS handshake
// needs a contiguous block of roughly this size (photo_client.cpp skips a whole photo fetch
// below the same figure). Above it, a stuck feed is an internet outage, not heap
// fragmentation — stay up, warn amber.
#define ADSB_STUCK_MS         180000UL
#define ADSB_STUCK_MIN_LARGEST_BLOCK 28000
// Last resort, independent of the heap check: WiFi up and no provider has answered for
// this long -> restart anyway. Covers a stuck feed whose cause the heap figure does not
// show (a wedged network stack, a socket that never closes). An outage that ends sooner
// never gets here: the first answer resets the clock.
#define ADSB_STUCK_HARD_MS    1800000UL     // 30 min

// ---------- WiFi: move to a clearly stronger mesh node (src/wifi_roam.h) ----------
// The join already picks the strongest node; these let a connected radar look again, so a
// mesh restart that left it on a far node doesn't keep it there until the next reboot.
// Set to 0 to turn it off: no background scans and no moves (the join still picks the
// strongest node, as before).
#define WIFI_ROAM_ENABLED         1
#define WIFI_ROAM_FIRST_CHECK_MS  180000UL  // first look 3 min after WiFi comes up
#define WIFI_ROAM_PERIOD_MS       600000UL  // then every 10 min
#define WIFI_ROAM_MAX_PERIOD_MS  2400000UL  // slowed down (below) at most to every 40 min
#define WIFI_ROAM_ALONE_CHECKS    3         // this many checks in a row hear no other node -> 20, then 40 min
#define WIFI_ROAM_WEAK_DBM        -70       // average of the last 3 feed polls below this -> look sooner
#define WIFI_ROAM_WEAK_GAP_MS     120000UL  // ...but no more often than every 2 min
#define WIFI_ROAM_WIDE_DBM        -60       // average below this and no move on this channel -> scan every channel
#define WIFI_ROAM_WIDE_SOON       3         // the first this many after a join may be WIFI_ROAM_PERIOD_MS apart
#define WIFI_ROAM_WIDE_GAP_MS    3600000UL  // ...then at most hourly
#define WIFI_ROAM_MARGIN_DB       10        // move only to a node at least this much stronger
#define WIFI_ROAM_MIN_DBM         -65       // ...and at least this strong
#define WIFI_ROAM_MOVE_GAP_MS     600000UL  // at most one move per 10 min
#define WIFI_ROAM_SCAN_MS_PER_CHAN 120      // active scan time on each channel
#define WIFI_ROAM_IN_USE_MS       30000UL   // touched this recently (or a detail card open) -> a move waits
#define WIFI_ROAM_DEFER_MS        30000UL   // ...and is looked at again this much later
#define WIFI_ROAM_HUD_HOLD_MS     10000UL   // during our own move the HUD shows the pre-move state up to this long
#define WIFI_ROAM_RETRY_MS        20000UL   // still not back this long after a move -> ask to connect once more

// ---------- WiFi: reconnect fallback (src/wifi_retry.h) ----------
// The core reconnects by itself after most drops, but not after every kind. Still down this
// long after losing WiFi -> ask it to connect, then keep asking until it is back.
#define WIFI_RETRY_FIRST_MS       60000UL
#define WIFI_RETRY_PERIOD_MS      60000UL

// A web-page update holds the 2.1's screen dark (display::holdDarkForUpdate); if no data has
// arrived for this long (the browser or WiFi went away without an abort), the screen comes back.
#define UPDATE_DARK_TIMEOUT_MS    15000UL

// ---------- Debug ----------
#define DEBUG_MEM           0               // 1 = print a [mem] heap/fps line every 5s on serial

// ---------- Board ----------
// The pin map, panel gaps, touch driver and which peripherals exist all live in a
// per-board header. Select one with a build flag in platformio.ini; the 1.75 is the
// default so an unflagged build behaves exactly as before.
//   -DBOARD_LCD21       -> Waveshare ESP32-S3-Touch-LCD-2.1
//   -DBOARD_AMOLED_143  -> Waveshare ESP32-S3-Touch-AMOLED-1.43
//   (none)              -> Waveshare ESP32-S3-Touch-AMOLED-1.75  (reference board)
// Never guess pins for a new board: take them from the vendor demo or the Arduino
// core board variant, then confirm them on hardware before committing.
#if defined(BOARD_LCD21)
#  include "boards/board_lcd_21.h"
#elif defined(BOARD_AMOLED_143)
#  include "boards/board_amoled_143.h"
#else
#  include "boards/board_amoled_175.h"
#endif

// Safety net: catches a board header that still has placeholder pins in it.
#if (PIN_LCD_SCLK < 0) || (PIN_I2C_SDA < 0)
#  error "board header: QSPI/I2C pins are placeholders (-1). Fill in the real values."
#endif

#ifndef ADSB_TASK_STACK_BYTES
#define ADSB_TASK_STACK_BYTES 16384
#endif

// An on/off buzzer instead of a codec (the LCD 2.1): see audio.cpp.
#ifndef BOARD_HAS_BUZZER
#define BOARD_HAS_BUZZER 0
#endif
