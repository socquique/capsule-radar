#pragma once
// The CO5300 AMOLED (co5300.h, QSPI) + LVGL: the panel, LVGL's display and touch drivers,
// rotation and the sweep compositor, so main.cpp stays glue-only.
#include <stdint.h>

namespace display {

// Init the panel and LVGL (draw buffer in internal RAM, compositor buffers in PSRAM).
// Returns false if the panel failed to initialize.
bool begin();

// Pump LVGL: render dirty areas + run LVGL timers. Call every loop() iteration.
void loop();

// 0..255 panel brightness (CO5300 command 0x51). 0 = dark (face-down sleep): a touch then
// only wakes the screen, and a press that starts while it is dark never reaches LVGL, up to
// its lift (TouchQueue::setWakeOnly). Any other value turns that off: see setTouchWakeOnly.
void setBrightness(uint8_t v);

// Hold the screen dark while a firmware update writes the flash (true), or let it show the
// brightness setBrightness() asked for again (false). On the LCD 2.1 the RGB panel is refilled
// from PSRAM, which can't be read while the flash is written, so the picture jitters for the
// whole upload; the backlight goes off instead, and a touch meanwhile only wakes (as at
// brightness 0). The AMOLED panels keep their own picture and don't jitter, so there it does
// nothing.
void holdDarkForUpdate(bool dark);

// ms since the last touch (LVGL inactivity timer) — for idle auto-dim.
uint32_t inactiveMs();

// Wake-only touch as at brightness 0, for a lit but dimmed screen (the idle dim): a tap or
// swipe meant to wake the radar can't also change the screen. Call it after setBrightness(),
// which sets wake-only from the brightness alone.
void setTouchWakeOnly(bool on);

// Rotate the whole UI clockwise by an arbitrary number of degrees (normalized to
// 0..359), e.g. to compensate for any enclosure/mounting angle. Cardinal rotations
// keep their optimized flush paths; other angles use a PSRAM framebuffer. Touch input
// is transformed back into the same logical coordinate space.
void setRotation(uint16_t degrees);
uint16_t rotation();

// Sweep compositor: draws the radar sweep (and the centre ripple) per pixel over the last
// pushed frame, so LVGL no longer repaints the whole layer stack under them on every tick.
// It also draws the idle clock's hands (radar::clockFrame()), which must move at its rate.
// radar_view hands over colours + on/off (main.cpp wires it); the UI is polled for
// visibility and the objects the sweep must not cover.
bool sweepAvailable();          // buffers allocated: the compositor can own the sweep
void sweepConfig(uint16_t ring565, uint16_t lead565, uint16_t ink565, bool sweep, bool pulse);
void sweepTick();               // advance the sweep if a tick is due; no LVGL, no I2C
// loop() while another driver owns the shared I2C bus (the GPS read waits ~0.3 s between its
// steps): LVGL renders and animates as usual, but the touch panel is not read until it ends.
void loopWithoutTouch();
float sweepAngleDeg();          // where the sweep line is now: degrees, 0 = up (logical), clockwise

} // namespace display

uint32_t display_frames();   // total rendered frames (for FPS measurement)
