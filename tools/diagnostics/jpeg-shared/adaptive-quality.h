#pragma once

#include <stdbool.h>
#include <stdint.h>

struct adaptive_quality {
    unsigned int quality, ceiling, floor;
    unsigned int budget, average, good_frames, pressure;
};

static void adaptive_update(struct adaptive_quality *state, unsigned int bytes, unsigned int header_bytes, bool send_failed)
{
    // Include the video header on each 1,200-byte fragment.
    const unsigned int payload = bytes + ((bytes + 1199) / 1200) * header_bytes;
    state->average = state->average ? (7 * state->average + payload) / 8 : payload;
    if (send_failed)
        state->pressure = 30;
    if (send_failed || payload > state->budget * 5 / 4 || state->average > state->budget) {
        const unsigned int step = send_failed ? 4 : 2;
        if (state->quality > state->floor)
            state->quality = state->quality > state->floor + step ? state->quality - step : state->floor;
        state->good_frames = 0;
        return;
    }
    if (state->pressure)
        --state->pressure;
    if (state->pressure || state->average >= state->budget * 9 / 10) {
        state->good_frames = 0;
        return;
    }
    if (++state->good_frames >= 60) {
        if (state->quality < state->ceiling)
            ++state->quality;
        state->good_frames = 0;
    }
}
