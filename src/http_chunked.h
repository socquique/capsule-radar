#pragma once
// Incremental decoder for an HTTP/1.1 chunked body (RFC 9112 section 7.1). Pure logic, so
// tests/http_chunked_test.cpp drives it on the host.
//
// net_fetch feeds it the raw bytes as they arrive and it writes the payload into one
// caller-owned buffer. The body only counts as complete once the last (zero-size) chunk and
// the blank line after it have arrived: a reply cut short is never mistaken for a whole one.
// Chunk extensions and trailer fields are skipped. Bare LF line endings are accepted as well
// as CRLF, as the core's own decoder does.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

class ChunkedDecoder {
public:
    ChunkedDecoder(uint8_t *out, size_t cap) : out_(out), cap_(cap) {}

    // Feed the next raw bytes. Returns false once the stream is invalid or the payload
    // would not fit in the buffer (see error()). Bytes after the end are ignored.
    bool feed(const uint8_t *in, size_t n) {
        size_t i = 0;
        while (i < n) {
            const uint8_t c = in[i];
            switch (state_) {
            case SIZE: {
                const int v = hex(c);
                if (v >= 0) {
                    if (digits_ == 8) return fail("chunk size too long");
                    chunk_ = (chunk_ << 4) | (uint32_t)v; ++digits_; ++i; break;
                }
                if (digits_ == 0) return fail("bad chunk size");
                if (c == ';' || c == ' ' || c == '\t') { state_ = EXT; ++i; break; }
                if (c == '\r') { state_ = SIZE_LF; ++i; break; }
                if (c == '\n') { endSizeLine(); ++i; break; }
                return fail("bad chunk size");
            }
            case EXT:        // chunk extension: skipped up to the end of the line
                if (c == '\r') state_ = SIZE_LF;
                else if (c == '\n') endSizeLine();
                ++i; break;
            case SIZE_LF:
                if (c != '\n') return fail("bad chunk size line");
                endSizeLine(); ++i; break;
            case DATA: {
                size_t take = n - i;
                if (take > chunk_) take = chunk_;
                if (take > cap_ - len_) return fail("body too big");
                memcpy(out_ + len_, in + i, take);
                len_ += take; chunk_ -= (uint32_t)take; i += take;
                if (chunk_ == 0) state_ = DATA_CR;
                break;
            }
            case DATA_CR:
                if (c == '\r') { state_ = DATA_LF; ++i; break; }
                if (c == '\n') { startSizeLine(); ++i; break; }
                return fail("missing chunk end");
            case DATA_LF:
                if (c != '\n') return fail("missing chunk end");
                startSizeLine(); ++i; break;
            case TRAILER_START:   // start of a line after the last chunk: blank = the end
                if (c == '\r') { ++i; break; }
                if (c == '\n') { state_ = DONE; ++i; break; }
                state_ = TRAILER_LINE; ++i; break;
            case TRAILER_LINE:
                if (c == '\n') state_ = TRAILER_START;
                ++i; break;
            case DONE:
                return true;
            case FAILED:
                return false;
            }
        }
        return state_ != FAILED;
    }

    bool done() const { return state_ == DONE; }
    bool failed() const { return state_ == FAILED; }
    size_t length() const { return len_; }          // payload bytes written so far
    const char *error() const { return err_; }      // why it failed, or "" if it has not

private:
    enum State : uint8_t {
        SIZE, EXT, SIZE_LF, DATA, DATA_CR, DATA_LF, TRAILER_START, TRAILER_LINE, DONE, FAILED
    };

    static int hex(uint8_t c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }
    void startSizeLine() { state_ = SIZE; chunk_ = 0; digits_ = 0; }
    void endSizeLine() { state_ = chunk_ ? DATA : TRAILER_START; }
    bool fail(const char *why) { state_ = FAILED; err_ = why; return false; }

    uint8_t *out_;
    size_t cap_;
    size_t len_ = 0;
    uint32_t chunk_ = 0;     // bytes left in the current chunk (or its size, while parsing)
    uint8_t digits_ = 0;
    State state_ = SIZE;
    const char *err_ = "";
};
