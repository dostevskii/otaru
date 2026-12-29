"""compare_lut.py OURS.cube REF.npy --space NAME --mean-de X [--p99-de P]

Compares otaru-cli lut's .cube with render_reference_lut.py's table, entry by entry (same grid points, R fastest).
NAME is the output space by spektrafilm_lut_creator's registry name (color_spaces.py: sRGB, ProPhoto RGB, Rec.709, ...):
  XYZ = color_spaces.to_xyz(rgb, NAME)   (the creator's own decode and primaries)
  Lab = XYZ_to_Lab(XYZ, whitepoint of NAME's primaries),  dE = colour.delta_E(..., 'CIE 2000')
Ours is clipped to [0, 1] first: the creator clips its table there (builders.py _bake_sublut), OTARU keeps the values
outside (P15-R3); the number of clipped values and the overshoot of OUR unclipped table (the largest value below 0 or
above 1, as a distance) are printed, and the overshoot is bounded (MAX_OVERSHOOT, plan 15 task 2 review).
Prints n, mean, p99, max dE and the worst entries with their grid index (r, g, b). Exit 1 if mean dE > X, p99 dE > P,
the sizes differ, any value is non-finite or the overshoot is above MAX_OVERSHOOT; else 0.
"""
import argparse
import sys

import numpy as np
import colour
from spektrafilm_lut_creator import color_spaces

MAX_OVERSHOOT = 0.02


def read_cube(path):
    size, rows = None, []
    for line in open(path, encoding="utf-8"):
        t = line.split()
        if not t or t[0].startswith("#") or t[0] in ("TITLE", "DOMAIN_MIN", "DOMAIN_MAX"):
            continue
        if t[0] == "LUT_3D_SIZE":
            size = int(t[1])
        else:
            rows.append([float(v) for v in t])
    return size, np.asarray(rows, dtype=np.float64)


def lab(rgb, name):
    wp = colour.RGB_COLOURSPACES[color_spaces.get(name).primaries].whitepoint
    return colour.XYZ_to_Lab(color_spaces.to_xyz(rgb, name), wp)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("ours")
    p.add_argument("ref")
    p.add_argument("--space", required=True)
    p.add_argument("--mean-de", type=float, required=True)
    p.add_argument("--p99-de", type=float)
    args = p.parse_args()
    n, a = read_cube(args.ours)
    b = np.load(args.ref).astype(np.float64)
    if n is None or a.shape != (n ** 3, 3) or b.shape != a.shape:
        print(f"need two size^3 x 3 tables, got LUT_3D_SIZE {n}, {a.shape} and {b.shape}")
        return 1
    nonfinite = int(np.count_nonzero(~np.isfinite(a)) + np.count_nonzero(~np.isfinite(b)))
    clipped = int(np.count_nonzero((a < 0) | (a > 1)))
    overshoot = float(max(np.nanmax(np.maximum(-a, 0.0)), np.nanmax(np.maximum(a - 1.0, 0.0))))
    a = np.clip(a, 0.0, 1.0)
    de = colour.delta_E(lab(a, args.space), lab(b, args.space), method="CIE 2000")
    nonfinite += int(np.count_nonzero(~np.isfinite(de)))
    mean, p99, max_de = float(np.nanmean(de)), float(np.nanpercentile(de, 99)), float(np.nanmax(de))
    print(f"{args.space}: {n}^3, n={de.size} mean dE={mean:.4e} p99 dE={p99:.4e} max dE={max_de:.4e} "
          f"max |d|={float(np.nanmax(np.abs(a - b))):.3e} clipped={clipped} overshoot={overshoot:.3e} nonfinite={nonfinite}")
    for i in np.argsort(np.nan_to_num(de, nan=np.inf))[::-1][:5]:
        r, g, bb = i % n, i // n % n, i // (n * n)
        print(f"  dE {de[i]:.4f} at (r, g, b)=({r}, {g}, {bb}): ours {a[i].tolist()} ref {b[i].tolist()}")
    ok = nonfinite == 0 and overshoot <= MAX_OVERSHOOT and mean <= args.mean_de and (args.p99_de is None or p99 <= args.p99_de)
    if not ok:
        print(f"FAIL: limits mean dE <= {args.mean_de}, p99 dE <= {args.p99_de}, no non-finite values, overshoot <= {MAX_OVERSHOOT}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
