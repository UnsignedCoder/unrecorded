#version 440
// Visualizer style "radial" (UI polish 2026-11-27, ADR-0161): circular bars around the centre,
// bass at the top and bottom mirrored left and right, treble meeting at the sides. The inner
// ring breathes with the loudness and kicks out on a beat.

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float time;
    float aspect;
    float intensity;
    float rms;
    float beat;
    float idle;
    float shade;
    vec4 band0;
    vec4 band1;
    vec4 band2;
    vec4 band3;
    vec4 band4;
    vec4 band5;
    vec4 band6;
    vec4 band7;
    vec4 color0;
    vec4 color1;
    vec4 color2;
    vec4 color3;
};

float bandRaw(int i) {
    vec4 B[8] = vec4[8](band0, band1, band2, band3, band4, band5, band6, band7);
    int q = clamp(i, 0, 31);
    return B[q / 4][q % 4];
}

float band(float x) {
    float i0 = floor(x);
    float live = mix(bandRaw(int(i0)), bandRaw(int(i0) + 1), x - i0);
    float synthetic = 0.20 + 0.14 * sin(time * 0.9 + x * 0.35) * sin(time * 0.37 + x * 0.11 + 1.3);
    return clamp(mix(live, synthetic, idle) * mix(0.45, 1.5, intensity), 0.0, 1.2);
}

vec4 finish(vec3 rgb) {
    rgb *= 1.0 - shade;
    float n = fract(sin(dot(qt_TexCoord0 * 1000.0, vec2(12.9898, 78.233))) * 43758.5453);
    rgb += (n - 0.5) / 255.0;
    return vec4(rgb, 1.0) * qt_Opacity;
}

void main() {
    const float PI = 3.14159265;
    vec2 p = (qt_TexCoord0 - vec2(0.5)) * vec2(aspect, 1.0);
    float r = length(p);
    float a = atan(p.x, -p.y) + time * 0.05; // 0 at the top, slow rotation

    // Mirror: the angle from the vertical axis, 0..π, picks the band.
    float folded = abs(mod(a + PI, 2.0 * PI) - PI);
    float x = folded / PI * 31.0;
    float level = band(x);

    // 96 spokes around the ring.
    float spoke = fract((a / (2.0 * PI) + 0.5) * 96.0);
    float gap = smoothstep(0.10, 0.30, spoke) * (1.0 - smoothstep(0.70, 0.90, spoke));

    float r0 = 0.15 + 0.025 * rms + 0.02 * beat;
    float len = 0.02 + level * 0.24;
    float along = (r - r0) / len;
    float body = smoothstep(0.0, 0.04, r - r0) * (1.0 - smoothstep(len - 0.015, len, r - r0)) * gap;
    float glow = exp(-abs(r - r0 - len * 0.5) * 9.0) * 0.18 * level;

    vec3 base = mix(color0.rgb, vec3(0.0), 0.6);
    base += color2.rgb * 0.25 * exp(-r * 3.0); // a soft centre light
    vec3 barColour = mix(color1.rgb, color3.rgb, clamp(along, 0.0, 1.0));
    vec3 rgb = base + barColour * (body * 0.95 + glow);
    // The ring itself.
    rgb += mix(color1.rgb, vec3(1.0), 0.3) * exp(-abs(r - r0) * 160.0) * (0.35 + 0.4 * rms + 0.5 * beat);
    fragColor = finish(rgb);
}
