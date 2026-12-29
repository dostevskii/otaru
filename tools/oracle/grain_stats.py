"""Python reference statistics of grain and glare noise (research D, P4-R7).

  grain_stats.py IN OUT_JSON --case NAME [--crop Y X H W]
  IN is a decoded ACES2065-1 npy (with --crop; the AE is measured on the whole frame's film raw preview, as in
  dump_taps.py: spektrafilm 28bf883's measure_raw_autoexposure_ev) or
  `flat:<ev>`: a 512x512 grey patch 0.184 * 2**ev (ACES2065-1).

Writes next to OUT_JSON a case folder `case/` for test_grain_stats (aces_in.npy float32, settings.json with AE off and
exposure_ev = the input's AE, ae.json, pixel.json) and OUT_JSON: for the library path (P4-R2) the statistics of
noise = grainy - noise-free, per tap (cmy_film, rgb_out), of 8 grain-only realizations (SeedOffset(1000 * o)) and, for
rgb_out, of 8 glare-only runs (numba, unseeded; none for a film scan, which has no glare upstream: its glare list is
empty). The "runs" lists hold every realization; ensemble() averages them.
The statistics, deviation() and SeedOffset are the research's g_stats.py; deviation() returns each statistic's
deviation as a fraction of its P4-R7 tolerance (<= 1 passes).
Refuses any path on D: (exit 2)."""
import argparse
import json
import sys
import time
from pathlib import Path

import numpy as np

NB = 8
PAIRS = ((0, 1), (0, 2), (1, 2))
FULL_LONG_SIDE_PX = 4256   # pixel size of every dump (P3-R7)
FLAT_SIZE = 512
N_RUNS = 8
# P4-R7 / research D.4: relative std, mean as a fraction of the Python sigma, relative PSD bin, absolute acf, cc, skew.
TOL = {"std": 0.02, "mean": 0.05, "psd": 0.10, "acf": 0.02, "cc": 0.02, "skew": 0.05}
FLOOR = 1e-4   # absolute floor of the std and mean criteria (flat white / black, sigma ~ 2e-5)


def stats(noise):
    """Per channel statistics of noise (H x W x 3): mean, std, skew, acx1/acy1/acx2 (normalised autocovariance at lag
    1 / 1 / 2 px), psd (radially averaged power in 8 equal bins of |f| on (0, 0.5] cycles/px, normalised to sum 1) and
    cc (correlation of channel pairs 01, 02, 12)."""
    H, W, C = noise.shape
    m = noise.mean((0, 1))
    n = noise - m
    s = n.std((0, 1))
    var = s ** 2
    out = {"mean": m, "std": s, "skew": (n ** 3).mean((0, 1)) / s ** 3,
           "acx1": (n[:, 1:] * n[:, :-1]).mean((0, 1)) / var,
           "acy1": (n[1:] * n[:-1]).mean((0, 1)) / var,
           "acx2": (n[:, 2:] * n[:, :-2]).mean((0, 1)) / var}
    P = np.abs(np.fft.fft2(n, axes=(0, 1))) ** 2
    fr = np.hypot(np.fft.fftfreq(H)[:, None], np.fft.fftfreq(W)[None, :])
    b = np.minimum((fr / 0.5 * NB).astype(int), NB)              # bin NB = corners beyond 0.5 (dropped)
    b[0, 0] = NB                                                   # drop DC
    psd = np.stack([np.bincount(b.ravel(), P[..., c].ravel(), NB + 1)[:NB] / np.bincount(b.ravel(), None, NB + 1)[:NB]
                    for c in range(C)], -1)
    out["psd"] = psd / psd.sum(0, keepdims=True)
    out["cc"] = np.array([(n[..., i] * n[..., j]).mean() / (s[i] * s[j]) for i, j in PAIRS])
    return out


def ensemble(list_of_stats):
    """Mean of each statistic over realizations."""
    return {k: np.mean([s[k] for s in list_of_stats], 0) for k in list_of_stats[0]}


def deviation(st, ref):
    """Each statistic of `st` against the reference ensemble mean `ref`, worst over channels / bins, as a fraction of
    its tolerance (P4-R7); <= 1 passes. std and mean pass on the relative tolerance or on |d| <= FLOOR."""
    ds, dm = np.abs(st["std"] - ref["std"]), np.abs(st["mean"] - ref["mean"])
    return {"std": np.max(np.minimum(ds / ref["std"] / TOL["std"], ds / FLOOR)),
            "mean": np.max(np.minimum(dm / ref["std"] / TOL["mean"], dm / FLOOR)),
            "psd": np.max(np.abs(st["psd"] / ref["psd"] - 1)) / TOL["psd"],
            "acf": max(np.max(np.abs(st[k] - ref[k])) for k in ("acx1", "acy1", "acx2")) / TOL["acf"],
            "cc": np.max(np.abs(st["cc"] - ref["cc"])) / TOL["cc"],
            "skew": np.max(np.abs(st["skew"] - ref["skew"])) / TOL["skew"]}


class SeedOffset:
    """The library path (scipy samplers) seeds np.random with 0, 1, 2 + 10 * sublayer; this adds `off` to every seed so
    the library path gives other (still deterministic) realizations."""
    def __init__(self, off):
        self.off = off

    def __enter__(self):
        import spektrafilm.model.grain as GM
        self.GM = GM
        orig = self.orig = GM.layer_particle_model
        off = self.off

        def lpm(*a, seed=None, **k):
            return orig(*a, seed=None if seed is None else seed + off, **k)
        GM.layer_particle_model = lpm
        return self

    def __exit__(self, *exc):
        self.GM.layer_particle_model = self.orig


def on_d(p):
    return Path(p).resolve().drive.upper() == "D:"


def jsonable(st):
    return {k: np.asarray(v).tolist() for k, v in st.items()}


def main():
    import colour
    from spektrafilm.runtime.pipeline import SimulationPipeline
    from spektrafilm.runtime.services.resize import _compute_small_preview
    from spektrafilm.utils.autoexposure import measure_raw_autoexposure_ev
    sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I drops the script dir from sys.path
    from oracle_common import engine_settings, load_cases, oracle_params

    cases = load_cases()
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("output", type=Path)
    ap.add_argument("--case", required=True, choices=list(cases))
    ap.add_argument("--crop", nargs=4, type=int, metavar=("Y", "X", "H", "W"))
    args = ap.parse_args()
    if on_d(args.output) or (not args.input.startswith("flat:") and on_d(args.input)):
        print("refusing any path on D:", file=sys.stderr)
        return 2
    t0 = time.perf_counter()
    s = dict(cases[args.case])
    if s["auto_exposure"] or s["exposure_ev"] != 0:
        raise SystemExit(f"case {args.case}: needs auto_exposure false and exposure_ev 0")
    pixel_size_um = s["film_format_mm"] * 1000 / FULL_LONG_SIDE_PX
    case_dir = args.output.parent / "case"
    case_dir.mkdir(parents=True, exist_ok=True)

    def pipe_of(**over):
        p = oracle_params({**s, **over})
        pipe = SimulationPipeline(p)
        pipe._resize_service.pixel_size_um = pixel_size_um   # inject='rgb_pre' skips _preprocess
        return p, pipe
    p_off, pipe_off = pipe_of(stochastic_effects=False)

    if args.input.startswith("flat:"):
        ev = float(args.input[5:])
        aces = np.full((FLAT_SIZE, FLAT_SIZE, 3), 0.184 * 2.0 ** ev, dtype=np.float32)
        ae, label = 0.0, f"flat ev {ev:+g}"
    else:
        if not args.crop:
            raise SystemExit("a decoded input needs --crop")
        full = np.load(args.input)
        y, x, ch, cw = args.crop
        if y < 0 or x < 0 or y + ch > full.shape[0] or x + cw > full.shape[1]:
            raise SystemExit(f"crop {args.crop} outside the {full.shape[0]}x{full.shape[1]} input")
        pp_full = colour.RGB_to_RGB(np.float64(full), "ACES2065-1", "ProPhoto RGB")
        raw_preview = pipe_off._filming_stage._rgb_to_film_raw(_compute_small_preview(pp_full),
                                                               color_space=p_off.io.input_color_space,
                                                               apply_cctf_decoding=p_off.io.input_cctf_decoding)
        ae = float(measure_raw_autoexposure_ev(raw_preview, method=p_off.camera.auto_exposure_method))
        if not np.isfinite(ae):
            raise SystemExit(f"AE is not finite: {ae}")
        del pp_full
        aces = np.ascontiguousarray(full[y:y + ch, x:x + cw], dtype=np.float32)
        label = f"{Path(args.input).stem} crop {args.crop}"
    h, w = aces.shape[:2]
    s["exposure_ev"] = ae   # AE of the whole frame as a fixed exposure; AE itself stays off
    np.save(case_dir / "aces_in.npy", aces)
    (case_dir / "settings.json").write_text(json.dumps(engine_settings(s), indent=2) + "\n", encoding="utf-8")
    (case_dir / "ae.json").write_text(json.dumps({"ev": ae, "source": str(args.input)}) + "\n", encoding="utf-8")
    (case_dir / "pixel.json").write_text(json.dumps({"pixel_size_um": pixel_size_um}) + "\n", encoding="utf-8")

    rgb_pre = colour.RGB_to_RGB(np.float64(aces), "ACES2065-1", "ProPhoto RGB") * 2.0 ** ae
    le = pipe_off.process(rgb_pre.copy(), inject="rgb_pre", collect="log_e_film")
    cmy0 = pipe_off.process(le.copy(), inject="log_e_film", collect="cmy_film")

    def to_rgb(cmy, pipe=pipe_off):
        return pipe.process(cmy.copy(), inject="cmy_film", collect="rgb_out")
    out0 = to_rgb(cmy0)

    _, pipe_grain = pipe_of(grain_active=True, glare_active=False, stochastic_effects=True)
    runs = {"cmy_film": [], "rgb_out": []}
    for o in range(N_RUNS):
        with SeedOffset(1000 * o):
            cmy = pipe_grain.process(le.copy(), inject="log_e_film", collect="cmy_film")
        # a BW film's one channel in OTARU's three lanes (P13-R2): their cc is 1, as OTARU's equal lanes give
        runs["cmy_film"].append(stats(np.repeat(cmy - cmy0, 3 // cmy.shape[-1], axis=-1)))
        runs["rgb_out"].append(stats(to_rgb(cmy) - out0))
    _, pipe_glare = pipe_of(grain_active=False, glare_active=True, stochastic_effects=True)
    glare = [] if p_off.workflow.scan_film else [stats(to_rgb(cmy0, pipe_glare) - out0) for _ in range(N_RUNS)]

    result = {"input": label, "case": args.case, "grain": {t: [jsonable(r) for r in v] for t, v in runs.items()},
              "glare": {"rgb_out": [jsonable(r) for r in glare]}}
    args.output.write_text(json.dumps(result) + "\n", encoding="utf-8")
    ref = ensemble(runs["rgb_out"])
    print(f"{label}: {h}x{w}, ae={ae!r}, grain rgb_out sigma {np.round(ref['std'], 5)}, "
          f"glare sigma {np.round(ensemble(glare)['std'], 6) if glare else 'none (film scan)'}, "
          f"elapsed_s={time.perf_counter() - t0:.1f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
