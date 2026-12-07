#pragma once
// Proximity watch list: limit the proximity alert to chosen aircraft.
//
// The list is a short string of callsigns, as the radar labels show them, separated by commas
// and/or spaces. Each entry is a whole match, where a '*' anywhere stands for any run of characters,
// none included (UAL* starts with UAL, *JB ends with JB, N12*5 starts N12 and ends 5). Letters
// are compared without case, and dashes are ignored on both sides, so GABCD and G-ABCD are
// the same entry and G-AB* works. Only the callsign is checked: the registration isn't shown on
// the device, so a match through it couldn't be seen. An empty list means no filter: the
// proximity alert fires for every aircraft, as it always has.
//
// watchListClean() tidies what the web page sends before it is stored (uppercase, one ", "
// between entries, only A-Z 0-9 '-' '*', '**' as one '*', exact repeats dropped), so the stored string is safe to put
// back into the page. No Arduino calls, so tests/watch_list_test.cpp drives it on the host.
#include <stddef.h>
#include <string.h>
#include "config.h"

namespace watchlist {

inline char up(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c; }
inline bool isSep(char c) { return c == ',' || c == ' ' || c == '\t' || c == ';'; }
inline bool isKept(char c) {   // characters an entry may hold (after up())
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '*';
}

// Copy a callsign in comparable form: uppercase, no dashes, no spaces.
inline void norm(const char *s, char *out, size_t cap) {
    size_t n = 0;
    for (; s && *s && n + 1 < cap; ++s) {
        const char c = up(*s);
        if (c == '-' || c == ' ') continue;
        out[n++] = c;
    }
    out[n] = '\0';
}

// Does one normalised entry (e[0..len), '*' = any run of characters, none included) match a
// whole normalised value? Only a '*' can match nothing, so an entry with a letter or digit never
// matches an empty value. Classic wildcard walk: on a mismatch, let the last '*' take one more
// character and retry from there.
inline bool entryMatches(const char *e, size_t len, const char *v) {
    size_t i = 0, star = (size_t)-1;
    const char *mark = v;
    while (*v) {
        if (i < len && e[i] == '*') { star = i++; mark = v; }
        else if (i < len && e[i] == *v) { ++i; ++v; }
        else if (star != (size_t)-1) { i = star + 1; v = ++mark; }
        else return false;
    }
    while (i < len && e[i] == '*') ++i;
    return i == len;
}

// Are two cleaned entries the same once dashes are ignored (G-ABCD and GABCD)?
inline bool sameEntry(const char *a, size_t al, const char *b, size_t bl) {
    size_t i = 0, j = 0;
    for (;;) {
        while (i < al && a[i] == '-') ++i;
        while (j < bl && b[j] == '-') ++j;
        if (i == al || j == bl) return i == al && j == bl;
        if (a[i++] != b[j++]) return false;
    }
}

// Is the entry e[0..len) already in the cleaned list out[0..n) (entries joined by ", ")?
inline bool listHas(const char *out, size_t n, const char *e, size_t len) {
    size_t s = 0;
    while (s < n) {
        size_t t = s;
        while (t < n && out[t] != ',') ++t;
        if (sameEntry(out + s, t - s, e, len)) return true;
        s = t + 2;                                               // skip ", "
    }
    return false;
}

}  // namespace watchlist

// True when the list holds no entries (no filter: every aircraft counts).
inline bool watchListEmpty(const char *list) {
    for (; list && *list; ++list)
        if (!watchlist::isSep(*list)) return false;
    return true;
}

// Does this aircraft match the list? An empty list matches every aircraft.
inline bool watchListMatches(const char *list, const char *callsign) {
    if (watchListEmpty(list)) return true;
    char cs[16], e[WATCH_LIST_MAX_CHARS + 1];
    watchlist::norm(callsign, cs, sizeof cs);
    const char *p = list;
    while (*p) {
        while (*p && watchlist::isSep(*p)) ++p;
        size_t n = 0;
        for (; *p && !watchlist::isSep(*p); ++p) {
            const char c = watchlist::up(*p);
            if (c != '-' && n < WATCH_LIST_MAX_CHARS) e[n++] = c;
        }
        if (n == 0) continue;
        if (watchlist::entryMatches(e, n, cs)) return true;
    }
    return false;
}

// Tidy a list typed on the web page into out (cap bytes incl. the terminator): entries in
// uppercase, joined by ", "; characters other than A-Z 0-9 '-' '*' dropped; a '*' kept where it
// is typed, with a run of them kept as one (UAL** becomes UAL*); an exact repeat is dropped, dashes ignored
// (G-ABCD, gabcd keeps only G-ABCD; VL* and VLG* are different entries, both kept); an entry
// that would not fit is left out whole.
inline void watchListClean(const char *in, char *out, size_t cap) {
    size_t n = 0;
    if (cap == 0) return;
    out[0] = '\0';
    const char *p = in ? in : "";
    while (*p) {
        while (*p && watchlist::isSep(*p)) ++p;
        char e[WATCH_LIST_MAX_CHARS + 1];
        size_t len = 0;
        for (; *p && !watchlist::isSep(*p); ++p) {
            const char c = watchlist::up(*p);
            if (!watchlist::isKept(c)) continue;
            if (c == '*' && len > 0 && e[len - 1] == '*') continue;   // '**' means the same as '*'
            if (len < WATCH_LIST_MAX_CHARS) e[len++] = c;
        }
        if (len == 0) continue;
        if (watchlist::listHas(out, n, e, len)) continue;        // exact repeat: keep the first
        const size_t need = (n ? 2 : 0) + len;
        if (n + need + 1 > cap) break;                           // keep whole entries only
        if (n) { out[n++] = ','; out[n++] = ' '; }
        memcpy(out + n, e, len);
        n += len;
        out[n] = '\0';
    }
}
