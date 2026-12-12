#pragma once

#include "frame-ring.h"

#ifdef __cplusplus
extern "C" {
#endif

struct frame_ring *shared_capture_open(const char *path, int width, int height);
struct frame_ring *shared_capture_open_fd(int fd);
void shared_capture_close(struct frame_ring *);
void shared_capture_copy_plane(uint8_t *dst, int width, int height, const uint8_t *src, int stride);
struct frame_slot *shared_capture_claim(struct frame_ring *, uint32_t *sequence);
void shared_capture_publish(struct frame_ring *, struct frame_slot *, uint32_t sequence, uint64_t capture_us);
void shared_capture_submit(struct frame_ring *, int width, int height,
                           const uint8_t *y, const uint8_t *uv, int y_stride, int uv_stride);

#ifdef __cplusplus
}
#endif
