#version 440
// The Unrecorded mark forming (9.11.3): three record grooves grow out of the bottom of the
// circle toward their gap at the top, outer groove first, then the centre dot pops in.
// Geometry matches tools/brand/make_brand.py (256-unit canvas). One ALU-only pass: signed
// distances per groove (iq's sdArc), antialiased with fwidth, no textures, no branches that
// depend on neighbouring pixels.

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float progress; // 0 = nothing, 1 = the finished mark
    vec4 colorFrom; // gradient start (top left)
    vec4 colorTo;   // gradient end (bottom right)
};

const vec2 CENTER = vec2(128.0, 124.0);
const float HALF_STROKE = 7.5;
const float DOT = 13.0;

// Distance to an arc symmetric about the downward axis with half-aperture `a` (radians), round caps.
float sdGroove(vec2 p, float radius, float a) {
    p = vec2(abs(p.x), p.y);
    vec2 sc = vec2(sin(a), cos(a));
    float d = (sc.y * p.x > sc.x * p.y) ? length(p - sc * radius) : abs(length(p) - radius);
    return d - HALF_STROKE;
}

float easeOutCubic(float x) {
    float k = 1.0 - clamp(x, 0.0, 1.0);
    return 1.0 - k * k * k;
}

// The groove's share of the animation: each starts 0.12 later and takes 0.64 of it.
float grooveReveal(float index) {
    return easeOutCubic((progress - index * 0.12) / 0.64);
}

void main() {
    vec2 p = qt_TexCoord0 * 256.0 - CENTER;
    float d = 1e5;
    // radius, final half-aperture in degrees (measured from the bottom)
    float r0 = grooveReveal(0.0);
    float r1 = grooveReveal(1.0);
    float r2 = grooveReveal(2.0);
    if (r0 > 0.0) d = min(d, sdGroove(p, 86.0, radians(148.0) * r0));
    if (r1 > 0.0) d = min(d, sdGroove(p, 61.0, radians(152.0) * r1));
    if (r2 > 0.0) d = min(d, sdGroove(p, 36.0, radians(158.0) * r2));
    // The dot: a small overshoot as it lands (ease-out-back).
    float t = clamp((progress - 0.45) / 0.4, 0.0, 1.0);
    float u = t - 1.0; // negative: no pow() (undefined for a negative base)
    float back = 1.0 + 2.2 * u * u * u + 1.2 * u * u;
    d = min(d, length(p) - DOT * back * step(0.0001, t));

    float aa = max(fwidth(d), 1e-3);
    float alpha = clamp(0.5 - d / aa, 0.0, 1.0);
    // Linear gradient from (40,40) to (216,216) in canvas units.
    vec2 q = qt_TexCoord0 * 256.0 - vec2(40.0);
    float g = clamp(dot(q, vec2(176.0)) / (2.0 * 176.0 * 176.0), 0.0, 1.0);
    vec3 rgb = mix(colorFrom.rgb, colorTo.rgb, g);
    fragColor = vec4(rgb * alpha, alpha) * qt_Opacity;
}
