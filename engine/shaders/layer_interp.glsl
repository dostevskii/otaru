// Sub-layer densities of one film channel (research B.2): numba's fast_interp of the sub-layer curves on the
// normalised density axis, with np.searchsorted's probe sequence. The axis is not monotone, so this search is kept
// apart from interp.glsl (P4-R9). The including shader declares `float tab[]` holding the table of
// layer_interp_table() (engine/precompute/grain.hpp) at offset 0: tab[0] = sign, then per channel axis_hi, axis_lo,
// inv_dx {256 each} and the layers {256,3}. axis_hi is the float64 axis rounded up, so `axis_hi <= x` is exactly
// numba's float64 comparison for a float32 x, and (x - axis_hi) - axis_lo is x - axis in float32 without the axis'
// rounding error.
const uint LI_N = 256u, LI_BLOCK = 6u * LI_N;

vec3 li_node(uint fp, uint i) { return vec3(tab[fp + 3u * i], tab[fp + 3u * i + 1u], tab[fp + 3u * i + 2u]); }

// Layers 0..2 of channel c for the channel density `density` (negated with the axis for positive film).
vec3 layer_interp(float density, uint c) {
    float x = tab[0] * density;
    uint hi = 1u + c * LI_BLOCK, lo = hi + LI_N, inv = lo + LI_N, fp = inv + LI_N;
    if (x < tab[hi] || (x == tab[hi] && tab[lo] == 0.0)) return li_node(fp, 0u);   // x <= axis[0]
    if (x >= tab[hi + LI_N - 1u]) return li_node(fp, LI_N - 1u);
    uint a = 0u, b = LI_N;   // numba _searchsorted, side='right'
    while (a < b) {
        uint mid = a + ((b - a) >> 1u);
        if (tab[hi + mid] <= x) a = mid + 1u; else b = mid;
    }
    uint low = clamp(a, 1u, LI_N - 1u) - 1u;   // a is 1..255 here (research B.2); the clamp only keeps a NaN x in range
    precise float t = ((x - tab[hi + low]) - tab[lo + low]) * tab[inv + low];   // precise: no rewrite to x - (hi + lo)
    vec3 y0 = li_node(fp, low);
    return y0 + t * (li_node(fp, low + 1u) - y0);
}
