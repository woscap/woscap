#pragma once

#include <arm_neon.h>
#include <cstdint>

namespace tv_capture {
namespace detail {

inline uint16x8_t weight(uint8x8_t outer, uint8x8_t middle)
{
    return vaddw_u8(vshll_n_u8(outer, 1), middle);
}

inline uint8x8_t average(uint16x8_t outer, uint16x8_t middle)
{
    const auto sum = vaddq_u16(vshlq_n_u16(outer, 1), middle);
    const auto rounded = vreinterpretq_s16_u16(vaddq_u16(sum, vdupq_n_u16(4)));
    // The weighted sum is at most 2295. This gives floor((sum + 4) / 9).
    return vmovn_u16(vreinterpretq_u16_s16(vqdmulhq_n_s16(rounded, 3641)));
}

template<class Sample>
inline uint8x8x3_t load_triplets(const Sample* row);

template<>
inline uint8x8x3_t load_triplets(const uint8_t* row)
{
    return vld3_u8(row);
}

template<>
inline uint8x8x3_t load_triplets(const uint16_t* row)
{
    // Each 16-bit sample holds one UV pair, so U and V stay separate.
    const auto pairs = vld3_u16(row);
    return {{vreinterpret_u8_u16(pairs.val[0]), vreinterpret_u8_u16(pairs.val[1]),
             vreinterpret_u8_u16(pairs.val[2])}};
}

inline void store_pairs(uint8_t* row, uint8x8_t left, uint8x8_t right)
{
    vst2_u8(row, {{left, right}});
}

inline void store_pairs(uint16_t* row, uint8x8_t left, uint8x8_t right)
{
    vst2_u16(row, {{vreinterpret_u16_u8(left), vreinterpret_u16_u8(right)}});
}

template<class Sample>
void scale_plane(const uint8_t* source, int source_stride, uint8_t* output,
                 int output_stride, int source_rows)
{
    constexpr int samples_per_vector = 8 / sizeof(Sample);
    constexpr int width = 3840 / sizeof(Sample);
    for (int y = 0; y < source_rows; y += 3) {
        const auto* top = reinterpret_cast<const Sample*>(source + y * source_stride);
        const auto* middle = reinterpret_cast<const Sample*>(source + (y + 1) * source_stride);
        const auto* bottom = reinterpret_cast<const Sample*>(source + (y + 2) * source_stride);
        auto* upper = reinterpret_cast<Sample*>(output + (y / 3 * 2) * output_stride);
        auto* lower = reinterpret_cast<Sample*>(output + (y / 3 * 2 + 1) * output_stride);
        for (int x = 0, dest = 0; x < width; x += 3 * samples_per_vector, dest += 2 * samples_per_vector) {
            const auto a = load_triplets(top + x);
            const auto b = load_triplets(middle + x);
            const auto c = load_triplets(bottom + x);
            const auto upper_middle = weight(a.val[1], b.val[1]);
            const auto lower_middle = weight(c.val[1], b.val[1]);
            store_pairs(upper + dest, average(weight(a.val[0], b.val[0]), upper_middle),
                        average(weight(a.val[2], b.val[2]), upper_middle));
            store_pairs(lower + dest, average(weight(c.val[0], b.val[0]), lower_middle),
                        average(weight(c.val[2], b.val[2]), lower_middle));
        }
    }
}

} // namespace detail

// Scale 3840x2160 NV12 to 2560x1440 with a 3:2 area filter. UV rows and
// strides must be 2-byte aligned. All strides are in bytes.
inline void scale_nv12_4k_to_1440p(const uint8_t* y, const uint8_t* uv, int source_stride,
                                   uint8_t* output_y, uint8_t* output_uv, int output_stride)
{
    detail::scale_plane<uint8_t>(y, source_stride, output_y, output_stride, 2160);
    detail::scale_plane<uint16_t>(uv, source_stride, output_uv, output_stride, 1080);
}

} // namespace tv_capture
