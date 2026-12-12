#pragma once

// One line per second about encoder pacing. "gap" is the time between
// finished encode calls, so uneven output shows up even at a good average.

#include "frame-ring.h"
#include <stdio.h>
#include <stdlib.h>

enum { TIMING_SAMPLES = 128 };

struct timing_log {
    uint64_t window, last_done, idle_us;
    uint32_t last_sequence, skipped;
    unsigned count, gaps;
    uint32_t encode[TIMING_SAMPLES], gap[TIMING_SAMPLES];
};

static inline int timing_compare(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static inline double timing_rank(const uint32_t *sorted, unsigned count, unsigned percent)
{
    return count ? sorted[(count - 1) * percent / 100] / 1000.0 : 0;
}

// sequence is the capture number; a jump means captures were not encoded.
static inline void timing_frame(struct timing_log *t, uint32_t sequence, uint64_t start, uint64_t done)
{
    if (!t->window) {
        t->window = start;
        t->idle_us = 0; // waiting for capture to start
    }
    if (t->last_sequence && sequence > t->last_sequence + 1)
        t->skipped += sequence - t->last_sequence - 1;
    t->last_sequence = sequence;
    if (t->count < TIMING_SAMPLES)
        t->encode[t->count++] = (uint32_t)(done - start);
    if (t->last_done && t->gaps < TIMING_SAMPLES)
        t->gap[t->gaps++] = (uint32_t)(done - t->last_done);
    t->last_done = done;
    if (done - t->window < 1000000)
        return;
    qsort(t->encode, t->count, sizeof(*t->encode), timing_compare);
    qsort(t->gap, t->gaps, sizeof(*t->gap), timing_compare);
    const double seconds = (done - t->window) / 1e6;
    fprintf(stderr, "x264 timing: fps=%.1f encode_ms p50=%.1f p95=%.1f max=%.1f "
            "gap_ms p50=%.1f p95=%.1f max=%.1f skipped=%u idle=%.0f%%\n", t->count / seconds,
            timing_rank(t->encode, t->count, 50), timing_rank(t->encode, t->count, 95),
            timing_rank(t->encode, t->count, 100), timing_rank(t->gap, t->gaps, 50),
            timing_rank(t->gap, t->gaps, 95), timing_rank(t->gap, t->gaps, 100),
            t->skipped, t->idle_us / (seconds * 1e4));
    t->window = done;
    t->idle_us = 0;
    t->skipped = t->count = t->gaps = 0;
}
