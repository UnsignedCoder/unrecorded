#version 440
// Soft four-colour mesh gradient (plan 8.4.1 lyrics background, 8.5.2 "mesh still" share card).
// Four colour points drift on closed Lissajous paths (integer frequencies, so `time` in 0..2*pi
// loops seamlessly); each pixel blends them by inverse squared distance. `shade` darkens toward
// black for text contrast. One ALU-only pass, no textures.

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float time;
    float aspect;
    float shade;
    vec4 color0;
    vec4 color1;
    vec4 color2;
    vec4 color3;
};

float weight(vec2 p, vec2 c) {
    vec2 d = p - c;
    return 1.0 / (dot(d, d) + 0.02);
}

void main() {
    vec2 p = vec2(qt_TexCoord0.x * aspect, qt_TexCoord0.y);
    float t = time;
    vec2 c0 = vec2((0.22 + 0.16 * sin(t)) * aspect, 0.20 + 0.14 * cos(2.0 * t));
    vec2 c1 = vec2((0.80 + 0.14 * cos(t)) * aspect, 0.30 + 0.18 * sin(t));
    vec2 c2 = vec2((0.30 + 0.18 * cos(2.0 * t)) * aspect, 0.82 + 0.12 * sin(t));
    vec2 c3 = vec2((0.78 + 0.16 * sin(2.0 * t)) * aspect, 0.78 + 0.14 * cos(t));
    float w0 = weight(p, c0);
    float w1 = weight(p, c1);
    float w2 = weight(p, c2);
    float w3 = weight(p, c3);
    vec3 rgb = (color0.rgb * w0 + color1.rgb * w1 + color2.rgb * w2 + color3.rgb * w3) / (w0 + w1 + w2 + w3);
    rgb *= 1.0 - shade;
    // A little hash noise (not an ordered dither) against banding in dark gradients (constant per pixel, not animated).
    float n = fract(sin(dot(qt_TexCoord0 * 1000.0, vec2(12.9898, 78.233))) * 43758.5453);
    rgb += (n - 0.5) / 255.0;
    fragColor = vec4(rgb, 1.0) * qt_Opacity;
}
