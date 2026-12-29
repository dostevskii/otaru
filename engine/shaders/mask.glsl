// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-12-16 (NOTICE).
// Mask formulas (plan 24, P24-R4), one place for the mask shaders (mask_stamp, mask_part); the CPU twins are in engine/mask.cpp.

// smoothstep(e0, e1, x); equal edges a step at the edge, by a branch (MaskBaker.swift smooth_edges)
float mask_smooth_edges(float e0, float e1, float x) {
    if (e0 == e1) return x < e0 ? 0.0 : 1.0;
    float t = clamp((x - e0) / (e1 - e0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

float mask_s01(float t) { return t * t * (3.0 - 2.0 * t); }

// The linear gradient at metric point q: a and d = b - a metric, l2 = |d|^2; c = 1 - s(clamp(t, 0, 1)), t = (q - a).d / l2; a = b
// (l2 0) gives 0.
float mask_linear(vec2 q, vec2 a, vec2 d, float l2) {
    if (!(l2 > 0.0)) return 0.0;
    return 1.0 - mask_s01(clamp(dot(q - a, d) / l2, 0.0, 1.0));
}

// The radial at metric point q: c = 1 - smoothstep(1 - feather, 1, |R(-angle)(q - centre) / (rx, ry)|); cs, sn = cos, sin of the
// angle (+ clockwise, y down), inv_r = 1 / (rx, ry).
float mask_radial(vec2 q, vec2 centre, float cs, float sn, vec2 inv_r, float feather) {
    vec2 r = q - centre;
    vec2 uv = vec2(r.x * cs + r.y * sn, -r.x * sn + r.y * cs) * inv_r;
    return 1.0 - mask_smooth_edges(1.0 - feather, 1.0, length(uv));
}

// invert: c -> 1 - c first; join 0 add m + c - mc, 1 subtract m (1 - c), 2 intersect mc.
float mask_join(float m, float c, uint join, bool invert) {
    if (invert) c = 1.0 - c;
    return join == 0u ? m + c - m * c : join == 1u ? m * (1.0 - c) : m * c;
}

// Layer2Local.swift l2MaskSample on a w x h plane at S point s (inside [0, 1]^2): bilinear between texel centres, edges clamped.
// ij = (x0, y0, x1, y1), the four texels; t the weights; mask_bilinear(v(x0,y0), v(x1,y0), v(x0,y1), v(x1,y1), t) the value.
void mask_sample_at(vec2 s, int w, int h, out ivec4 ij, out vec2 t) {
    float x = clamp(s.x * float(w) - 0.5, 0.0, float(w - 1)), y = clamp(s.y * float(h) - 0.5, 0.0, float(h - 1));
    int x0 = int(x), y0 = int(y);
    ij = ivec4(x0, y0, min(x0 + 1, w - 1), min(y0 + 1, h - 1));
    t = vec2(x - float(x0), y - float(y0));
}
float mask_bilinear(float v00, float v10, float v01, float v11, vec2 t) {
    float top = v00 + (v10 - v00) * t.x, bot = v01 + (v11 - v01) * t.x;
    return top + (bot - top) * t.y;
}

// One dab on a texel at rho = distance / radius (stamp_cpu, plan 29 decision 9): a = flow (1 - smoothstep(hard, 1, rho)); above
// the stroke's c here (c' = a), paint v + (a - c) / (1 - c) max(D - v, 0), erase v (1 - (a - c) D / (1 - c D)). rho >= 1, or a
// not above c, leaves v and c as they are.
void mask_dab(inout float v, inout float c, float rho, float flow, float hard, float density, bool erase) {
    if (!(rho < 1.0)) return;
    float a = flow * (1.0 - mask_smooth_edges(hard, 1.0, rho));
    if (!(a > c)) return;
    v = erase ? v * (1.0 - (a - c) * density / (1.0 - c * density)) : v + (a - c) / (1.0 - c) * max(density - v, 0.0);
    c = a;
}
