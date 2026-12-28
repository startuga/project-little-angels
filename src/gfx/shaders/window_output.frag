#version 460

// Turns a finished picture into what a window with HDR takes. The picture has the values of the game, made for a screen
// where 1 is white, and those of what shines go above 1. See window_output.cpp for where the numbers come from.

layout(constant_id = 0) const bool kHdr10 = true;  // Or scRGB

layout(binding = 0) uniform sampler2D picture;
layout(push_constant) uniform Values {
    float white;         // Nits
    float bend;          // From these nits on, everything gets closer to the brightest that the screen can show
    float bend_end;      // What comes out there, on the scale of HDR10
    float brightest;     // What goes in there, on the same scale. It is the end of the bend.
    uint srgb_gamma;
} v;

layout(location = 0) in vec2 at;
layout(location = 0) out vec4 color;

// SMPTE ST 2084
const float kM1 = 0.1593017578125, kM2 = 78.84375, kC1 = 0.8359375, kC2 = 18.8515625, kC3 = 18.6875;

vec3 to_pq(vec3 nits) {
    const vec3 p = pow(nits / 10000, vec3(kM1));
    return pow((kC1 + kC2 * p) / (1 + kC3 * p), vec3(kM2));
}

float from_pq(float value) {
    const float p = pow(value, 1 / kM2);
    return 10000 * pow(max(p - kC1, 0) / (kC2 - kC3 * p), 1 / kM1);
}

vec3 to_light(vec3 value) {
    const vec3 tv = pow(value, vec3(2.2));
    if (v.srgb_gamma == 0) return tv;
    const vec3 windows = mix(pow((value + 0.055) / 1.055, vec3(2.4)), value / 12.92, lessThanEqual(value, vec3(0.04045)));
    return mix(windows, tv, greaterThan(value, vec3(1)));
}

// ITU-R BT.2408, annex 5
float bent(float nits) {
    const float start = to_pq(vec3(v.bend)).x;
    const float x = min(to_pq(vec3(nits)).x, v.brightest), t = clamp((x - start) / max(v.brightest - start, 1e-6), 0, 1), t2 = t * t, t3 = t2 * t;
    return from_pq((2 * t3 - 3 * t2 + 1) * start + (t3 - 2 * t2 + t) * (v.brightest - start) + (3 * t2 - 2 * t3) * v.bend_end);
}

void main() {
    vec3 nits = to_light(clamp(textureLod(picture, at, 0).rgb, 0, 100)) * v.white;
    const float most = max(max(nits.r, nits.g), nits.b);
    if (most > v.bend) nits *= bent(most) / most;  // All three alike, or the color would change
    if (!kHdr10) {
        color = vec4(nits / 80, 1);
        return;
    }
    const mat3 kBt709ToBt2020 = mat3(0.627403896, 0.069097289, 0.016391439, 0.329283038, 0.919540395, 0.088013308, 0.043313066, 0.011362316, 0.895595253);
    // Less than a step of the 10 bits, in another place for each pixel, so that the sky has no stripes
    const float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5;
    color = vec4(to_pq(kBt709ToBt2020 * nits) + noise / 1023, 1);
}
