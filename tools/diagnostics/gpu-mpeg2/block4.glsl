#version 450
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#extension GL_EXT_shader_explicit_arithmetic_types_int16 : require
// H.264-style 4x4 integer transform, quantization and reconstruction, with
// bilinear half-pel prediction. Built four ways:
//   PASS 0  vertex shader for a full-screen triangle
//   PASS 1  compute: one invocation per 4x4 block does everything
//   PASS 2  fragment: one fragment per block writes levels to RGBA32UI
//   PASS 3  fragment: one fragment per pixel rebuilds the reference
// CHROMA 1 handles interleaved Cb and Cr together.
#if PASS == 0
void main() { gl_Position = vec4(vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0, 0, 1); }
#else
#define I i16vec4
#define F float16_t
#if CHROMA
#define COMPONENTS 2
const ivec2 SIZE = ivec2(960, 544);
const vec2 CUR_SCALE = 1.0 / vec2(960, 540), REF_SCALE = 1.0 / vec2(960, 544);
const int MB_SHIFT = 3;
#else
#define COMPONENTS 1
const ivec2 SIZE = ivec2(1920, 1088);
const vec2 CUR_SCALE = 1.0 / vec2(1920, 1080), REF_SCALE = 1.0 / vec2(1920, 1088);
const int MB_SHIFT = 4;
#endif
layout(binding = 0) uniform sampler2D cur;
layout(binding = 1) uniform sampler2D ref;
layout(binding = 2, std430) readonly buffer Vectors { int vectors[]; };
// Factors for coefficient positions (even, even), (odd, odd) and mixed.
layout(push_constant) uniform Push {
    int force_intra; int qscale; int pitch; int base;
    vec4 scale; ivec4 dequant;
} push;

// Returns false for intra; mv is in half pixels of this plane.
bool motion(ivec2 pixel, out ivec2 mv)
{
    const ivec2 mb = pixel >> MB_SHIFT;
    const int v = vectors[mb.y * 120 + mb.x];
    mv = ivec2((v << 16) >> 16, v >> 16);
#if CHROMA
    mv /= 2;
#endif
    return v != 0x7fff7fff;
}

I level_scale(int u)
{
    const i16vec3 d = i16vec3(push.dequant.xyz);
    return (u & 1) == 0 ? d.xzxz : d.zyzy;
}

I unpack(uint w) { return I((ivec4(w) << ivec4(24, 16, 8, 0)) >> 24); }

#if PASS != 3
void transpose4(inout I a[4])
{
    const I b = a[0], c = a[1], d = a[2], e = a[3];
    a[0] = I(b.x, c.x, d.x, e.x);
    a[1] = I(b.y, c.y, d.y, e.y);
    a[2] = I(b.z, c.z, d.z, e.z);
    a[3] = I(b.w, c.w, d.w, e.w);
}

void forward(inout I a[4])
{
    const I s0 = a[0] + a[3], s1 = a[1] + a[2], d0 = a[0] - a[3], d1 = a[1] - a[2];
    a[0] = s0 + s1;
    a[1] = d0 + d0 + d1;
    a[2] = s0 - s1;
    a[3] = d0 - d1 - d1;
}

void load_current(ivec2 pixel, int component, out I r[4])
{
    const vec2 p = vec2(pixel) + 1.0;
    vec4 a, b, c, d;
    if (component == 0) {
        a = textureGather(cur, p * CUR_SCALE, 0);
        b = textureGather(cur, (p + vec2(2, 0)) * CUR_SCALE, 0);
        c = textureGather(cur, (p + vec2(0, 2)) * CUR_SCALE, 0);
        d = textureGather(cur, (p + vec2(2, 2)) * CUR_SCALE, 0);
    } else {
        a = textureGather(cur, p * CUR_SCALE, 1);
        b = textureGather(cur, (p + vec2(2, 0)) * CUR_SCALE, 1);
        c = textureGather(cur, (p + vec2(0, 2)) * CUR_SCALE, 1);
        d = textureGather(cur, (p + vec2(2, 2)) * CUR_SCALE, 1);
    }
    r[0] = I(vec4(a.wz, b.wz) * 255.0 + 0.5);
    r[1] = I(vec4(a.xy, b.xy) * 255.0 + 0.5);
    r[2] = I(vec4(c.wz, d.wz) * 255.0 + 0.5);
    r[3] = I(vec4(c.xy, d.xy) * 255.0 + 0.5);
}

#define S(x, y) textureLod(ref, (origin + vec2(x, y)) * REF_SCALE, 0)
#define ROW(y, c) I(vec4(S(0, y)[c], S(1, y)[c], S(2, y)[c], S(3, y)[c]) * 255.0 + 0.5)

// Transform and quantize a residual. r returns levels by horizontal frequency.
uvec4 quantize(inout I r[4], bool inter)
{
    forward(r);
    transpose4(r);
    forward(r);
    // After the transpose, the index is horizontal and the component vertical frequency.
    const f16vec3 s = f16vec3(push.scale.xyz);
    const F rounding = inter ? F(0.166667) : F(0.333333);
    uvec4 words;
    for (int u = 0; u < 4; ++u) {
        const f16vec4 scale = (u & 1) == 0 ? s.xzxz : s.zyzy;
        const f16vec4 m = min(floor(f16vec4(abs(r[u])) * scale + rounding), f16vec4(127));
        r[u] = I(m) * sign(r[u]);
        words[u] = packSnorm4x8(vec4(r[u]) / 127.0);
    }
    return words;
}
#endif

#if PASS == 1
layout(local_size_x = 4, local_size_y = 4) in;
layout(binding = 3, std430) writeonly buffer Plane { uint plane[]; };
layout(binding = 4, std430) writeonly buffer Levels { uvec4 levels[]; };

void inverse4(inout I a[4])
{
    const I e0 = a[0] + a[2], e1 = a[0] - a[2];
    const I e2 = (a[1] >> I(1)) - a[3], e3 = a[1] + (a[3] >> I(1));
    a[0] = e0 + e3;
    a[1] = e1 + e2;
    a[2] = e1 - e2;
    a[3] = e0 - e3;
}

void main()
{
    const ivec2 block = ivec2(gl_GlobalInvocationID.xy), pixel = block * 4;
    ivec2 mv;
    const bool inter = motion(pixel, mv);
    const vec2 origin = vec2(pixel) + 0.5 * vec2(mv) + 0.5;
    const int index = push.base + (block.y * (SIZE.x >> 2) + block.x) * COMPONENTS;
#if CHROMA
    uvec4 first;
#endif
    for (int c = 0; c < COMPONENTS; ++c) {
        I r[4], p[4];
        load_current(pixel, c, r);
        if (inter) {
            p[0] = ROW(0, c); p[1] = ROW(1, c); p[2] = ROW(2, c); p[3] = ROW(3, c);
        } else {
            p[0] = p[1] = p[2] = p[3] = I(128);
        }
        for (int i = 0; i < 4; ++i)
            r[i] -= p[i];
        const uvec4 words = quantize(r, inter);
        levels[index + c] = words;
        if (words != uvec4(0)) {
            for (int u = 0; u < 4; ++u)
                r[u] *= level_scale(u);
            inverse4(r);
            transpose4(r);
            inverse4(r);
            for (int i = 0; i < 4; ++i)
                p[i] = clamp(p[i] + ((r[i] + I(32)) >> I(6)), I(0), I(255));
        }
        uvec4 bytes;
        for (int i = 0; i < 4; ++i)
            bytes[i] = packUnorm4x8(vec4(p[i]) / 255.0);
#if CHROMA
        if (c == 0) {
            first = bytes;
        } else {
            for (int y = 0; y < 4; ++y) {
                const uint a = first[y], b = bytes[y];
                const int at = ((pixel.y + y) * push.pitch + pixel.x * 2) >> 2;
                plane[at] = (a & 255u) | (b & 255u) << 8 | (a & 0xff00u) << 8 | (b & 0xff00u) << 16;
                plane[at + 1] = ((a >> 16) & 255u) | ((b >> 16) & 255u) << 8 | (a >> 24) << 16 | (b >> 24) << 24;
            }
        }
#else
        for (int y = 0; y < 4; ++y)
            plane[((pixel.y + y) * push.pitch + pixel.x) >> 2] = bytes[y];
#endif
    }
}

#elif PASS == 2
layout(location = 0) out uvec4 levels0;
#if CHROMA
layout(location = 1) out uvec4 levels1;
#endif

uvec4 code(ivec2 pixel, vec2 origin, bool inter, int c)
{
    I r[4];
    load_current(pixel, c, r);
    if (inter) {
        r[0] -= ROW(0, c); r[1] -= ROW(1, c); r[2] -= ROW(2, c); r[3] -= ROW(3, c);
    } else {
        for (int i = 0; i < 4; ++i)
            r[i] -= I(128);
    }
    return quantize(r, inter);
}

void main()
{
    const ivec2 pixel = ivec2(gl_FragCoord.xy) * 4;
    ivec2 mv;
    const bool inter = motion(pixel, mv);
    const vec2 origin = vec2(pixel) + 0.5 * vec2(mv) + 0.5;
    levels0 = code(pixel, origin, inter, 0);
#if CHROMA
    levels1 = code(pixel, origin, inter, 1);
#endif
}

#else
layout(binding = 3) uniform usampler2D levels0;
#if CHROMA
layout(binding = 4) uniform usampler2D levels1;
layout(location = 0) out vec2 result;
#else
layout(location = 0) out float result;
#endif

// One residual pixel of the exact integer inverse transform.
int residual(uvec4 w, ivec2 p)
{
    const I c0 = unpack(w.x) * level_scale(0), c1 = unpack(w.y) * level_scale(1);
    const I c2 = unpack(w.z) * level_scale(0), c3 = unpack(w.w) * level_scale(1);
    const bool outer_x = p.x == 0 || p.x == 3, outer_y = p.y == 0 || p.y == 3;
    const I even = outer_x ? c0 + c2 : c0 - c2;
    const I odd = outer_x ? c1 + (c3 >> I(1)) : (c1 >> I(1)) - c3;
    const I f = p.x < 2 ? even + odd : even - odd;
    const int16_t e = outer_y ? f.x + f.z : f.x - f.z;
    const int16_t o = outer_y ? f.y + (f.w >> int16_t(1)) : (f.y >> int16_t(1)) - f.w;
    return (int(p.y < 2 ? e + o : e - o) + 32) >> 6;
}

void main()
{
    const ivec2 pixel = ivec2(gl_FragCoord.xy), p = pixel & 3;
    ivec2 mv;
    const bool inter = motion(pixel, mv);
    vec2 value = vec2(128);
    if (inter)
        value = floor(textureLod(ref, (vec2(pixel) + 0.5 * vec2(mv) + 0.5) * REF_SCALE, 0).rg * 255.0 + 0.5);
    const uvec4 w0 = texelFetch(levels0, pixel >> 2, 0);
    if (w0 != uvec4(0))
        value.x += float(residual(w0, p));
#if CHROMA
    const uvec4 w1 = texelFetch(levels1, pixel >> 2, 0);
    if (w1 != uvec4(0))
        value.y += float(residual(w1, p));
    result = value / 255.0;
#else
    result = value.x / 255.0;
#endif
}
#endif
#endif
