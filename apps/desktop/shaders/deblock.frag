#version 450

layout(set = 2, binding = 0) uniform sampler2D source_image;
layout(location = 0) out vec4 output_color;

// Work in source pixels after SDL's range and color conversion. Only touch
// the two pixels on either side of an 8x8 boundary. Favor 16x16 edges.
vec3 correction(ivec2 p, ivec2 axis, int coordinate, int extent)
{
    int phase = coordinate & 7;
    if (phase >= 2 && phase < 6)
        return vec3(0);
    int distance = phase < 2 ? phase : 7 - phase;
    int edge = coordinate + (phase < 2 ? -distance : distance + 1);
    if (edge < 3 || edge + 2 >= extent)
        return vec3(0);

    ivec2 step_to_edge = phase < 2 ? -axis : axis;
    ivec2 a = p + distance * step_to_edge;
    vec3 a0 = texelFetch(source_image, a, 0).rgb;
    vec3 a1 = texelFetch(source_image, a - step_to_edge, 0).rgb;
    vec3 b0 = texelFetch(source_image, a + step_to_edge, 0).rgb;
    vec3 b1 = texelFetch(source_image, a + 2 * step_to_edge, 0).rgb;
    // Measure the largest channel change to protect colored text as well
    // as luma edges. Fade smoothly on detail rather than switching on/off.
    vec3 variation = max(abs(a0 - a1), abs(b0 - b1)) * 255.0;
    vec3 jump = abs(b0 - a0) * 255.0;
    float activity = max(variation.r, max(variation.g, variation.b));
    float contrast = max(jump.r, max(jump.g, jump.b));
    float weight = (1.0 - smoothstep(3.0, 11.0, activity)) *
                   (1.0 - smoothstep(9.0, 24.0, contrast));
    if ((edge & 15) != 0)
        weight *= 0.7;
    // The outer samples cancel the correction on a linear ramp.
    vec3 delta = (3.0 * (b0 - a0) + a1 - b1) * 0.125;
    if (distance == 1)
        delta *= 0.35;
    return weight * clamp(delta, vec3(-4.0 / 255.0), vec3(4.0 / 255.0));
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 size = textureSize(source_image, 0);
    vec4 c = texelFetch(source_image, p, 0);
    vec3 d = correction(p, ivec2(1, 0), p.x, size.x)
           + correction(p, ivec2(0, 1), p.y, size.y);
    output_color = vec4(c.rgb + clamp(d, vec3(-5.0 / 255.0), vec3(5.0 / 255.0)), c.a);
}
