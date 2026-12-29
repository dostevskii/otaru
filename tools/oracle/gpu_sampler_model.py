"""numpy model of the GPU sampler recommended in the plan-4 research (section E), float32 where the GPU would be:
Philox4x32-10 counter-based generator (Salmon et al. 2011, Random123), keyed by the photo seed, counter =
(pixel index, draw slot, 0, 0); one Philox block per (pixel, layer) gives the 4 x u32 used by one draw.

  count K ~ Poisson(mu), mu = lam * p (= n p / sat): the thinned Poisson that Binomial(Poisson(lam), p) equals
  in distribution (B.3). mu < T: inversion (sequential search, one uniform); mu >= T: round(mu + sqrt(mu) z), z from
  Box-Muller on two uniforms, clamped at 0 (Python's fast_stats uses T = 30 for its Poisson step); optionally
  + (z^2 - 1)/6 (first Cornish-Fisher term: Poisson skewness).
  glare field: exp(m + s z), (m, s) from fast_lognormal_from_mean_std's formulas.
"""
import numpy as np

M0, M1 = np.uint64(0xD2511F53), np.uint64(0xCD9E8D57)
W0, W1 = np.uint64(0x9E3779B9), np.uint64(0xBB67AE85)
MASK = np.uint64(0xFFFFFFFF)


def philox4x32_10(c0, c1, c2, c3, k0, k1):
    """Vectorised Philox4x32-10. All inputs uint32-valued arrays/scalars; returns four uint64 arrays (u32 values)."""
    c = [np.asarray(v, np.uint64) & MASK for v in (c0, c1, c2, c3)]
    k0, k1 = np.uint64(k0) & MASK, np.uint64(k1) & MASK
    for r in range(10):
        if r:
            k0, k1 = (k0 + W0) & MASK, (k1 + W1) & MASK
        p0, p1 = M0 * c[0], M1 * c[2]              # < 2^64, exact in uint64
        hi0, lo0 = p0 >> np.uint64(32), p0 & MASK
        hi1, lo1 = p1 >> np.uint64(32), p1 & MASK
        c = [hi1 ^ c[1] ^ k0, lo1, hi0 ^ c[3] ^ k1, lo0]
    return c


def u01(x):
    """u32 -> float32 in (0, 1): (x >> 8) * 2^-24 + 2^-25 (24 random bits, never 0 or 1)."""
    return ((x >> np.uint64(8)).astype(np.float32) * np.float32(2.0 ** -24) + np.float32(2.0 ** -25)).astype(np.float32)


def normal(u1, u2):
    return (np.sqrt(np.float32(-2) * np.log(u1)) * np.cos(np.float32(2 * np.pi) * u2)).astype(np.float32)


def poisson(mu, slot, seed, T=30.0, max_iter=200, cf=False):
    # max_iter only bounds this numpy loop; the stall test ends every search long before (E14)
    """K ~ Poisson(mu) per pixel; mu float array H x W, slot = draw slot (0..8 grain, 9 glare).
    cf=True adds the first Cornish-Fisher term (z^2 - 1)/6 above T, which restores the Poisson skewness 1/sqrt(mu)."""
    H, W = mu.shape
    idx = np.arange(H * W, dtype=np.uint64).reshape(H, W)
    w = philox4x32_10(idx, slot, 0, 0, seed & 0xFFFFFFFF, seed >> 32)
    mu32 = mu.astype(np.float32)
    # inversion for small means
    u = u01(w[0])
    k = np.zeros((H, W), np.float32)
    pk = np.exp(-mu32).astype(np.float32)
    cdf = pk.copy()
    small = mu32 < np.float32(T)
    live = small.copy()
    for i in range(max_iter):
        live &= cdf < u
        if not live.any():
            break
        k1 = k + 1
        pk1 = (pk * mu32 / k1).astype(np.float32)
        cdf1 = (cdf + pk1).astype(np.float32)
        adv = live & (cdf1 > cdf)   # float32 cdf can stall below u (u up to 1 - 2^-25): stop there, keep k
        live &= adv
        k, pk, cdf = np.where(adv, k1, k), np.where(adv, pk1, pk), np.where(adv, cdf1, cdf)
    z = normal(u01(w[1]), u01(w[2]))
    x = mu32 + np.sqrt(mu32) * z
    if cf:
        x = x + (z * z - np.float32(1)) / np.float32(6)
    big = np.maximum(np.rint(x), 0).astype(np.float32)
    return np.where(small, k, big)


def lognormal(mean, std, shape, slot, seed):
    H, W = shape
    idx = np.arange(H * W, dtype=np.uint64).reshape(H, W)
    w = philox4x32_10(idx, slot, 0, 0, seed & 0xFFFFFFFF, seed >> 32)
    s2 = np.log1p(std * std / (mean * mean))
    m, s = np.float32(np.log(mean) - s2 / 2), np.float32(np.sqrt(s2))
    return np.exp(m + s * normal(u01(w[0]), u01(w[1]))).astype(np.float32)


if __name__ == "__main__":
    # Random123 known-answer vectors (kat_vectors, philox4x32 R=10)
    kat = [((0, 0, 0, 0), (0, 0), (0x6627e8d5, 0xe169c58d, 0xbc57ac4c, 0x9b00dbd8)),
           ((0xffffffff,) * 4, (0xffffffff,) * 2, (0x408f276d, 0x41c83b0e, 0xa20bc7c6, 0x6d5451fd)),
           ((0x243f6a88, 0x85a308d3, 0x13198a2e, 0x03707344), (0xa4093822, 0x299f31d0),
            (0xd16cfe09, 0x94fdcceb, 0x5001e420, 0x24126ea1))]
    for ctr, key, want in kat:
        got = tuple(int(v) for v in philox4x32_10(*ctr, *key))
        print(f"KAT ctr {[hex(v) for v in ctr]} key {[hex(v) for v in key]}: {[hex(v) for v in got]} ok={got == want}")
        assert got == want
    for T, m in ((30, 0.2), (30, 3.7), (30, 29.0), (30, 31.0), (30, 120.0)):
        k = poisson(np.full((512, 512), m), 0, 12345, T=T)
        print(f"Poisson mu={m} T={T}: mean {k.mean():.4f} var {k.var():.4f} (exact: {m}, {m} + 1/12 above T)")
