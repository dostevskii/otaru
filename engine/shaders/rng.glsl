// Philox4x32-10 counter-based generator and the Poisson / lognormal samplers (plan 4, P4-R8).
// numpy model: docs/superpowers/research/2026-11-13-scripts/gpu_sampler_model.py (same word usage, order, stall test).
// Counter layout (research E.1): (pixel index y*W+x, slot, iteration, 0); slots 0..8 grain (3*c + l), 9 glare;
// key (grain_seed, 0). The samplers draw ONE Philox block from the counter, so the iteration word (counter.z) stays 0.

uvec4 philox4x32_10(uvec4 counter, uvec2 key) {
    uvec4 c = counter;
    uint k0 = key.x, k1 = key.y;
    for (int r = 0; r < 10; ++r) {
        if (r > 0) { k0 += 0x9E3779B9u; k1 += 0xBB67AE85u; }
        uint hi0, lo0, hi1, lo1;
        umulExtended(0xD2511F53u, c.x, hi0, lo0);
        umulExtended(0xCD9E8D57u, c.z, hi1, lo1);
        c = uvec4(hi1 ^ c.y ^ k0, lo1, hi0 ^ c.w ^ k1, lo0);
    }
    return c;
}

// 24 random bits, centred in the cell: never 0. The maximum (x >> 8 == 0xFFFFFF) is 1 - 2^-25, a float32 tie that
// rounds to exactly 1.0f (the numpy model does the same; P4-R11). Both uses are safe: Box-Muller takes log(u), which
// is finite at u = 1 (it is 0) and u is never 0 (and std_normal clamps -2 log(u) at 0 against a slightly negative log); the Poisson inversion's stall test ends the search when cdf cannot reach u.
float u01(uint x) { return float(x >> 8) * 5.9604644775390625e-8 + 2.98023223876953125e-8; }

// The argument of sqrt is clamped at 0: Vulkan only bounds log() to 2^-21 absolute on [0.5, 2], so at the top u values
// -2 log(u) may come out slightly negative (NaN otherwise). Bit-identical to numpy wherever the argument is >= 0.
float std_normal(uint a, uint b) {
    return sqrt(max(-2.0 * log(u01(a)), 0.0)) * cos(6.28318530717958647692 * u01(b));
}

#ifdef RNG_DEBUG_STALL
bool rng_stalled = false;   // probe only: set when the inversion ended through the stall test
#endif

// Float32 inversion for mu < 30 (research E.2/E14): smallest k with cdf(k) >= u, or the k where cdf stops growing.
uint poisson_inv(float mu, float u) {
    float pk = exp(-mu);
    float cdf = pk;
    uint k = 0u;
    while (cdf < u) {
        float pk1 = pk * mu / float(k + 1u);
        float cdf1 = cdf + pk1;
        if (!(cdf1 > cdf)) {   // float32 cdf stalled below u: keep k
#ifdef RNG_DEBUG_STALL
            rng_stalled = true;
#endif
            break;
        }
        ++k;
        pk = pk1;
        cdf = cdf1;
    }
    return k;
}

// K ~ Poisson(mu). mu < 30: poisson_inv with word 0. mu >= 30: round(mu + sqrt(mu) z + (z^2 - 1)/6), z from words 1
// and 2, clamped at 0.
uint poisson(float mu, uvec4 counter, uvec2 key) {
    if (!(mu > 0.0)) return 0u;
    uvec4 w = philox4x32_10(counter, key);
    if (mu < 30.0) return poisson_inv(mu, u01(w.x));
    float z = std_normal(w.y, w.z);
    float x = mu + sqrt(mu) * z + (z * z - 1.0) / 6.0;
    return uint(clamp(roundEven(x), 0.0, 4294967040.0));   // largest float < 2^32; the cast is undefined above
}

// exp(mu_ln + sigma_ln z); a, b are Philox words 0 and 1 of the draw's block.
float lognormal(float mu_ln, float sigma_ln, uint a, uint b) {
    if (sigma_ln < 1e-6) return exp(mu_ln);
    return exp(mu_ln + sigma_ln * std_normal(a, b));
}
