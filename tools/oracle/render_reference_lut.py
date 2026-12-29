"""The .cube LUT reference (plan 15 task 2, P15-R11): spektrafilm_lut_creator's own bake (single.build_luts @28bf883).

  render_reference_lut.py OUT_DIR --case NAME

NAME is one of LUT_CASES: a case of cases.json (with film / print overrides), the input and output space by the LUT
creator's registry names (color_spaces.py) and the LUT's exposure_ev. The params are oracle_params(case) - already
digested once; build_luts digests a deep copy again in lut_mode, which gives the same params as the pre-digest object for
these cases (digest_params is idempotent on them; checked 2026-11-29 for portra400_endura, doublex_2302, velvia100_scan).
A scan_film case: the LUT creator forces the route "input > film > print > scan" (bake.BAKE_ROUTE) and has no slide
route, so this script sets that module constant to "input > film > scan" for the bake (oracle_params' own route for a
render), changing no file of the oracle.
Writes OUT_DIR/ref.npy (size^3 x 3 float64, R fastest: the cube's own order, after the creator's [0, 1] clip),
OUT_DIR/settings.json (the case's RenderSettings for otaru-cli) and OUT_DIR/lut.json (the otaru-cli lut arguments:
size, input, output, ev, and the registry name of the output space for compare_lut.py), then prints one line.
Refuses an existing ref.npy and any path on D: (exit 2).
"""
import argparse
import json
import os
import sys
import time
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I drops the script dir from sys.path
from oracle_common import engine_settings, load_cases, oracle_params

# name -> (cases.json case, overrides, input space, output space, exposure_ev); the spaces are registry names
LUT_CASES = {
    "portra400_endura": ("portra400_endura", {}, "sRGB", "sRGB", 0.0),
    "vision3_250d_2383": ("portra400_endura", {"film": "kodak_vision3_250d", "print": "kodak_2383"}, "sRGB", "sRGB", 0.0),
    "doublex_2302": ("doublex_2302", {}, "sRGB", "sRGB", 0.0),
    "velvia100_scan": ("velvia100_scan", {}, "sRGB", "sRGB", 0.0),
    "portra400_endura_prophoto": ("portra400_endura", {}, "sRGB", "ProPhoto RGB", 0.0),
    "portra400_endura_p3": ("portra400_endura", {}, "Display P3", "Display P3", 0.0),
    "portra400_endura_ev1": ("portra400_endura", {}, "sRGB", "sRGB", 1.0),
    "vision3_250d_2383_dwg_rec709": ("portra400_endura", {"film": "kodak_vision3_250d", "print": "kodak_2383"},
                                     "DaVinci Intermediate", "Rec.709", 0.0),
    "vision3_250d_2383_rec709": ("portra400_endura", {"film": "kodak_vision3_250d", "print": "kodak_2383"},
                                 "Rec.709", "Rec.709", 0.0),
}
# registry name -> otaru-cli lut space (engine/lut_bake.hpp, P15-R12)
CLI_SPACE = {"sRGB": "srgb", "Display P3": "display_p3", "ProPhoto RGB": "prophoto", "Rec.709": "rec709_g24",
             "DaVinci Intermediate": "dwg_intermediate"}
SIZE = 33


def on_d(p):
    return Path(p).resolve().drive.upper() == "D:"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out_dir", type=Path)
    ap.add_argument("--case", required=True, choices=list(LUT_CASES))
    args = ap.parse_args()
    ref = args.out_dir / "ref.npy"
    if on_d(args.out_dir):
        print("refusing any path on D:", file=sys.stderr)
        return 2
    if ref.exists():
        print(f"refusing to overwrite {ref}", file=sys.stderr)
        return 2
    base, overrides, cs_in, cs_out, ev = LUT_CASES[args.case]
    s = {**load_cases()[base], **overrides}
    t0 = time.perf_counter()
    from spektrafilm_lut_creator import bake
    from spektrafilm_lut_creator.single import LutSpec, build_luts

    params = oracle_params(s)
    route = bake.BAKE_ROUTE
    if s["scan_film"]:
        bake.BAKE_ROUTE = "input > film > scan"
    try:
        bundle = build_luts(params, LutSpec(input_color_space=cs_in, output_color_space=cs_out, resolution=SIZE,
                                            exposure_ev=ev))
    finally:
        bake.BAKE_ROUTE = route
    (path, lut), = bundle.luts
    table = np.asarray(lut.table, dtype=np.float64).reshape(-1, 3)   # table[b, g, r]: R fastest
    if table.shape != (SIZE ** 3, 3) or not np.isfinite(table).all():
        raise SystemExit(f"unexpected table {table.shape}, finite {np.isfinite(table).all()}")
    baked = bundle.baked_params[params.print.info.stock]
    elapsed = time.perf_counter() - t0

    args.out_dir.mkdir(parents=True, exist_ok=True)
    tmp = ref.with_name("ref.npy.partial")
    with open(tmp, "xb") as f:   # "x": never replaces a leftover partial file
        np.save(f, table)
    os.rename(tmp, ref)
    (args.out_dir / "settings.json").write_text(json.dumps(engine_settings(s), indent=2) + "\n", encoding="utf-8")
    (args.out_dir / "lut.json").write_text(json.dumps(
        {"size": SIZE, "input": CLI_SPACE[cs_in], "output": CLI_SPACE[cs_out], "ev": ev, "oracle_output": cs_out}) + "\n",
        encoding="utf-8")
    print(f"case {args.case}: {s['film']} / {'scan' if s['scan_film'] else s['print']}, {cs_in} -> {cs_out}, ev {ev}, "
          f"{SIZE}^3, route {baked.workflow.route!r}, lut_mode {baked.debug.lut_mode}, {path}, "
          f"min {table.min():.6g} max {table.max():.6g}, elapsed_s={elapsed:.1f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
