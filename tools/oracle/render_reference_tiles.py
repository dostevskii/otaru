"""Full-frame spektrafilm reference in row tiles (research H "Full-frame parity").
Plan 10 (F2): no test registers this script any more; the full-frame references use render_reference_full.py, which
runs the 28bf883 auto-exposure inside the pipeline (bands cannot reproduce its print-balance mid-grey scale).

  render_reference_tiles.py IN_ACES_NPY OUT_NPY --case NAME

1. AE once on the whole frame's ProPhoto pp = RGB_to_RGB(float64(aces), ACES2065-1 -> ProPhoto RGB): 28bf883's
   measure_raw_autoexposure_ev of the film raw of _compute_small_preview(pp) (as dump_taps.py). AE is always applied,
   like the otaru-cli default; the case's auto_exposure key is not used.
2. rgb_pre = pp * 2**(ae + exposure_ev).
3. Row bands of at most 1 MP, each pipe.process(band, inject='rgb_pre', collect='rgb_out') with the case's
   oracle_params (research B settings, camera.auto_exposure=False).
Writes settings.json (the case's settings, auto_exposure true) next to OUT_NPY for `otaru-cli render --settings`.
Saves rgb_out as float64 H x W x 3 and prints the AE (repr) and the elapsed seconds.
Refuses an existing OUT_NPY and any path on D: (exit 2).
"""
import argparse
import json
import os
import sys
import time
from pathlib import Path

import numpy as np
import colour
from spektrafilm.runtime.pipeline import SimulationPipeline
from spektrafilm.runtime.services.resize import _compute_small_preview
from spektrafilm.utils.autoexposure import measure_raw_autoexposure_ev

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I drops the script dir from sys.path
from oracle_common import load_cases, oracle_params

MAX_TILE_PIXELS = 1_000_000


def on_d(p):
    return Path(p).resolve().drive.upper() == "D:"


def main():
    cases = load_cases()
    ap = argparse.ArgumentParser()
    ap.add_argument("input", type=Path)
    ap.add_argument("output", type=Path)
    ap.add_argument("--case", required=True, choices=list(cases))
    args = ap.parse_args()
    if on_d(args.input) or on_d(args.output):
        print("refusing any path on D:", file=sys.stderr)
        return 2
    if args.output.exists():
        print(f"refusing to overwrite {args.output}", file=sys.stderr)
        return 2
    s = cases[args.case]
    t0 = time.perf_counter()
    aces = np.load(args.input)
    if aces.ndim != 3 or aces.shape[2] != 3:
        raise SystemExit(f"{args.input}: expected H x W x 3, got {aces.shape}")
    h, w = aces.shape[:2]

    p = oracle_params(s)
    pipe = SimulationPipeline(p)
    pp = colour.RGB_to_RGB(np.float64(aces), "ACES2065-1", "ProPhoto RGB")
    del aces
    ae = float(measure_raw_autoexposure_ev(
        pipe._filming_stage._rgb_to_film_raw(_compute_small_preview(pp), color_space=p.io.input_color_space,
                                             apply_cctf_decoding=p.io.input_cctf_decoding),
        method=p.camera.auto_exposure_method))
    if not np.isfinite(ae):
        raise SystemExit(f"AE is not finite: {ae}")
    rgb_pre = pp * 2.0 ** (ae + s["exposure_ev"])
    del pp

    rows = max(1, MAX_TILE_PIXELS // w)
    out = np.empty((h, w, 3), dtype=np.float64)
    for y in range(0, h, rows):
        out[y:y + rows] = pipe.process(rgb_pre[y:y + rows].copy(), inject="rgb_pre", collect="rgb_out")
    elapsed = time.perf_counter() - t0

    args.output.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.output.with_name(args.output.name + ".partial")
    with open(tmp, "xb") as f:   # "x": never replaces a leftover partial file
        np.save(f, out)
    os.rename(tmp, args.output)   # fails if OUT_NPY appeared meanwhile (Windows rename never replaces)
    args.output.with_name("settings.json").write_text(
        json.dumps({**s, "auto_exposure": True}, indent=2) + "\n", encoding="utf-8")
    print(f"case {args.case}: {h}x{w}, {-(-h // rows)} bands of {rows} rows, ae={ae!r}, elapsed_s={elapsed:.1f}, "
          f"rgb_out min {out.min():.6g} max {out.max():.6g}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
