// ES8311 codec "ping" generator. See audio.h for the core/bus discipline.
//
// Uses the IDF standard-mode I2S driver directly. (On an older core the Arduino ESP_I2S
// wrapper failed to start here: "Register tx callback failed".)
// The ES8311 register init below is the canonical DAC-playback sequence; if the
// speaker stays silent, cross-check it against the Waveshare 08_ES8311 demo — only
// that table is board-specific, the rest is independent.
#include "audio.h"
#include "config.h"

#include <Arduino.h>

// Boards without an ES8311 (e.g. the 1.43) compile to no-ops. This is not just
// dead weight: that board reuses GPIO 9/10 -- the 1.75's I2S BCLK/DIN -- as the
// panel's QSPI CS and SCLK, so configuring I2S here would break the display.
#if BOARD_HAS_AUDIO
#include <Wire.h>
#include "driver/i2s_std.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include <math.h>

#define ES8311_ADDR   0x18
#define SR            16000          // playback sample rate (a beep; pitch-tolerant)
#define I2S_PORT      I2S_NUM_0

static i2s_chan_handle_t s_tx = nullptr;
static bool s_ok = false;
static int16_t *s_buf = nullptr;     // tone scratch in PSRAM (keeps internal RAM free for TLS)
static const size_t S_BUF_LEN = SR / 2 * 2;   // up to 500 ms, stereo interleaved
static volatile int  s_vol = 60;     // 0..100
static volatile bool s_muted = false;
// Cue queue (not one shared slot + semaphore): with a single slot, an AUDIO_ALERT could
// be overwritten by an AUDIO_NEW queued in the same poll, and the urgent ping never
// played. A full queue (four cues; a burst of web "Test ping" presses fills it) drops a
// new ping, but an alert or emergency jumps the queue and displaces the cue due next
// (audio_play).
static QueueHandle_t s_queue = nullptr;

static void es_write(uint8_t reg, uint8_t val) {
    Wire.beginTransmission(ES8311_ADDR);
    Wire.write(reg);
    Wire.write(val);
    Wire.endTransmission();
}
static uint8_t es_read(uint8_t reg) {
    Wire.beginTransmission(ES8311_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return 0;
    if (Wire.requestFrom((int)ES8311_ADDR, 1) != 1) return 0;
    return Wire.read();
}

static void es_update(uint8_t reg, uint8_t andmask, uint8_t ormask) {
    es_write(reg, (uint8_t)((es_read(reg) & andmask) | ormask));
}

// ES8311 init replicated faithfully from the vendor esp_codec_dev driver for this
// exact board: DAC playback, I2S slave, external MCLK = 256*fs, fs = 16 kHz, 16-bit,
// internal reference (ADCL+DACR). Mirrors es8311_open + config_sample + config_fmt +
// set_bits + start + volume/unmute.
static void es8311_init() {
    // --- open() ---
    es_write(0x0D, 0xFA);                 // power up system
    es_write(0x44, 0x08);                 // (written twice: ES8311 first-write quirk)
    es_write(0x44, 0x08);
    es_write(0x01, 0x30);
    es_write(0x02, 0x00);
    es_write(0x03, 0x10);
    es_write(0x16, 0x24);
    es_write(0x04, 0x10);
    es_write(0x05, 0x00);
    es_write(0x0B, 0x00);
    es_write(0x0C, 0x00);
    es_write(0x10, 0x1F);
    es_write(0x11, 0x7F);
    es_write(0x00, 0x80);                 // reset csm/clock, slave mode
    es_write(0x00, 0x80);                 // slave: bit6=0
    es_write(0x01, 0xBF);                 // clk src = SCLK/BCLK-derived (no external MCLK needed)
    es_update(0x06, (uint8_t)~0x20, 0x00); // SCLK not inverted
    es_write(0x13, 0x10);
    es_write(0x1B, 0x0A);
    es_write(0x1C, 0x6A);
    es_write(0x44, 0x58);                 // internal reference (ADCL + DACR) -> drives DAC

    // --- config_sample(): MCLK 4.096 MHz / 16 kHz coeff {pre=1,mult=1,adc=1,dac=1,osr 0x10/0x20,lrck 0xFF,bclk 4} ---
    es_write(0x02, 0x18);                 // pre_div=1, pre_multi=8 (BCLK*8 = DIG_MCLK, use_mclk=false)
    es_write(0x05, 0x00);                 // adc_div=1, dac_div=1
    es_write(0x03, 0x10);                 // fs_mode=0, adc_osr=0x10
    es_write(0x04, 0x20);                 // dac_osr=0x20
    es_update(0x07, 0xC0, 0x00);          // lrck_h=0
    es_write(0x08, 0xFF);                 // lrck_l=0xFF
    es_update(0x06, 0xE0, 0x03);          // bclk_div=4 (preserves SCLK-invert bit)

    // --- config_fmt(NORMAL) + set_bits(16) -> SDP in/out = standard I2S, 16-bit ---
    es_write(0x09, 0x0C);
    es_write(0x0A, 0x0C);

    // --- start() (DAC, slave) ---
    es_write(0x00, 0x80);
    es_write(0x01, 0xBF);                 // keep BCLK-derived clock
    es_write(0x09, 0x0C);                 // DAC iface enabled (bit6=0)
    es_write(0x0A, 0x0C);
    es_write(0x17, 0xBF);
    es_write(0x0E, 0x02);
    es_write(0x12, 0x00);                 // enable DAC
    es_write(0x14, 0x1A);
    es_write(0x0D, 0x01);
    es_write(0x15, 0x40);
    es_write(0x37, 0x08);
    es_write(0x45, 0x00);

    // --- volume + unmute ---
    es_write(0x32, 0xBF);                 // DAC volume ~0 dB
    es_update(0x31, 0x9F, 0x00);          // unmute DAC
}

static bool i2s_setup() {
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_PORT, I2S_ROLE_MASTER);
    chan.dma_desc_num  = 4;                 // 4 x 256 frames, ~64 ms at 16 kHz
    chan.dma_frame_num = 256;
    chan.auto_clear    = true;              // silence, not a repeat of the last buffer, when idle
    chan.intr_priority = 1;
    esp_err_t err = i2s_new_channel(&chan, &s_tx, nullptr);
    if (err != ESP_OK) {
        Serial.printf("[audio] I2S channel: %s\n", esp_err_to_name(err));
        return false;
    }

    i2s_std_config_t cfg = {};
    cfg.clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(SR);          // MCLK = 256 * SR
    cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    cfg.gpio_cfg.mclk = (gpio_num_t)PIN_I2S_MCLK;
    cfg.gpio_cfg.bclk = (gpio_num_t)PIN_I2S_BCLK;
    cfg.gpio_cfg.ws   = (gpio_num_t)PIN_I2S_LRCLK;
    cfg.gpio_cfg.dout = (gpio_num_t)PIN_I2S_DOUT;
    cfg.gpio_cfg.din  = I2S_GPIO_UNUSED;
    err = i2s_channel_init_std_mode(s_tx, &cfg);
    if (err == ESP_OK) err = i2s_channel_enable(s_tx);
    if (err != ESP_OK) {
        Serial.printf("[audio] I2S start: %s\n", esp_err_to_name(err));
        i2s_del_channel(s_tx);
        s_tx = nullptr;
        return false;
    }
    return true;
}

// Synthesize one beep (freq Hz, ms) with a short fade in/out, into a stereo buffer.
static size_t gen_beep(int16_t *buf, size_t cap, float freq, int ms, float amp) {
    const size_t n = (size_t)((long)SR * ms / 1000);
    const size_t fade = SR / 200;                 // ~5 ms ramps (anti-click)
    size_t i = 0;
    for (; i < n && (i * 2 + 1) < cap; ++i) {
        float env = 1.0f;
        if (i < fade)            env = (float)i / fade;
        else if (i > n - fade)   env = (float)(n - i) / fade;
        const int16_t s = (int16_t)(amp * env * sinf(2.0f * (float)M_PI * freq * i / SR));
        buf[i * 2] = s; buf[i * 2 + 1] = s;       // L = R
    }
    return i * 2;                                  // samples written (stereo interleaved)
}

// Queue `ms` of silence. A gap between beeps must be written as samples: the DMA holds
// ~64 ms (4 x 256 frames at 16 kHz), so i2s_channel_write() returns while a beep is still playing,
// and a delay() shorter than that leaves no audible gap (the double beep sounds like one).
static void write_silence(int16_t *buf, int ms) {
    const size_t n = (size_t)((long)SR * ms / 1000) * 2;   // stereo samples
    memset(buf, 0, n * sizeof(int16_t));
    size_t bw;
    i2s_channel_write(s_tx, buf, n * 2, &bw, portMAX_DELAY);
}

static void play_cue(int cue) {
    if (!s_ok || !s_buf || (s_muted && cue != 2) || s_vol <= 0) return;
    int16_t *buf = s_buf;
    const float amp = (s_vol / 100.0f) * 17000.0f;
    digitalWrite(PIN_AUDIO_PA, HIGH);              // enable speaker amp
    // The NS4150B amp needs FAR more than 8 ms to stabilise after power-off: with the old
    // delay(8) the short pings ended before the speaker was audible on some units (only the
    // long self-test tone could be heard, or nothing at all — issue #12). Lesson learned on
    // the same board in TamaPoke. Pings are rare, so a generous settle beats keeping the amp
    // always-on (which risks idle hiss and burns battery).
    delay(150);
    size_t bw;
    if (cue == 2) {                                // self-test: ~2 s continuous tone, PA held
        size_t ns = gen_beep(buf, S_BUF_LEN, 1000.0f, 480, amp);
        for (int k = 0; k < 4; ++k) i2s_channel_write(s_tx, buf, ns * 2, &bw, portMAX_DELAY);
    } else if (cue == AUDIO_EMERGENCY) {           // three rising beeps, distinct from the double beep
        const float f[3] = {1320.0f, 1570.0f, 1760.0f};
        for (int k = 0; k < 3; ++k) {
            size_t ns = gen_beep(buf, S_BUF_LEN, f[k], 80, amp);
            i2s_channel_write(s_tx, buf, ns * 2, &bw, portMAX_DELAY);
            if (k < 2) write_silence(buf, 70);
        }
    } else if (cue == AUDIO_ALERT) {
        for (int k = 0; k < 2; ++k) {
            size_t ns = gen_beep(buf, S_BUF_LEN, 1320.0f, 80, amp);
            i2s_channel_write(s_tx, buf, ns * 2, &bw, portMAX_DELAY);
            if (k == 0) write_silence(buf, 70);
        }
    } else {
        size_t ns = gen_beep(buf, S_BUF_LEN, 880.0f, 160, amp);
        i2s_channel_write(s_tx, buf, ns * 2, &bw, portMAX_DELAY);
    }
    delay(90);                                     // let the DMA clock the tail out before cutting the amp
    digitalWrite(PIN_AUDIO_PA, LOW);               // mute amp between pings (saves power, kills hiss)
}

static void audio_task(void *) {
    int cue;
    for (;;) {
        if (xQueueReceive(s_queue, &cue, portMAX_DELAY) == pdTRUE) play_cue(cue);
    }
}

bool audio_begin() {
    pinMode(PIN_AUDIO_PA, OUTPUT);
    digitalWrite(PIN_AUDIO_PA, LOW);

    const uint8_t id1 = es_read(0xFD), id2 = es_read(0xFE);   // expect 0x83, 0x11
    if (id1 != 0x83) {
        Serial.printf("[audio] ES8311 not found (id=0x%02X 0x%02X)\n", id1, id2);
        s_ok = false;
        return false;
    }
    es8311_init();

    const uint8_t dr[] = {0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x09,0x0A,0x0D,0x0E,0x12,0x14,0x31,0x32,0x37,0x44};
    Serial.print("[audio] ES8311 regs:");
    for (uint8_t r : dr) Serial.printf(" %02X=%02X", r, es_read(r));
    Serial.println();

    if (!i2s_setup()) {
        Serial.println("[audio] I2S init failed");
        s_ok = false;
        return false;
    }
    s_buf = (int16_t *)heap_caps_malloc(S_BUF_LEN * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!s_buf) {
        Serial.println("[audio] tone buffer alloc failed");
        s_ok = false;
        return false;
    }
    s_queue = xQueueCreate(4, sizeof(int));
    if (!s_queue) {
        Serial.println("[audio] cue queue alloc failed");
        s_ok = false;
        return false;
    }
    xTaskCreatePinnedToCore(audio_task, "audio", 4096, nullptr, 1, nullptr, 0);  // I2S only -> core 0
    s_ok = true;
    Serial.println("[audio] ES8311 ready");
    return true;
}

bool audio_present() { return s_ok; }
void audio_set_volume(int pct) { s_vol = constrain(pct, 0, 100); }
void audio_set_muted(bool m) { s_muted = m; }

void audio_play(AudioCue cue) {
    if (!s_ok || s_muted || !s_queue) return;
    const int c = (int)cue;
    // Never blocks the LVGL loop.
    if (cue == AUDIO_NEW) { xQueueSend(s_queue, &c, 0); return; }     // full: drop the ping
    if (xQueueSendToFront(s_queue, &c, 0) == pdTRUE) return;
    // Full: the alert / emergency takes the place of the cue due next. Every producer runs on this
    // (loop) task and the audio task only ever empties the queue, so the slot stays free.
    int displaced;
    xQueueReceive(s_queue, &displaced, 0);
    xQueueSendToFront(s_queue, &c, 0);
}

void audio_selftest() {   // ~2 s continuous tone, ignores mute, PA held on
    if (!s_ok || !s_queue) return;
    const int c = 2;
    xQueueSend(s_queue, &c, 0);
}

void audio_loop() {}

#elif BOARD_HAS_BUZZER
// An active buzzer on the TCA9554 expander (LCD 2.1: EXIO_AUX, high = tone). The expander
// sits on the shared I2C bus, so the beeps are timed from loop() on core 1 (audio_loop),
// never from another task. Each cue is a list of on/off durations; a slow loop (a whole
// frame at an odd rotation, ~300 ms) can stretch a step, never cut one short.
#include "tca9554.h"

static bool s_ok = false;
static volatile bool s_muted = false;
static const uint16_t PAT_NEW[]   = { 160 };            // soft single beep
static const uint16_t PAT_ALERT[] = { 80, 40, 80 };     // urgent double beep
static const uint16_t PAT_EMERG[] = { 80, 40, 80, 40, 80 };  // emergency squawk: three short beeps
static const uint16_t PAT_TEST[]  = { 2000 };           // self-test tone
static const uint16_t *s_pat = nullptr;                 // cue playing (nullptr = idle)
static uint8_t  s_patLen = 0, s_step = 0;
static uint8_t  s_urgency = 0;                          // of the cue playing: 0 ping, 1 alert, 2 emergency
static uint32_t s_stepStart = 0;

static void buzzer(bool on) { tca9554_set(EXIO_AUX, on ? 1 : 0); }

static void start(const uint16_t *pat, uint8_t len, uint8_t urgency) {
    s_pat = pat; s_patLen = len; s_step = 0; s_urgency = urgency;
    s_stepStart = millis();
    buzzer(true);                                       // even steps sound, odd ones are gaps
}

bool audio_begin() {
    buzzer(false);                                      // display::begin() already set up the expander
    s_ok = true;
    Serial.printf("[audio] buzzer on EXIO%d ready\n", EXIO_AUX);
    return true;
}
bool audio_present()           { return s_ok; }
void audio_set_volume(int)     {}                     // a buzzer has no level; mute only
void audio_set_muted(bool m)   { s_muted = m; }

void audio_play(AudioCue cue) {
    // No volume here: the web page hides the slider, so a saved 0 must not silence it.
    if (!s_ok || s_muted) return;
    if (cue == AUDIO_EMERGENCY) {
        if (!s_pat || s_urgency < 2) start(PAT_EMERG, 5, 2);   // cuts a ping or an alert short
    } else if (cue == AUDIO_ALERT) {
        if (!s_pat || s_urgency < 1) start(PAT_ALERT, 3, 1);   // cuts a ping short
    } else if (!s_pat) {
        start(PAT_NEW, 1, 0);                           // busy: drop the ping
    }
}

void audio_selftest() {                                 // ignores mute, as on the codec boards
    if (s_ok) start(PAT_TEST, 1, 0);
}

void audio_loop() {
    if (!s_pat || millis() - s_stepStart < s_pat[s_step]) return;
    if (++s_step >= s_patLen) {
        buzzer(false);
        s_pat = nullptr;
        s_urgency = 0;
        return;
    }
    s_stepStart = millis();
    buzzer((s_step & 1) == 0);
}

#else   // no codec, no buzzer

bool audio_begin()              { Serial.println("[audio] no codec on this board"); return false; }
bool audio_present()            { return false; }
void audio_set_volume(int)      {}
void audio_set_muted(bool)      {}
void audio_play(AudioCue)       {}
void audio_selftest()           {}
void audio_loop()               {}

#endif  // BOARD_HAS_AUDIO / BOARD_HAS_BUZZER
