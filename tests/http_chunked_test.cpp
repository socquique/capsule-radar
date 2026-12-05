// Host test for ChunkedDecoder (src/http_chunked.h), the chunked-body decoder net_fetch uses.
// Build: g++ -std=gnu++17 -Isrc tests/http_chunked_test.cpp (run_host_tests.sh does this).
#include "http_chunked.h"

#include <assert.h>
#include <stdio.h>
#include <string>
#include <vector>

// A reply body of `n` bytes that is not all one value.
static std::vector<uint8_t> payload(size_t n) {
    std::vector<uint8_t> p(n);
    uint32_t x = 12345;
    for (auto &b : p) { x = x * 1103515245u + 12345u; b = (uint8_t)(x >> 16); }
    return p;
}

// Frame a payload as chunks of the given sizes (the last size repeats), CRLF line ends.
static std::string frame(const std::vector<uint8_t> &p, std::vector<size_t> sizes,
                         const char *ext = "", const char *trailer = "") {
    std::string s; size_t at = 0, k = 0;
    while (at < p.size()) {
        size_t n = sizes[k < sizes.size() ? k : sizes.size() - 1]; ++k;
        if (n > p.size() - at) n = p.size() - at;
        char line[32]; snprintf(line, sizeof(line), "%zX%s\r\n", n, ext);
        s += line; s.append((const char *)p.data() + at, n); s += "\r\n"; at += n;
    }
    s += "0\r\n"; s += trailer; s += "\r\n";
    return s;
}

struct Result { bool ok, done; size_t len; std::string err; std::vector<uint8_t> out; };

// Decode `wire` fed `step` bytes at a time into a buffer of `cap` bytes.
static Result decode(const std::string &wire, size_t step, size_t cap) {
    Result r; r.out.assign(cap ? cap : 1, 0);
    ChunkedDecoder d(r.out.data(), cap);
    r.ok = true;
    for (size_t i = 0; i < wire.size() && r.ok; i += step) {
        const size_t n = wire.size() - i < step ? wire.size() - i : step;
        r.ok = d.feed((const uint8_t *)wire.data() + i, n);
    }
    r.done = d.done(); r.len = d.length(); r.err = d.error(); r.out.resize(d.length());
    return r;
}

static void expectWhole(const char *what, const std::string &wire, const std::vector<uint8_t> &p) {
    // Every way of splitting the reply across reads gives the same whole body.
    for (size_t step : {1, 2, 3, 7, 64, 511, 512, 4096, 1 << 20}) {
        const Result r = decode(wire, step, p.size() + 100);
        if (!(r.ok && r.done && r.out == p))
            printf("  FAIL %s, %zu-byte reads: ok=%d done=%d len=%zu err='%s'\n", what, step,
                   (int)r.ok, (int)r.done, r.len, r.err.c_str());
        assert(r.ok && r.done && r.out == p);
    }
}

int main() {
    const std::vector<uint8_t> img = payload(34634);

    // A GIBS-like reply (two chunks, 32718 + 1916, seen 11-20) and other chunkings.
    expectWhole("GIBS-like", frame(img, {32718}), img);
    expectWhole("4 KB chunks", frame(img, {4096}), img);
    expectWhole("1-byte chunks", frame(payload(300), {1}), payload(300));
    expectWhole("lowercase hex", [] {
        std::string s = frame(payload(4000), {4000}); s[0] = 'f'; s[1] = 'a'; s[2] = '0';
        return s; }(), payload(4000));
    expectWhole("chunk extension", frame(img, {10000}, ";name=value"), img);
    expectWhole("trailer field", frame(img, {10000}, "", "X-Trailer: 1\r\n"), img);
    expectWhole("empty body", std::string("0\r\n\r\n"), {});
    {
        // Bare LF line ends (0x3E8 = 1000-byte chunks).
        std::string s; const auto p = payload(5000);
        for (size_t at = 0; at < p.size(); at += 1000) {
            s += "3E8\n"; s.append((const char *)p.data() + at, 1000); s += "\n";
        }
        s += "0\n\n";
        expectWhole("bare LF", s, p);
    }
    {   // Leading zeros are part of the size, up to 8 digits.
        std::string s = "00000003\r\nabc\r\n0\r\n\r\n";
        const Result r = decode(s, 1, 10);
        assert(r.ok && r.done && r.len == 3);
    }

    // A reply cut short anywhere is never complete: the bug this decoder exists for.
    {
        const std::string wire = frame(img, {32718});
        for (size_t cut : {(size_t)0, (size_t)5, (size_t)24534, (size_t)32718 + 7,
                           wire.size() - 5, wire.size() - 2, wire.size() - 1}) {
            const Result r = decode(wire.substr(0, cut), 512, img.size());
            assert(r.ok && !r.done);
        }
    }

    // Bad framing and an oversized body fail, with a reason.
    {
        Result r = decode("xyz\r\n", 1, 100);
        assert(!r.ok && !r.done && r.err == "bad chunk size");
        r = decode("\r\n", 1, 100);
        assert(!r.ok && r.err == "bad chunk size");
        r = decode("123456789\r\n", 1, 100);
        assert(!r.ok && r.err == "chunk size too long");
        r = decode("3\r\nabcX\r\n0\r\n\r\n", 1, 100);
        assert(!r.ok && r.err == "missing chunk end");
        r = decode("3\rX", 1, 100);
        assert(!r.ok && r.err == "bad chunk size line");
        r = decode(frame(img, {4096}), 512, img.size() - 1);
        assert(!r.ok && r.err == "body too big");
        // Exactly the buffer size fits.
        r = decode(frame(img, {4096}), 512, img.size());
        assert(r.ok && r.done && r.len == img.size());
    }

    // Bytes after the end are ignored and do not change the body.
    {
        const auto p = payload(100);
        const Result r = decode(frame(p, {50}) + "garbage", 1, 200);
        assert(r.ok && r.done && r.out == p);
    }

    printf("  http chunked: all checks passed\n");
    return 0;
}
