#pragma once

#include <stdint.h>

typedef struct tile_sender tile_sender;

// Base quality is the JPEG quality of changed tiles. With a nonzero
// target_mbps it is a ceiling: the sender lowers the quality of changed
// tiles when the average payload rate exceeds the target or when single
// updates grow large enough to add latency, and raises it again slowly.
// Refined still tiles keep their quality. WOSCAP_TILE_* environment
// variables override the other parameters.
tile_sender *tile_sender_start(const char *address, int port, int width, int height, int quality,
                               int target_mbps);
void tile_sender_submit(tile_sender *, const uint8_t *y, const uint8_t *uv, int y_stride, int uv_stride, uint64_t capture_us);
void tile_sender_stop(tile_sender *);
