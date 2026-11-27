#version 440
// Visualizer style "waves" (UI polish 2026-11-27, ADR-0161): three layered waves across the
// lower part of the window, one per part of the spectrum (bass, mids, treble). Each wave's
// height follows its energy, with the spectrum itself as detail along it; the area under each
// wave is a translucent fill and the crest a soft bright line.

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

void main() {
    vec2 uv = qt_TexCoord0;
    vec3 rgb = mix(color0.rgb, vec3(0.0), 0.6);
    rgb = mix(rgb, color2.rgb * 0.3, 0.4 * uv.y);

    float e[3];
    e[0] = energy(0.0, 8.0);
    e[1] = energy(8.0, 20.0);
    e[2] = energy(20.0, 31.0);
    vec3 tint[3];
    tint[0] = color1.rgb;
    tint[1] = color3.rgb;
    tint[2] = mix(color2.rgb, vec3(1.0), 0.2);

    // Back to front: treble (thin, fast) behind, bass (tall, slow) in front.
    for (int k = 2; k >= 0; --k) {
        float fk = float(k);
        float freq = 1.2 + fk * 0.9;
        float speed = 0.5 + fk * 0.45;
        float detail = band(uv.x * 31.0) * 0.05;
        float amp = 0.03 + 0.20 * e[k];
        float crest = 0.66 - fk * 0.07
            - amp * (0.6 + 0.4 * sin(uv.x * aspect * freq * 6.2831853 + time * speed + fk * 1.7))
            - detail;
        float below = smoothstep(crest - 0.004, crest + 0.004, uv.y);
        float line = exp(-abs(uv.y - crest) * 90.0);
        float fade = 1.0 - smoothstep(crest, crest + 0.45, uv.y);
        rgb = mix(rgb, tint[k] * (0.35 + 0.5 * e[k]), below * (0.28 + 0.12 * fk) * fade);
        rgb += tint[k] * line * (0.35 + 0.6 * e[k] + 0.3 * beat);
    }
    fragColor = finish(rgb);
}
