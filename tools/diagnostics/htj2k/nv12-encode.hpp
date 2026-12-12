#pragma once

#include "encoder.hpp"
#include <algorithm>

inline void encode_nv12(open_htj2k::openhtj2k_encoder& encoder, const uint8_t* y_plane,
                        const uint8_t* uv_plane, uint32_t width, size_t y_stride, size_t uv_stride)
{
    encoder.invoke_line_based_stream([&](uint32_t y, int32_t** rows, uint16_t) {
        const auto* luma = y_plane + size_t{y} * y_stride;
        const auto* chroma = uv_plane + size_t{y / 2} * uv_stride;
        std::copy_n(luma, width, rows[0]);
        for (uint32_t x = 0; x < width / 2; ++x) {
            rows[1][x] = chroma[2 * x];
            rows[2][x] = chroma[2 * x + 1];
        }
    });
}
