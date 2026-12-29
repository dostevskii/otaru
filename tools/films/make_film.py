# SPDX-License-Identifier: GPL-3.0-only
"""Step 2 of tools/films: a film's input file into its profile and its neutral print filters (README.md).

  make_film.py FILM.json --out DIR
      writes DIR/profiles/<stock>.json and, for a negative, puts the film's neutral filters for every print stock into
      DIR/filters/neutral_print_filters.json (other films' entries stay). The same input gives the same bytes.

The method is spektrafilm's, Copyright (c) Andrea Volpato, GPL-3.0: his profile factory (commit 9428440, unchanged in
factory/) makes the profile from the curves, and his runtime (commit 28bf883, the oracle checkout whose Python runs this)
films, prints and scans the grey ramp. What comes between the two - densitometer normalisation, an 18.4 % grey as
exposure 1, the ramp fit on the curve model, the choice between the alignments - follows the recipe that negs
(https://github.com/noahhaasis/negs, Copyright (c) Noah Haasis, GPL-3.0-only, tools/film_profiles) worked out.
"""
import argparse
import contextlib
import copy
import io
import json
import math
import sys
import tomllib
import warnings
from pathlib import Path

HERE = Path(__file__).resolve().parent
DATA = HERE.parents[1] / "data"
sys.path.insert(0, str(HERE / "factory"))
try:
    import matplotlib
    matplotlib.use("Agg")   # the factory imports pyplot
    import colour
    import numpy as np
    from scipy.optimize import least_squares
    from scipy.special import erf
    from scipy.stats import norm
    from spektrafilm import init_params
    from spektrafilm.data.profiles_loader import profile_from_dict
    from spektrafilm.runtime.params_builder import COUPLER_PRESETS, digest_params
    from spektrafilm.runtime.pipeline import SimulationPipeline
    from spektrafilm.runtime.print_balance import solve_neutral_filter_shifts
    from spektrafilm.utils.gamut_compression import InputGamutCompressSpec, OutputGamutCompressSpec
    from profiles_factory import balance, correct, factory
    from spectral_film_lab.config import LOG_EXPOSURE, SPECTRAL_SHAPE, STANDARD_OBSERVER_CMFS
    from spectral_film_lab.engine.illuminants import standard_illuminant
    from spectral_film_lab.utils.io import interpolate_to_common_axis, load_densitometer_data
except ImportError as e:
    sys.exit(f"tools/films needs the oracle's Python, with spektrafilm 28bf883 in it ({e}); see tools/films/README.md")

GREY = 0.184
WL = SPECTRAL_SHAPE.wavelengths
CMF = STANDARD_OBSERVER_CMFS.values
LAMP = "TH-KG3"
# the DIR couplers as in OTARU: 28bf883's class defaults and film rows, negs's film rows, and a film's own (load_film)
COUPLER_PRESETS.update(tomllib.loads((DATA / "negs" / "presets" / "couplers.toml").read_text(encoding="utf-8")))
RAMP = {"negative": range(-2, 7), "positive": range(-1, 3)}   # stops, spektrafilm's own grey ramps


def load_film(path):
    film = json.loads(Path(path).read_text(encoding="utf-8"))
    if "couplers" in film:
        COUPLER_PRESETS[film["info"]["stock"]] = film["couplers"]
    return film


def load_profile(stock):
    for source in ("spektrafilm", "negs", "fotufilm", "otaru"):
        p = DATA / source / "profiles" / f"{stock}.json"
        if p.exists():
            return json.loads(p.read_text(encoding="utf-8"))
    sys.exit(f"no profile {stock} in {DATA}")


def print_filters():
    """print stock -> film -> [C, M, Y] for the films that OTARU has already."""
    out = {}
    for source in ("negs", "spektrafilm"):
        db = json.loads((DATA / source / "filters" / "neutral_print_filters.json").read_text(encoding="utf-8"))
        for prn, by_lamp in db.items():
            out.setdefault(prn, {}).update(by_lamp[LAMP])
    return out


# ------------------------------------------------------------------ the curve model: three normal CDFs per channel

def curves(model, le, positive):
    c, a, s = (np.asarray(model[k], float) for k in ("centers", "amplitudes", "sigmas"))
    layers = a * norm.cdf((-1 if positive else 1) * (np.asarray(le, float)[:, None, None] - c) / s)
    return layers.sum(2), layers   # (n, channel), (n, channel, layer)


def moved(model, shift=(0, 0, 0), scale=(1, 1, 1)):
    return dict(model, centers=np.asarray(model["centers"]) + np.asarray(shift, float)[:, None],
                amplitudes=np.asarray(model["amplitudes"]) * np.asarray(scale, float)[:, None])


# ------------------------------------------------------------------ the factory

def factory_profile(film):
    info, c = film["info"], film["curves"]
    points = {k: np.array(v["points"], float).T for k, v in c.items()}

    def loader(**_):
        """load_agx_emulsion_data, with the input file's points in place of the package's CSV files."""
        spectra = lambda names: np.stack([interpolate_to_common_axis(points[n], WL) if n in points  # noqa: E731
                                          else np.zeros(WL.size) for n in names], 1)
        g = points["density_g"][0]
        le = np.copy(LOG_EXPOSURE)
        dc = np.stack([interpolate_to_common_axis(points[f"density_{ch}"], le + (g.max() + g.min()) / 2) for ch in "rgb"], 1)
        dyes = spectra([f"dye_{ch}" for ch in ("c", "m", "y", "min", "mid")])
        return spectra([f"log_sensitivity_{ch}" for ch in "rgb"]), dyes, WL, dc, le
    factory.load_agx_emulsion_data = loader
    base = loader()[1][:, 3]
    def through_base(densitometer, dyes):  # noqa: E306
        """What the densitometer reads of 1 of each dye. Through the film's base, unlike in 9428440: every film that
        spektrafilm ships reads exactly 1.000 of its own dye that way, and up to 1.10 without the orange mask."""
        def reads(d):
            t = 10.0 ** -d[:, None] * densitometer
            return np.nansum(np.where(np.isfinite(dyes).all(1)[:, None], t, 0), 0)
        return np.stack([-np.log10(reads(dyes[:, j] + base) / reads(dyes[:, j] * 0 + base)) for j in range(3)], 1)
    factory.compute_densitometer_crosstalk_matrix = through_base
    return factory.create_profile(**{k: info[k] for k in ("stock", "name", "type", "densitometer", "reference_illuminant",
                                                          "viewing_illuminant", "log_sensitivity_density_over_min")})


def run_factory(film):
    """Steps 1 to 6: the factory's own steps for its type of film. Returns its profile and how well the pieces fit."""
    raw = factory_profile(film)
    if film["info"]["type"] == "negative":
        p = factory.process_negative_profile(raw)
        dyes = p.data.dye_density
        off = dyes[:, :3] @ np.asarray(p.info.density_midscale_neutral) - (dyes[:, 4] - dyes[:, 3])
        band = (WL >= 400) & (WL <= 700)
        fit = {"dyes against mid - min, 400-700 nm (D)": float(np.nanmax(np.abs(off[band])))}
    else:   # process_paper_profile's order, with the film steps of process_negative_profile
        p = factory.adjust_log_exposure(factory.remove_density_min(raw))
        p = factory.unmix_density(balance.balance_metameric_neutral(p, midgray_value=GREY))
        p = factory.replace_fitted_density_curves(p)
        p = factory.replace_fitted_density_curves(balance.balance_sensitivity(p))
        fit = {}
    matplotlib.pyplot.close("all")
    return p, fit


# ------------------------------------------------------------------ an 18.4 % grey as exposure 1

LUT = np.load(DATA / "spektrafilm" / "luts" / "spectral_upsampling" / "hanatos2025_irradiance_xy_tc.npy").astype(float)


def upsampled(xyz):
    """The spectra that the runtime makes of XYZ (n, 3), before the film's window."""
    b = xyz.sum(1)
    x, y = xyz[:, 0] / b, xyz[:, 1] / b
    n = LUT.shape[0] - 1
    tx, ty = np.clip((1 - x) ** 2, 0, 1) * n, np.clip(y / np.maximum(1 - x, 1e-10), 0, 1) * n
    i, j = np.minimum(tx.astype(int), n - 1), np.minimum(ty.astype(int), n - 1)
    u, v = (tx - i)[:, None], (ty - j)[:, None]
    return ((1 - u) * (1 - v) * LUT[i, j] + u * (1 - v) * LUT[i + 1, j]
            + (1 - u) * v * LUT[i, j + 1] + u * v * LUT[i + 1, j + 1]) * b[:, None]


def grey_exposure(log_sensitivity, illuminant):
    white = standard_illuminant(illuminant) @ CMF
    return upsampled(white[None] / white[1] * GREY)[0] @ np.nan_to_num(10.0 ** log_sensitivity)


# ------------------------------------------------------------------ the window of the spectral upsampling

def shipped_windows():
    out = {}
    for f in sorted((DATA / "spektrafilm" / "profiles").glob("*.json")):
        d = json.loads(f.read_text(encoding="utf-8"))
        w = d["data"].get("hanatos2025_adaptation_window_params")
        if w and d["info"]["support"] == "film" and d["info"]["channel_model"] == "color" and "_push" not in f.stem:
            out[f.stem] = w
    return out


def window_errors(log_sensitivity, illuminant):
    """w -> the log exposure errors of the runtime's spectra on 99 real reflectances (CIE 224:2017, in colour-science)."""
    from colour.quality.cfi2017 import load_TCS_CIE2017
    s = np.nan_to_num(10.0 ** log_sensitivity)
    ill = standard_illuminant(illuminant)
    lit = load_TCS_CIE2017(SPECTRAL_SHAPE).values.T * ill
    lit = np.concatenate([ill[None], lit])
    lit /= (lit @ CMF[:, 1])[:, None]
    true, ups = np.log10(lit @ s), upsampled(lit @ CMF)

    def errors(w):
        band = (1 + erf((WL - w[0]) / (w[1] * math.sqrt(2)))) * (1 - erf((WL - w[2]) / (w[3] * math.sqrt(2)))) / 4
        e = np.log10(ups @ (s * band[:, None])) - true
        return (e[1:] - e[0]).ravel()
    return errors


def fit_window(log_sensitivity, illuminant, leave_out=None):
    """The window with the smallest errors, held weakly to the middle of the shipped films' windows. The errors hardly
    see the width at the blue end; 0.005 gave the windows nearest the shipped ones, each film left out in turn."""
    middle = np.median([w for k, w in shipped_windows().items() if k != leave_out], axis=0)
    errors = window_errors(log_sensitivity, illuminant)
    size = math.sqrt(99 * 3)
    fit = least_squares(lambda w: np.concatenate([errors(w) / size, 0.005 * (w - middle) / [15, 8, 15, 10]]), middle,
                        x_scale=[10, 5, 10, 5], bounds=([360, 3, 520, 3], [520, 120, 760, 150]))
    return fit.x, float(np.std(errors(fit.x)))


# ------------------------------------------------------------------ the profile in the app's format

def r6(v):
    if isinstance(v, (list, tuple, np.ndarray)):
        return [r6(x) for x in v]
    return round(float(v), 6) if math.isfinite(v) else None


def profile_json(film, log_sensitivity, dyes, model, window, metadata):
    dc, layers = curves(model, LOG_EXPOSURE, film["info"]["type"] == "positive")
    return {"metadata": metadata, "info": film["info"], "data": {
        "wavelengths": r6(WL), "log_sensitivity": r6(log_sensitivity), "channel_density": r6(dyes[:, :3]),
        "base_density": r6(dyes[:, 3]), "midscale_neutral_density": r6(dyes[:, 4]), "log_exposure": r6(LOG_EXPOSURE),
        "density_curves": r6(dc), "density_curves_layers": r6(layers),
        "density_curves_model": {"model_type": "norm_cdfs", **{k: r6(model[k]) for k in ("centers", "amplitudes", "sigmas")},
                                 "alphas": None},
        "development_time": None, "hanatos2025_adaptation_window_params": r6(window)}}


def metadata(film, how):
    sheet, borrowed = film["sheet"], {}
    for name, c in film["curves"].items():
        if c["from"] != "data":
            borrowed.setdefault(c["from"], []).append(name)
    lines = [f"Data sheet: {sheet['document']}, {sheet['number']}, {sheet['date']}. Data (c) {sheet['maker'].rstrip('.')}. "
             + "Read from it: " + "; ".join(f"page {f['page']}, {f['name']}" for f in film["figures"].values()) + "."]
    lines += [f"Not from it: {', '.join(names)}: {why}." for why, names in borrowed.items()]
    return {
        "version": "otaru-datasheet-1",
        "copyright": "Copyright (c) 2026 John HB (OTARU). Method by Andrea Volpato (spektrafilm), recipe after Noah Haasis "
                     f"(negs). Measurement data (c) {sheet['maker'].rstrip('.')}.",
        "created": film["created"],
        "license": "OTARU film profile, licensed under CC BY-SA 4.0 (https://creativecommons.org/licenses/by-sa/4.0/). Made with "
                   "the profile factory, the grey ramp and the runtime data of spektrafilm by Andrea Volpato "
                   "(https://github.com/andreavolpato/spektrafilm; profiles CC BY-SA 4.0).",
        "citation": "spektrafilm, https://github.com/andreavolpato/spektrafilm, see CITATION.cff there for details.",
        "datasource": "\n".join(lines + [how] + film.get("notes", [])),
        "manufacturer_data": True}


# ------------------------------------------------------------------ the grey ramp on the 28bf883 runtime

def runtime_params(film, paper):
    """Linear light through the film (and the paper; None scans the film), linear light out, nothing spatial or random."""
    p = init_params("kodak_vision3_250d", "kodak_2383")
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")   # "unknown field manufacturer_data", negs's addition to the metadata
        p.film = profile_from_dict(film)
        if paper is None:
            p.workflow.route = "input > film > scan"
        else:
            p.print = profile_from_dict(paper)
    p.camera.auto_exposure = False
    p.settings.neutral_print_filters_from_database = False
    p.enlarger.illuminant = LAMP
    p.enlarger.c_filter_neutral, p.enlarger.m_filter_neutral, p.enlarger.y_filter_neutral = 0.0, 50.0, 50.0
    p.enlarger.m_filter_shift = p.enlarger.y_filter_shift = 0.0
    p.io.input_color_space, p.io.input_cctf_decoding, p.io.output_cctf_encoding = "sRGB", False, False
    p.io.input_gamut_compress = InputGamutCompressSpec(active=False)   # leaves a grey as it is, and costs 95 % of the time
    p.io.output_gamut_compress =OutputGamutCompressSpec(algorithm="off", lightness_compression=None)
    p.film_render.grain.active = p.film_render.glare.active = p.print_render.glare.active = False
    p.debug.deactivate_spatial_effects = p.debug.deactivate_stochastic_effects = True
    return p


def neutral_filters(film, paper):
    """[C, M, Y] with which the 18.4 % grey prints neutral."""
    m, y = solve_neutral_filter_shifts(runtime_params(film, paper))
    return [0.0, 50.0 + m, 50.0 + y]


def grey_ramp(film, paper=None, filters=None, evs=None, model=None, light=((GREY, GREY, GREY),)):
    """The scan (stops, patches, RGB) of `light`, linear sRGB patches, exposed over the ramp. A print is exposed so that
    the grey stays where it is; one patch comes back as (stops, RGB)."""
    p = runtime_params(film, paper)
    if filters:
        p.enlarger.c_filter_neutral, p.enlarger.m_filter_neutral, p.enlarger.y_filter_neutral = filters
    if model:
        for k in ("centers", "amplitudes"):
            setattr(p.film.data.density_curves_model, k, np.asarray(model[k], float))
    out = []
    for ev in evs if evs is not None else RAMP[film["info"]["type"]]:
        q = copy.deepcopy(p)
        q.camera.exposure_compensation_ev = float(ev)
        out.append(SimulationPipeline(digest_params(q)).process(np.array([light], float))[0])
    return np.array(out).squeeze(1) if len(light) == 1 else np.array(out)


def colour_of(ramp):
    """The mean over the ramp of the larger of |R - G| and |B - G|, relative to G."""
    return float((np.abs(ramp[:, [0, 2]] - ramp[:, 1:2]) / ramp[:, 1:2]).max(1).mean())


def refine(profile, paper, filters, trust):
    """spektrafilm's correct_*_curves_with_gray_ramp: a density scale per channel and an exposure shift of red and blue
    that make the ramp neutral, held to no change by `trust`."""
    model = profile["data"]["density_curves_model"]

    def residual(x):
        rgb = grey_ramp(profile, paper, filters, model=moved(model, (x[3], 0, x[4]), x[:3]))
        if paper is None:   # his positive residual divides by (mean - 0.184), zero at EV 0: relative to the mean instead
            mean = rgb.mean(1)[:, None]
            res = (rgb - mean) / mean * GREY
        else:
            res = rgb - GREY
        return np.concatenate([res.ravel(), 2 * (x[:3] - 1) * trust])
    x = least_squares(residual, [1.0, 1.0, 1.0, 0.0, 0.0]).x
    return moved(model, (x[3], 0, x[4]), x[:3]), x


# ------------------------------------------------------------------ all of it

def make(film):
    """(profile, {what: number} for the report)."""
    info = film["info"]
    positive = info["type"] == "positive"
    ill = info["reference_illuminant"]
    with contextlib.redirect_stdout(io.StringIO()):   # the factory talks a lot
        base, report = run_factory(film)
    paper = None if positive else load_profile(info["target_print"])
    trust = 1.0 if positive else 0.3
    tried = {}
    for align in ("own",) if positive else ("none", "green", "mid"):
        with contextlib.redirect_stdout(io.StringIO()):
            p = copy.deepcopy(base)
            if align in ("green", "mid"):
                p = correct.align_midscale_neutral_exposures(p, "green" if align == "green" else None)
            peak = np.nanmax(p.data.dye_density[:, :3], 0)
            for _ in range(8):   # one pass leaves 1 or 2 %: a densitometer does not add spectral densities
                p = factory.densitometer_normalization(p)
            m = peak / np.nanmax(p.data.dye_density[:, :3], 0)
            x = factory.fit_density_curves(p.data.log_exposure, p.data.density_curves, type=info["type"])
        model = {"centers": x[:, :3], "amplitudes": x[:, 3:6], "sigmas": x[:, 6:]}
        fit = np.nanmax(np.abs(curves(model, p.data.log_exposure, positive)[0] - p.data.density_curves))
        ls = p.data.log_sensitivity
        gain = -np.log10(grey_exposure(ls, ill))
        ls, model = ls + gain, moved(model, gain)
        grid = np.linspace(-6, 6, 4801)

        def zero(model):
            """Log exposure 0 where green is 0.2 over its minimum, three stops over (adjust_log_exposure)."""
            g = curves(model, grid, False)[0][:, 1]
            return moved(model, [-np.interp(0.2, g, grid) - math.log10(8)] * 3)
        if positive:   # log exposure 0 makes the dye amounts that look like an 18.4 % grey
            dc = curves(model, grid, True)[0]
            model = moved(model, [-np.interp(-base.info.density_midscale_neutral * m[i],-dc[:, i], grid) for i in range(3)])
        else:
            model = zero(model)
        if "window" not in report:
            window, report["window error on 99 reflectances (log E, rms)"] = fit_window(ls, ill, info["stock"])
            report["window"] = [round(float(w), 1) for w in window]
        prof = profile_json(film, ls, p.data.dye_density, model, window, {})
        filters = None if positive else neutral_filters(prof, paper)
        before = colour_of(grey_ramp(prof, paper, filters))
        model, x = refine(prof, paper, filters, trust)
        model = dict(model, sigmas=prof["data"]["density_curves_model"]["sigmas"])
        prof = profile_json(film, ls, p.data.dye_density, model if positive else zero(model), window, {})
        filters = None if positive else neutral_filters(prof, paper)
        tried[align] = {"profile": prof, "filters": filters, "curves against the data (D)": float(fit),
                        "ramp colour before": before, "ramp colour": colour_of(grey_ramp(prof, paper, filters)),
                        "density scale": x[:3].round(4).tolist(), "log E shift r b": x[3:].round(4).tolist()}
    pick = tried
    if not positive:   # an alignment whose filters no shipped film needs is wrong, however neutral
        others = [f for k, f in print_filters()[info["target_print"]].items()
                  if k != info["stock"] and load_profile(k)["info"]["type"] == "negative"]
        lo, hi = np.min(others, 0), np.max(others, 0)
        report["filters of the other films, M Y"] = [lo[1:].round(1).tolist(), hi[1:].round(1).tolist()]
        pick = {k: t for k, t in tried.items() if (lo <= t["filters"]).all() and (t["filters"] <= hi).all()}
        if not pick:
            sys.exit(f"no alignment gives print filters within the other films': {[t['filters'] for t in tried.values()]}")
    align = min(pick, key=lambda k: pick[k]["ramp colour"])
    prof = tried[align]["profile"]
    report["alignment"] = align
    report["ramp colour of each"] = {k: round(t["ramp colour"], 4) for k, t in tried.items()}
    report.update({k: v for k, v in tried[align].items() if k != "profile"})
    prof["metadata"] = metadata(film, (
        "Fitted: " + ("" if positive else "the masking couplers and small width, height and place changes of the dyes that "
                      "add up to the mid-scale neutral and the minimum density; ")
        + "three normal CDFs per layer to the characteristic curves unmixed from the densitometer; "
        f"the upsampling window {report['window']} on the CIE 224:2017 reflectances; a grey ramp's correction, density scale "
        f"{report['density scale']} and log exposure shift of red and blue {report['log E shift r b']}"
        + ("." if positive else f", through {info['target_print']} (alignment {align}).")
        + " Made by tools/films/make_film.py (OTARU) with spektrafilm 9428440 (factory) and 28bf883 (grey ramp)."))
    return prof, report


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("film")
    ap.add_argument("--out", type=Path, required=True)
    a = ap.parse_args()
    film = load_film(a.film)
    stock = film["info"]["stock"]
    prof, report = make(film)
    write(a.out / "profiles" / f"{stock}.json", prof)
    print(stock)
    for k, v in report.items():
        print(f"  {k}: {round(v, 4) if isinstance(v, float) else v}")
    if film["info"]["type"] == "negative":
        path = a.out / "filters" / "neutral_print_filters.json"
        db = json.loads(path.read_text(encoding="utf-8")) if path.exists() else {}
        for prn in sorted(print_filters()):
            if load_profile(prn)["info"]["channel_model"] == "bw":
                continue   # a black and white print has no colour to balance; the app takes its default C0 M50 Y50
            cmy = [round(v, 4) for v in neutral_filters(prof, load_profile(prn))]
            db.setdefault(prn, {}).setdefault(LAMP, {})[stock] = cmy
            print(f"  {prn}: {cmy}")
        write(path, {p: {LAMP: dict(sorted(v[LAMP].items()))} for p, v in sorted(db.items())})


def write(path, obj):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj, indent=4, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
