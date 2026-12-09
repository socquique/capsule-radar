// Host test for the proximity watch list (src/watch_list.h).
// Build: g++ -std=gnu++17 -Isrc tests/watch_list_test.cpp (run_host_tests.sh does this).
#include "watch_list.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static bool m(const char *list, const char *cs) {
    return watchListMatches(list, cs);
}

static void clean(const char *in, const char *want, size_t cap = WATCH_LIST_MAX_CHARS + 1) {
    char out[WATCH_LIST_MAX_CHARS + 1];
    watchListClean(in, out, cap);
    if (strcmp(out, want) != 0) {
        printf("  clean(\"%s\") = \"%s\", want \"%s\"\n", in, out, want);
        assert(false);
    }
}

int main() {
    // Empty list (or only separators): no filter, every aircraft counts, as today.
    assert(watchListEmpty("") && watchListEmpty(nullptr) && watchListEmpty(" , ;  "));
    assert(m("", "UAL123") && m("", "") && m(nullptr, "X"));
    assert(m(" ,, ", "UAL123"));

    // Whole match against the callsign only (the registration is not checked).
    assert(m("UAL123", "UAL123"));
    assert(m("N12345", "N12345"));
    assert(!m("N12345", "UAL123"));
    assert(!m("UAL12", "UAL123"));       // whole match only, not a prefix
    assert(!m("UAL1234", "UAL123"));

    // A '*' stands for any run of characters (none included), wherever it is.
    assert(m("UAL*", "UAL123"));
    assert(m("N12*", "N12345"));
    assert(!m("UAL*", "AAL123"));
    assert(m("*", "ANY") && m("*", ""));    // a lone '*': everything
    assert(m("UAL*", "UAL"));                    // '*' may match nothing
    assert(m("*JB", "N623JB") && !m("*JB", "N623JBX") && m("*JB", "JB"));
    assert(m("N12*5", "N12345") && m("N12*5", "N125"));
    assert(!m("N12*5", "N1234") && !m("N12*5", "N1245X"));
    assert(m("*12*", "UAL123") && !m("*12*", "UAL3"));
    assert(m("A*B*C", "AXBYC") && m("A*B*C", "ABBC") && !m("A*B*C", "ACB"));
    assert(m("U*L*", "UAL123") && m("*L1*3", "UAL123"));
    assert(m("AA*A", "AAA") && !m("AA*A", "AA"));   // the '*' can't reuse a letter
    assert(m("**", "X") && m("*-*", "G-ABCD"));       // runs of '*' (and dashes) still fine

    // Case and dashes don't matter, on either side.
    assert(m("ual123", "UAL123"));
    assert(m("UAL123", "ual123"));
    assert(m("GABCD", "G-ABCD"));
    assert(m("G-ABCD", "GABCD"));
    assert(m("g-ab*", "G-ABCD"));
    assert(m("EC-MLD", "ECMLD"));

    // Callsign padding from the feed is ignored.
    assert(m("IBS1679", "IBS1679 "));

    // Commas and/or spaces separate entries; any entry can match.
    assert(m("AAL1, UAL*", "UAL9"));
    assert(m("AAL1 UAL*", "UAL9"));
    assert(m("AAL1,UAL*;N1", "N1"));
    assert(!m("AAL1, UAL*", "DAL5"));

    // An entry never matches an aircraft with no callsign (except '*').
    assert(!m("UAL*", ""));
    assert(!m("*JB", ""));
    assert(!m("N12345", ""));

    // '?' is not a wildcard (and cleaning drops it anyway).
    assert(!m("UAL12?", "UAL123"));

    // Cleaning what the web page sends.
    clean("", "");
    clean("  ,  ", "");
    clean("ual*, n12345", "UAL*, N12345");
    clean("UAL* N12345;g-abcd", "UAL*, N12345, G-ABCD");
    clean("U*AL", "U*AL");                          // '*' kept where it is typed
    clean("*jb, n12*5", "*JB, N12*5");
    clean("UAL**", "UAL*");                          // a run of '*' kept as one
    clean("**a***b*", "*A*B*");
    clean("***", "*");
    clean("*JB, *jb, JB*", "*JB, JB*");              // repeats dropped, different '*' places kept
    clean("<b>x</b>", "BXB");                        // anything but A-Z 0-9 - * dropped (no '<' '>' '/' quotes)
    clean("'\"&", "");
    clean("abc,,,def", "ABC, DEF");
    // Exact repeats are dropped (case and dashes ignored); the first spelling is kept.
    clean("VLG*, vlg*", "VLG*");
    clean("G-ABCD, gabcd, GA-BCD", "G-ABCD");
    clean("UAL1, AAL2, ual1, AAL2", "UAL1, AAL2");
    clean("UAL, UAL*", "UAL, UAL*");                 // whole vs prefix: different entries
    clean("VL*, VLG*, VLG1234", "VL*, VLG*, VLG1234");  // overlaps are kept as typed
    clean("AB, ABC, AB", "AB, ABC");                 // a prefix of a stored entry is not a repeat
    clean("ABC, AB, ABC", "ABC, AB");
    // A dropped repeat frees its room for a later entry.
    clean("AAAA, aaaa, BBBB", "AAAA, BBBB", 11);
    // Whole entries only when the space runs out.
    clean("AAAA, BBBB, CCCC", "AAAA, BBBB", 11);
    clean("AAAA, BBBB, CCCC", "AAAA", 10);
    // The cleaned list matches like the raw one.
    {
        char out[WATCH_LIST_MAX_CHARS + 1];
        watchListClean("g-ab*  ual12?", out, sizeof out);
        assert(m(out, "G-ABXY"));
        assert(m(out, "UAL12"));                 // '?' dropped by cleaning
    }
    // A full-length list stays within the cap.
    {
        char in[400], out[WATCH_LIST_MAX_CHARS + 1];
        in[0] = '\0';
        for (int i = 0; i < 40; i++) {
            char e[16];
            snprintf(e, sizeof e, "ABCDE%02d, ", i);   // all different, so none is dropped as a repeat
            strcat(in, e);
        }
        watchListClean(in, out, sizeof out);
        assert(strlen(out) <= WATCH_LIST_MAX_CHARS);
        assert(strlen(out) > WATCH_LIST_MAX_CHARS - 10);  // filled up to the last whole entry
        assert(m(out, "ABCDE00"));
        assert(!m(out, "ABCDE39"));                   // past the cap: left out
    }

    printf("  OK — watch list: empty = all, whole/wildcard match, case/dash-blind, cleaning, repeats dropped\n");
    return 0;
}
