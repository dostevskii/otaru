"""Unit references for the spatial filters (research E8 border-stress images), from spektrafilm 28bf883.

  dump_spatial_units.py OUT_DIR [--self-check]

Writes OUT_DIR/<kind>_<n>/ per unit: in.npy (float32 H x W x 3), ref.npy (float64: spektrafilm applied to the
float32 input converted to float64), params.json ({"kind", the parameters, "shape": [H, W]}).
Kinds: gauss (fast_gaussian_filter, per-channel sigma, truncate 3), expo (fast_exponential_filter, per-channel
lambda), boost (boost_highlights), fft (uniform complex in [-1, 1] for the GPU FFT: in.npy float32 and ref.npy
float64 of shape (ny, nx, 2) = (re, im), ref = numpy.fft.fft2 in float64, "shape" [ny, nx]), mist_kernel (no
in.npy: ref.npy is the (2R+1, 2R+1, 3) per-channel PSF, params.json adds R and p_s; all three recorded from
spektrafilm's own helpers while apply_diffusion_filter_um runs on a zero image of "shape"), mist
(apply_diffusion_filter_um), layer_interp (one unit per film stock, in name order, with the curves refreshed
from density_curves_model as the 28bf883 pipeline does; a BW film (plan 13): the pipeline's curves at the default
development time, the one channel in OTARU's three lanes (P13-R2); params.json adds "film" and "positive": in.npy
float32 N x 1 x 3 = per channel a sweep of the normalised channel density x: every axis node of that channel, its
float32 neighbours (+-1, +-2 ulp) and a dense linspace over the axis range; ref.npy float64 N x 1 x 3 x 3 [y, x,
sub-layer l, channel c] = interp_density_cmy_layers, spektrafilm's fast_interp of the sub-layer curves on the
normalised density curves as develop passes them; --self-check compares mini_port_grain.layer_densities, absolute
error <= 1e-15). Both mist kinds carry the MistSettings fields (active, family, strength, spatial_scale,
halo_warmth) and pixel_size_um = 35000/4256 (P3-R7). --self-check also compares mini_port_spatial (float64; for fft a
direct DFT by matrix products) with ref.npy: relative error (to the peak of ref) <= 1e-9, <= 1e-8 for sigma 137,
<= 2e-6 for mist (28bf883 convolves in float32, see MIST_SELF_CHECK_REL); for mist_kernel also R exactly and p_s within
1e-15 relative. Replaces an existing OUT_DIR holding only unit folders,
refuses anything else there and any path on D:.
"""
import argparse
import json
import re
import shutil
import sys
from pathlib import Path

import numpy as np
import spektrafilm.model.diffusion as D
from spektrafilm.data.profiles_loader import load_profile, load_profile_infos
from spektrafilm.model.density_curves import interp_density_cmy_layers, refresh_density_curves_from_model
from spektrafilm.model.diffusion import boost_highlights
from spektrafilm import init_params
from spektrafilm.runtime.params_builder import digest_params
from spektrafilm.runtime.params_schema import DiffusionFilterParams
from spektrafilm.runtime.pipeline import SimulationPipeline
from spektrafilm.utils.fast_gaussian_filter import fast_exponential_filter, fast_gaussian_filter

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I drops the script dir from sys.path
import mini_port_grain as MG
import mini_port_spatial as M

SIZES = [(301, 203), (64, 4096), (7, 5), (1, 9)]   # (H, W)
GAUSS_SIGMAS = [(0.2, 0.7, 1.7), (2.4, 2.999, 3.0), (7.9, 13.69, 67.3), (137.0, 0.0, 3.0)]
EXPO_LAMBDAS = [(1.1309, 1.1795, 1.1066), (24.32, 24.32, 24.32)]
BOOST_ARGS = (2.0, 0.3, 4.0)   # boost_ev, boost_range, protect_ev
FFT_SHAPES = [(1, 8), (8, 1), (4, 16), (256, 128), (2048, 1024),   # (ny, nx); then 2^a 3^b 5^c (P5-R9)
              (240, 360), (675, 1500), (1, 30), (75, 1), (64, 4320)]
FFT_LAYOUT = "(ny, nx, 2) = (re, im) of row-major complex; in.npy float32, ref.npy float64 numpy.fft.fft2(in)"
MIST_PIXEL_UM = 35000 / 4256   # 8.223684210526315 (P3-R7)
MIST_FAMILIES = ["glimmerglass", "black_pro_mist", "pro_mist", "cinebloom"]
# (family, strength, spatial_scale, halo_warmth, (H, W)); (96, 160) caps R at 47, (1024, 1024) at 511
MIST_KERNELS = [(f, 0.5, 1.0, 0.0, hw) for f in MIST_FAMILIES for hw in [(1024, 1024), (96, 160)]] + [
    ("glimmerglass", 0.5, 1.0, 0.5, (96, 160)),       # halo warmth
    ("cinebloom", 0.5, 1.0, -1.0, (96, 160)),
    ("black_pro_mist", 0.5, 1.0, 1.5, (96, 160)),     # base 0.65 + 1.5, clipped to 1.5
    ("glimmerglass", 1 / 16, 1.0, 0.0, (96, 160)),    # strength below 1/8 acts as 1/8
    ("cinebloom", 2.0, 1.0, 0.0, (96, 160)),
    ("black_pro_mist", 0.5, 0.3, 0.0, (1024, 1024)),  # size: R = 278, below the cap
]
LAYER_INTERP_DENSE = 4001   # dense sweep points per channel, on top of 256 nodes x 5 float32 neighbours
MIST_SIZES = [(301, 203), (96, 160), (4, 9), (1, 7)]   # (H, W); R = 100, 47 (caps), 1, 1
# The reference stays spektrafilm's own apply_diffusion_filter_um. Since 28bf883 it runs its FFT convolution in float32
# (model/diffusion.py:710-717@28bf883, research 1.1 no. 18), so the float64 mini port can only agree to float32
# precision: the mist self-check alone compares at 2e-6 relative (plan 10 F1). The OTARU mist_units limit (5e-5 of the
# peak |ref|) and every other self-check tolerance are unchanged.
MIST_SELF_CHECK_REL = 2e-6


def stress_images(h, w, rng):
    """Corner point light, edge point light, vertical and horizontal step edges, HDR noise (research E8)."""
    corner = np.full((h, w, 3), 1e-3)
    corner[min(1, h - 1), min(2, w - 1)] = [1000.0, 500.0, 50.0]
    edge_pt = np.full((h, w, 3), 1e-3)
    edge_pt[h - 1, w - 3 if w >= 3 else 0] = [20.0, 40.0, 60.0]
    vert = np.full((h, w, 3), 0.01)
    vert[:, w // 2:] = [10.0, 7.0, 3.0]
    horiz = np.full((h, w, 3), 0.01)
    horiz[h // 3:] = [10.0, 7.0, 3.0]
    noise = rng.uniform(0, 2, (h, w, 3)) ** 4
    return {"corner_point": corner, "edge_point": edge_pt, "vertical_edge": vert, "horizontal_edge": horiz,
            "hdr_noise": noise}


def units():
    """Yield (kind, name, float32 image, params dict, ref function of a float64 image)."""
    rng = np.random.default_rng(3)
    for h, w in SIZES:
        for name, img in stress_images(h, w, rng).items():
            img = img.astype(np.float32)
            for sig in GAUSS_SIGMAS:
                yield "gauss", name, img, {"sigma": list(sig), "truncate": 3.0}, \
                    lambda x, s=sig: fast_gaussian_filter(x, np.array(s), truncate=3.0)
            for lam in EXPO_LAMBDAS:
                yield "expo", name, img, {"lambda": list(lam)}, lambda x, l=lam: fast_exponential_filter(x, np.array(l))
    ev, rg, pe = BOOST_ARGS
    start = 0.184 * 2.0 ** pe
    for h, w in [(301, 203), (7, 5)]:
        noise = rng.uniform(0, 2, (h, w, 3)) ** 4
        for name, img in {"hdr_noise": noise,
                          "max_below_start": noise * (0.9 * start / noise.max()),   # max <= start: copied
                          "all_zero": np.zeros((h, w, 3))}.items():
            yield "boost", name, img.astype(np.float32), {"boost_ev": ev, "boost_range": rg, "protect_ev": pe}, \
                lambda x: boost_highlights(x.copy(), ev, rg, pe)
    for ny, nx in FFT_SHAPES:
        yield "fft", "uniform_complex", rng.uniform(-1, 1, (ny, nx, 2)).astype(np.float32), {"layout": FFT_LAYOUT}, \
            lambda x: re_im(np.fft.fft2(x[..., 0] + 1j * x[..., 1]))
    for film in films():
        dcn, dcl, positive = film_curves(film)
        sweep = np.stack([layer_interp_sweep(dcn[:, c]) for c in range(3)], axis=-1)[:, None, :]   # N x 1 x 3
        yield "layer_interp", film, sweep, {"film": film, "positive": positive}, \
            lambda x, d=dcn, l=dcl, pos=positive: interp_density_cmy_layers(x.copy(), d, l, positive_film=pos)
    for family, strength, scale, warmth, (h, w) in MIST_KERNELS:
        m = mist_settings(family, strength, scale, warmth)
        yield "mist_kernel", "none", None, {**m, "shape": [h, w]}, lambda m=m, h=h, w=w: mist_kernel_ref(m, h, w)
    for h, w in MIST_SIZES:
        stress = stress_images(h, w, rng)
        for name in ("corner_point", "hdr_noise"):
            for family in MIST_FAMILIES:
                m = mist_settings(family, 0.5, 1.0, 0.0)
                yield "mist", name, stress[name].astype(np.float32), m, \
                    lambda x, m=m: D.apply_diffusion_filter_um(x, diffusion_params(m), m["pixel_size_um"])


def films():
    """The film stocks (stage filming: colour and BW) in name order."""
    return [k for k, i in load_profile_infos().items() if i.stage == "filming"]


def film_curves(name):
    """(normalised density curves 256 x 3, sub-layer curves 256 x 3 x 3, positive) of a film stock as develop uses them:
    refreshed from density_curves_model (runtime/pipeline.py:52-58@28bf883; the default film chemistry is identity)."""
    prof = load_profile(name)
    if prof.info.channel_model == "bw":   # folded to the default development time by the pipeline (pipeline.py:59-78)
        prof = SimulationPipeline(digest_params(init_params(name, "kodak_2302"))).film
    else:
        refresh_density_curves_from_model(prof.data, prof.info.type)
    dc = np.asarray(prof.data.density_curves)
    dcn = dc - np.nanmin(dc, axis=0)
    dcl = np.asarray(prof.data.density_curves_layers)
    if dcn.shape[-1] == 1:   # one channel in OTARU's three lanes
        dcn, dcl = np.repeat(dcn, 3, axis=-1), np.repeat(dcl, 3, axis=-1)
    if not (np.all(np.isfinite(dcn)) and np.all(np.isfinite(dcl))):
        raise SystemExit(f"{name}: non-finite density curves")
    return dcn, dcl, prof.info.type == "positive"


def layer_interp_sweep(axis):
    """float32 sweep of one channel: each axis node with its float32 neighbours, then a dense linspace over the range."""
    node32 = axis.astype(np.float32)
    near = [np.nextafter(node32, np.float32(np.inf if up else -np.inf)) for up in (False, True)]
    near += [np.nextafter(n, np.float32(np.inf if up else -np.inf)) for n, up in ((near[0], False), (near[1], True))]
    dense = np.linspace(-0.01, axis.max() + 0.01, LAYER_INTERP_DENSE).astype(np.float32)
    return np.concatenate([node32, *near, dense])


def mist_settings(family, strength, spatial_scale, halo_warmth):
    """MistSettings fields of a mist unit (params.json), with the pixel size."""
    return {"active": True, "family": family, "strength": strength, "spatial_scale": spatial_scale,
            "halo_warmth": halo_warmth, "pixel_size_um": MIST_PIXEL_UM}


def diffusion_params(m):
    return DiffusionFilterParams(active=m["active"], filter_family=m["family"], strength=m["strength"],
                                 spatial_scale=m["spatial_scale"], halo_warmth=m["halo_warmth"])


def mist_kernel_ref(m, h, w):
    """(R, p_s, PSF) exactly as apply_diffusion_filter_um builds them for an h x w image: its own helpers
    _strength_to_scatter and diffusion_filter_psf, recorded while it runs on a zero image."""
    rec = {}
    psf, ps = D.diffusion_filter_psf, D._strength_to_scatter
    D.diffusion_filter_psf = lambda *a, **k: rec.setdefault("psf", psf(*a, **k))
    D._strength_to_scatter = lambda *a, **k: rec.setdefault("p_s", ps(*a, **k))
    try:
        D.apply_diffusion_filter_um(np.zeros((h, w, 3)), diffusion_params(m), m["pixel_size_um"])
    finally:
        D.diffusion_filter_psf, D._strength_to_scatter = psf, ps
    return rec["psf"].shape[0] // 2, rec["p_s"], rec["psf"]


def re_im(z):
    """Complex (ny, nx) array as float64 (ny, nx, 2) = (re, im)."""
    return np.stack([z.real, z.imag], axis=-1)


def dft_matrix(n):
    """exp(-2 pi i j k / n) with j k reduced mod n first, so the angle stays accurate in double."""
    return np.exp(-2j * np.pi * (np.outer(np.arange(n), np.arange(n)) % n) / n)


def mini(kind, p, x):
    if kind == "mist_kernel":
        return M.mist_psf(p["R"], p["family"], p["spatial_scale"], p["pixel_size_um"], p["halo_warmth"])
    if kind == "mist":
        d = {"filter_family": p["family"], **{k: p[k] for k in ("active", "strength", "spatial_scale", "halo_warmth")}}
        return M.mist(x, d, p["pixel_size_um"])
    if kind == "layer_interp":
        dcn, dcl, positive = film_curves(p["film"])
        return MG.layer_densities(x, dcn, dcl, positive)
    if kind == "gauss":
        return M.gauss(x, np.array(p["sigma"]), p["truncate"])
    if kind == "expo":
        return M.expo(x, np.array(p["lambda"]))
    if kind == "fft":   # direct DFT, independent of numpy.fft
        ny, nx = p["shape"]
        return re_im(dft_matrix(ny) @ (x[..., 0] + 1j * x[..., 1]) @ dft_matrix(nx))
    return M.boost(x, p["boost_ev"], p["boost_range"], p["protect_ev"])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out_dir", type=Path)
    ap.add_argument("--self-check", action="store_true")
    args = ap.parse_args()
    if args.out_dir.resolve().drive.upper() == "D:":
        print("refusing any path on D:", file=sys.stderr)
        return 2
    if args.out_dir.exists():   # a rerun replaces an earlier run's output, nothing else
        unit = r"(gauss|expo|boost|fft|mist_kernel|mist|layer_interp)_\d+"
        if not all(c.is_dir() and re.fullmatch(unit, c.name) for c in args.out_dir.iterdir()):
            print(f"refusing to overwrite {args.out_dir}: not a unit folder", file=sys.stderr)
            return 2
        shutil.rmtree(args.out_dir)
    count, worst = {}, 0.0
    for kind, name, img, params, ref_fn in units():
        n = count[kind] = count.get(kind, 0) + 1
        if img is None:   # mist_kernel: no input image; R and p_s go to params.json
            R, p_s, ref = ref_fn()
            params = {**params, "R": R, "p_s": p_s}
            shape = (2 * R + 1, 2 * R + 1, 3)
        else:
            ref = ref_fn(np.float64(img))
            params = {**params, "shape": [img.shape[0], img.shape[1]]}
            shape = img.shape + (3,) if kind == "layer_interp" else img.shape
        ref = np.ascontiguousarray(ref, dtype=np.float64)
        if ref.shape != shape or not np.all(np.isfinite(ref)):
            raise SystemExit(f"{kind}_{n} {name}: reference shape {ref.shape} / non-finite")
        d = args.out_dir / f"{kind}_{n}"
        d.mkdir(parents=True)
        if img is not None:
            np.save(d / "in.npy", img)
        np.save(d / "ref.npy", ref)
        params = {"kind": kind, **params, "image": name}
        (d / "params.json").write_text(json.dumps(params, indent=2) + "\n", encoding="utf-8")
        if args.self_check:
            if kind == "mist_kernel":
                h, w = params["shape"]
                R = M.mist_radius(params["family"], params["spatial_scale"], params["pixel_size_um"], h, w)
                p_s = M.mist_strength_to_ps(params["strength"], params["family"])
                if R != params["R"] or not abs(p_s - params["p_s"]) <= 1e-15 * params["p_s"]:
                    raise SystemExit(f"self-check {kind}_{n} {params}: mini_port R {R}, p_s {p_s!r}")
            mine = mini(kind, params, None if img is None else np.load(d / "in.npy").astype(np.float64))
            rel = float(np.max(np.abs(mine - ref)) / max(float(np.max(np.abs(ref))), 1e-300))
            if kind == "layer_interp":   # absolute: the sub-layer densities are O(1)
                err = float(np.max(np.abs(mine - ref)))
                worst = max(worst, err / 1e-15)
                if not err <= 1e-15:
                    raise SystemExit(f"self-check {kind}_{n} {name}: absolute error {err:.3e} > 1e-15")
                continue
            tol = MIST_SELF_CHECK_REL if kind == "mist" else 1e-8 if params.get("sigma", [0])[0] >= 137.0 else 1e-9
            worst = max(worst, rel / tol)
            if not rel <= tol:
                raise SystemExit(f"self-check {kind}_{n} {name} {params}: relative error {rel:.3e} > {tol:g}")
    print(", ".join(f"{k}: {v}" for k, v in count.items()) + f" units in {args.out_dir}")
    if args.self_check:
        print(f"self-check OK: worst error / tolerance = {worst:.3g}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
