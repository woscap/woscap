#version 450
#extension GL_GOOGLE_include_directive : require

layout(set = 2, binding = 0) uniform sampler2D source_image;
layout(set = 3, binding = 0, std140) uniform Settings {
    vec2 output_size;
    int mode;
    int anti_ringing;
};
layout(location = 0) out vec4 output_color;

#define A_GPU 1
#define A_GLSL 1
#include "ffx_a.h"
#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) { return textureGather(source_image, p, 0); }
AF4 FsrEasuGF(AF2 p) { return textureGather(source_image, p, 1); }
AF4 FsrEasuBF(AF2 p) { return textureGather(source_image, p, 2); }
#include "ffx_fsr1.h"

vec4 cubic_weights(float t)
{
    return vec4(-t + 2.0 * t * t - t * t * t,
                2.0 - 5.0 * t * t + 3.0 * t * t * t,
                t + 4.0 * t * t - 3.0 * t * t * t,
                -t * t + t * t * t) * 0.5;
}

vec3 bicubic(vec2 position, ivec2 size)
{
    ivec2 origin = ivec2(floor(position));
    vec4 wx = cubic_weights(fract(position.x));
    vec4 wy = cubic_weights(fract(position.y));
    vec3 result = vec3(0.0);
    vec3 local_min = vec3(1.0), local_max = vec3(0.0);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            ivec2 p = clamp(origin + ivec2(x - 1, y - 1), ivec2(0), size - 1);
            vec3 sample_color = texelFetch(source_image, p, 0).rgb;
            result += sample_color * wx[x] * wy[y];
            if (anti_ringing != 0 && x >= 1 && x <= 2 && y >= 1 && y <= 2) {
                local_min = min(local_min, sample_color);
                local_max = max(local_max, sample_color);
            }
        }
    }
    // Keep the negative lobes of the cubic kernel from overshooting the
    // four texels around the sample position.
    if (anti_ringing != 0)
        return clamp(result, local_min, local_max);
    return clamp(result, 0.0, 1.0);
}

void main()
{
    ivec2 size = textureSize(source_image, 0);
    vec3 color;
    if (mode == 2) {
        uvec4 con0, con1, con2, con3;
        FsrEasuCon(con0, con1, con2, con3, float(size.x), float(size.y),
                   float(size.x), float(size.y), output_size.x, output_size.y);
        FsrEasuF(color, uvec2(gl_FragCoord.xy), con0, con1, con2, con3);
    } else {
        color = bicubic(gl_FragCoord.xy / output_size * vec2(size) - 0.5, size);
    }
    output_color = vec4(color, 1.0);
}
