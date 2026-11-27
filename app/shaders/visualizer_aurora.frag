#version 440
// Visualizer style "aurora" (UI polish 2026-11-27, ADR-0161): the lyrics mesh gradient
// (meshgradient.frag) made to listen. Four palette colours drift on closed paths; each one's
// weight follows a part of the spectrum (bass, low mid, high mid, treble), and slow curtains
// of light ripple across them with the loudness. A beat brightens it briefly.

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

// Mean level over a band range (a handful of samples is plenty after smoothing).
float energy(float from, float to) {
    float sum = 0.0;
    for (int k = 0; k < 4; ++k) {
        sum += band(mix(from, to, (float(k) + 0.5) / 4.0));
    }
    return sum / 4.0;
}

vec4 finish(vec3 rgb) {
    rgb *= 1.0 - shade;
    float n = fract(sin(dot(qt_TexCoord0 * 1000.0, vec2(12.9898, 78.233))) * 43758.5453);
    rgb += (n - 0.5) / 255.0;
    return vec4(rgb, 1.0) * qt_Opacity;
}

float weight(vec2 p, vec2 c, float e) {
    vec2 d = p - c;
    return (0.4 + 2.2 * e) / (dot(d, d) + 0.03);
}

void main() {
    vec2 p = vec2(qt_TexCoord0.x * aspect, qt_TexCoord0.y);
    float t = time * 0.35;
    float e0 = energy(0.0, 6.0);
    float e1 = energy(6.0, 14.0);
    float e2 = energy(14.0, 23.0);
    float e3 = energy(23.0, 31.0);

    vec2 c0 = vec2((0.22 + 0.16 * sin(t)) * aspect, 0.25 + 0.14 * cos(2.0 * t));
    vec2 c1 = vec2((0.80 + 0.14 * cos(t)) * aspect, 0.30 + 0.18 * sin(t));
    vec2 c2 = vec2((0.30 + 0.18 * cos(2.0 * t)) * aspect, 0.80 + 0.12 * sin(t));
    vec2 c3 = vec2((0.76 + 0.16 * sin(2.0 * t)) * aspect, 0.76 + 0.14 * cos(t));
    float w0 = weight(p, c0, e0);
    float w1 = weight(p, c1, e1);
    float w2 = weight(p, c2, e2);
    float w3 = weight(p, c3, e3);
    vec3 mesh = (color1.rgb * w0 + color3.rgb * w1 + color2.rgb * w2 + color0.rgb * w3) / (w0 + w1 + w2 + w3);

    // Curtains: slow vertical ribbons whose sway follows the mids and whose glow follows the loudness.
    float sway = sin(p.y * 3.2 + time * 0.8) * (0.15 + 0.35 * e1);
    float ribbon = 0.5 + 0.5 * sin(p.x * 4.0 + sway * 3.0 + time * 0.5);
    ribbon = pow(ribbon, 6.0) * (1.0 - qt_TexCoord0.y * 0.6);

    // Bright enough to read through the acrylic tint (70 % black by default).
    float lift = 0.7 + 0.7 * rms + 0.3 * beat;
    vec3 rgb = mesh * lift + mix(color1.rgb, vec3(1.0), 0.25) * ribbon * (0.12 + 0.45 * e2);
    rgb = mix(rgb, mesh * 0.2, 0.25 * qt_TexCoord0.y); // a darker floor for the player bar
    fragColor = finish(rgb);
}
