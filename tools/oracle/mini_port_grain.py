"""Independent numpy re-implementation of spektrafilm's grain (sub-layer path) and print glare, written from the
plan-4 research document (sections B.1-B.4) and moved to 28bf883 in plan 10 task 1: the grain size from the film's
rms_granularity (the exact realized peak over the sub-layer curves, grain.py:171-200@28bf883), the finishing order
micro-structure -> blur -> multiplicative unsharp mask -> - density_min (grain.py:277-289@28bf883); the single-layer
path is gone (28bf883 treats one layer as the one-sub-layer case). The random draws are INPUTS (injected), so the
deterministic part can be checked exactly against spektrafilm; draw_params() gives the sampler parameters for a GPU
or numpy sampler.
Blurs reuse mini_port_spatial.gauss2d (plan-3 port of fast_gaussian_filter). Parameterised by dtype.

Shapes: cmy H x W x 3 (channel c = C, M, Y dye layer of the film, index 0..2), layers H x W x 3 x 3 = [.., sublayer,
channel], counts K the same shape (integers), micro and glare fields H x W x 3 and H x W."""
import numpy as np

from mini_port_spatial import gauss2d


def searchsorted_right(xa, x):
    """numba's np.searchsorted(xa, x, side='right') for a scalar x, vectorised: the binary search of
    numba/np/arraymath.py _searchsorted with cmp = (a <= b). On a non-monotone axis the result is whatever this exact
    probe sequence finds (B.2)."""
    lo = np.zeros(x.shape, np.int64)
    hi = np.full(x.shape, len(xa), np.int64)
    for _ in range(int(np.ceil(np.log2(len(xa) + 1))) + 1):
        act = lo < hi
        mid = lo + ((hi - lo) >> 1)
        le = xa[np.minimum(mid, len(xa) - 1)] <= x
        lo = np.where(act & le, mid + 1, lo)
        hi = np.where(act & ~le, mid, hi)
    return lo


def interp1(x, xa, fp):
    """fast_interp for one channel with a common axis xa (K,) and K x L values fp: endpoints outside, reciprocal
    differences (0 for a zero step) inside."""
    K = len(xa)
    dx = np.diff(xa)
    inv = np.where(dx != 0, 1.0 / np.where(dx != 0, dx, 1.0), 0.0).astype(x.dtype)
    idx = searchsorted_right(xa, x)
    low = np.clip(idx - 1, 0, K - 2)
    t = (x - xa[low]) * inv[low]
    y = fp[low] + t[..., None] * (fp[low + 1] - fp[low])
    y = np.where((x <= xa[0])[..., None], fp[0], y)
    y = np.where((x >= xa[K - 1])[..., None], fp[K - 1], y)
    return y


def layer_densities(cmy, dcn, dcl, positive):
    """interp_density_cmy_layers: density of each sub-layer from the channel density (B.2)."""
    dt = cmy.dtype
    out = np.empty(cmy.shape[:2] + (3, 3), dt)
    s = -1.0 if positive else 1.0
    for c in range(3):
        out[:, :, :, c] = interp1(s * cmy[:, :, c], (s * dcn[:, c]).astype(dt), dcl[:, :, c].astype(dt))
    return out


RMS_APERTURE_AREA_UM2 = np.pi * 24.0 ** 2   # the 48 um aperture of the RMS granularity (ISO 6328)


def grain_consts(dcl, g, pixel_um):
    """Per (sublayer, channel) constants of apply_grain (B.3; grain.py:202-248@28bf883), float64 (CPU precompute).
    The coarsest sub-layer area a1 [channel] makes the realized peak variance over the exposure axis,
    max_x sum_l (scale_l / frac_l) D_l(x) (Dmax_l - u D_l(x)) on absolute (floor-inclusive) densities, equal to
    (rms_granularity / 1000)^2 * A48 / a1; sub-layer l has the area a1 * scale_l."""
    dml = np.nanmax(dcl, axis=0)                                     # [sl, ch]
    frac = dml / dml.sum(axis=0)[None, :]
    dmin_l = frac * np.asarray(g.density_min, float)[None, :]
    dmax_l = dml + dmin_l
    u = np.asarray(g.uniformity, float)
    scales = np.asarray(g.particle_scale_sublayers, float)[:dcl.shape[1]]
    d_abs = np.nan_to_num(dcl) + dmin_l[None]                        # [le, sl, ch]
    var = (scales[None, :, None] / frac[None]) * d_abs * (dmax_l[None] - u[None, None, :] * d_abs)
    peak = np.nanmax(var.sum(axis=1), axis=0)                        # [ch]
    a1 = (np.asarray(g.rms_granularity, float) / 1000.0) ** 2 * RMS_APERTURE_AREA_UM2 / np.maximum(peak, 1e-9)
    n = pixel_um ** 2 * frac / (a1[None, :] * scales[:, None])
    od = dmax_l / n
    return dict(dmin_l=dmin_l, dmax_l=dmax_l, n=n, od=od, u=u, a1=a1, sigma_dye=g.blur_dye_clouds_um * np.sqrt(od))


def mult_usm(img, sigma, amount, eps=1e-6):
    """apply_multiplicative_unsharp_mask (diffusion.py:24-58@28bf883): D = max(img, 0), out = 0 where D <= 0, else
    max(D, eps)^(1 + amount) / max(G_sigma * D, eps)^amount; then each channel times sum(D) / sum(out) (when > 0)."""
    if sigma <= 0 or amount <= 0:
        return img
    dt = img.dtype.type
    D = np.maximum(img, dt(0))
    G = np.maximum(np.stack([gauss2d(D[..., c], sigma) for c in range(D.shape[-1])], -1), dt(eps))
    out = np.where(D <= 0, dt(0), np.maximum(D, dt(eps)) ** dt(1 + amount) / G ** dt(amount))
    for c in range(out.shape[-1]):
        s = out[..., c].sum()
        if s > 0:
            out[..., c] *= D[..., c].sum() / s
    return out


def draw_params(cmy, dcn, dcl, positive, g, pixel_um):
    """Sampler inputs per layer: p (development probability), sat (saturation), lam = n/sat (Poisson mean of
    the seeds); the count K ~ Binomial(Poisson(lam), p), i.e. in distribution K ~ Poisson(lam*p) (B.3)."""
    k = grain_consts(dcl, g, pixel_um)
    d = layer_densities(cmy, dcn, dcl, positive) + k["dmin_l"]
    p = np.clip(d / k["dmax_l"], 1e-6, 1 - 1e-6)
    sat = 1 - p * k["u"][None, None, None, :] * (1 - 1e-6)
    return p, sat, k["n"][None, None] / sat, k


def grain(cmy, counts, dcn, dcl, positive, g, pixel_um, micro=None, dt=np.float64):
    """Deterministic part of apply_grain given the binomial counts K (and the micro-structure lognormal field when it
    is active). cmy is the develop output after the DIR re-interpolation."""
    cmy = cmy.astype(dt)
    k = grain_consts(dcl, g, pixel_um)
    d = layer_densities(cmy, dcn, dcl, positive) + k["dmin_l"].astype(dt)
    out = np.zeros(cmy.shape, dt)
    for c in range(3):
        for sl in range(3):
            dmax, od = dt(k["dmax_l"][sl, c]), dt(k["od"][sl, c])
            p = np.clip(d[:, :, sl, c] / dmax, dt(1e-6), dt(1 - 1e-6))
            sat = dt(1) - p * dt(k["u"][c]) * dt(1 - 1e-6)
            gl = counts[:, :, sl, c].astype(dt) * od * sat
            if g.blur_dye_clouds_um > 0:
                gl = gauss2d(gl, g.blur_dye_clouds_um * np.sqrt(k["od"][sl, c]))
            out[:, :, c] += gl
    mb, ms = g.micro_structure[0] / pixel_um, g.micro_structure[1] * 0.001 / pixel_um
    if ms > 0.05:                       # never at realistic sizes (B.3)
        clump = micro.astype(dt)
        if mb > 0.4:
            clump = np.stack([gauss2d(clump[..., c], mb) for c in range(3)], -1)
        out *= clump
    if g.blur > 0:
        out = np.stack([gauss2d(out[..., c], g.blur) for c in range(3)], -1)
    out = mult_usm(out, g.mult_usm_sigma, g.mult_usm_amount)
    out -= np.asarray(g.density_min, float).astype(dt)
    return out


def glare_amount(field, gp, dt=np.float64):
    """compute_random_glare_amount given the lognormal field (mean percent, std roughness*percent): blur, /100."""
    return gauss2d(field.astype(dt), gp.blur) / dt(100)


def add_glare(xyz, field, gp, illuminant_xyz, dt=np.float64):
    return xyz.astype(dt) + glare_amount(field, gp, dt)[:, :, None] * illuminant_xyz.astype(dt)[None, None, :]


def lognormal_params(mean, std):
    """fast_lognormal_from_mean_std: sigma^2 = ln(1 + s^2/m^2), mu = ln m - sigma^2/2; value = exp(mu + sigma z)."""
    s2 = np.log(1.0 + std * std / (mean * mean))
    return np.log(mean) - s2 / 2.0, np.sqrt(s2)
