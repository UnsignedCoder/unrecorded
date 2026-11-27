#version 440
// Visualizer style "bars" (UI polish 2026-11-27, ADR-0161): a mirrored spectrum. Bass in the
// middle, treble at both edges; bars grow up and down from a line a little above centre, the
// lower half dimmer like a reflection. Rendered into a low-resolution layer and upscaled, so the
// edges are soft on purpose. Same uniform block as every visualizer shader (VisualizerBackground).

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

// Live level at a continuous band position, blended with a gentle synthetic motion when idle.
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
    vec2 uv = qt_TexCoord0;
    vec3 base = mix(color0.rgb, vec3(0.0), 0.6);
    base = mix(base, color2.rgb * 0.35, 0.35 * (1.0 - uv.y));

    // 2 x 32 bars across the width, bass at the centre.
    float d = abs(uv.x - 0.5) * 2.0;
    float pos = d * 32.0;
    float index = floor(pos);
    float local = fract(pos);
    float gap = smoothstep(0.06, 0.22, local) * (1.0 - smoothstep(0.78, 0.94, local));
    float level = band(index);

    const float axis = 0.56;
    float dy = uv.y - axis;
    float up = dy < 0.0 ? 1.0 : 0.55; // the lower half is the dimmer reflection
    float h = level * (dy < 0.0 ? 0.42 : 0.26) + 0.004;
    float ay = abs(dy);
    float body = (1.0 - smoothstep(h - 0.02, h, ay)) * gap;
    float glow = exp(-max(ay - h, 0.0) * 14.0) * 0.35 * gap;

    vec3 barColour = mix(color1.rgb, color3.rgb, clamp(ay / max(h, 0.01), 0.0, 1.0));
    barColour = mix(barColour, vec3(1.0), 0.15 * beat);
    vec3 rgb = base + barColour * (body * 0.9 + glow) * up;
    // A soft horizon line that breathes with the loudness.
    rgb += color1.rgb * exp(-ay * 220.0) * (0.25 + 0.5 * rms);
    fragColor = finish(rgb);
}
