"""Independent numpy re-implementation of spektrafilm's per-pixel path (spatial+stochastic off, AE off),
parameterised by dtype, using only precomputed tables. Used to validate the porting document.
Plan 10 task 1: the tables are spektrafilm 28bf883's (curves refreshed from the model, no density_curve_gamma, the
DIR Langmuir donor (negative) and receiver (positive) of couplers.py@28bf883). The output compression stays the CAM16
path, with the 3bb2c2d defaults: OTARU's cam16_classic (P10-R22; the 28bf883 default is oklch)."""
import sys, os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np, colour
from spektrafilm.config import STANDARD_OBSERVER_CMFS
from spektrafilm.model.illuminants import standard_illuminant
from spektrafilm.model.couplers import compute_density_curves_before_dir_couplers
from spektrafilm.utils.spectral_upsampling import _illuminant_to_xy
from spektrafilm.utils.morph_curves import apply_print_curves_morph
from spektrafilm.utils import gamut_compression as gc
from spektrafilm.runtime.pipeline import SimulationPipeline
from colour.adaptation import matrix_chromatic_adaptation_VonKries
from colour.appearance.cam16 import MATRIX_16, MATRIX_INVERSE_16
from dump_precompute import dir_langmuir
from dump_taps import CLASSIC_COMPRESS


def precompute(params):
    pipe = SimulationPipeline(params)
    film, prn = pipe.film.data, pipe.print.data   # the pipeline's curves: refreshed from the model
    T = {}
    cs_in = colour.RGB_COLOURSPACES[params.io.input_color_space]
    T['M_in'] = cs_in.matrix_RGB_to_XYZ
    ref_xy = _illuminant_to_xy(params.film.info.reference_illuminant)
    T['M_cat16_in'] = matrix_chromatic_adaptation_VonKries(
        colour.xyY_to_XYZ(colour.xy_to_xyY(cs_in.whitepoint)),
        colour.xyY_to_XYZ(colour.xy_to_xyY(ref_xy)), 'CAT16')
    sens = np.nan_to_num(10 ** film.log_sensitivity)
    T['tc_lut'] = pipe._lut_service.get_filming_tc_lut(params.settings.rgb_to_raw_method, sens,
                                                       params.film.info.reference_illuminant)
    dcn = film.density_curves - np.nanmin(film.density_curves, axis=0)
    T['le_film'] = np.repeat(film.log_exposure[:, None], 3, 1)
    T['dcn'] = dcn
    pos = params.film.is_positive
    lk, d_ref, kr, c_ref, M = dir_langmuir(dcn, params.film_render.dir_couplers, pos)
    T['dir_active'] = params.film_render.dir_couplers.active
    T['M_dir'] = M
    T['langmuir_k'], T['langmuir_d_ref'], T['receiver_kr'], T['receiver_c_ref'] = lk, d_ref, kr, c_ref
    T['dc0'] = compute_density_curves_before_dir_couplers(dcn, film.log_exposure, M, None if pos else lk, d_ref,
                                                          receiver_kr=kr if pos else None,
                                                          receiver_c_ref=c_ref if pos else None, positive=pos)
    T['positive'] = pos
    T['dmax'] = np.nanmax(dcn, axis=0)
    T['scan_film'] = params.workflow.scan_film
    # enlarger
    sensP = np.nan_to_num(10 ** prn.log_sensitivity)
    ill = pipe._enlarger_service.enlarger_filtered_illuminant(standard_illuminant(params.enlarger.illuminant))
    T['cdF'], T['baseF'] = film.channel_density, film.base_density
    T['ill_print'], T['sensP'] = ill, sensP
    T['factor'] = float(np.squeeze(pipe._printing_stage._compute_exposure_factor_midgray(sensP, ill)))
    T['print_exposure'] = params.enlarger.print_exposure
    T['le_print'] = np.repeat(prn.log_exposure[:, None], 3, 1)
    T['dcP'] = apply_print_curves_morph(prn.log_exposure, prn.density_curves_model, params.print_render.chemistry,
                                        profile_type=params.print.info.type)
    # scanner
    if params.workflow.scan_film:
        sill = standard_illuminant(params.film.info.viewing_illuminant)
        T['cdS'], T['baseS'] = film.channel_density, film.base_density
    else:
        sill = standard_illuminant(params.print.info.viewing_illuminant)
        T['cdS'], T['baseS'] = prn.channel_density, prn.base_density
    T['sill'] = sill
    norm = np.sum(sill * STANDARD_OBSERVER_CMFS[:, 1]); T['norm'] = norm
    T['cmfs'] = STANDARD_OBSERVER_CMFS[:]
    ixyz = sill @ STANDARD_OBSERVER_CMFS[:] / norm
    ixy = colour.XYZ_to_xy(ixyz)
    out = colour.RGB_COLOURSPACES[params.io.output_color_space]
    T['M_cat02_out'] = matrix_chromatic_adaptation_VonKries(colour.xyY_to_XYZ(colour.xy_to_xyY(ixy)), colour.xyY_to_XYZ(colour.xy_to_xyY(out.whitepoint)), 'CAT02')
    T['M_xyz2rgb'] = out.matrix_XYZ_to_RGB
    T['M_rgb2xyz'] = out.matrix_RGB_to_XYZ
    T['M_cat02_ww'] = matrix_chromatic_adaptation_VonKries(colour.xyY_to_XYZ(colour.xy_to_xyY(out.whitepoint)), colour.xyY_to_XYZ(colour.xy_to_xyY(out.whitepoint)), 'CAT02')
    T['M_rgb2rgb'] = colour.matrix_RGB_to_RGB(out, out)
    T['cmax'] = gc._get_output_c_max_table('cam16ucs', params.io.output_color_space)
    T['xyz_w'] = gc._output_cs_whitepoint_xyz(params.io.output_color_space) * 100
    T['Jp_w'] = gc._cam16ucs_white_Jp(params.io.output_color_space)
    T['ogc'] = CLASSIC_COMPRESS   # cam16_classic (P10-R22)
    return T, pipe


def mitchell(t):
    x = np.abs(t)
    one, two = (x < 1), (x < 2)
    a = (1 / 6) * (7 * x ** 3 - 12 * x ** 2 + 16 / 3)
    b = (1 / 6) * ((-7 / 3) * x ** 3 + 12 * x ** 2 - 20 * x + 32 / 3)
    return np.where(one, a, np.where(two, b, 0.0)).astype(t.dtype)


def cubic2d(lut, tc):
    L = lut.shape[0]; dt = tc.dtype

    def base_frac(c):
        c = np.clip(c, 0, L - 1)
        base = np.floor(c).astype(int); frac = c - base
        top = c >= L - 1
        base = np.where(top, L - 2, base); frac = np.where(top, dt.type(1.0), frac)
        return base, frac

    bx, fx = base_frac(tc[:, 0] * dt.type(L - 1)); by, fy = base_frac(tc[:, 1] * dt.type(L - 1))
    refl = lambda i: np.where(i < 0, -i, np.where(i >= L, 2 * (L - 1) - i, i))
    wx = [mitchell(fx + 1), mitchell(fx), mitchell(fx - 1), mitchell(fx - 2)]
    wy = [mitchell(fy + 1), mitchell(fy), mitchell(fy - 1), mitchell(fy - 2)]
    out = np.zeros((tc.shape[0], lut.shape[2]), dt); ws = np.zeros(tc.shape[0], dt)
    for i in range(4):
        xi = refl(bx - 1 + i)
        for j in range(4):
            yj = refl(by - 1 + j); w = wx[i] * wy[j]; ws += w
            out += w[:, None] * lut[xi, yj].astype(dt)
    return out / ws[:, None]


def interp_clamp(x, xa, ya):
    out = np.empty_like(x)
    for c in range(3):
        xc, ax, ay = x[:, c], xa[:, c], ya[:, c]
        idx = np.clip(np.searchsorted(ax, xc, side='right') - 1, 0, len(ax) - 2)
        dx = ax[idx + 1] - ax[idx]
        inv = np.where(dx != 0, 1 / np.where(dx != 0, dx, 1), 0)
        v = ay[idx] + ((xc - ax[idx]) * inv) * (ay[idx + 1] - ay[idx])
        out[:, c] = np.where(xc <= ax[0], ay[0], np.where(xc >= ax[-1], ay[-1], v))
    return out


def spow(a, p):
    return np.sign(a) * np.abs(a) ** p


def langmuir(x, k, ref):
    """Amplitude-matched Langmuir per channel (last axis), x (K + ref) / (K + x): the DIR donor g(D) and the receiver
    S(c) of couplers.py:31-99@28bf883. A channel with K = +inf stays linear."""
    fin = np.isfinite(k)
    ks = np.where(fin, k, 1.0).astype(x.dtype)
    return np.where(fin, x * (ks + np.asarray(ref, x.dtype)) / (ks + x), x)


def dir_correction(d, T, f):
    """The DIR log-exposure correction before the blur: donor (Langmuir for a negative) times the amount-scaled matrix."""
    silver = f(T['dmax']) - d if T['positive'] else d
    return langmuir(silver, T['langmuir_k'], f(T['langmuir_d_ref'])) @ f(T['M_dir'])


def cam16_consts(xyz_w, dt):
    L_A, Y_b, F, c, N_c = 64.0, 20.0, 1.0, 0.69, 1.0
    Y_w = xyz_w[1]; RGB_w = MATRIX_16 @ xyz_w
    D = np.clip(F * (1 - 1 / 3.6 * np.exp((-L_A - 42) / 92)), 0, 1)
    n = Y_b / Y_w; k = 1 / (5 * L_A + 1); k4 = k ** 4
    F_L = 0.2 * k4 * (5 * L_A) + 0.1 * (1 - k4) ** 2 * spow(5 * L_A, 1 / 3)
    N_bb = 0.725 * spow(1 / n, 0.2); z = 1.48 + np.sqrt(n)
    D_RGB = D * Y_w / RGB_w + 1 - D

    def fwd(x):
        fl = spow(F_L * np.abs(x) / 100, 0.42); return 400 * np.sign(x) * fl / (27.13 + fl) + 0.1

    RGB_aw = fwd(D_RGB * RGB_w); A_w = (2 * RGB_aw[0] + RGB_aw[1] + RGB_aw[2] / 20 - 0.305) * N_bb
    return dict(D_RGB=D_RGB.astype(dt), F_L=dt.type(F_L), N_bb=dt.type(N_bb), z=dt.type(z), n=dt.type(n),
                c=dt.type(c), N_c=dt.type(N_c), A_w=dt.type(A_w), M16=MATRIX_16.astype(dt), M16i=MATRIX_INVERSE_16.astype(dt),
                D=D, F_L64=F_L, z64=z, n64=n, A_w64=A_w)


def _z0(u, v):
    with np.errstate(divide='ignore', invalid='ignore'):
        return np.nan_to_num(u / v, nan=0, posinf=0, neginf=0)


def xyz_to_cam16ucs(XYZ, K):
    dt = XYZ.dtype; c1, c2 = dt.type(0.007), dt.type(0.0228)
    RGB = (XYZ * dt.type(100)) @ K['M16'].T
    x = K['D_RGB'] * RGB
    fl = spow(K['F_L'] * np.abs(x) / dt.type(100), dt.type(0.42))
    Ra = dt.type(400) * np.sign(x) * fl / (dt.type(27.13) + fl) + dt.type(0.1)
    a = Ra[:, 0] - 12 * Ra[:, 1] / 11 + Ra[:, 2] / 11; b = (Ra[:, 0] + Ra[:, 1] - 2 * Ra[:, 2]) / 9
    h = np.degrees(np.arctan2(b, a)) % 360
    e_t = (np.cos(2 + h * np.pi / 180) + dt.type(3.8)) / 4
    A = (2 * Ra[:, 0] + Ra[:, 1] + Ra[:, 2] / 20 - dt.type(0.305)) * K['N_bb']
    J = 100 * spow(_z0(A, K['A_w']), K['c'] * K['z'])
    t = (dt.type(50000) / 13) * K['N_c'] * K['N_bb'] * _z0(e_t * spow(a ** 2 + b ** 2, dt.type(0.5)), Ra[:, 0] + Ra[:, 1] + 21 * Ra[:, 2] / 20)
    C = spow(t, dt.type(0.9)) * spow(J / 100, dt.type(0.5)) * spow(dt.type(1.64) - dt.type(0.29) ** K['n'], dt.type(0.73))
    M = C * spow(K['F_L'], dt.type(0.25))
    Jp = (1 + 100 * c1) * J / (1 + c1 * J); Mp = np.log1p(c2 * M) / c2; hr = np.radians(h)
    return np.stack([Jp, Mp * np.cos(hr), Mp * np.sin(hr)], -1)


def cam16ucs_to_xyz(Jab, K):
    dt = Jab.dtype; c1, c2 = dt.type(0.007), dt.type(0.0228)
    Jp, ap, bp = Jab[:, 0], Jab[:, 1], Jab[:, 2]
    J = -Jp / (c1 * Jp - 1 - 100 * c1); Mp = np.hypot(ap, bp); h = np.degrees(np.arctan2(bp, ap)) % 360
    M = np.expm1(Mp * c2) / c2
    C = M / spow(K['F_L'], dt.type(0.25))
    Jpr = np.maximum(J, dt.type(np.finfo(np.float64).eps))
    t = spow(C / (np.sqrt(Jpr / 100) * spow(dt.type(1.64) - dt.type(0.29) ** K['n'], dt.type(0.73))), dt.type(1 / 0.9))
    e_t = (np.cos(2 + h * np.pi / 180) + dt.type(3.8)) / 4
    A = K['A_w'] * spow(J / 100, 1 / (K['c'] * K['z']))
    P1 = _z0((dt.type(50000) / 13) * K['N_c'] * K['N_bb'] * e_t, t)
    P2 = A / K['N_bb'] + dt.type(0.305); P3 = dt.type(21 / 20)
    hr = np.radians(h); s, co = np.sin(hr), np.cos(hr)
    cs, sc, P4, P5 = _z0(co, s), _z0(s, co), _z0(P1, s), _z0(P1, co)
    nn = P2 * (2 + P3) * (dt.type(460) / 1403)
    big = np.abs(s) >= np.abs(co)
    with np.errstate(divide='ignore', invalid='ignore'):
        b1 = nn / (P4 + (2 + P3) * (dt.type(220) / 1403) * cs - dt.type(27) / 1403 + P3 * (dt.type(6300) / 1403)); a1 = b1 * cs
        a2 = nn / (P5 + (2 + P3) * (dt.type(220) / 1403) - (dt.type(27) / 1403 - P3 * (dt.type(6300) / 1403)) * sc); b2 = a2 * sc
    a = np.where(big, a1, a2); b = np.where(big, b1, b2)
    a = a * np.where(t == 0, 0, 1); b = b * np.where(t == 0, 0, 1)
    Mpost = np.array([[460, 451, 288], [460, -891, -261], [460, -220, -6300]], dt) / dt.type(1403)
    Ra = np.stack([P2, a, b], -1) @ Mpost.T
    u = Ra - dt.type(0.1)
    Rc = np.sign(u) * 100 / K['F_L'] * spow(dt.type(27.13) * np.abs(u) / (400 - np.abs(u)), dt.type(1 / 0.42))
    return (Rc / K['D_RGB']) @ K['M16i'].T / dt.type(100)


def knee(d, t, l, p):
    d = d.copy(); m = d > t
    x = (d[m] - t) / (l - t); d[m] = t + (l - t) * (x / np.power(1 + np.power(x, p), 1 / p)); return d


def cmax_lookup(L, h, Lg, hg, tab):
    L = np.clip(L, Lg[0], Lg[-1]); hs = hg[1] - hg[0]; hi = (h - hg[0]) / hs
    hlo = np.floor(hi).astype(int) % len(hg); hhi = (hlo + 1) % len(hg); hf = hi - np.floor(hi)
    Li = (L - Lg[0]) / (Lg[-1] - Lg[0]) * (len(Lg) - 1); Llo = np.clip(np.floor(Li).astype(int), 0, len(Lg) - 2); Lf = Li - Llo
    return tab[Llo, hlo] * (1 - Lf) * (1 - hf) + tab[Llo, hhi] * (1 - Lf) * hf + tab[Llo + 1, hlo] * Lf * (1 - hf) + tab[Llo + 1, hhi] * Lf * hf


def run(T, img, dt=np.float64):
    dt = np.dtype(dt); H, W, _ = img.shape; f = lambda a: np.asarray(a, dt)
    rgb = f(img.reshape(-1, 3)); taps = {}
    # filming.expose
    xyz = (rgb @ f(T['M_in']).T) @ f(T['M_cat16_in']).T
    b = xyz.sum(1); xy = xyz[:, :2] / np.fmax(b, dt.type(1e-10))[:, None]
    tc = np.stack([np.clip((1 - xy[:, 0]) ** 2, 0, 1), np.clip(xy[:, 1] / np.fmax(1 - xy[:, 0], dt.type(1e-10)), 0, 1)], -1)
    raw = cubic2d(f(T['tc_lut']), tc) * np.nan_to_num(b)[:, None]
    taps['raw_film'] = raw
    le = np.log10(np.fmax(raw, 0) + dt.type(1e-10)); taps['log_e_film'] = le
    # filming.develop
    d = interp_clamp(le, f(T['le_film']), f(T['dcn']))
    if T['dir_active']:
        corr = langmuir(dir_correction(d, T, f), T['receiver_kr'], f(T['receiver_c_ref']))   # S: positive only
        d = interp_clamp(le - corr, f(T['le_film']), f(T['dc0']))
    taps['cmy_film'] = d
    if not T['scan_film']:
        # printing.expose
        ds = d @ f(T['cdF']).T + f(T['baseF'])
        light = np.nan_to_num(10 ** (-ds) * f(T['ill_print']), nan=0)
        rawp = (light @ f(T['sensP'])) * dt.type(T['factor'])
        lp = np.log10(np.fmax(rawp, 0) + dt.type(1e-10))
        rawp = 10 ** lp * dt.type(T['print_exposure'])
        lp = np.log10(np.fmax(rawp, 0) + dt.type(1e-10)); taps['log_e_print'] = lp
        # printing.develop
        d = interp_clamp(lp, f(T['le_print']), f(T['dcP'])); taps['cmy_print'] = d
    # scanning
    ds = d @ f(T['cdS']).T + f(T['baseS'])
    light = np.nan_to_num(10 ** (-ds) * f(T['sill']), nan=0)
    xyz = light @ f(T['cmfs']) / dt.type(T['norm'])
    taps['xyz_scan'] = xyz
    xyz = 10 ** np.log10(np.fmax(xyz, 0) + dt.type(1e-10))
    lin = (xyz @ f(T['M_cat02_out']).T) @ f(T['M_xyz2rgb']).T; taps['rgb_lin'] = lin
    # output gamut compression (cam16ucs)
    K = cam16_consts(T['xyz_w'], np.dtype(dt)); o = T['ogc']
    xyz2 = (lin @ f(T['M_rgb2xyz']).T) @ f(T['M_cat02_ww']).T
    jab = xyz_to_cam16ucs(xyz2, K)
    Jp = jab[:, 0]
    if o.lightness_compression is not None:
        Jp = knee(Jp / dt.type(T['Jp_w']), *o.lightness_compression) * dt.type(T['Jp_w'])
    Cp = np.hypot(jab[:, 1], jab[:, 2]); hp = np.arctan2(jab[:, 2], jab[:, 1])
    Lg, hg, tab = T['cmax']
    cmx = np.fmax(cmax_lookup(Jp, hp, f(Lg), f(hg), f(tab)), dt.type(1e-9))
    Cn = knee(Cp / cmx, *o.knee) * cmx
    xyz3 = cam16ucs_to_xyz(np.stack([Jp, Cn * np.cos(hp), Cn * np.sin(hp)], -1), K)
    rgbc = (xyz3 @ f(T['M_cat02_ww']).T) @ f(T['M_xyz2rgb']).T; taps['rgb_compressed'] = rgbc
    r = rgbc @ f(T['M_rgb2rgb']).T
    out = np.where(r <= dt.type(0.0031308), r * dt.type(12.92), dt.type(1.055) * spow(r, dt.type(1 / 2.4)) - dt.type(0.055))
    taps['rgb_out'] = out
    return {k: v.reshape(H, W, 3) for k, v in taps.items()}
