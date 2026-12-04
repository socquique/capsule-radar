// Host test for CuePick (src/alert_cue.h): one alert sound per poll, the most urgent wins.
// Build: g++ -std=gnu++17 -Isrc tests/alert_cue_test.cpp (run_host_tests.sh does this).
#include "alert_cue.h"

#include <assert.h>
#include <stdio.h>

// Offer the cues in order and return the pick.
static CuePick pickOf(const AudioCue *cues, int n) {
    CuePick p;
    for (int i = 0; i < n; i++) p.offer(cues[i]);
    return p;
}

int main() {
    // Nothing offered: nothing to play.
    {
        CuePick p;
        assert(!p.any);
    }

    // A single cue plays as itself.
    {
        const AudioCue one[] = { AUDIO_NEW, AUDIO_ALERT, AUDIO_EMERGENCY };
        for (AudioCue c : one) {
            CuePick p;
            p.offer(c);
            assert(p.any && p.cue == c);
        }
    }

    // The ranking: emergency > alert > new.
    assert(CuePick::rank(AUDIO_EMERGENCY) > CuePick::rank(AUDIO_ALERT));
    assert(CuePick::rank(AUDIO_ALERT) > CuePick::rank(AUDIO_NEW));

    // Two events in one poll: the more urgent wins, in either order.
    // (The case from the issue: a 7700 that also crosses the proximity circle.)
    {
        const AudioCue a[] = { AUDIO_EMERGENCY, AUDIO_ALERT };
        const AudioCue b[] = { AUDIO_ALERT, AUDIO_EMERGENCY };
        assert(pickOf(a, 2).cue == AUDIO_EMERGENCY);
        assert(pickOf(b, 2).cue == AUDIO_EMERGENCY);
    }
    {
        const AudioCue a[] = { AUDIO_NEW, AUDIO_ALERT };
        const AudioCue b[] = { AUDIO_ALERT, AUDIO_NEW };
        assert(pickOf(a, 2).cue == AUDIO_ALERT);
        assert(pickOf(b, 2).cue == AUDIO_ALERT);
    }
    {
        const AudioCue a[] = { AUDIO_NEW, AUDIO_EMERGENCY };
        const AudioCue b[] = { AUDIO_EMERGENCY, AUDIO_NEW };
        assert(pickOf(a, 2).cue == AUDIO_EMERGENCY);
        assert(pickOf(b, 2).cue == AUDIO_EMERGENCY);
    }

    // All three, in every order: always the emergency.
    {
        const AudioCue all[] = { AUDIO_NEW, AUDIO_ALERT, AUDIO_EMERGENCY };
        int idx[3] = { 0, 1, 2 };
        int orders = 0;
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                for (int k = 0; k < 3; k++) {
                    if (i == j || j == k || i == k) continue;
                    const AudioCue seq[] = { all[idx[i]], all[idx[j]], all[idx[k]] };
                    const CuePick p = pickOf(seq, 3);
                    assert(p.any && p.cue == AUDIO_EMERGENCY);
                    orders++;
                }
        assert(orders == 6);
    }

    // Repeats of the same cue (two military contacts, or a military contact that is also
    // inside the proximity circle) still give one cue, not two.
    {
        const AudioCue a[] = { AUDIO_ALERT, AUDIO_ALERT, AUDIO_NEW, AUDIO_NEW };
        const CuePick p = pickOf(a, 4);
        assert(p.any && p.cue == AUDIO_ALERT);
    }

    // A lesser cue after the winner doesn't replace it.
    {
        const AudioCue a[] = { AUDIO_EMERGENCY, AUDIO_NEW, AUDIO_ALERT, AUDIO_NEW };
        assert(pickOf(a, 4).cue == AUDIO_EMERGENCY);
    }

    printf("  alert cue: all checks passed\n");
    return 0;
}
