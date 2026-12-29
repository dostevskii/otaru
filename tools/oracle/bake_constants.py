"""Bake colour-science standard data from the pinned oracle into float64 .npy files for the C++ engine.

  bake_constants.py OUT_DIR [--outputs "sRGB" ...] [--check]

Write mode refuses to overwrite existing files (exit 2). --check recomputes everything and compares
bytes with OUT_DIR (exit 0 identical, 1 different). Output is deterministic (no timestamps).
Plan 10 task 1 (spektrafilm 28bf883): locus_hull_xy.npy, the input gamut boundary (gc.inscribed_locus_hull around
D65 with detail 5.0, a closed polygon {1025, 2}; P10-R14), and per output space cmax_oklch_<space>_{l,h,table}.npy
(the oklch C_max table; P10-R2). The cmax_cam16ucs_* tables stay: the cam16ucs code of 28bf883 is 3bb2c2d's, so they
must come out byte for byte as before (cam16_classic, P10-R22). Plan 10 task 3: spectral_locus_xy.npy is no longer baked
(the hull replaced it as the input gamut boundary; P10-R14). Plan 10 task 7c: the default --outputs are the four export
colour spaces (P10-R23), each with its cs_*, m_*_to_*, cmax_oklch_* and cmax_cam16ucs_* files.
"""
import argparse
import io
import json
import re
import sys
from pathlib import Path

import numpy as np
import colour
from spektrafilm.config import SPECTRAL_SHAPE, STANDARD_OBSERVER_CMFS
from spektrafilm.model.color_filters import custom_dichroic_filters
from spektrafilm.model.illuminants import standard_illuminant
from spektrafilm.utils import gamut_compression as gc
from spektrafilm.utils.spectral_upsampling import _illuminant_to_xy

ILLUMINANTS = ["D50", "D55", "D65", "T", "K75P", "TH-KG3", "BB3100", "BB3200"]
INPUT_SPACES = ["ProPhoto RGB", "ACES2065-1"]
OUTPUT_SPACES = ["sRGB", "Display P3", "Adobe RGB (1998)", "ProPhoto RGB"]   # the export colour spaces (P10-R23)


def slug(name):
    return re.sub(r"[^a-z0-9]", "_", name.lower())


def npy_bytes(a):
    buf = io.BytesIO()
    np.save(buf, np.ascontiguousarray(a, dtype=np.float64))
    return buf.getvalue()


def colourspace_files(name):
    cs = colour.RGB_COLOURSPACES[name]
    s = slug(name)
    return {
        f"cs_{s}_whitepoint.npy": cs.whitepoint,
        f"cs_{s}_rgb_to_xyz.npy": cs.matrix_RGB_to_XYZ,
        f"cs_{s}_xyz_to_rgb.npy": cs.matrix_XYZ_to_RGB,
    }


def build(outputs):
    f = {
        "wavelengths.npy": SPECTRAL_SHAPE.wavelengths,
        "cmfs_cie1931_2deg.npy": STANDARD_OBSERVER_CMFS[:],
        "dichroic_custom.npy": custom_dichroic_filters.filters,
        "locus_hull_xy.npy": gc.inscribed_locus_hull(_illuminant_to_xy("D65"), 5.0),
        "cat02.npy": colour.adaptation.CHROMATIC_ADAPTATION_TRANSFORMS["CAT02"],
        "cat16.npy": colour.adaptation.CHROMATIC_ADAPTATION_TRANSFORMS["CAT16"],
        "m_aces2065_1_to_prophoto_rgb.npy": colour.matrix_RGB_to_RGB("ACES2065-1", "ProPhoto RGB", "CAT02"),
    }
    for label in ILLUMINANTS:
        f[f"illuminant_{label}.npy"] = standard_illuminant(label)
    for name in INPUT_SPACES:
        f.update(colourspace_files(name))
    for name in outputs:
        s = slug(name)
        f.update(colourspace_files(name))
        f[f"m_{s}_to_{s}.npy"] = colour.matrix_RGB_to_RGB(name, name)
        l, h, t = gc._get_output_c_max_table("cam16ucs", name)
        f[f"cmax_cam16ucs_{s}_l.npy"], f[f"cmax_cam16ucs_{s}_h.npy"], f[f"cmax_cam16ucs_{s}_table.npy"] = l, h, t
        l, h, t = gc._get_output_c_max_table("oklch", name)
        f[f"cmax_oklch_{s}_l.npy"], f[f"cmax_oklch_{s}_h.npy"], f[f"cmax_oklch_{s}_table.npy"] = l, h, t
    blobs = {k: npy_bytes(v) for k, v in f.items()}
    shapes = {k: np.shape(v) for k, v in f.items()}
    blobs["outputs.json"] = (json.dumps(list(outputs)) + "\n").encode()
    return blobs, shapes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out_dir", type=Path)
    ap.add_argument("--outputs", nargs="+", default=OUTPUT_SPACES)
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    blobs, shapes = build(a.outputs)
    if a.check:
        bad = [k for k, b in blobs.items() if not (a.out_dir / k).is_file() or (a.out_dir / k).read_bytes() != b]
        for k in bad:
            print("MISMATCH", k)
        print(f"checked {len(blobs)} files, {len(bad)} differ")
        return 1 if bad else 0
    exist = [k for k in blobs if (a.out_dir / k).exists()]
    if exist:
        print("refusing to overwrite:", ", ".join(exist), file=sys.stderr)
        return 2
    a.out_dir.mkdir(parents=True, exist_ok=True)
    for k, b in blobs.items():
        (a.out_dir / k).write_bytes(b)
        print(f"{k:42s} {shapes.get(k, '')}")
    print(f"wrote {len(blobs)} files")
    return 0


if __name__ == "__main__":
    sys.exit(main())
