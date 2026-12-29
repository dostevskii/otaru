"""icc_decode.py DIR NAME [NAME ...] --dst DST_NAME

Exact ICC decode of exported files for export_spaces_compare_* (P10-R23; controller ruling 2026-11-20: WIC's colour
transform was measured wrong on dark saturated colours, so the judge does the profile maths itself). For each NAME:
  DIR/NAME_raw.npy   the file's decoded pixels in its own encoding, H x W x 3, code / 65535 (tests/test_export_spaces.cpp)
  DIR/NAME.icc       the profile embedded in the file
  -> DIR/NAME_as_srgb.npy (float64 H x W x 3): the pixels through that profile, as a matrix/TRC CMM does with relative
     colorimetric intent: each channel through its TRC (curv tables interpolated linearly, curv gamma, para types 0-4),
     the colorants to PCS XYZ D50, then back through DST_NAME.icc's colorants (the sRGB TIFF's own profile) to linear
     RGB, clipped to 0..1 and encoded with the sRGB OETF.
The profiles are read from the files only, never from engine code. Standard library and numpy only.
Exit 1 when a profile is not an RGB matrix/TRC profile with an XYZ PCS, or a file is missing or malformed.
"""
import argparse
import struct
import sys
from pathlib import Path

import numpy as np


def s15(b, off):
    return struct.unpack(">i", b[off:off + 4])[0] / 65536.0


def curve(t, where):
    """The TRC tag `t` as a function of an array in 0..1."""
    kind = t[:4]
    if kind == b"curv":
        n = struct.unpack(">I", t[8:12])[0]
        if n == 0:
            return lambda x: x
        if n == 1:
            g = struct.unpack(">H", t[12:14])[0] / 256.0
            return lambda x: np.power(x, g)
        table = np.array(struct.unpack(f">{n}H", t[12:12 + 2 * n]), dtype=np.float64) / 65535.0
        grid = np.linspace(0.0, 1.0, n)
        return lambda x: np.interp(x, grid, table)
    if kind == b"para":
        ftype = struct.unpack(">H", t[8:10])[0]
        count = {0: 1, 1: 3, 2: 4, 3: 5, 4: 7}.get(ftype)
        if count is None:
            raise SystemExit(f"{where}: para function type {ftype} not handled")
        p = [s15(t, 12 + 4 * i) for i in range(count)]
        g = p[0]
        if ftype == 0:
            return lambda x: np.power(x, g)
        if ftype == 1:
            a, b = p[1:3]
            return lambda x: np.where(x >= -b / a, np.power(np.maximum(a * x + b, 0.0), g), 0.0)
        if ftype == 2:
            a, b, c = p[1:4]
            return lambda x: np.where(x >= -b / a, np.power(np.maximum(a * x + b, 0.0), g) + c, c)
        if ftype == 3:
            a, b, c, d = p[1:5]
            return lambda x: np.where(x >= d, np.power(np.maximum(a * x + b, 0.0), g), c * x)
        a, b, c, d, e, f = p[1:7]
        return lambda x: np.where(x >= d, np.power(np.maximum(a * x + b, 0.0), g) + e, c * x + f)
    raise SystemExit(f"{where}: TRC type {kind!r} not handled")


def profile(path):
    """(3 x 3 colorant matrix RGB -> PCS XYZ, [three TRC functions]) of a matrix/TRC RGB profile."""
    b = Path(path).read_bytes()
    if len(b) < 132 or b[36:40] != b"acsp" or b[16:20] != b"RGB " or b[20:24] != b"XYZ ":
        raise SystemExit(f"{path}: not an RGB profile with an XYZ PCS")
    n = struct.unpack(">I", b[128:132])[0]
    tags = {}
    for i in range(n):
        sig, off, size = struct.unpack(">4sII", b[132 + 12 * i:144 + 12 * i])
        tags[sig] = b[off:off + size]
    for sig in (b"rXYZ", b"gXYZ", b"bXYZ", b"rTRC", b"gTRC", b"bTRC"):
        if sig not in tags:
            raise SystemExit(f"{path}: no {sig.decode()} tag (not a matrix/TRC profile)")
    cols = [[s15(tags[s], 8 + 4 * j) for j in range(3)] for s in (b"rXYZ", b"gXYZ", b"bXYZ")]
    m = np.array(cols, dtype=np.float64).T   # rows X Y Z, columns R G B
    return m, [curve(tags[s], f"{path} {s.decode()}") for s in (b"rTRC", b"gTRC", b"bTRC")]


def srgb_oetf(x):
    return np.where(x <= 0.0031308, 12.92 * x, 1.055 * np.power(np.maximum(x, 0.0), 1 / 2.4) - 0.055)


def decode(raw, src, dst):
    m_src, trc = src
    m_dst, _ = dst
    x = np.clip(raw.astype(np.float64), 0.0, 1.0)
    lin = np.stack([trc[c](x[..., c]) for c in range(3)], axis=-1)
    xyz = lin @ m_src.T
    rgb = np.clip(xyz @ np.linalg.inv(m_dst).T, 0.0, 1.0)
    return srgb_oetf(rgb)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir", type=Path)
    ap.add_argument("names", nargs="+")
    ap.add_argument("--dst", required=True, help="the name whose .icc is the sRGB target (srgb_tif)")
    a = ap.parse_args()
    dst = profile(a.dir / f"{a.dst}.icc")
    for name in a.names:
        raw = np.load(a.dir / f"{name}_raw.npy")
        if raw.ndim != 3 or raw.shape[2] != 3:
            raise SystemExit(f"{name}_raw.npy: expected H x W x 3, got {raw.shape}")
        out = decode(raw, profile(a.dir / f"{name}.icc"), dst)
        np.save(a.dir / f"{name}_as_srgb.npy", out)
        print(f"{name}: {raw.shape[1]}x{raw.shape[0]} through {name}.icc -> {a.dst}.icc -> {name}_as_srgb.npy")
    return 0


if __name__ == "__main__":
    sys.exit(main())
