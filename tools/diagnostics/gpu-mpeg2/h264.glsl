#version 450
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#extension GL_EXT_shader_explicit_arithmetic_types_int16 : require
#extension GL_KHR_shader_subgroup_arithmetic : require
#extension GL_KHR_shader_subgroup_shuffle : require
// H.264 inter prediction, 4x4 transform, quantization and reconstruction. The
// reconstruction must match a decoder exactly. Macroblocks without a motion
// match are predicted from a flat grey (128) long-term reference picture.
// Each workgroup of 16 must fit in one subgroup.
//   CHROMA 0: a workgroup is one macroblock, an invocation one 4x4 luma block.
//   CHROMA 1: a workgroup is two macroblocks; invocation bits 0-1 select the 4x4
//             block, bit 2 Cb or Cr, bit 3 the macroblock. The reference stores
//             Cb above Cr.
//   CHROMA 2: luma and chroma of intra-predicted macroblocks, after the others. They
//             depend on their left and top neighbours, so they run in PASSES passes.
#define I i16vec4
#define F float16_t
#if CHROMA
layout(local_size_x = 16) in;
#else
layout(local_size_x = 4, local_size_y = 4) in;
#endif
layout(constant_id = 0) const int DECIMATE = 1;
const int INTRA = 0x7fff7ff8;  // plus 0, 1 or 2: vertical, horizontal or DC prediction
// SLICES must match gpu-encoder.h. Slice i starts at macroblock row i * 68 / SLICES, as
// in encoder_finish; prediction never crosses into the slice above.
const int SLICES = 6;
bool slice_top(int y) { return y == 0 || ((y + 1) * SLICES - 1) / MB_H != (y * SLICES - 1) / MB_H; }
bool is_intra(int v) { return (v & ~3) == INTRA; }
#if CHROMA == 2
layout(constant_id = 1) const int PASSES = 8;
layout(binding = 0) uniform mediump sampler2D cur;
layout(binding = 1) uniform mediump sampler2D cur_chroma;
layout(binding = 2, std430) readonly buffer Vectors { int vectors[]; };
layout(binding = 3, std430) buffer Plane { uint plane[]; };
layout(binding = 4, std430) writeonly buffer Levels { uvec4 levels[]; };
layout(binding = 5, std430) buffer Masks { uint masks[]; };
layout(binding = 6, std430) buffer Chroma { uint chroma[]; };
layout(push_constant) uniform Push {
    int order; int chroma_pitch; int pitch; int base;
    vec4 scale; ivec4 dequant; vec4 chroma_scale; ivec4 chroma_dequant;
} push;
#else
layout(binding = 0) uniform mediump sampler2D cur;
#if CHROMA == 0
layout(binding = 1) uniform mediump sampler2D ref;
#else
layout(binding = 1) uniform sampler2D ref;
#endif
layout(binding = 2, std430) readonly buffer Vectors { int vectors[]; };
layout(binding = 3, std430) writeonly buffer Plane { uint plane[]; };
// Levels in zigzag order. Only blocks flagged in masks are written.
layout(binding = 4, std430) writeonly buffer Levels { uvec4 levels[]; };
layout(binding = 5, std430) writeonly buffer Masks { uint masks[]; };
// Factors for coefficient positions (even, even), (odd, odd) and mixed.
layout(push_constant) uniform Push {
    int force_intra; int qscale; int pitch; int base;
    vec4 scale; ivec4 dequant;
} push;
#endif

void transpose4(inout I a[4])
{
    const I b = a[0], c = a[1], d = a[2], e = a[3];
    a[0] = I(b.x, c.x, d.x, e.x);
    a[1] = I(b.y, c.y, d.y, e.y);
    a[2] = I(b.z, c.z, d.z, e.z);
    a[3] = I(b.w, c.w, d.w, e.w);
}

void forward4(inout I a[4])
{
    const I s0 = a[0] + a[3], s1 = a[1] + a[2], d0 = a[0] - a[3], d1 = a[1] - a[2];
    a[0] = s0 + s1;
    a[1] = d0 + d0 + d1;
    a[2] = s0 - s1;
    a[3] = d0 - d1 - d1;
}

void inverse4(inout I a[4])
{
    const I e0 = a[0] + a[2], e1 = a[0] - a[2];
    const I e2 = (a[1] >> I(1)) - a[3], e3 = a[1] + (a[3] >> I(1));
    a[0] = e0 + e3;
    a[1] = e1 + e2;
    a[2] = e1 - e2;
    a[3] = e0 - e3;
}

I quantize_row(I r, F rounding, f16vec4 scale)
{
    const I level = I(min(floor(f16vec4(abs(r)) * scale + rounding), f16vec4(127)));
    return mix(level, -level, lessThan(r, I(0)));
}

// r is indexed by horizontal frequency; components are vertical frequencies.
void quantize(inout I r[4], F rounding, vec4 factors)
{
    const f16vec3 s = f16vec3(factors.xyz);
    r[0] = quantize_row(r[0], rounding, s.xzxz);
    r[1] = quantize_row(r[1], rounding, s.zyzy);
    r[2] = quantize_row(r[2], rounding, s.xzxz);
    r[3] = quantize_row(r[3], rounding, s.zyzy);
}

void dequantize(inout I r[4], ivec4 factors)
{
    const i16vec3 d = i16vec3(factors.xyz);
    r[0] *= d.xzxz;
    r[1] *= d.zyzy;
    r[2] *= d.xzxz;
    r[3] *= d.zyzy;
}

uint pack(I v) { return packSnorm4x8(vec4(v) / 127.0); }

uvec4 zigzag(I c[4])
{
    return uvec4(pack(I(c[0].x, c[1].x, c[0].y, c[0].z)), pack(I(c[1].y, c[2].x, c[3].x, c[2].y)),
                 pack(I(c[1].z, c[0].w, c[1].w, c[2].z)), pack(I(c[3].y, c[3].z, c[2].w, c[3].w)));
}

// Map the four frequency columns to bits in the same order as zigzag().
uint positions(I c[4])
{
    const u16vec4 a = mix(u16vec4(0), u16vec4(1, 4, 8, 512), notEqual(c[0], I(0)));
    const u16vec4 b = mix(u16vec4(0), u16vec4(2, 16, 256, 1024), notEqual(c[1], I(0)));
    const u16vec4 d = mix(u16vec4(0), u16vec4(32, 128, 2048, 16384), notEqual(c[2], I(0)));
    const u16vec4 e = mix(u16vec4(0), u16vec4(64, 4096, 8192, 32768), notEqual(c[3], I(0)));
    const u16vec4 set = a | b | d | e;
    return uint(set.x | set.y | set.z | set.w);
}

// How much a block's levels are worth, as in x264: 9 for anything above 1, less
// for a lone 1 the more zeros come before it.
int worth(I c[4], uint set)
{
    const I large = max(max(abs(c[0]), abs(c[1])), max(abs(c[2]), abs(c[3])));
    if (max(max(large.x, large.y), max(large.z, large.w)) > int16_t(1))
        return 9;
    int score = 0;
    while (set != 0u && score < 9) {
        const int last = findMSB(set);
        set &= ~(1u << last);
        const int zeros = last - findMSB(set) - 1;  // findMSB(0) is -1
        score += zeros == 0 ? 3 : zeros < 3 ? 2 : zeros < 6 ? 1 : 0;
    }
    return score;
}

I rebuild_row(I p, I r)
{
    return clamp(p + ((r + I(32)) >> I(6)), I(0), I(255));
}

void add_residual(inout I p[4], I r[4])
{
    p[0] = rebuild_row(p[0], r[0]);
    p[1] = rebuild_row(p[1], r[1]);
    p[2] = rebuild_row(p[2], r[2]);
    p[3] = rebuild_row(p[3], r[3]);
}

uint pack_pixels(I p)
{
    const uvec4 b = uvec4(p);
    return b.x | (b.y << 8) | (b.z << 16) | (b.w << 24);
}

I unpack_pixels(uint p) { return I((uvec4(p) >> uvec4(0, 8, 16, 24)) & 255u); }

#if CHROMA == 1
int select_dc2(ivec4 q, int id)
{
    const ivec2 pair = (id & 2) == 0 ? q.xy : q.zw;
    return (id & 1) == 0 ? pair.x : pair.y;
}

int inverse_dc2(ivec4 q, int id)
{
    const ivec2 pair = (id & 1) == 0 ? q.xz + q.yw : q.xz - q.yw;
    return (id & 2) == 0 ? pair.x + pair.y : pair.x - pair.y;
}
#elif CHROMA == 2
int hadamard_dc2(int v, int id)
{
    int other = subgroupShuffleXor(v, 1u);
    v = (id & 1) != 0 ? other - v : v + other;
    other = subgroupShuffleXor(v, 2u);
    return (id & 2) != 0 ? other - v : v + other;
}
#endif

// A gather returns unfiltered 8-bit UNORM texels. FP16 conversion error
// stays below half a byte after scaling, so rounding recovers each texel.
#define PIXELS(v) I(f16vec4(v) * F(255) + F(0.5))

#if CHROMA == 0
const vec2 CUR_SCALE = 1.0 / vec2(WIDTH, HEIGHT), REF_SCALE = 1.0 / vec2(WIDTH, PADDED);

// 2x2 pixels with their top left at p: components x to w are bottom left,
// bottom right, top right, top left.
#define G(p) PIXELS(textureGather(ref, (vec2(p) + 1.0) * REF_SCALE))

// Unrounded 6-tap filter for pixels 0-3 of two rows.
void filter_rows(ivec2 p, out I top, out I bottom)
{
    const I a = G(p - ivec2(2, 0)), b = G(p), c = G(p + ivec2(2, 0)), d = G(p + ivec2(4, 0)), e = G(p + ivec2(6, 0));
    top = I(a.w, a.z, b.w, b.z) + I(c.z, d.w, d.z, e.w) - int16_t(5) * (I(a.z, b.w, b.z, c.w) + I(c.w, c.z, d.w, d.z))
        + int16_t(20) * (I(b.w, b.z, c.w, c.z) + I(b.z, c.w, c.z, d.w));
    bottom = I(a.x, a.y, b.x, b.y) + I(c.y, d.x, d.y, e.x) - int16_t(5) * (I(a.y, b.x, b.y, c.x) + I(c.x, c.y, d.x, d.y))
        + int16_t(20) * (I(b.x, b.y, c.x, c.y) + I(b.y, c.x, c.y, d.x));
}

void load_rows(ivec2 p, out I top, out I bottom)
{
    const I a = G(p), b = G(p + ivec2(2, 0));
    top = I(a.wz, b.wz);
    bottom = I(a.xy, b.xy);
}

I vertical(I a, I b, I c, I d, I e, I f, int shift, int rounding)
{
    // Horizontal intermediates are in [-2550, 10710], so pair sums fit in
    // signed 16 bits. Widen before the vertical multiply.
    const ivec4 sum = ivec4(a + f) - 5 * ivec4(b + e) + 20 * ivec4(c + d);
    return I(clamp((sum + rounding) >> shift, 0, 255));
}

void prediction_rows(ivec2 at, bool fx, out I a, out I b)
{
    if (fx)
        filter_rows(at, a, b);
    else
        load_rows(at, a, b);
}

uvec4 predict(ivec2 pixel, ivec2 mv)
{
    const ivec2 at = pixel + (mv >> 1);
    const bool fx = (mv.x & 1) != 0, fy = (mv.y & 1) != 0;
    I a, b, c, d;
    if (!fy) {
        prediction_rows(at, fx, a, b);
        prediction_rows(at + ivec2(0, 2), fx, c, d);
        if (fx) {
            a = clamp((a + I(16)) >> I(5), I(0), I(255));
            b = clamp((b + I(16)) >> I(5), I(0), I(255));
            c = clamp((c + I(16)) >> I(5), I(0), I(255));
            d = clamp((d + I(16)) >> I(5), I(0), I(255));
        }
        return uvec4(pack_pixels(a), pack_pixels(b), pack_pixels(c), pack_pixels(d));
    }

    // Prime the six-row window, then produce two rows per new gather pair.
    // At y = 4, a through f hold rows -2 through 3.
    const int shift = fx ? 10 : 5, rounding = fx ? 512 : 16;
    a = b = c = d = I(0);
    I e = I(0), f = I(0);
    uvec4 result = uvec4(0);
    for (int y = -2; y <= 6; y += 2) {
        I g, h;
        prediction_rows(at + ivec2(0, y), fx, g, h);
        if (y >= 4) {
            const I top = vertical(a, b, c, d, e, f, shift, rounding);
            const I bottom = vertical(b, c, d, e, f, g, shift, rounding);
            result = uvec4(result.zw, pack_pixels(top), pack_pixels(bottom));
        }
        a = c;
        b = d;
        c = e;
        d = f;
        e = g;
        f = h;
    }
    return result;
}

void main()
{
    const ivec2 block = ivec2(gl_GlobalInvocationID.xy), pixel = block * 4, mb = ivec2(gl_WorkGroupID.xy);
    const int index = mb.y * MB_W + mb.x, v = vectors[index];
    if (is_intra(v))
        return;
    const bool inter = v != 0x7fff7fff;
    uvec4 p = inter ? predict(pixel, ivec2((v << 16) >> 16, v >> 16)) : uvec4(0x80808080u);

    const vec2 at = vec2(pixel) + 1.0;
    const I a = PIXELS(textureGather(cur, at * CUR_SCALE)), b = PIXELS(textureGather(cur, (at + vec2(2, 0)) * CUR_SCALE));
    const I c = PIXELS(textureGather(cur, (at + vec2(0, 2)) * CUR_SCALE));
    const I d = PIXELS(textureGather(cur, (at + vec2(2, 2)) * CUR_SCALE));
    I r[4];
    r[0] = I(a.wz, b.wz) - unpack_pixels(p.x);
    r[1] = I(a.xy, b.xy) - unpack_pixels(p.y);
    r[2] = I(c.wz, d.wz) - unpack_pixels(p.z);
    r[3] = I(c.xy, d.xy) - unpack_pixels(p.w);
    forward4(r);
    transpose4(r);
    forward4(r);
    quantize(r, inter ? F(0.166667) : F(0.333333), push.scale);
    const I any_level = r[0] | r[1] | r[2] | r[3];
    bool coded = any_level != I(0);
    // Drop scattered small levels: they cost more bits than they improve.
    if (DECIMATE != 0 && inter) {
        const int score = coded ? worth(r, positions(r)) : 0, part = (block.x >> 1 & 1) + (block.y & 2);
        // Four scores of at most 9 per partition fit in each 6-bit field.
        const uint sums = subgroupAdd(uint(score) << (6 * part));
        const uvec4 scores = (uvec4(sums) >> uvec4(0, 6, 12, 18)) & 63u;
        const uvec4 kept = uvec4(greaterThanEqual(scores, uvec4(4))) * scores;
        coded = coded && ((sums >> (6 * part)) & 63u) >= 4u && kept.x + kept.y + kept.z + kept.w >= 6u;
    }
    if (coded) {
        levels[block.y * (WIDTH / 4) + block.x] = zigzag(r);
        dequantize(r, push.dequant);
        inverse4(r);
        transpose4(r);
        inverse4(r);
        p.x = pack_pixels(rebuild_row(unpack_pixels(p.x), r[0]));
        p.y = pack_pixels(rebuild_row(unpack_pixels(p.y), r[1]));
        p.z = pack_pixels(rebuild_row(unpack_pixels(p.z), r[2]));
        p.w = pack_pixels(rebuild_row(unpack_pixels(p.w), r[3]));
    }
    const int dst = pixel.y * push.pitch + pixel.x;
    plane[dst >> 2] = p.x;
    plane[(dst + push.pitch) >> 2] = p.y;
    plane[(dst + 2 * push.pitch) >> 2] = p.z;
    plane[(dst + 3 * push.pitch) >> 2] = p.w;
    const uint mask = subgroupOr(coded ? 1u << gl_LocalInvocationIndex : 0u);
    if (gl_LocalInvocationIndex == 0)
        masks[index] = mask;
}

#elif CHROMA == 1
const vec2 CUR_SCALE = 1.0 / vec2(WIDTH / 2, HEIGHT / 2), REF_SCALE = 1.0 / vec2(WIDTH / 2, PADDED);
shared int dc[16];

void main()
{
    const int id = int(gl_LocalInvocationIndex), component = (id >> 2) & 1;
    const ivec2 offset = ivec2(id & 1, (id >> 1) & 1);
    const ivec2 mb = ivec2(gl_WorkGroupID.x * 2 + (id >> 3), gl_WorkGroupID.y);
    const ivec2 block = mb * 2 + offset, pixel = block * 4;
    const int v = vectors[mb.y * MB_W + mb.x];
    if (subgroupAnd(is_intra(v) ? 1 : 0) != 0) {
        if (id == 0)
            masks[MB_W * MB_H + mb.y * (MB_W / 2) + (mb.x >> 1)] = 0u;
        return;
    }
    const bool inter = v != 0x7fff7fff;
    I p[4];
    if (inter) {
        // Luma half pixels are chroma quarter pixels. Bilinear weights are
        // multiples of 1/16, so the small bias rounds exact halves up safely.
        const vec2 origin = vec2(pixel) + 0.25 * vec2((v << 16) >> 16, v >> 16) + 0.5;
#define S(dx, dy) textureLod(ref, vec2(origin.x + dx, clamp(origin.y + dy, 0.5, PADDED / 2 - 0.5) + float(PADDED / 2) * component) * REF_SCALE, 0).r
#define ROW(dy) I(vec4(S(0, dy), S(1, dy), S(2, dy), S(3, dy)) * 255.0 + 0.515625)
        p[0] = ROW(0);
        p[1] = ROW(1);
        p[2] = ROW(2);
        p[3] = ROW(3);
    } else {
        p[0] = p[1] = p[2] = p[3] = I(128);
    }

    const vec2 at = vec2(pixel) + 1.0;
    vec4 a, b, c, d;
    if (component == 0) {
        a = textureGather(cur, at * CUR_SCALE, 0);
        b = textureGather(cur, (at + vec2(2, 0)) * CUR_SCALE, 0);
        c = textureGather(cur, (at + vec2(0, 2)) * CUR_SCALE, 0);
        d = textureGather(cur, (at + vec2(2, 2)) * CUR_SCALE, 0);
    } else {
        a = textureGather(cur, at * CUR_SCALE, 1);
        b = textureGather(cur, (at + vec2(2, 0)) * CUR_SCALE, 1);
        c = textureGather(cur, (at + vec2(0, 2)) * CUR_SCALE, 1);
        d = textureGather(cur, (at + vec2(2, 2)) * CUR_SCALE, 1);
    }
    I r[4];
    r[0] = PIXELS(vec4(a.wz, b.wz)) - p[0];
    r[1] = PIXELS(vec4(a.xy, b.xy)) - p[1];
    r[2] = PIXELS(vec4(c.wz, d.wz)) - p[2];
    r[3] = PIXELS(vec4(c.xy, d.xy)) - p[3];
    forward4(r);
    transpose4(r);
    forward4(r);

    // The four DC coefficients of each component get a second 2x2 transform.
    dc[id] = int(r[0].x);
    barrier();
    const int first = id & 12;
    const ivec4 w = ivec4(dc[first], dc[first + 1], dc[first + 2], dc[first + 3]);
    const ivec4 y = ivec4(w.x + w.y + w.z + w.w, w.x - w.y + w.z - w.w, w.x + w.y - w.z - w.w, w.x - w.y - w.z + w.w);
    const F rounding = inter ? F(0.166667) : F(0.333333);
    const ivec4 q = ivec4(min(floor(vec4(abs(y)) * push.scale.x * 0.5 + float(rounding)), vec4(127))) * sign(y);
    const int rebuilt_dc = inverse_dc2(q, id);

    r[0].x = int16_t(0);
    quantize(r, rounding, push.scale);
    bool ac = (r[0] | r[1] | r[2] | r[3]) != I(0);
    if (DECIMATE != 0 && inter) {
        const int score = ac ? worth(r, positions(r) >> 1) : 0, part = id >> 2;
        const uint sums = subgroupAdd(uint(score) << (6 * part));
        if (((sums >> (6 * part)) & 63u) < 7u) {
            ac = false;
            r[0] = r[1] = r[2] = r[3] = I(0);
        }
    }
    const int own = select_dc2(q, id);
    if (ac || own != 0) {
        r[0].x = int16_t(own);
        levels[push.base + (block.y * (WIDTH / 8) + block.x) * 2 + component] = zigzag(r);
    }
    if (ac || rebuilt_dc != 0) {
        dequantize(r, push.dequant);
        r[0].x = int16_t((rebuilt_dc * push.dequant.x) >> 1);
        inverse4(r);
        transpose4(r);
        inverse4(r);
        add_residual(p, r);
    }
    const bool used = !is_intra(v);
    if (used) {
        const int dst = (pixel.y + component * (PADDED / 2)) * push.pitch + pixel.x;
        plane[dst >> 2] = pack_pixels(p[0]);
        plane[(dst + push.pitch) >> 2] = pack_pixels(p[1]);
        plane[(dst + 2 * push.pitch) >> 2] = pack_pixels(p[2]);
        plane[(dst + 3 * push.pitch) >> 2] = pack_pixels(p[3]);
    }
    // Per macroblock: bits 0-7 flag AC and bits 8-15 DC, Cb blocks first.
    const uint flags = used ? (ac ? 1u : 0u) | (own != 0 ? 256u : 0u) : 0u;
    const uint mask = subgroupOr(flags << ((id & 7) + (id >> 3) * 16));
    if (id == 0)
        masks[MB_W * MB_H + mb.y * (MB_W / 2) + (mb.x >> 1)] = mask;
}

#else
shared int dc[16];

I row(uint v) { return I(unpackUnorm4x8(v) * 255.0 + 0.5); }
#define LAST_BYTE(buffer, at) int16_t(buffer[(at) >> 2] >> 24)
int total(I v) { const ivec4 w = ivec4(v); return w.x + w.y + w.z + w.w; }

// 4x4 Hadamard transform of one value per invocation, which is a 16-point Walsh
// transform. In each direction index k holds H.264 frequency FREQUENCY(k), and the
// same function inverts it.
#define FREQUENCY(k) ((0x2130 >> ((k) * 4)) & 3)  // 0, 3, 1, 2
int hadamard(int v, int id)
{
    for (int bit = 1; bit < 16; bit <<= 1) {
        const int other = subgroupShuffleXor(v, uint(bit));
        v = (id & bit) != 0 ? other - v : v + other;
    }
    return v;
}

void rebuild(inout I p[4], inout I r[4])
{
    inverse4(r);
    transpose4(r);
    inverse4(r);
    add_residual(p, r);
}

void main()
{
    const int my = int(gl_WorkGroupID.y);
    const ivec2 mb = ivec2(((push.order - 2 * my) & (PASSES - 1)) + PASSES * int(gl_WorkGroupID.x), my);
    if (mb.x >= MB_W)
        return;
    const int index = mb.y * MB_W + mb.x, v = vectors[index];
    if (!is_intra(v))
        return;
    const int id = int(gl_LocalInvocationIndex), mode = v & 3;
    const bool left = mb.x > 0, above = !slice_top(mb.y);
    I p[4], r[4];
    {
        const ivec2 block = ivec2(id & 3, id >> 2), origin = mb * 16, pixel = origin + block * 4;
        I a = I(0), l = I(0);
        if (above)
            a = row(plane[((origin.y - 1) * push.pitch + pixel.x) >> 2]);
        if (left) {
            const int at = pixel.y * push.pitch + origin.x - 1;
            l = I(LAST_BYTE(plane, at), LAST_BYTE(plane, at + push.pitch), LAST_BYTE(plane, at + 2 * push.pitch),
                  LAST_BYTE(plane, at + 3 * push.pitch));
        }
        const int sum = subgroupAdd((block.y == 0 ? total(a) : 0) + (block.x == 0 ? total(l) : 0));
        const int16_t mean = int16_t(left && above ? (sum + 16) >> 5 : left || above ? (sum + 8) >> 4 : 128);
        p[0] = mode == 0 ? a : I(mode == 1 ? l.x : mean);
        p[1] = mode == 0 ? a : I(mode == 1 ? l.y : mean);
        p[2] = mode == 0 ? a : I(mode == 1 ? l.z : mean);
        p[3] = mode == 0 ? a : I(mode == 1 ? l.w : mean);
        const vec2 at = vec2(pixel) + 1.0, S = 1.0 / vec2(WIDTH, HEIGHT);
        const I e = PIXELS(textureGather(cur, at * S)), f = PIXELS(textureGather(cur, (at + vec2(2, 0)) * S));
        const I g = PIXELS(textureGather(cur, (at + vec2(0, 2)) * S)), h = PIXELS(textureGather(cur, (at + vec2(2, 2)) * S));
        r[0] = I(e.wz, f.wz) - p[0];
        r[1] = I(e.xy, f.xy) - p[1];
        r[2] = I(g.wz, h.wz) - p[2];
        r[3] = I(g.xy, h.xy) - p[3];
        forward4(r);
        transpose4(r);
        forward4(r);
        // The 16 DC coefficients get a second transform and are always sent.
        const int sum16 = hadamard(int(r[0].x), id);
        const int level = int(min(floor(float(abs(sum16)) * push.scale.x * 0.25 + 0.333333), 2000.0)) * sign(sum16);
        dc[FREQUENCY(id >> 2) * 4 + FREQUENCY(id & 3)] = level;
        barrier();
        if (id < 2) {
            const int k = id * 8;
            levels[MB_W * MB_H * 24 + index * 2 + id] = uvec4((dc[k] & 0xffff) | dc[k + 1] << 16, (dc[k + 2] & 0xffff) | dc[k + 3] << 16,
                                                       (dc[k + 4] & 0xffff) | dc[k + 5] << 16, (dc[k + 6] & 0xffff) | dc[k + 7] << 16);
        }
        const int rebuilt = hadamard(level, id);
        r[0].x = int16_t(0);
        quantize(r, F(0.333333), push.scale);
        const bool ac = (r[0] | r[1] | r[2] | r[3]) != I(0);
        if (ac)
            levels[(pixel.y >> 2) * (WIDTH / 4) + (pixel.x >> 2)] = zigzag(r);
        dequantize(r, push.dequant);
        r[0].x = int16_t((rebuilt * push.dequant.x + 2) >> 2);
        rebuild(p, r);
        const int dst = pixel.y * push.pitch + pixel.x;
        plane[dst >> 2] = pack_pixels(p[0]);
        plane[(dst + push.pitch) >> 2] = pack_pixels(p[1]);
        plane[(dst + 2 * push.pitch) >> 2] = pack_pixels(p[2]);
        plane[(dst + 3 * push.pitch) >> 2] = pack_pixels(p[3]);
        const uint mask = subgroupOr(ac ? 1u << id : 0u);
        if (id == 0)
            masks[index] = mask;
    }
    barrier();
    {
        // Invocations 8-15 repeat the work of 0-7 without writing.
        const int component = (id >> 2) & 1;
        const ivec2 block = ivec2(id & 1, (id >> 1) & 1), origin = mb * 8, pixel = origin + block * 4;
        const int offset = component * (PADDED / 2) * push.chroma_pitch;
        I a = I(0), l = I(0);
        if (above)
            a = row(chroma[(offset + (origin.y - 1) * push.chroma_pitch + pixel.x) >> 2]);
        if (left) {
            const int at = offset + pixel.y * push.chroma_pitch + origin.x - 1;
            l = I(LAST_BYTE(chroma, at), LAST_BYTE(chroma, at + push.chroma_pitch), LAST_BYTE(chroma, at + 2 * push.chroma_pitch),
                  LAST_BYTE(chroma, at + 3 * push.chroma_pitch));
        }
        // Off-diagonal blocks use only their nearer edge when they have it.
        const bool use_above = above && (block.x >= block.y || !left), use_left = left && (block.y >= block.x || !above);
        const int sum = (use_above ? total(a) : 0) + (use_left ? total(l) : 0);
        const int16_t mean = int16_t(use_above && use_left ? (sum + 4) >> 3 : use_above || use_left ? (sum + 2) >> 2 : 128);
        p[0] = mode == 0 ? a : I(mode == 1 ? l.x : mean);
        p[1] = mode == 0 ? a : I(mode == 1 ? l.y : mean);
        p[2] = mode == 0 ? a : I(mode == 1 ? l.z : mean);
        p[3] = mode == 0 ? a : I(mode == 1 ? l.w : mean);
        const vec2 at = vec2(pixel) + 1.0, S = 1.0 / vec2(WIDTH / 2, HEIGHT / 2);
        const vec4 e0 = textureGather(cur_chroma, at * S, 0), e1 = textureGather(cur_chroma, at * S, 1);
        const vec4 f0 = textureGather(cur_chroma, (at + vec2(2, 0)) * S, 0), f1 = textureGather(cur_chroma, (at + vec2(2, 0)) * S, 1);
        const vec4 g0 = textureGather(cur_chroma, (at + vec2(0, 2)) * S, 0), g1 = textureGather(cur_chroma, (at + vec2(0, 2)) * S, 1);
        const vec4 h0 = textureGather(cur_chroma, (at + vec2(2, 2)) * S, 0), h1 = textureGather(cur_chroma, (at + vec2(2, 2)) * S, 1);
        const I e = PIXELS(component == 0 ? e0 : e1), f = PIXELS(component == 0 ? f0 : f1);
        const I g = PIXELS(component == 0 ? g0 : g1), h = PIXELS(component == 0 ? h0 : h1);
        r[0] = I(e.wz, f.wz) - p[0];
        r[1] = I(e.xy, f.xy) - p[1];
        r[2] = I(g.wz, h.wz) - p[2];
        r[3] = I(g.xy, h.xy) - p[3];
        forward4(r);
        transpose4(r);
        forward4(r);
        const int transformed_dc = hadamard_dc2(int(r[0].x), id);
        const float magnitude = float(abs(transformed_dc)) * push.chroma_scale.x * 0.5;
        const int own = int(min(floor(magnitude + 0.333333), 127.0)) * sign(transformed_dc);
        const int rebuilt_dc = hadamard_dc2(own, id);
        r[0].x = int16_t(0);
        quantize(r, F(0.333333), push.chroma_scale);
        const bool ac = (r[0] | r[1] | r[2] | r[3]) != I(0);
        const uint flags = (ac ? 1u : 0u) | (own != 0 ? 256u : 0u);
        const uint mask = subgroupOr(flags << (id & 7));
        if (id == 0)
            atomicOr(masks[MB_W * MB_H + mb.y * (MB_W / 2) + (mb.x >> 1)], mask << ((mb.x & 1) * 16));
        if (id < 8 && flags != 0u) {
            r[0].x = int16_t(own);
            levels[push.base + ((pixel.y >> 2) * (WIDTH / 8) + (pixel.x >> 2)) * 2 + component] = zigzag(r);
        }
        dequantize(r, push.chroma_dequant);
        r[0].x = int16_t((rebuilt_dc * push.chroma_dequant.x) >> 1);
        rebuild(p, r);
        if (id < 8) {
            const int dst = offset + pixel.y * push.chroma_pitch + pixel.x;
            chroma[dst >> 2] = pack_pixels(p[0]);
            chroma[(dst + push.chroma_pitch) >> 2] = pack_pixels(p[1]);
            chroma[(dst + 2 * push.chroma_pitch) >> 2] = pack_pixels(p[2]);
            chroma[(dst + 3 * push.chroma_pitch) >> 2] = pack_pixels(p[3]);
        }
    }
}
#endif
