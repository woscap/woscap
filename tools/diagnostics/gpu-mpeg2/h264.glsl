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
bool slice_top(int y) { return y == 0 || ((y + 1) * SLICES - 1) / 68 != (y * SLICES - 1) / 68; }
bool is_intra(int v) { return (v & ~3) == INTRA; }
#if CHROMA == 2
layout(constant_id = 1) const int PASSES = 8;
layout(binding = 0) uniform sampler2D cur;
layout(binding = 1) uniform sampler2D cur_chroma;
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
layout(binding = 0) uniform sampler2D cur;
layout(binding = 1) uniform sampler2D ref;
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

// r is indexed by horizontal frequency; components are vertical frequencies.
void quantize(inout I r[4], F rounding, vec4 factors)
{
    const f16vec3 s = f16vec3(factors.xyz);
    for (int u = 0; u < 4; ++u) {
        const f16vec4 scale = (u & 1) == 0 ? s.xzxz : s.zyzy;
        r[u] = I(min(floor(f16vec4(abs(r[u])) * scale + rounding), f16vec4(127))) * sign(r[u]);
    }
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

// Bit i is set when zigzag position i holds a nonzero level.
uint positions(I c[4])
{
    const bvec4 a = notEqual(I(c[0].x, c[1].x, c[0].y, c[0].z), I(0)), b = notEqual(I(c[1].y, c[2].x, c[3].x, c[2].y), I(0));
    const bvec4 d = notEqual(I(c[1].z, c[0].w, c[1].w, c[2].z), I(0)), e = notEqual(I(c[3].y, c[3].z, c[2].w, c[3].w), I(0));
    const vec4 w = vec4(1, 2, 4, 8);
    return uint(dot(vec4(a), w) + 16.0 * dot(vec4(b), w) + 256.0 * dot(vec4(d), w) + 4096.0 * dot(vec4(e), w));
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

#define PIXELS(v) I((v) * 255.0 + 0.5)

#if CHROMA == 0
const vec2 CUR_SCALE = 1.0 / vec2(1920, 1080), REF_SCALE = 1.0 / vec2(1920, 1088);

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

I vertical(I a, I b, I c, I d, I e, I f)
{
    return clamp((a + f - int16_t(5) * (b + e) + int16_t(20) * (c + d) + I(16)) >> I(5), I(0), I(255));
}

I vertical_wide(I a, I b, I c, I d, I e, I f)
{
    const ivec4 sum = ivec4(a) + ivec4(f) - 5 * (ivec4(b) + ivec4(e)) + 20 * (ivec4(c) + ivec4(d));
    return I(clamp((sum + 512) >> 10, 0, 255));
}

void predict(ivec2 pixel, ivec2 mv, out I p[4])
{
    const ivec2 at = pixel + (mv >> 1);
    const bool fx = (mv.x & 1) != 0, fy = (mv.y & 1) != 0;
    if (!fy) {
        if (!fx) {
            load_rows(at, p[0], p[1]);
            load_rows(at + ivec2(0, 2), p[2], p[3]);
        } else {
            filter_rows(at, p[0], p[1]);
            filter_rows(at + ivec2(0, 2), p[2], p[3]);
            for (int i = 0; i < 4; ++i)
                p[i] = clamp((p[i] + I(16)) >> I(5), I(0), I(255));
        }
    } else {
        I a, b, c, d, e, f, g, h, i, unused;
        if (!fx) {
            load_rows(at - ivec2(0, 2), a, b);
            load_rows(at, c, d);
            load_rows(at + ivec2(0, 2), e, f);
            load_rows(at + ivec2(0, 4), g, h);
            load_rows(at + ivec2(0, 6), i, unused);
            p[0] = vertical(a, b, c, d, e, f);
            p[1] = vertical(b, c, d, e, f, g);
            p[2] = vertical(c, d, e, f, g, h);
            p[3] = vertical(d, e, f, g, h, i);
        } else {
            filter_rows(at - ivec2(0, 2), a, b);
            filter_rows(at, c, d);
            filter_rows(at + ivec2(0, 2), e, f);
            filter_rows(at + ivec2(0, 4), g, h);
            filter_rows(at + ivec2(0, 6), i, unused);
            p[0] = vertical_wide(a, b, c, d, e, f);
            p[1] = vertical_wide(b, c, d, e, f, g);
            p[2] = vertical_wide(c, d, e, f, g, h);
            p[3] = vertical_wide(d, e, f, g, h, i);
        }
    }
}

void main()
{
    const ivec2 block = ivec2(gl_GlobalInvocationID.xy), pixel = block * 4, mb = ivec2(gl_WorkGroupID.xy);
    const int index = mb.y * 120 + mb.x, v = vectors[index];
    if (is_intra(v))
        return;
    const bool inter = v != 0x7fff7fff;
    I p[4];
    if (inter)
        predict(pixel, ivec2((v << 16) >> 16, v >> 16), p);
    else
        p[0] = p[1] = p[2] = p[3] = I(128);

    const vec2 at = vec2(pixel) + 1.0;
    const I a = PIXELS(textureGather(cur, at * CUR_SCALE)), b = PIXELS(textureGather(cur, (at + vec2(2, 0)) * CUR_SCALE));
    const I c = PIXELS(textureGather(cur, (at + vec2(0, 2)) * CUR_SCALE));
    const I d = PIXELS(textureGather(cur, (at + vec2(2, 2)) * CUR_SCALE));
    I r[4];
    r[0] = I(a.wz, b.wz) - p[0];
    r[1] = I(a.xy, b.xy) - p[1];
    r[2] = I(c.wz, d.wz) - p[2];
    r[3] = I(c.xy, d.xy) - p[3];
    forward4(r);
    transpose4(r);
    forward4(r);
    quantize(r, inter ? F(0.166667) : F(0.333333), push.scale);
    const I any_level = r[0] | r[1] | r[2] | r[3];
    bool coded = any_level != I(0);
    // Drop scattered small levels: they cost more bits than they improve.
    if (DECIMATE != 0 && inter) {
        const int score = coded ? worth(r, positions(r)) : 0, part = (block.x >> 1 & 1) + (block.y & 2);
        const ivec4 sums = subgroupAdd(ivec4(equal(ivec4(part), ivec4(0, 1, 2, 3))) * score);
        const ivec4 kept = ivec4(greaterThanEqual(sums, ivec4(4))) * sums;
        coded = coded && kept[part] > 0 && kept.x + kept.y + kept.z + kept.w >= 6;
    }
    if (coded) {
        levels[block.y * 480 + block.x] = zigzag(r);
        dequantize(r, push.dequant);
        inverse4(r);
        transpose4(r);
        inverse4(r);
        for (int i = 0; i < 4; ++i)
            p[i] = clamp(p[i] + ((r[i] + I(32)) >> I(6)), I(0), I(255));
    }
    for (int y = 0; y < 4; ++y)
        plane[((pixel.y + y) * push.pitch + pixel.x) >> 2] = packUnorm4x8(vec4(p[y]) / 255.0);
    const uint mask = subgroupOr(coded ? 1u << gl_LocalInvocationIndex : 0u);
    if (gl_LocalInvocationIndex == 0)
        masks[index] = mask;
}

#elif CHROMA == 1
const vec2 CUR_SCALE = 1.0 / vec2(960, 540), REF_SCALE = 1.0 / vec2(960, 1088);
shared int dc[16];

void main()
{
    const int id = int(gl_LocalInvocationIndex), component = (id >> 2) & 1;
    const ivec2 offset = ivec2(id & 1, (id >> 1) & 1);
    const ivec2 mb = ivec2(gl_WorkGroupID.x * 2 + (id >> 3), gl_WorkGroupID.y);
    const ivec2 block = mb * 2 + offset, pixel = block * 4;
    const int v = vectors[mb.y * 120 + mb.x];
    if (subgroupAnd(is_intra(v) ? 1 : 0) != 0) {
        if (id == 0)
            masks[8160 + mb.y * 60 + (mb.x >> 1)] = 0u;
        return;
    }
    const bool inter = v != 0x7fff7fff;
    I p[4];
    if (inter) {
        // Luma half pixels are chroma quarter pixels. Bilinear weights are
        // multiples of 1/16, so the small bias rounds exact halves up safely.
        const vec2 origin = vec2(pixel) + 0.25 * vec2((v << 16) >> 16, v >> 16) + 0.5;
#define S(dx, dy) textureLod(ref, vec2(origin.x + dx, clamp(origin.y + dy, 0.5, 543.5) + 544.0 * component) * REF_SCALE, 0).r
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
    const ivec4 f = ivec4(q.x + q.y + q.z + q.w, q.x - q.y + q.z - q.w, q.x + q.y - q.z - q.w, q.x - q.y - q.z + q.w);

    r[0].x = int16_t(0);
    quantize(r, rounding, push.scale);
    bool ac = (r[0] | r[1] | r[2] | r[3]) != I(0);
    if (DECIMATE != 0 && inter) {
        const int score = ac ? worth(r, positions(r) >> 1) : 0, part = id >> 2;
        const ivec4 sums = subgroupAdd(ivec4(equal(ivec4(part), ivec4(0, 1, 2, 3))) * score);
        if (sums[part] < 7) {
            ac = false;
            r[0] = r[1] = r[2] = r[3] = I(0);
        }
    }
    const int own = q[id & 3];
    if (ac || own != 0) {
        r[0].x = int16_t(own);
        levels[push.base + (block.y * 240 + block.x) * 2 + component] = zigzag(r);
    }
    if (ac || f[id & 3] != 0) {
        dequantize(r, push.dequant);
        r[0].x = int16_t((f[id & 3] * push.dequant.x) >> 1);
        inverse4(r);
        transpose4(r);
        inverse4(r);
        for (int i = 0; i < 4; ++i)
            p[i] = clamp(p[i] + ((r[i] + I(32)) >> I(6)), I(0), I(255));
    }
    const bool used = !is_intra(v);
    for (int i = 0; i < 4 && used; ++i)
        plane[((pixel.y + component * 544 + i) * push.pitch + pixel.x) >> 2] = packUnorm4x8(vec4(p[i]) / 255.0);
    // Per macroblock: bits 0-7 flag AC and bits 8-15 DC, Cb blocks first.
    const uint flags = used ? (ac ? 1u : 0u) | (own != 0 ? 256u : 0u) : 0u;
    const uint mask = subgroupOr(flags << ((id & 7) + (id >> 3) * 16));
    if (id == 0)
        masks[8160 + mb.y * 60 + (mb.x >> 1)] = mask;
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
    for (int i = 0; i < 4; ++i)
        p[i] = clamp(p[i] + ((r[i] + I(32)) >> I(6)), I(0), I(255));
}

void main()
{
    const int my = int(gl_WorkGroupID.y);
    const ivec2 mb = ivec2(((push.order - 2 * my) & (PASSES - 1)) + PASSES * int(gl_WorkGroupID.x), my);
    if (mb.x >= 120)
        return;
    const int index = mb.y * 120 + mb.x, v = vectors[index];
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
        for (int i = 0; i < 4; ++i)
            p[i] = mode == 0 ? a : I(mode == 1 ? l[i] : mean);
        const vec2 at = vec2(pixel) + 1.0, S = 1.0 / vec2(1920, 1080);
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
            levels[8160 * 24 + index * 2 + id] = uvec4((dc[k] & 0xffff) | dc[k + 1] << 16, (dc[k + 2] & 0xffff) | dc[k + 3] << 16,
                                                       (dc[k + 4] & 0xffff) | dc[k + 5] << 16, (dc[k + 6] & 0xffff) | dc[k + 7] << 16);
        }
        const int rebuilt = hadamard(level, id);
        r[0].x = int16_t(0);
        quantize(r, F(0.333333), push.scale);
        const bool ac = (r[0] | r[1] | r[2] | r[3]) != I(0);
        if (ac)
            levels[(pixel.y >> 2) * 480 + (pixel.x >> 2)] = zigzag(r);
        dequantize(r, push.dequant);
        r[0].x = int16_t((rebuilt * push.dequant.x + 2) >> 2);
        rebuild(p, r);
        for (int y = 0; y < 4; ++y)
            plane[((pixel.y + y) * push.pitch + pixel.x) >> 2] = packUnorm4x8(vec4(p[y]) / 255.0);
        const uint mask = subgroupOr(ac ? 1u << id : 0u);
        if (id == 0)
            masks[index] = mask;
    }
    barrier();
    {
        // Invocations 8-15 repeat the work of 0-7 without writing.
        const int component = (id >> 2) & 1;
        const ivec2 block = ivec2(id & 1, (id >> 1) & 1), origin = mb * 8, pixel = origin + block * 4;
        const int offset = component * 544 * push.chroma_pitch;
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
        for (int i = 0; i < 4; ++i)
            p[i] = mode == 0 ? a : I(mode == 1 ? l[i] : mean);
        const vec2 at = vec2(pixel) + 1.0, S = 1.0 / vec2(960, 540);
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
        dc[id] = int(r[0].x);
        barrier();
        const int first = id & 12;
        const ivec4 w = ivec4(dc[first], dc[first + 1], dc[first + 2], dc[first + 3]);
        const ivec4 y = ivec4(w.x + w.y + w.z + w.w, w.x - w.y + w.z - w.w, w.x + w.y - w.z - w.w, w.x - w.y - w.z + w.w);
        const ivec4 q = ivec4(min(floor(vec4(abs(y)) * push.chroma_scale.x * 0.5 + 0.333333), vec4(127))) * sign(y);
        const ivec4 d = ivec4(q.x + q.y + q.z + q.w, q.x - q.y + q.z - q.w, q.x + q.y - q.z - q.w, q.x - q.y - q.z + q.w);
        r[0].x = int16_t(0);
        quantize(r, F(0.333333), push.chroma_scale);
        const bool ac = (r[0] | r[1] | r[2] | r[3]) != I(0);
        const int own = q[id & 3];
        const uint flags = (ac ? 1u : 0u) | (own != 0 ? 256u : 0u);
        const uint mask = subgroupOr(flags << (id & 7));
        if (id == 0)
            atomicOr(masks[8160 + mb.y * 60 + (mb.x >> 1)], mask << ((mb.x & 1) * 16));
        if (id < 8 && flags != 0u) {
            r[0].x = int16_t(own);
            levels[push.base + ((pixel.y >> 2) * 240 + (pixel.x >> 2)) * 2 + component] = zigzag(r);
        }
        dequantize(r, push.chroma_dequant);
        r[0].x = int16_t((d[id & 3] * push.chroma_dequant.x) >> 1);
        rebuild(p, r);
        for (int i = 0; i < 4 && id < 8; ++i)
            chroma[(offset + (pixel.y + i) * push.chroma_pitch + pixel.x) >> 2] = packUnorm4x8(vec4(p[i]) / 255.0);
    }
}
#endif
