"""Per-settings precompute goldens from spektrafilm (28bf883), one folder per case of cases.json.

  dump_precompute.py OUT_DIR [--case NAME ...]
  dump_precompute.py --films DIR

Writes OUT_DIR/<case>/: settings.json, digest.json and float64 .npy files (research A.3-A.5, G.1; tie-breaker
tools/oracle/mini_port.py precompute). The curves are the pipeline's (refreshed from density_curves_model, film chemistry
identity; runtime/pipeline.py:52-75@28bf883). Plan 10 task 1 adds the DIR Langmuir constants (langmuir_k: negative
k * d_max, positive +inf; langmuir_d_ref; receiver_kr: positive k_r * 2 c_ref, negative +inf; receiver_c_ref = D_ref . M_unit
for every film), d_mid_ae (the print-balance mid-grey of the same case with camera.auto_exposure True), the grain sizes
at a 10 um pixel (grain_a_coarsest [channel]; grain_n_px10, grain_od_px10, grain_sigma_dye_px10 [sub-layer, channel]);
the CAM16 constants (cam16.json) are gone (P10-R22).
--films DIR writes DIR/<stock>.json, the digest.json of the default settings with only the film changed, for every
film stock (stage filming: colour and, plan 13, BW). Refuses to overwrite an existing case folder or stock file
(exit 2).
A BW film (P13-R2, R8): upstream runs one channel and takes the first value of each per-channel parameter
(match_channels, diffusion.py:61-73@28bf883; couplers [:n_ch]; no interlayer term). digest.json and the goldens are
written in OTARU's three-lane form (lanes()): that first value, or the one channel, in every lane, the interlayer
gammas 0 and the 1 x 1 DIR matrix on the diagonal.
"""
import argparse
import copy
import json
import sys
from pathlib import Path

import numpy as np
import colour
from colour.adaptation import matrix_chromatic_adaptation_VonKries
import spektrafilm.model.grain as GM
from spektrafilm.config import STANDARD_OBSERVER_CMFS
from spektrafilm.data.profiles_loader import load_profile_infos
from spektrafilm.model.couplers import (
    compute_density_curves_before_dir_couplers,
    compute_dir_couplers_matrix,
    langmuir_donor_params,
    receiver_langmuir_params,
)
from spektrafilm.model.color_filters import color_filter_transmittance
from spektrafilm.model.illuminants import standard_illuminant
from spektrafilm.runtime.pipeline import SimulationPipeline
from spektrafilm.utils.morph_curves import apply_print_curves_morph
from spektrafilm.utils.spectral_upsampling import _illuminant_to_xy

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I drops the script dir from sys.path
from oracle_common import RENDER_SETTINGS_DEFAULTS, engine_settings, load_cases, oracle_params

GRAIN_PIXEL_UM = 10.0   # the pixel size of the grain-size goldens


def lanes(a):
    """A BW golden in OTARU's three lanes (P13-R2): the last axis of length 1 repeated 3 times; a 1 x 1 matrix on the
    diagonal of a 3 x 3."""
    a = np.asarray(a, dtype=np.float64)
    if a.shape == (1, 1):
        return np.eye(3) * a[0, 0]
    if a.shape[-1] != 1:
        raise ValueError(f"not one channel: {a.shape}")
    return np.repeat(a, 3, axis=-1)


def first3(v):
    """A per-channel parameter as a one-channel film uses it (match_channels): its first value in all three lanes."""
    return [float(v[0])] * 3


def xy_XYZ(xy):
    return colour.xyY_to_XYZ(colour.xy_to_xyY(xy))


def valid_range(channel_density, base_density):
    """Inclusive [lo, hi] wavelength indices where all three channel densities and the base are finite."""
    idx = np.flatnonzero(np.all(np.isfinite(channel_density), axis=1) & np.isfinite(base_density))
    if idx.size == 0 or idx.size != idx[-1] - idx[0] + 1:
        raise ValueError(f"valid wavelengths are not one contiguous range: {idx}")
    return np.array([idx[0], idx[-1]])


def mist_json(d):
    return {"active": d.active, "family": d.filter_family, "strength": d.strength,
            "spatial_scale": d.spatial_scale, "halo_warmth": d.halo_warmth}


def spatial_json(p):
    h, dc = p.film_render.halation, p.film_render.dir_couplers
    return {
        "film_format_mm": p.camera.film_format_mm,
        "halation_active": h.active,
        "scatter_amount": h.scatter_amount,
        "scatter_spatial_scale": h.scatter_spatial_scale,
        "scatter_core_um": list(h.scatter_core_um),
        "scatter_tail_um": list(h.scatter_tail_um),
        "scatter_tail_weight": list(h.scatter_tail_weight),
        "halation_amount": h.halation_amount,
        "halation_spatial_scale": h.halation_spatial_scale,
        "halation_strength": list(h.halation_strength),
        "halation_first_sigma_um": list(h.halation_first_sigma_um),
        "halation_n_bounces": h.halation_n_bounces,
        "halation_bounce_decay": h.halation_bounce_decay,
        "halation_renormalize": h.halation_renormalize,
        "boost_ev": h.boost_ev,
        "boost_range": h.boost_range,
        "protect_ev": h.protect_ev,
        "lens_blur_um": p.camera.lens_blur_um,
        "dir_diffusion_size_um": dc.diffusion_size_um,
        "dir_diffusion_tail_um": dc.diffusion_tail_um,
        "dir_diffusion_tail_weight": dc.diffusion_tail_weight,
        "mist": mist_json(p.camera.diffusion_filter),
        "enlarger_mist": mist_json(p.enlarger.diffusion_filter),
        "scanner_lens_blur": p.scanner.lens_blur,
        "unsharp_sigma": p.scanner.unsharp_mask[0],
        "unsharp_amount": p.scanner.unsharp_mask[1],
    }


def stochastic_json(p, seed):
    g, gl = p.film_render.grain, p.print_render.glare
    return {
        "grain_active": g.active,
        "seed": seed,
        "rms_granularity": list(g.rms_granularity),
        "density_min": list(g.density_min),
        "uniformity": list(g.uniformity),
        "particle_scale_sublayers": list(g.particle_scale_sublayers),
        "blur": g.blur,
        "blur_dye_clouds_um": g.blur_dye_clouds_um,
        "mult_usm_sigma": g.mult_usm_sigma,
        "mult_usm_amount": g.mult_usm_amount,
        "glare_active": gl.active,
        "glare_percent": gl.percent,
        "glare_roughness": gl.roughness,
        "glare_blur": gl.blur,
    }


def digest_json(p, seed):
    d = digest_json_upstream(p, seed)
    if p.film.is_bw:   # OTARU's three lanes of the one channel (settings.cpp digest, P13-R2)
        d["gamma_samelayer"] = first3(d["gamma_samelayer"])
        d["gamma_r_to_gb"] = d["gamma_g_to_rb"] = d["gamma_b_to_rg"] = [0.0, 0.0]
        for k in ("langmuir_donor_k", "langmuir_receiver_k"):
            d[k] = first3(d[k])
        for k in ("scatter_core_um", "scatter_tail_um", "scatter_tail_weight", "halation_strength",
                  "halation_first_sigma_um"):
            d["spatial"][k] = first3(d["spatial"][k])
        for k in ("rms_granularity", "density_min", "uniformity"):
            d["stochastic"][k] = first3(d["stochastic"][k])
    return d


def digest_json_upstream(p, seed):
    dc, en = p.film_render.dir_couplers, p.enlarger
    return {
        "gamma_samelayer": list(dc.gamma_samelayer_rgb),
        "gamma_r_to_gb": list(dc.gamma_interlayer_r_to_gb),
        "gamma_g_to_rb": list(dc.gamma_interlayer_g_to_rb),
        "gamma_b_to_rg": list(dc.gamma_interlayer_b_to_rg),
        "dir_amount": dc.amount,
        "inhibition_samelayer": dc.inhibition_samelayer,
        "inhibition_interlayer": dc.inhibition_interlayer,
        "langmuir_donor_k": list(dc.langmuir_donor_k_rgb),
        "langmuir_receiver_k": list(dc.langmuir_receiver_k_rgb),
        "c_filter_neutral": en.c_filter_neutral,
        "m_filter_neutral": en.m_filter_neutral,
        "y_filter_neutral": en.y_filter_neutral,
        "enlarger_illuminant": en.illuminant,
        "print_exposure_compensation": en.print_exposure_compensation,
        "normalize_print_exposure": en.normalize_print_exposure,
        "preflash_exposure": en.preflash_exposure,
        "spatial": spatial_json(p),
        "stochastic": stochastic_json(p, seed),
    }


def dir_langmuir(dcn, dc, positive, n_ch):
    """The Langmuir constants of apply_density_correction_dir_couplers (couplers.py:246-269@28bf883) for the normalised
    curves dcn: (langmuir_k, langmuir_d_ref, receiver_kr, receiver_c_ref, the amount-scaled matrix). The side a film does
    not use is +inf (linear); receiver_c_ref is D_ref . M_unit for every film."""
    m_unit = compute_dir_couplers_matrix(dc, n_ch=n_ch)
    k, d_ref = langmuir_donor_params(dcn, dc.langmuir_donor_k_rgb, n_ch=n_ch)
    kr, c_ref = receiver_langmuir_params(d_ref, m_unit, dc.langmuir_receiver_k_rgb, n_ch=n_ch)
    inf = np.full(n_ch, np.inf)
    return (inf if positive else k), d_ref, (kr if positive else inf), c_ref, m_unit * dc.amount


def grain_sizes(film, grain):
    """apply_grain's grain sizes (grain.py:338-372@28bf883) at a GRAIN_PIXEL_UM pixel: the coarsest sub-layer area
    a_1 [channel] (the value _coarsest_area_from_curves returns inside _layer_grain_params), and per [sub-layer, channel]
    the grains per pixel n, the grain optical density od = Dmax_l / n and the dye-cloud blur sigma
    blur_dye_clouds_um * sqrt(od) of layer_particle_model (grain.py:101-147@28bf883)."""
    dcn = film.density_curves - np.nanmin(film.density_curves, axis=0)   # develop's normalised curves
    dcl = film.density_curves_layers if film.density_curves_layers is not None else dcn[:, None, :]
    rec = {}
    orig = GM._coarsest_area_from_curves
    GM._coarsest_area_from_curves = lambda *a, **k: rec.setdefault("a", orig(*a, **k))
    try:
        _, _, dmax_l, n = GM._layer_grain_params(
            np.nanmax(dcl, axis=0), grain.density_min, grain.rms_granularity,
            list(grain.particle_scale_sublayers)[:dcl.shape[1]], grain.uniformity, dcl.shape[2], GRAIN_PIXEL_UM,
            density_curves_layers=dcl)
    finally:
        GM._coarsest_area_from_curves = orig
    od = dmax_l / n
    return rec["a"], n, od, grain.blur_dye_clouds_um * np.sqrt(od)


def goldens(p):
    pipe = SimulationPipeline(p)
    film, prn = pipe.film.data, pipe.print.data   # the pipeline's curves: refreshed from the model
    g = {}
    # filming.expose (research A.3 E1, A.4)
    cs_in = colour.RGB_COLOURSPACES[p.io.input_color_space]
    g["xy_ref"] = _illuminant_to_xy(p.film.info.reference_illuminant)
    m_cat16 = matrix_chromatic_adaptation_VonKries(xy_XYZ(cs_in.whitepoint), xy_XYZ(g["xy_ref"]), "CAT16")
    g["m_first"] = m_cat16 @ cs_in.matrix_RGB_to_XYZ
    sens_film = np.nan_to_num(10 ** film.log_sensitivity)
    t_filter = color_filter_transmittance(p.camera.color_filter)   # filming.py:117-123: the camera filter, not renormalised
    if t_filter is not None:
        sens_film = sens_film * t_filter[:, None]
    g["tc_lut"] = pipe._lut_service.get_filming_tc_lut(p.settings.rgb_to_raw_method, sens_film,
                                                       p.film.info.reference_illuminant)
    g["film_gain"] = 2.0 ** p.camera.exposure_compensation_ev
    # filming.develop (A.3 D1-D3; DIR Langmuir, P10-R15)
    dc = p.film_render.dir_couplers
    dcn = film.density_curves - np.nanmin(film.density_curves, axis=0)
    positive = p.film.is_positive
    n_ch = dcn.shape[1]
    lk, d_ref, kr, c_ref, m_dir = dir_langmuir(dcn, dc, positive, n_ch)
    g["log_exposure"] = film.log_exposure
    g["dcn"] = dcn
    g["dc0"] = compute_density_curves_before_dir_couplers(
        dcn, film.log_exposure, m_dir, None if positive else lk, d_ref,
        receiver_kr=kr if positive else None, receiver_c_ref=c_ref if positive else None, positive=positive)
    if not dc.active:   # couplers.py:241-242@28bf883: no correction (P11-R23): m_dir 0, both sides linear, dc0 = dcn
        m_dir = np.zeros_like(m_dir)
        lk, kr = np.full(n_ch, np.inf), np.full(n_ch, np.inf)
        g["dc0"] = dcn.copy()
    g["m_dir"] = m_dir
    g["dmax"] = np.nanmax(dcn, axis=0)
    g["langmuir_k"], g["langmuir_d_ref"], g["receiver_kr"], g["receiver_c_ref"] = lk, d_ref, kr, c_ref
    g["grain_a_coarsest"], g["grain_n_px10"], g["grain_od_px10"], g["grain_sigma_dye_px10"] = \
        grain_sizes(film, p.film_render.grain)
    # printing.expose / develop (A.3 X2, V1)
    sens_print = np.nan_to_num(10 ** prn.log_sensitivity)
    g["i_print"] = pipe._enlarger_service.enlarger_filtered_illuminant(standard_illuminant(p.enlarger.illuminant))
    # the mid-grey used by the default f_mid branch (print_exposure_compensation and normalize_print_exposure)
    g["d_mid"] = pipe._enlarger_service.density_spectral_midgray_comp.reshape(-1)
    # the same with auto-exposure on: the mid-grey raw scaled by its own metered EV (filming.py:143-170@28bf883)
    p_ae = copy.deepcopy(p)
    p_ae.camera.auto_exposure = True
    g["d_mid_ae"] = SimulationPipeline(p_ae)._enlarger_service.density_spectral_midgray_comp.reshape(-1)
    g["f_mid"] = pipe._printing_stage._compute_exposure_factor_midgray(sens_print, g["i_print"]).reshape(())
    g["print_curves"] = apply_print_curves_morph(prn.log_exposure, prn.density_curves_model,
                                                 p.print_render.chemistry, profile_type=p.print.info.type)
    g["film_valid"] = valid_range(film.channel_density, film.base_density)
    # scanning (A.3 S1): the scanned medium is the film when scan_film, else the print
    medium = pipe.film if p.workflow.scan_film else pipe.print
    V = standard_illuminant(medium.info.viewing_illuminant)
    cmfs = STANDARD_OBSERVER_CMFS[:]
    N = np.sum(V * cmfs[:, 1], axis=0)
    g["scan_weights"] = V[:, None] * cmfs / N
    if not np.all(np.isfinite(g["scan_weights"])):
        raise ValueError("scan_weights has non-finite values")
    g["scan_valid"] = valid_range(medium.data.channel_density, medium.data.base_density)
    g["scan_illuminant_xy"] = colour.XYZ_to_xy(V @ cmfs / N)
    out = colour.RGB_COLOURSPACES[p.io.output_color_space]
    m_cat02 = matrix_chromatic_adaptation_VonKries(xy_XYZ(g["scan_illuminant_xy"]), xy_XYZ(out.whitepoint), "CAT02")
    g["m_scan"] = out.matrix_XYZ_to_RGB @ m_cat02
    g["m_out_to_out"] = colour.matrix_RGB_to_RGB(out, out)
    if p.film.is_bw:   # the film-channel goldens in OTARU's three lanes
        for k in ("tc_lut", "dcn", "dc0", "m_dir", "dmax", "langmuir_k", "langmuir_d_ref", "receiver_kr",
                  "receiver_c_ref", "grain_a_coarsest", "grain_n_px10", "grain_od_px10", "grain_sigma_dye_px10"):
            g[k] = lanes(g[k])
    if p.print.is_bw:
        g["print_curves"] = lanes(g["print_curves"])
    return g


def films(out_dir):
    """DIR/<stock>.json for every film stock: the default settings with only the film changed."""
    stocks = [k for k, i in load_profile_infos().items() if i.stage == "filming"]
    existing = [str(out_dir / f"{k}.json") for k in stocks if (out_dir / f"{k}.json").exists()]
    if existing:
        print(f"refusing to overwrite {existing}", file=sys.stderr)
        return 2
    out_dir.mkdir(parents=True, exist_ok=True)
    for stock in stocks:
        s = {**RENDER_SETTINGS_DEFAULTS, "film": stock}
        (out_dir / f"{stock}.json").write_text(json.dumps(digest_json(oracle_params(s), s["grain_seed"]), indent=2) + "\n",
                                               encoding="utf-8")
    print(f"{len(stocks)} film digests in {out_dir}: {', '.join(stocks)}")
    return 0


def main():
    cases = load_cases()
    ap = argparse.ArgumentParser()
    ap.add_argument("out_dir", type=Path, nargs="?")
    ap.add_argument("--case", action="append", choices=list(cases), help="default: every case")
    ap.add_argument("--films", type=Path, metavar="DIR", help="write the film digests to DIR instead")
    args = ap.parse_args()
    if (args.out_dir is None) == (args.films is None):
        ap.error("give OUT_DIR or --films DIR")
    if (args.films or args.out_dir).resolve().drive.upper() == "D:":
        print("refusing to write under D:", file=sys.stderr)
        return 2
    if args.films:
        return films(args.films)
    names = args.case or list(cases)
    existing = [n for n in names if (args.out_dir / n).exists()]
    if existing:
        print(f"refusing to overwrite {[str(args.out_dir / n) for n in existing]}", file=sys.stderr)
        return 2
    for name in names:
        s = cases[name]
        p = oracle_params(s)
        d = args.out_dir / name
        d.mkdir(parents=True)
        files = {"settings.json": engine_settings(s), "digest.json": digest_json(p, s["grain_seed"])}
        for f, obj in files.items():
            (d / f).write_text(json.dumps(obj, indent=2) + "\n", encoding="utf-8")
        print(f"{name}: " + ", ".join(files))
        for key, a in goldens(p).items():
            a = np.asarray(a, dtype=np.float64, order="C")   # keeps 0-d scalars 0-d
            np.save(d / f"{key}.npy", a)
            print(f"  {key}.npy {a.shape}" + (f" = {a.tolist()}" if a.size <= 3 else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
