#version 460
#extension GL_EXT_samplerless_texture_functions : require

// The menu of this program over the finished picture. Its colors are already multiplied by its opacity, and both are made to be
// mixed as they are written. A window with HDR mixes light instead, or the scale of HDR10: there the opacity becomes the one
// that leaves white as bright behind the menu as in a window without HDR.

layout(binding = 0) uniform texture2D menu;
layout(push_constant) uniform Values {
    ivec2 place;  // In the window
    int signal;   // As platform::Hdr
    float white;  // Nits
} v;

layout(location = 0) out vec4 color;

// SMPTE ST 2084
vec3 to_pq(vec3 nits) {
    const vec3 p = pow(nits / 10000, vec3(0.1593017578125));
    return pow((0.8359375 + 18.8515625 * p) / (1 + 18.6875 * p), vec3(78.84375));
}

void main() {
    color = texelFetch(menu, ivec2(gl_FragCoord.xy) - v.place, 0);
    if (v.signal == 0) return;
    const vec3 nits = pow(color.rgb, vec3(2.2)) * v.white;
    const float behind = pow(1 - color.a, 2.2);  // How much of the light
    if (v.signal == 2) {
        color = vec4(nits / 80, 1 - behind);
        return;
    }
    const mat3 kBt709ToBt2020 = mat3(0.627403896, 0.069097289, 0.016391439, 0.329283038, 0.919540395, 0.088013308, 0.043313066, 0.011362316, 0.895595253);
    const float black = to_pq(vec3(0)).x;  // Almost 0
    color = vec4(to_pq(kBt709ToBt2020 * nits) - black, 1 - to_pq(vec3(v.white * behind)).x / to_pq(vec3(v.white)).x);
}
