// One pass of spektrafilm's separable FIR (_fir_2d_fused, research C.2) on the FIR channels of pixel-interleaved RGB,
// along columns (vertical = 1) or rows: dst[i] = sum over k = -r..r of src[reflect(i + k)] * w[k + r], accumulated from
// 0 in k order, per channel with its own radius. A channel with radius nibble 15 is not touched (an IIR channel); radius 0
// with weight 1 copies. The kernels are symmetric, so only the centre and one side are passed: w[10 c + |k|].
// Away from the edges no index is reflected (its remainder took half the time on an Apple M3 Pro).
// reflect = scipy 'reflect' (d c b a | a b c d | d c b a) over any number of periods.
layout(local_size_x = 16, local_size_y = 16) in;
layout(std430, binding = 0) readonly buffer Src { float src[]; };
layout(std430, binding = 1) writeonly buffer Dst { float dst[]; };
#ifdef ADD
// blur_fir_add.comp: the result v is not stored but added up, in the expression of axpby.comp: acc = ka * v + kb * v (add 1, the first of a
// sum) or ka * acc + kb * v (2), then with blend acc = ba * other + bb * acc. As blur_iir.comp's add and blend; the push constants are full,
// so the numbers lie in a buffer, `slot` of them.
layout(std430, binding = 2) buffer Acc { float acc[]; };
layout(std430, binding = 3) readonly buffer Other { float other[]; };   // only when blend != 0; may be src's own source, never acc
struct Sum { float ka, kb; uint add, blend; float ba[3], bb[3]; };
layout(std430, binding = 4) readonly buffer Sums { Sum sums[]; };
#endif
// wv: width | slot << 20 | vertical << 31; hr: height | radii << 20 (4 bits per channel, channel c at bit 20 + 4 c).
layout(push_constant) uniform P { uint wv, hr; float w[30]; } p;

// Half-sample symmetric about -0.5 with period 2n: fold i < 0 onto -i - 1, then mirror the upper half period.
uint reflect_idx(int i, uint n) {
    if (uint(i) < n) return uint(i);
    uint j = uint(i < 0 ? -i - 1 : i) % (2u * n);
    return j < n ? j : 2u * n - 1u - j;
}

void put(uint k, uint c, float v) {
#ifdef ADD
    uint i = (p.wv >> 20) & 0x7ffu;
    float s = sums[i].ka * (sums[i].add == 1u ? v : acc[k]) + sums[i].kb * v;
    acc[k] = sums[i].blend == 0u ? s : sums[i].ba[c] * other[k] + sums[i].bb[c] * s;
#else
    dst[k] = v;
#endif
}

void main() {
    uint width = p.wv & 0xfffffu, height = p.hr & 0xfffffu;
    bool vertical = (p.wv >> 31) != 0u;
    uvec2 g = gl_GlobalInvocationID.xy;
    if (g.x >= width || g.y >= height) return;
    int r0 = int((p.hr >> 20) & 15u), r1 = int((p.hr >> 24) & 15u), r2 = int((p.hr >> 28) & 15u);
    bool a0 = r0 != 15, a1 = r1 != 15, a2 = r2 != 15;
    int rmax = max(max(a0 ? r0 : 0, a1 ? r1 : 0), a2 ? r2 : 0);
    float s0 = 0.0, s1 = 0.0, s2 = 0.0;
    uint at = (g.y * width + g.x) * 3u, step = vertical ? 3u * width : 3u;
    uint here = vertical ? g.y : g.x, n = vertical ? height : width;
    if (here >= uint(rmax) && here + uint(rmax) < n) {   // the whole kernel inside
        uint base = at - uint(rmax) * step;
        for (int k = -rmax; k <= rmax; ++k, base += step) {
            int a = abs(k);
            if (a0 && a <= r0) s0 += src[base] * p.w[a];
            if (a1 && a <= r1) s1 += src[base + 1u] * p.w[10 + a];
            if (a2 && a <= r2) s2 += src[base + 2u] * p.w[20 + a];
        }
    } else {
        for (int k = -rmax; k <= rmax; ++k) {
            uint base = vertical ? (reflect_idx(int(g.y) + k, height) * width + g.x) * 3u : (g.y * width + reflect_idx(int(g.x) + k, width)) * 3u;
            int a = abs(k);
            if (a0 && a <= r0) s0 += src[base] * p.w[a];
            if (a1 && a <= r1) s1 += src[base + 1u] * p.w[10 + a];
            if (a2 && a <= r2) s2 += src[base + 2u] * p.w[20 + a];
        }
    }
    uint o = (g.y * width + g.x) * 3u;
    if (a0) put(o, 0u, s0);
    if (a1) put(o + 1u, 1u, s1);
    if (a2) put(o + 2u, 2u, s2);
}
