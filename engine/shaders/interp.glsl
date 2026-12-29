// fast_interp for one channel (research D.1). The including shader declares `float tab[]` (a storage buffer) holding
// the curve axis and curves; `ax` is the offset of the 256-node axis, `cv` the offset of a {256,3} curve table.
//   x <= xa[0] -> y[0]; x >= xa[255] -> y[255]; else low = (first node > x) - 1 and
//   y = y[low] + (x - xa[low]) * inv_dx[low] * (y[low+1] - y[low])
const uint INTERP_N = 256u;

float interp_curve(float x, uint ax, uint cv, uint ch) {
    if (x <= tab[ax]) return tab[cv + ch];
    if (x >= tab[ax + INTERP_N - 1u]) return tab[cv + (INTERP_N - 1u) * 3u + ch];
    uint lo = 0u, hi = INTERP_N - 1u;   // invariant: xa[lo] <= x < xa[hi]
    while (hi - lo > 1u) {
        uint mid = (lo + hi) >> 1u;
        if (tab[ax + mid] <= x) lo = mid; else hi = mid;
    }
    float dx = tab[ax + lo + 1u] - tab[ax + lo];
    float t = (x - tab[ax + lo]) * (dx != 0.0 ? 1.0 / dx : 0.0);
    float y0 = tab[cv + lo * 3u + ch];
    return y0 + t * (tab[cv + (lo + 1u) * 3u + ch] - y0);
}
