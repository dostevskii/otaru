"""decode_image.py CODES_NPY IMAGE OUT_NPY [--check-pillow]

The image-decode oracle (plan 17 task 4, P17-R12). CODES_NPY is `otaru-cli decode IMAGE ... --codes CODES_NPY`: the file's own codes,
upright, uint16 H x W x 3 (0..255 for an 8-bit file). This script does P17-R3 on those codes by itself and writes ACES2065-1 linear
as float32 OUT_NPY (computed in float64; compare_npy.py takes float32):
  - the profile: the embedded ICC (Pillow info["icc_profile"]; TIFF: tifffile tag 34675), else Adobe RGB (1998) when EXIF ColorSpace
    is 2 or the Interop index is "R03" (Pillow getexif()), else sRGB.
  - ICC (RGB matrix/TRC only): TRC by icc_decode.curve, C = the colorant columns (PCS XYZ D50), A = inv(chad), else Bradford
    (PCS illuminant -> wtpt) when wtpt is not D50, else identity; the file's white = A . PCS illuminant.
  - built-in sRGB (IEC 61966-2-1 curve) and Adobe RGB (gamma 563/256): the normalised primary matrix of the primaries and
    D65 xy (0.3127, 0.3290) (T2-R1).
  - M = XYZ_to_AP0 . CAT02(file white -> ACES white) . A . C, the CAT02 and AP0 matrices from colour
    (matrix_chromatic_adaptation_VonKries(..., transform="CAT02"), RGB_COLOURSPACES["ACES2065-1"].matrix_XYZ_to_RGB), whites at Y = 1.
--check-pillow: the decoder check of P17-R12. Pillow's codes (JPEG: ImageOps.exif_transpose) or tifffile's (TIFF: its Orientation
applied; a compressed TIFF through OpenImageIO, as the venv has no imagecodecs) against CODES_NPY: a TIFF must be equal; a JPEG must have 99.9 % of the codes within +-2 and none over 8. Exit 1 when not.
JPEG and TIFF only (exit 1 for anything else, and for a Gray, CMYK, Lab or LUT-only profile). Reads the image file only, never
engine code. Exit 2 when OUT_NPY exists or is on D:.
"""
import argparse
import struct
import sys
from pathlib import Path

import numpy as np
import colour
import tifffile
from PIL import Image, ImageOps

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I drops the script dir from sys.path
from icc_decode import curve, s15

D65_XY = np.array([0.3127, 0.3290])
SRGB_PRIMARIES = np.array([[0.64, 0.33], [0.30, 0.60], [0.15, 0.06]])
ADOBE_PRIMARIES = np.array([[0.64, 0.33], [0.21, 0.71], [0.15, 0.06]])


def srgb_eotf(x):
    return np.where(x <= 0.04045, x / 12.92, np.power((x + 0.055) / 1.055, 2.4))


def xyz_y1(xyz):
    return np.asarray(xyz, dtype=np.float64) / xyz[1]


def icc_transform(b):
    """(three TRC functions, A . C, the file's white XYZ) of an RGB matrix/TRC profile."""
    if len(b) < 132 or b[36:40] != b"acsp":
        raise SystemExit("malformed profile")
    space, pcs = b[16:20], b[20:24]
    if space != b"RGB " or pcs != b"XYZ ":
        raise SystemExit(f"profile not handled: colour space {space!r}, PCS {pcs!r}")
    n = struct.unpack(">I", b[128:132])[0]
    tags = {}
    for i in range(n):
        sig, off, size = struct.unpack(">4sII", b[132 + 12 * i:144 + 12 * i])
        tags[sig] = b[off:off + size]
    for sig in (b"rXYZ", b"gXYZ", b"bXYZ", b"rTRC", b"gTRC", b"bTRC"):
        if sig not in tags:
            raise SystemExit(f"profile not handled: no {sig.decode()} (LUT-based)")
    c = np.array([[s15(tags[s], 8 + 4 * j) for j in range(3)] for s in (b"rXYZ", b"gXYZ", b"bXYZ")]).T
    d50 = np.array([s15(b, 68 + 4 * j) for j in range(3)])   # the header's PCS illuminant
    if b"chad" in tags:
        a = np.linalg.inv(np.array([s15(tags[b"chad"], 8 + 4 * j) for j in range(9)]).reshape(3, 3))
    elif b"wtpt" in tags and not np.allclose(wt := np.array([s15(tags[b"wtpt"], 8 + 4 * j) for j in range(3)]), d50, rtol=0, atol=1e-4):
        a = colour.adaptation.matrix_chromatic_adaptation_VonKries(d50, wt, transform="Bradford")
    else:
        a = np.eye(3)
    trc = [curve(tags[s], s.decode()) for s in (b"rTRC", b"gTRC", b"bTRC")]
    return trc, a @ c, a @ d50


def builtin_transform(primaries, eotf):
    npm = colour.normalised_primary_matrix(primaries, D65_XY)
    return [eotf] * 3, npm, colour.xy_to_XYZ(D65_XY)


def exif_colour(im):
    ex = im.getexif()
    try:
        exif_ifd = ex.get_ifd(0x8769)
    except KeyError:
        exif_ifd = {}
    try:
        interop = ex.get_ifd(0xA005)
    except KeyError:
        interop = {}
    return exif_ifd.get(0xA001), interop.get(1)


def orient(a, o):
    """TIFF/EXIF Orientation o applied: the stored rows and columns to the upright picture."""
    return {1: a, 2: a[:, ::-1], 3: a[::-1, ::-1], 4: a[::-1], 5: a.transpose(1, 0, 2),
            6: np.rot90(a, -1), 7: np.rot90(a, -1)[::-1], 8: np.rot90(a, 1)}.get(o, a)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("codes", type=Path)
    ap.add_argument("image", type=Path)
    ap.add_argument("out", type=Path)
    ap.add_argument("--check-pillow", action="store_true")
    a = ap.parse_args()
    if a.out.exists():
        print(f"refusing to overwrite {a.out}", file=sys.stderr)
        return 2
    if a.out.resolve().drive.upper() == "D:":
        print("refusing to write under D:", file=sys.stderr)
        return 2
    ext = a.image.suffix.lower()
    if ext not in (".jpg", ".jpeg", ".tif", ".tiff"):
        print(f"{a.image.name}: only JPEG and TIFF are handled", file=sys.stderr)
        return 1
    codes = np.load(a.codes)
    if codes.dtype != np.uint16 or codes.ndim != 3 or codes.shape[2] != 3:
        print(f"codes must be uint16 H x W x 3, got {codes.dtype} {codes.shape}", file=sys.stderr)
        return 1

    with Image.open(a.image) as im:
        icc = im.info.get("icc_profile")
        colour_space, interop = exif_colour(im)
        pil = np.asarray(ImageOps.exif_transpose(im).convert("RGB")) if ext in (".jpg", ".jpeg") else None
    decoder = "Pillow"
    if pil is None:   # TIFF: tifffile for the 16-bit codes and the profile tag
        with tifffile.TiffFile(a.image) as t:
            page = t.pages[0]
            tags = page.tags
            icc = bytes(tags[34675].value) if 34675 in tags else None
            bits = 16 if page.dtype == np.uint16 else 8
            if page.compression == 1:
                stored, decoder = page.asarray(), "tifffile"
            else:   # tifffile needs imagecodecs for LZW/deflate (not in the oracle venv); OpenImageIO decodes them, unturned
                import OpenImageIO as oiio
                inp = oiio.ImageInput.open(str(a.image))
                stored = inp.read_image(0, 0, 0, 3, "uint16" if bits == 16 else "uint8")
                inp.close()
                decoder = "OpenImageIO"
            pil = orient(stored, tags[274].value if 274 in tags else 1)
    else:
        bits = 8
    scale = 65535.0 if bits == 16 else 255.0

    if icc:
        trc, ac, white = icc_transform(icc)
        what = f"embedded ICC ({len(icc)} bytes)"
    elif colour_space == 2 or interop == "R03":
        trc, ac, white = builtin_transform(ADOBE_PRIMARIES, lambda x: np.power(x, 563 / 256))
        what = f"Adobe RGB (EXIF ColorSpace {colour_space}, Interop {interop!r})"
    else:
        trc, ac, white = builtin_transform(SRGB_PRIMARIES, srgb_eotf)
        what = f"sRGB (EXIF ColorSpace {colour_space}, Interop {interop!r})"
    aces = colour.RGB_COLOURSPACES["ACES2065-1"]
    cat = colour.adaptation.matrix_chromatic_adaptation_VonKries(
        xyz_y1(white), colour.xy_to_XYZ(aces.whitepoint), transform="CAT02")
    m = aces.matrix_XYZ_to_RGB @ cat @ ac
    x = codes.astype(np.float64) / scale
    lin = np.stack([trc[c](x[..., c]) for c in range(3)], axis=-1)
    out = (lin @ m.T).astype(np.float32)
    a.out.parent.mkdir(parents=True, exist_ok=True)
    np.save(a.out, out)
    print(f"{a.image.name}: {codes.shape[1]}x{codes.shape[0]}, {bits}-bit, {what}, white xy "
          f"{tuple(round(float(v), 6) for v in colour.XYZ_to_xy(white))}")

    if a.check_pillow:
        if pil.shape != codes.shape:
            print(f"decoder check: shape {pil.shape} vs codes {codes.shape}")
            return 1
        d = np.abs(pil.astype(np.int64) - codes.astype(np.int64))
        p999, mx, within2 = float(np.percentile(d, 99.9)), int(d.max()), float(np.mean(d <= 2))
        print(f"decoder check ({decoder}): max {mx} codes, "
              f"99.9th percentile {p999:g}, within +-2: {100 * within2:.4f} %")
        ok = mx == 0 if ext in (".tif", ".tiff") else (within2 >= 0.999 and mx <= 8)
        if not ok:
            print("decoder check FAILED (P17-R12: TIFF equal; JPEG 99.9 % within +-2, max 8)")
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
