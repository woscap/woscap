// NEON versions of FFmpeg 7.1's C MPEG-2 quantizer, coefficient permutation
// and inter dequantizer. Output matches the C code exactly.
// Included by patch-ffmpeg.py into mpegvideo_enc.c and mpegvideo.c.
#pragma once
#include <arm_neon.h>
#include <stdint.h>

// Zigzag position plus one, for each raster coefficient.
static const uint8_t neon_zigzag_rank[64] = {
     1,  2,  6,  7, 15, 16, 28, 29,  3,  5,  8, 14, 17, 27, 30, 43,
     4,  9, 13, 18, 26, 31, 42, 44, 10, 12, 19, 25, 32, 41, 45, 54,
    11, 20, 24, 33, 40, 46, 53, 55, 21, 23, 34, 39, 47, 52, 56, 61,
    22, 35, 38, 48, 51, 57, 60, 62, 36, 37, 49, 50, 58, 59, 63, 64,
};

// Returns the last nonzero zigzag position, or -1; *max_out is the OR of all levels.
static inline int neon_quantize(int16_t *block, const int *qmat, int bias, int shift, int *max_out)
{
    const int32x4_t vbias = vdupq_n_s32(bias), vshift = vdupq_n_s32(-shift), zero = vdupq_n_s32(0);
    int32x4_t all = zero;
    uint8x16_t last = vdupq_n_u8(0);
    for (int i = 0; i < 64; i += 16) {
        int16x8_t out[2];
        for (int k = 0; k < 2; ++k) {
            const int16x8_t b = vld1q_s16(block + i + 8 * k);
            const int32x4_t lo = vmulq_s32(vmovl_s16(vget_low_s16(b)), vld1q_s32(qmat + i + 8 * k));
            const int32x4_t hi = vmulq_s32(vmovl_high_s16(b), vld1q_s32(qmat + i + 8 * k + 4));
            const int32x4_t a = vshlq_s32(vmaxq_s32(vaddq_s32(vabsq_s32(lo), vbias), zero), vshift);
            const int32x4_t c = vshlq_s32(vmaxq_s32(vaddq_s32(vabsq_s32(hi), vbias), zero), vshift);
            const int16x8_t sign = vshrq_n_s16(b, 15), level = vmovn_high_s32(vmovn_s32(a), c);
            all = vorrq_s32(all, vorrq_s32(a, c));
            out[k] = vsubq_s16(veorq_s16(level, sign), sign);
            vst1q_s16(block + i + 8 * k, out[k]);
        }
        const uint8x16_t set = vmovn_high_u16(vmovn_u16(vtstq_s16(out[0], out[0])), vtstq_s16(out[1], out[1]));
        last = vmaxq_u8(last, vandq_u8(set, vld1q_u8(neon_zigzag_rank + i)));
    }
    const int32x2_t folded = vorr_s32(vget_low_s32(all), vget_high_s32(all));
    *max_out = vget_lane_s32(folded, 0) | vget_lane_s32(folded, 1);
    return vmaxvq_u8(last) - 1;
}

// FF_IDCT_PERM_PARTTRANS: transpose each 4x4 quadrant.
static inline void neon_permute(int16_t *block)
{
    for (int i = 0; i < 64; i += 32) {
        const int16x8_t a = vld1q_s16(block + i), b = vld1q_s16(block + i + 8);
        const int16x8_t c = vld1q_s16(block + i + 16), d = vld1q_s16(block + i + 24);
        const int32x4_t e = vreinterpretq_s32_s16(vtrn1q_s16(a, b)), f = vreinterpretq_s32_s16(vtrn2q_s16(a, b));
        const int32x4_t g = vreinterpretq_s32_s16(vtrn1q_s16(c, d)), h = vreinterpretq_s32_s16(vtrn2q_s16(c, d));
        vst1q_s16(block + i, vreinterpretq_s16_s32(vtrn1q_s32(e, g)));
        vst1q_s16(block + i + 8, vreinterpretq_s16_s32(vtrn1q_s32(f, h)));
        vst1q_s16(block + i + 16, vreinterpretq_s16_s32(vtrn2q_s32(e, g)));
        vst1q_s16(block + i + 24, vreinterpretq_s16_s32(vtrn2q_s32(f, h)));
    }
}

// Coefficients after the last nonzero one must already be zero.
static inline void neon_unquantize_inter(int16_t *block, const uint16_t *matrix, int qscale)
{
    int16x8_t parity = vdupq_n_s16(0);
    for (int i = 0; i < 64; i += 8) {
        const int16x8_t b = vld1q_s16(block + i), sign = vshrq_n_s16(b, 15);
        const uint16x8_t coded = vtstq_s16(b, b);
        const uint16x8_t twice = vreinterpretq_u16_s16(vaddq_s16(vshlq_n_s16(vabsq_s16(b), 1), vdupq_n_s16(1)));
        const uint16x8_t scale = vmulq_n_u16(vld1q_u16(matrix + i), (uint16_t)qscale);
        const uint32x4_t lo = vshrq_n_u32(vmull_u16(vget_low_u16(twice), vget_low_u16(scale)), 5);
        const uint32x4_t hi = vshrq_n_u32(vmull_high_u16(twice, scale), 5);
        int16x8_t level = vreinterpretq_s16_u16(vandq_u16(vmovn_high_u32(vmovn_u32(lo), hi), coded));
        level = vsubq_s16(veorq_s16(level, sign), sign);
        parity = veorq_s16(parity, level);
        vst1q_s16(block + i, level);
    }
    const int16x4_t half = veor_s16(vget_low_s16(parity), vget_high_s16(parity));
    const uint64_t bits = vget_lane_u64(vreinterpret_u64_s16(half), 0);
    const unsigned odd = (unsigned)(bits ^ bits >> 16 ^ bits >> 32 ^ bits >> 48) & 1;
    block[63] ^= (int16_t)(odd ^ 1);
}
