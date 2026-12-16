#pragma once

#include <stdint.h>

typedef struct direct_mjpeg direct_mjpeg;

direct_mjpeg *direct_mjpeg_start(const char *address, int port, int width, int height, int quality, int fps);
void direct_mjpeg_submit(direct_mjpeg *, int width, int height, const uint8_t *y, const uint8_t *uv,
                         int y_stride, int uv_stride);
void direct_mjpeg_submit_captured(direct_mjpeg *, int width, int height, const uint8_t *y, const uint8_t *uv,
                                  int y_stride, int uv_stride, uint64_t capture_us);
void direct_mjpeg_stop(direct_mjpeg *);
