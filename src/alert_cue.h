#pragma once
// One alert sound per feed poll. checkAudioEvents() (main.cpp) offers the cue of every event
// it finds in a poll, then plays only the most urgent one, once, after the pass:
// emergency squawk > alert (military / proximity) > new contact.
// Without this, a poll with two events (say a 7700 that also crosses the proximity circle)
// queued both cues on the codec boards and they played back to back, in no fixed order. The
// 2.1's buzzer already let the more urgent cue cut a lesser one short; now every board sounds
// the same. No Arduino calls, so tests/alert_cue_test.cpp drives it on the host.
#include "audio.h"

struct CuePick {
    bool     any = false;        // was anything offered this poll?
    AudioCue cue = AUDIO_NEW;    // the most urgent cue offered (valid when any)

    static int rank(AudioCue c) {
        return c == AUDIO_EMERGENCY ? 3 : c == AUDIO_ALERT ? 2 : 1;
    }
    void offer(AudioCue c) {
        if (!any || rank(c) > rank(cue)) { cue = c; any = true; }
    }
};
