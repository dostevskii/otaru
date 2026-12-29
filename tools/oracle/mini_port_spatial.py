"""Independent numpy re-implementation of spektrafilm's spatial effects (3bb2c2d; plan 10: the DIR correction of
28bf883 with the Langmuir donor / receiver, see run()), written from the plan-3 research document's formulas,
parameterised by dtype. Uses no spektrafilm code for the effects themselves; the per-pixel
path reuses mini_port.py (plan 2). Every function takes H x W x 3 arrays.

Sections of the document: C.2 (FIR), C.3 (Young-van Vliet), C.4 (exponential mixture), C.5 (mist convolution), B.2-B.8 (effects).
G.2: IIR_FORM = 'cascade' is the recommended float32 form."""
import math
import numpy as np

# ---------------------------------------------------------------- C.2 small-sigma FIR (scipy 'reflect' borders)
SMALL_SIGMA_MAX = 3.0


def gauss_kernel(sigma, truncate):
    r = int(truncate * sigma + 0.5)
    x = np.arange(-r, r + 1, dtype=np.float64)
    k = np.exp(-0.5 * (x / sigma) ** 2)
    return k / k.sum(), r


def reflect_idx(i, n):
    """scipy.ndimage 'reflect' = half-sample symmetric: d c b a | a b c d | d c b a (any number of periods)."""
    i = np.mod(i, 2 * n)
    return np.where(i >= n, 2 * n - 1 - i, i)


def fir_axis(x, k, r, axis):
    n = x.shape[axis]
    xp = np.take(x, reflect_idx(np.arange(-r, n + r), n), axis=axis)
    out = np.zeros_like(x)
    for t in range(2 * r + 1):
        sl = [slice(None)] * x.ndim
        sl[axis] = slice(t, t + n)
        out += xp[tuple(sl)] * x.dtype.type(k[t])
    return out


def fir2d(x, sigma, truncate):
    k, r = gauss_kernel(sigma, truncate)
    return fir_axis(fir_axis(x, k, r, 0), k, r, 1)   # vertical then horizontal, like _fir_2d_fused


# ---------------------------------------------------------------- C.3 Young & van Vliet 2002 recursive Gaussian
def yvv_coeffs(sigma):
    q = 0.98711 * sigma - 0.96330 if sigma >= 2.5 else 3.97156 - 4.14554 * math.sqrt(1.0 - 0.26891 * sigma)
    q2, q3 = q * q, q * q * q
    b0 = 1.57825 + 2.44413 * q + 1.4281 * q2 + 0.422205 * q3
    b1 = 2.44413 * q + 2.85619 * q2 + 1.26661 * q3
    b2 = -(1.4281 * q2 + 1.26661 * q3)
    b3 = 0.422205 * q3
    return 1.0 - (b1 + b2 + b3) / b0, b1 / b0, b2 / b0, b3 / b0


IIR_FORM = "direct"   # "direct" (as spektrafilm), "unitgain" (B from the rounded b's), "cascade" (G.2 float32 form)


def yvv_cascade(sigma):
    """Factor 1 - b1 z^-1 - b2 z^-2 - b3 z^-3 = (1 - p z^-1)(1 - c1 z^-1 - c2 z^-2) in float64 (one real pole p,
    one complex pair r, r*: c1 = 2 Re r, c2 = -|r|^2). Each section has unit DC gain."""
    _, b1, b2, b3 = yvv_coeffs(sigma)
    roots = np.roots([1.0, -b1, -b2, -b3])
    p = float(roots[np.argmin(np.abs(roots.imag))].real)
    c1, c2 = b1 - p, -b3 / p
    return p, c1, c2


def iir_axis_cascade(x, sigma, axis):
    """Same filter and same edge states as iir_axis, as a 1st-order + 2nd-order section in difference form."""
    p, c1, c2 = (x.dtype.type(c) for c in yvv_cascade(sigma))
    a, g = x.dtype.type(1) - p, x.dtype.type(1) - c1 - c2
    X = np.moveaxis(x, axis, 0)
    out = np.empty_like(X)

    def sweep(src, rng, u1, w1, w2):
        for i in rng:
            u = u1 + a * (src[i] - u1)
            w = w1 + g * (u - w1) - c2 * (w1 - w2)
            out[i] = w
            u1, w2, w1 = u, w1, w
    sweep(X, range(X.shape[0]), X[0], X[0], X[0])
    e = out[-1].copy()
    sweep(out, range(X.shape[0] - 1, -1, -1), e, e, e)
    return np.moveaxis(out, 0, axis)


def iir_axis(x, sigma, axis):
    """Causal pass with state = first sample, anti-causal pass with state = last causal output (replicate-like)."""
    if IIR_FORM == "cascade":
        return iir_axis_cascade(x, sigma, axis)
    B, b1, b2, b3 = (x.dtype.type(c) for c in yvv_coeffs(sigma))
    if IIR_FORM == "unitgain":
        B = x.dtype.type(1.0 - (float(b1) + float(b2) + float(b3)))
    X = np.moveaxis(x, axis, 0)
    out = np.empty_like(X)
    w1 = w2 = w3 = X[0]
    for i in range(X.shape[0]):
        w = B * X[i] + b1 * w1 + b2 * w2 + b3 * w3
        out[i] = w
        w3, w2, w1 = w2, w1, w
    y1 = y2 = y3 = out[-1].copy()
    for i in range(X.shape[0] - 1, -1, -1):
        y = B * out[i] + b1 * y1 + b2 * y2 + b3 * y3
        out[i] = y
        y3, y2, y1 = y2, y1, y
    return np.moveaxis(out, 0, axis)


def gauss2d(x, sigma, truncate=3.0):
    """fast_gaussian_filter on one channel: sigma >= 3 -> IIR (horizontal then vertical), 0 < sigma < 3 -> FIR."""
    sigma = float(sigma)
    if sigma <= 0:
        return x.copy()
    if sigma >= SMALL_SIGMA_MAX:
        return iir_axis(iir_axis(x, sigma, 1), sigma, 0)
    return fir2d(x, sigma, truncate)


def gauss(img, sigma, truncate=3.0):
    s = np.broadcast_to(np.asarray(sigma, np.float64), (img.shape[2],))
    return np.stack([gauss2d(img[..., c], s[c], truncate) for c in range(img.shape[2])], -1)


# ---------------------------------------------------------------- C.4 2D exponential as a 3-Gaussian mixture
EXP_FIT3 = ((0.1633, 0.5360), (0.6496, 1.5236), (0.1870, 2.7684))   # (amplitude, sigma / lambda)


def expo(img, lam, truncate=3.0):
    lam = np.asarray(lam, np.float64)
    out = None
    for a, ratio in EXP_FIT3:
        c = gauss(img, ratio * lam, truncate) * img.dtype.type(a)
        out = c if out is None else out + c
    return out


# ---------------------------------------------------------------- B.2 highlight boost (image-global max)
def boost(x, boost_ev, boost_range, protect_ev, midgray=0.184, max_raw=None):
    if boost_ev == 0:
        return x.copy()
    m = float(np.max(x)) if max_raw is None else max_raw
    if m == 0.0:
        return np.zeros_like(x)
    x0r = min(max(midgray * 2.0 ** protect_ev, 0.0), m)
    if x0r == m:
        return x.copy()
    a = 28.0 ** (1.0 - boost_range)
    x0 = x0r / m
    k = (2.0 ** boost_ev - 1.0) / (math.exp(a * (1 - x0)) - a * (1 - x0) - 1.0)
    dt = x.dtype.type
    dx = (x - dt(x0r)) * dt(1.0 / m)
    return np.where(x <= dt(x0r), x, x + dt(k * m) * (np.exp(dt(a) * dx) - dt(a) * dx - dt(1.0)))


# ---------------------------------------------------------------- B.5 halation (scatter + back-reflection)
def halation(raw, h, pixel_um):
    s, w = h["scatter_amount"], np.asarray(h["scatter_tail_weight"], np.float64)
    sc = np.asarray(h["scatter_core_um"], np.float64) * h["scatter_spatial_scale"] / pixel_um
    st = np.asarray(h["scatter_tail_um"], np.float64) * h["scatter_spatial_scale"] / pixel_um
    dt = raw.dtype.type
    if s > 0 and (np.any(sc > 0) or np.any(st > 0)):
        core = gauss(raw, np.maximum(sc, 1e-6))
        tail = expo(raw, np.maximum(st, 1e-6))
        raw = dt(1 - s) * raw + dt(s) * ((1 - w).astype(raw.dtype) * core + w.astype(raw.dtype) * tail)
    a = np.asarray(h["halation_strength"], np.float64) * h["halation_amount"]
    sh = np.asarray(h["halation_first_sigma_um"], np.float64) * h["halation_spatial_scale"] / pixel_um
    N, rho = int(h["halation_n_bounces"]), float(h["halation_bounce_decay"])
    if N >= 1 and np.any(a > 0) and np.any(sh > 0):
        dec = np.array([rho ** (k - 1) for k in range(1, N + 1)]); dec /= dec.sum()
        acc = np.zeros_like(raw)
        for k in range(1, N + 1):
            acc += dt(dec[k - 1]) * gauss(raw, np.maximum(sh * math.sqrt(k), 1e-6))
        raw = raw + a.astype(raw.dtype) * acc
        if h["halation_renormalize"]:
            raw = raw / (1 + a).astype(raw.dtype)
    return raw


# ---------------------------------------------------------------- B.3 diffusion (mist) filter
FAMILIES = {   # core / halo / bloom: (lambda_um, spread, n[, alpha]); weights; halo warmth base; total gain
    "glimmerglass":   dict(core=(10, 1.5, 2), halo=(50, 2.0, 3), bloom=(260, 2.5, 4, 3.2), w=(0.60, 0.30, 0.10), warm=0.0, gain=0.65),
    "black_pro_mist": dict(core=(16, 1.5, 2), halo=(95, 2.0, 3), bloom=(380, 2.5, 4, 3.5), w=(0.40, 0.47, 0.13), warm=0.65, gain=0.75),
    "pro_mist":       dict(core=(14, 1.5, 2), halo=(150, 2.0, 3), bloom=(650, 2.5, 4, 2.9), w=(0.28, 0.42, 0.30), warm=0.40, gain=1.05),
    "cinebloom":      dict(core=(20, 1.5, 2), halo=(200, 2.0, 3), bloom=(1000, 2.5, 4, 2.5), w=(0.22, 0.30, 0.48), warm=0.85, gain=1.00),
}
WARMTH_AXIS = np.array([1.30, 0.15, -1.45])


def mist_strength_to_ps(strength, family):
    if strength <= 0:
        return 0.0
    t = np.interp(math.log2(max(strength, 1e-6)), np.log2([0.125, 0.25, 0.5, 1.0, 2.0]), [0.10, 0.20, 0.35, 0.55, 0.75])
    return float(min(max(t * FAMILIES[family]["gain"], 0.0), 0.99))


def _group(lam, spread, n, alpha=None):
    lams = np.exp(np.linspace(math.log(lam / spread), math.log(lam * spread), n))
    wts = lams ** (2.0 - alpha) if alpha is not None else np.ones(n)
    return lams, wts / wts.sum()


def mist_psf(R, family, spatial_scale, pixel_um, warmth=0.0, ov=None):
    """Per-channel (2R+1)^2 PSF, each channel summing to 1 on the square grid. ov = per-group multipliers."""
    f = FAMILIES[family]
    ov = ov or {}
    wc, wh, wb = (f["w"][i] * max(ov.get(k + "_intensity", 1.0), 0.0) for i, k in enumerate(("core", "halo", "bloom")))
    if any(ov.get(k, 1.0) != 1.0 for k in ("core_intensity", "halo_intensity", "bloom_intensity", "core_size", "halo_size", "bloom_size")) and wc + wh + wb > 0:
        t = wc + wh + wb; wc, wh, wb = wc / t, wh / t, wb / t
        size = {k: max(ov.get(k + "_size", 1.0), 1e-6) for k in ("core", "halo", "bloom")}
    else:
        wc, wh, wb = f["w"]; size = {"core": 1.0, "halo": 1.0, "bloom": 1.0}
    cl, cw = _group(f["core"][0] * size["core"], *f["core"][1:])
    hl, hw = _group(f["halo"][0] * size["halo"], *f["halo"][1:])
    bl, bw = _group(f["bloom"][0] * size["bloom"], f["bloom"][1], f["bloom"][2], f["bloom"][3])
    warm = float(np.clip(f["warm"] + warmth, -1.5, 1.5))
    g = np.linspace(-1.0, 1.0, len(hw)); g = g - np.sum(g * hw) / np.sum(hw)
    hch = []
    for c in range(3):
        rw = np.maximum(hw * (1.0 + warm * WARMTH_AXIS[c] * g), 0.0)
        hch.append(rw * (hw.sum() / rw.sum()) if rw.sum() > 0 else hw)
    sc = max(spatial_scale, 1e-6) / pixel_um
    yy, xx = np.ogrid[:2 * R + 1, :2 * R + 1]
    r = np.sqrt((xx - R) ** 2 + (yy - R) ** 2).astype(np.float64)

    def esum(lams, wts):
        tot = np.zeros_like(r)
        for wk, lk in zip(wts, lams * sc):
            lk = max(lk, 1e-6)
            tot += wk * np.exp(-r / lk) / (2.0 * np.pi * lk ** 2)
        return tot
    core, bloom = wc * esum(cl, cw), wb * esum(bl, bw)
    psf = np.stack([core + wh * esum(hl, hch[c]) + bloom for c in range(3)], -1)
    return psf / psf.sum(axis=(0, 1))


def mist_radius(family, spatial_scale, pixel_um, H, W, bloom_size=1.0):
    f = FAMILIES[family]
    lam_max_px = f["bloom"][0] * max(bloom_size, 1e-6) * f["bloom"][1] * spatial_scale / pixel_um
    R = int(math.ceil(max(8.0 * lam_max_px, 5.0)))
    return min(R, max(min(H, W) // 2 - 1, 1))


def mirror_idx(i, n):
    """numpy pad mode='reflect' (no edge repeat): c b | a b c d | c b, single period; a length-1 axis repeats its
    only sample (numpy's legacy singleton case)."""
    if n == 1:
        return np.zeros_like(i)
    return np.where(i < 0, -i, np.where(i >= n, 2 * (n - 1) - i, i))


def mist(img, d, pixel_um):
    """d: dict(active, filter_family, strength, spatial_scale, halo_warmth, + optional *_intensity/*_size)."""
    if not d["active"] or d["strength"] <= 0 or d["spatial_scale"] <= 0:
        return img
    fam = d["filter_family"]
    ps = mist_strength_to_ps(d["strength"], fam)
    if ps <= 0:
        return img
    H, W, _ = img.shape
    R = mist_radius(fam, d["spatial_scale"], pixel_um, H, W, d.get("bloom_size", 1.0))
    psf = mist_psf(R, fam, d["spatial_scale"], pixel_um, d.get("halo_warmth", 0.0), d)
    dt = img.dtype
    yi, xi = mirror_idx(np.arange(-R, H + R), H), mirror_idx(np.arange(-R, W + R), W)
    pad = img[yi][:, xi]
    N0, N1 = pad.shape[:2]
    out = np.empty_like(img)
    wrap = (np.arange(-R, R + 1) % N0, np.arange(-R, R + 1) % N1)
    for c in range(3):
        k = np.zeros((N0, N1), dt)       # kernel centred at (0,0), circularly wrapped; no wrap reaches [R, R+H)
        k[np.ix_(*wrap)] = psf[..., c].astype(dt)
        F = np.fft.rfft2(pad[..., c]) * np.fft.rfft2(k)   # numpy >= 2: float32 in -> complex64 math
        out[..., c] = np.fft.irfft2(F, s=(N0, N1))[R:R + H, R:R + W]
    return dt.type(1 - ps) * img + dt.type(ps) * out


# ---------------------------------------------------------------- B.6 DIR-coupler correction blur
def dir_blur(corr, size_px, tail_px, tail_w):
    if size_px <= 0:
        return corr
    dt = corr.dtype.type
    return dt(1 - tail_w) * gauss(corr, size_px) + expo(corr, tail_px) * dt(tail_w)


# ---------------------------------------------------------------- B.8 scanner blur and unsharp mask (sigma in px)
def scanner(rgb, lens_blur_px, unsharp):
    if lens_blur_px > 0:
        rgb = gauss(rgb, lens_blur_px)
    s, a = unsharp
    if s > 0 and a > 0:
        rgb = rgb + rgb.dtype.type(a) * (rgb - gauss(rgb, s))
    return rgb


# ---------------------------------------------------------------- end-to-end (mini_port per-pixel path + effects)
def run(T, img, P, dt=np.float64, pixel_um=35000 / 4256, taps_in=None):
    """P: plain dict of the spatial params (see sp_params()). Returns the taps of TapRecorder + the pipeline taps."""
    import mini_port as mp
    dt = np.dtype(dt); H, W, _ = img.shape; f = lambda a: np.asarray(a, dt)
    t = {}
    rgb = f(img.reshape(-1, 3))
    xyz = (rgb @ f(T['M_in']).T) @ f(T['M_cat16_in']).T
    b = xyz.sum(1); xy = xyz[:, :2] / np.fmax(b, dt.type(1e-10))[:, None]
    tc = np.stack([np.clip((1 - xy[:, 0]) ** 2, 0, 1), np.clip(xy[:, 1] / np.fmax(1 - xy[:, 0], dt.type(1e-10)), 0, 1)], -1)
    raw = (mp.cubic2d(f(T['tc_lut']), tc) * np.nan_to_num(b)[:, None]).reshape(H, W, 3)
    raw = raw * dt.type(2.0 ** P["exposure_compensation_ev"])
    t['raw_film'] = raw
    hb = P["halation"]
    raw = boost(raw, hb["boost_ev"], hb["boost_range"], hb["protect_ev"], max_raw=P.get("boost_max")); t['raw_boost'] = raw
    raw = mist(raw, P["camera_mist"], pixel_um); t['raw_mist'] = raw
    if P["lens_blur_um"] > 0:
        raw = gauss(raw, P["lens_blur_um"] / pixel_um)
    t['raw_lens'] = raw
    if hb["active"]:
        hs = dict(hb, halation_amount=0.0); hh = dict(hb, scatter_amount=0.0)
        raw = halation(raw, hs, pixel_um); t['raw_scatter'] = raw
        raw = halation(raw, hh, pixel_um)
    else:
        t['raw_scatter'] = raw
    t['raw_halation'] = raw
    le = np.log10(np.fmax(raw, 0) + dt.type(1e-10)); t['log_e_film'] = le
    le2 = le.reshape(-1, 3)
    d = mp.interp_clamp(le2, f(T['le_film']), f(T['dcn']))
    if T['dir_active']:
        corr = mp.dir_correction(d, T, f).reshape(H, W, 3); t['dir_corr'] = corr
        dc = P["dir"]
        sz = dc["diffusion_size_um"] / pixel_um if dc["diffusion_size_um"] > 0 else 0.0
        tl = dc["diffusion_tail_um"] / pixel_um if dc["diffusion_size_um"] > 0 else 0.0
        cb = dir_blur(corr, sz, tl, dc["diffusion_tail_weight"]); t['dir_corr_blur'] = cb
        cb = mp.langmuir(cb, T['receiver_kr'], f(T['receiver_c_ref']))   # the receiver S after the blur (positive)
        d = mp.interp_clamp(le2 - cb.reshape(-1, 3), f(T['le_film']), f(T['dc0']))
    t['cmy_film'] = d.reshape(H, W, 3)
    if not T['scan_film']:
        ds = d @ f(T['cdF']).T + f(T['baseF'])
        light = np.nan_to_num(10 ** (-ds) * f(T['ill_print']), nan=0)
        rawp = (light @ f(T['sensP'])) * dt.type(T['factor'])
        lp = np.log10(np.fmax(rawp, 0) + dt.type(1e-10))
        rawp = (10 ** lp * dt.type(T['print_exposure'])).reshape(H, W, 3); t['raw_print'] = rawp
        rawp = mist(rawp, P["enlarger_mist"], pixel_um); t['raw_print_mist'] = rawp
        lp = np.log10(np.fmax(rawp, 0) + dt.type(1e-10)); t['log_e_print'] = lp
        d = mp.interp_clamp(lp.reshape(-1, 3), f(T['le_print']), f(T['dcP'])); t['cmy_print'] = d.reshape(H, W, 3)
    # scan + output compression: reuse mini_port.run from cmy by feeding a dummy and replacing? -> inline (same as mini_port)
    ds = d @ f(T['cdS']).T + f(T['baseS'])
    light = np.nan_to_num(10 ** (-ds) * f(T['sill']), nan=0)
    xyz = light @ f(T['cmfs']) / dt.type(T['norm'])
    xyz = 10 ** np.log10(np.fmax(xyz, 0) + dt.type(1e-10))
    lin = (xyz @ f(T['M_cat02_out']).T) @ f(T['M_xyz2rgb']).T
    K = mp.cam16_consts(T['xyz_w'], dt); o = T['ogc']
    xyz2 = (lin @ f(T['M_rgb2xyz']).T) @ f(T['M_cat02_ww']).T
    jab = mp.xyz_to_cam16ucs(xyz2, K)
    Jp = jab[:, 0]
    if o.lightness_compression is not None:
        Jp = mp.knee(Jp / dt.type(T['Jp_w']), *o.lightness_compression) * dt.type(T['Jp_w'])
    Cp = np.hypot(jab[:, 1], jab[:, 2]); hp = np.arctan2(jab[:, 2], jab[:, 1])
    Lg, hg, tab = T['cmax']
    cmx = np.fmax(mp.cmax_lookup(Jp, hp, f(Lg), f(hg), f(tab)), dt.type(1e-9))
    Cn = mp.knee(Cp / cmx, *o.knee) * cmx
    xyz3 = mp.cam16ucs_to_xyz(np.stack([Jp, Cn * np.cos(hp), Cn * np.sin(hp)], -1), K)
    rgbc = ((xyz3 @ f(T['M_cat02_ww']).T) @ f(T['M_xyz2rgb']).T).reshape(H, W, 3); t['rgb_compressed'] = rgbc
    sb = gauss(rgbc, P["scanner_lens_blur"]) if P["scanner_lens_blur"] > 0 else rgbc; t['rgb_scan_blur'] = sb
    s, a = P["unsharp"]
    us = sb + dt.type(a) * (sb - gauss(sb, s)) if (s > 0 and a > 0) else sb; t['rgb_unsharp'] = us
    r = us.reshape(-1, 3) @ f(T['M_rgb2rgb']).T
    out = np.where(r <= dt.type(0.0031308), r * dt.type(12.92), dt.type(1.055) * mp.spow(r, dt.type(1 / 2.4)) - dt.type(0.055))
    t['rgb_out'] = out.reshape(H, W, 3)
    return t


def sp_params(p):
    """Plain dict of the spatial parameters of a digested RuntimePhotoParams (the only spektrafilm object read)."""
    from dataclasses import asdict
    return dict(halation=asdict(p.film_render.halation), dir=asdict(p.film_render.dir_couplers),
                camera_mist=asdict(p.camera.diffusion_filter), enlarger_mist=asdict(p.enlarger.diffusion_filter),
                lens_blur_um=p.camera.lens_blur_um, exposure_compensation_ev=p.camera.exposure_compensation_ev,
                scanner_lens_blur=p.scanner.lens_blur, unsharp=tuple(p.scanner.unsharp_mask))
