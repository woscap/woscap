#pragma once

#include <arpa/inet.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// The browser's latency chart needs the TV's own stages. Each sender fills one
// of these per picture, in CLOCK_MONOTONIC microseconds (ring_now_us). A zero
// means unknown; the browser then merges that stage into its neighbour.
struct capture_stages {
    uint64_t captured; // the frame was captured from HDMI
    uint64_t started;  // the encoder picked the picture up
    uint64_t coded;    // encoding finished (for sliced pictures: slice zero)
};

// Trailer after the last chunk of a whole picture, or of slice zero:
// captured (8 bytes) then three 32-bit offsets from it in microseconds:
// started, coded and first datagram sent, 0xffffffff when unknown. All
// big-endian. The 8-byte form (captured only) is still accepted by browsers.
enum { CAPTURE_STAMP_WORDS = 5, CAPTURE_STAMP_BYTES = CAPTURE_STAMP_WORDS * 4 };

static inline int capture_timing_enabled(void)
{
    const char *value = getenv("WOSCAP_CAPTURE_TIMING");
    return value && strcmp(value, "true") == 0;
}

// Only stamp a final chunk that fits in the relay's 1100-byte fallback
// payload, including the 12-byte picture header and the trailer. Call this
// before the chunk's pacing wait to size the packet.
static inline size_t capture_timing_size(const struct capture_stages *stages, size_t remaining)
{
    if (!stages || !stages->captured || remaining > 1100 - 12 - CAPTURE_STAMP_BYTES)
        return 0;
    return CAPTURE_STAMP_BYTES;
}

static inline uint32_t capture_timing_offset(uint64_t captured, uint64_t at)
{
    return at >= captured && at - captured < 0xfffffffeu ? (uint32_t)(at - captured) : 0xffffffffu;
}

// Fill the trailer once the chunk is about to leave, so "sent" includes the
// pacer's wait. first_sent is when the picture's first datagram left.
static inline void capture_timing_fill(uint32_t words[CAPTURE_STAMP_WORDS], const struct capture_stages *stages,
                                       uint64_t first_sent)
{
    words[0] = htonl((uint32_t)(stages->captured >> 32));
    words[1] = htonl((uint32_t)stages->captured);
    words[2] = htonl(stages->started ? capture_timing_offset(stages->captured, stages->started) : 0xffffffffu);
    words[3] = htonl(stages->coded ? capture_timing_offset(stages->captured, stages->coded) : 0xffffffffu);
    words[4] = htonl(first_sent ? capture_timing_offset(stages->captured, first_sent) : 0xffffffffu);
}
