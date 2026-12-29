"""compare_rgb.py OURS.npy REF.npy --mean-de X [--p99-de P] [--max-de Y] [--max-abs Z] [--space NAME]

Compares two encoded output RGB images (H x W x 3, any float dtype) of the output colour space NAME (default sRGB):
  Lab = XYZ_to_Lab(RGB_to_XYZ(rgb, NAME, apply_cctf_decoding=True), whitepoint xy of NAME)
  dE  = colour.delta_E(Lab_ours, Lab_ref, 'CIE 2000')
Prints n, mean, p99, max dE, max |d| and the number of non-finite values (inputs and dE), then the worst pixels
(each skipped when none of its values is finite).
Exit 1 if mean dE > X, p99 dE > P, max dE > Y, max |d| > Z, or any value is non-finite; else 0.
Plan 17b (owner 2026-12-06, the PC's memory): both files are read in bands of rows (at most BAND_PIXELS pixels) and every
per-pixel value (Lab, dE, |d|) is computed band by band, so no whole float64 copy of an image or of colour's temporaries
exists; only the dE map (8 bytes a pixel) is kept whole, and the mean, the 99th percentile and the worst pixel are taken
from it as before. max |d| and its first worst position are those of the whole image.
"""
import argparse
import os
import sys

import numpy as np
import colour

BAND_PIXELS = 1_000_000


def lab(rgb, space):
    cs = colour.RGB_COLOURSPACES[space]
    return colour.XYZ_to_Lab(colour.RGB_to_XYZ(rgb, cs, apply_cctf_decoding=True), cs.whitepoint)


class Npy:
    """An .npy file read in bands of rows (C order only). A file shorter than its header says is refused here (exit 1), before
    any pixel is compared; close() (or the with block) closes it."""

    def __init__(self, path):
        self.f = open(path, "rb")
        try:
            major, _ = np.lib.format.read_magic(self.f)
            read = np.lib.format.read_array_header_1_0 if major == 1 else np.lib.format.read_array_header_2_0
            self.shape, self.fortran, self.dtype = read(self.f)
            self.offset = self.f.tell()
            need = self.offset + int(np.prod(self.shape, dtype=np.int64)) * self.dtype.itemsize
            size = os.path.getsize(path)
            if size < need:
                raise SystemExit(f"{path}: truncated: {size} bytes, its header ({self.shape}, {self.dtype}) needs {need}")
        except BaseException:
            self.f.close()
            raise

    def close(self):
        self.f.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def rows(self, y0, y1):
        """Rows y0..y1-1 as float64 (the astype of the whole array before, band by band)."""
        row = int(np.prod(self.shape[1:], dtype=np.int64))
        self.f.seek(self.offset + y0 * row * self.dtype.itemsize)
        band = np.fromfile(self.f, dtype=self.dtype, count=(y1 - y0) * row)
        return band.reshape((y1 - y0,) + tuple(self.shape[1:])).astype(np.float64)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("ours")
    p.add_argument("ref")
    p.add_argument("--mean-de", type=float, required=True)
    p.add_argument("--p99-de", type=float)
    p.add_argument("--max-de", type=float)
    p.add_argument("--max-abs", type=float)
    p.add_argument("--space", default="sRGB")
    args = p.parse_args()
    with Npy(args.ours) as a, Npy(args.ref) as b:
        return compare(a, b, args)


def compare(a, b, args):
    if (a.shape != b.shape or len(a.shape) != 3 or a.shape[2] != 3 or 0 in a.shape) or a.fortran or b.fortran:
        print(f"need two non-empty H x W x 3 arrays of the same shape, got {a.shape} and {b.shape}")
        return 1
    h, w = a.shape[:2]
    step = max(1, BAND_PIXELS // w)
    de = np.empty((h, w))
    nonfinite = 0
    best = worst_d = None   # max |d| and its first position (nanargmax order)
    d_finite = False
    for y0 in range(0, h, step):
        y1 = min(h, y0 + step)
        ab, bb = a.rows(y0, y1), b.rows(y0, y1)
        de[y0:y1] = colour.delta_E(lab(ab, args.space), lab(bb, args.space), method="CIE 2000")
        nonfinite += int(np.count_nonzero(~np.isfinite(ab)) + np.count_nonzero(~np.isfinite(bb)))
        d = np.abs(ab - bb)
        d_finite = d_finite or bool(np.isfinite(d).any())
        if not np.isnan(d).all():
            m = np.nanmax(d)
            if best is None or m > best:   # strictly: an equal maximum in a later band is not the first
                best = m
                i = np.unravel_index(int(np.nanargmax(d)), d.shape)
                worst_d = ((y0 + int(i[0]), int(i[1]), int(i[2])), ab[i], bb[i])
    nonfinite += int(np.count_nonzero(~np.isfinite(de)))
    mean, p99, max_de = float(np.nanmean(de)), float(np.nanpercentile(de, 99)), float(np.nanmax(de))
    max_abs = float(best) if best is not None else float("nan")
    print(f"{args.space}: n={de.size} mean dE={mean:.3e} p99 dE={p99:.3e} max dE={max_de:.3e} "
          f"max |d|={max_abs:.3e} nonfinite={nonfinite}")
    if np.isfinite(de).any():   # nanargmax raises on an all-NaN array
        y, x = np.unravel_index(int(np.nanargmax(de)), de.shape)
        print(f"  worst dE at (y, x)=({y}, {x}): ours {a.rows(y, y + 1)[0, x].tolist()} ref {b.rows(y, y + 1)[0, x].tolist()}")
    if d_finite:
        i, va, vb = worst_d
        print(f"  worst |d| at (y, x, c)={i}: ours {va!r} ref {vb!r}")
    ok = nonfinite == 0 and mean <= args.mean_de
    for value, limit in ((p99, args.p99_de), (max_de, args.max_de), (max_abs, args.max_abs)):
        if limit is not None:
            ok = ok and value <= limit
    if not ok:
        print(f"FAIL: limits mean dE <= {args.mean_de}, p99 dE <= {args.p99_de}, max dE <= {args.max_de}, "
              f"max |d| <= {args.max_abs}, no non-finite values")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
