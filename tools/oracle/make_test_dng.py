"""Synthetic DNG twins from one CC0 Sony ARW (plan 17 task 1). None has a preview IFD. Writes
  cfa_plain.dng       16-bit CFA, uncompressed
  cfa_deflate_int.dng the same, integer deflate (LibRaw 0.22.0 does NOT open this: its deflate decoder takes floating point only)
  cfa_float.dng       the same data as 32-bit float, uncompressed
  cfa_deflate.dng     cfa_float.dng deflated with the floating-point predictor (the one deflate form LibRaw opens)
  linear_jpeg.dng     half-size 8-bit RGB as lossy-JPEG tiles (LinearRaw, 256-entry LinearizationTable)
  linear_plain.dng    the decoded tiles of linear_jpeg.dng, uncompressed
  linear_opcodes.dng  linear_plain.dng with an OpcodeList3 (plan 20 task 2): FixVignetteRadial, then WarpRectilinear (3 planes)
  linear_opcodes_rot.dng  the same, Orientation 6 (LibRaw flip 6: turned 90 degrees clockwise)
  linear_opcodes_sony.dng linear_opcodes.dng with Make "SONY" (plan 20 task 2 review: a Sony-made DNG reads its OpcodeList3)
  linear_opcodes2.dng linear_plain.dng with an OpcodeList2 (plan 20b task 2, P20b-R7): FixVignetteRadial, then a GainMap; no OpcodeList3

usage: python -I make_test_dng.py ARW OUTDIR   (oracle venv; exit 2 when OUTDIR exists)
"""
import io
import struct
import sys
import zlib
from pathlib import Path

import numpy as np
import rawpy
import tifffile
from PIL import Image

W, H = 1024, 768
TILE = 256
D = tifffile.DATATYPE
SRGB_XYZ_TO_RGB = np.array([[3.2404542, -1.5371385, -0.4985314], [-0.9692660, 1.8760108, 0.0415560],
                            [0.0556434, -0.2040259, 1.0572252]])
# linear_opcodes*.dng's OpcodeList3 (plan 20 task 2; tests/test_raw_dng_twins.cpp reads these values back): WarpRectilinear per plane
# kr0..kr3, kt0, kt1 (a barrel, red and blue scaled about green), FixVignetteRadial k0..k4, both centred at (CX, CY) of the stored frame
WARP_PLANES = [(1.0004, -0.03, 0, 0, 0, 0), (1.0, -0.03, 0, 0, 0, 0), (0.9996, -0.03, 0, 0, 0, 0)]   # red, green, blue
VIGNETTE_K = (0.3, 0, 0, 0, 0)
CX, CY = 0.48, 0.52
# linear_opcodes2.dng's OpcodeList2 (plan 20b task 2; tests/test_raw_dng_twins.cpp reads these back): FixVignetteRadial k0..k4 at (CX2, CY2)
VIGNETTE2_K = (0.2, 0.05, 0, 0, 0)
CX2, CY2 = 0.47, 0.51


def srational(m):
    return tuple(int(v) for x in np.asarray(m, float).ravel() for v in (round(x * 1_000_000), 1_000_000))


def common_tags(color_matrix, neutral, cfa=None, black=0, white=65535):
    t = [(271, D.ASCII, 0, "OTARU", True), (272, D.ASCII, 0, "TwinDNG", True), (50706, D.BYTE, 4, (1, 4, 0, 0), True),
         (50707, D.BYTE, 4, (1, 1, 0, 0), True), (50708, D.ASCII, 0, "OTARU TwinDNG", True),
         (50714, D.SHORT, len(np.atleast_1d(black)), tuple(int(v) for v in np.atleast_1d(black)), True),
         (50717, D.SHORT, 1, int(white), True), (50721, D.SRATIONAL, 9, srational(color_matrix), True),
         (50778, D.SHORT, 1, 21, True),   # CalibrationIlluminant1 = D65
         (50728, D.RATIONAL, 3, tuple(int(v) for n in neutral for v in (round(n * 1_000_000), 1_000_000)), True)]
    if cfa is not None:
        t += [(33421, D.SHORT, 2, (2, 2), True), (33422, D.BYTE, 4, tuple(int(v) for v in cfa.ravel()), True),
              (50710, D.BYTE, 3, (0, 1, 2), True), (50711, D.SHORT, 1, 1, True), (50713, D.SHORT, 2, (2, 2), True)]
    return t


def write_cfa(path, cfa_img, tags, **kw):
    tifffile.imwrite(path, cfa_img, photometric=tifffile.PHOTOMETRIC.CFA, extratags=tags, **kw)


def fp_tile(tile):
    """One float32 tile as a deflate stream with TIFF predictor 3 (byte planes, most significant first, then byte deltas)."""
    rows = []
    for row in tile:
        planes = row.astype(">f4").view(np.uint8).reshape(-1, 4).T.reshape(-1)
        delta = planes.copy()
        delta[1:] = planes[1:] - planes[:-1]
        rows.append(delta)
    return zlib.compress(np.concatenate(rows).tobytes(), 6)


def opcode_list3():
    """DNG 1.4 section 6, big-endian: the count, then per opcode its id, version 1.3, flags 0, parameter size, parameters."""
    def op(op_id, params):
        return struct.pack(">IIII", op_id, 0x01030000, 0, len(params)) + params
    vignette = struct.pack(">7d", *VIGNETTE_K, CX, CY)                                          # FixVignetteRadial = 3
    warp = struct.pack(">I", len(WARP_PLANES)) + b"".join(struct.pack(">6d", *p) for p in WARP_PLANES) + struct.pack(">2d", CX, CY)
    return struct.pack(">I", 2) + op(3, vignette) + op(1, warp)                                 # WarpRectilinear = 1


def opcode_list2():
    """FixVignetteRadial (VIGNETTE2_K at CX2, CY2), then a GainMap (id 9, flags 1: optional) of 2 x 2 gains 1.0 (DNG 1.4 section 6:
    Top, Left, Bottom, Right, Plane, Planes, RowPitch, ColPitch, MapPointsV, MapPointsH, MapSpacingV, MapSpacingH, MapOriginV, MapOriginH,
    MapPlanes, the gains)."""
    def op(op_id, params, flags=0):
        return struct.pack(">IIII", op_id, 0x01030000, flags, len(params)) + params
    vignette = struct.pack(">7d", *VIGNETTE2_K, CX2, CY2)
    gain = (struct.pack(">10I", 0, 0, H // 2, W // 2, 0, 3, 1, 1, 2, 2) + struct.pack(">4d", 1, 1, 0, 0) + struct.pack(">I", 1)
            + struct.pack(">4f", 1, 1, 1, 1))
    return struct.pack(">I", 2) + op(3, vignette) + op(9, gain, 1)


def main():
    arw, out = Path(sys.argv[1]), Path(sys.argv[2])
    if out.exists():
        print(f"{out} exists", file=sys.stderr)
        return 2
    out.mkdir(parents=True)

    with rawpy.imread(str(arw)) as rp:
        vis = rp.raw_image_visible
        y0, x0 = (vis.shape[0] - H) // 2 // 2 * 2, (vis.shape[1] - W) // 2 // 2 * 2
        cfa_img = np.ascontiguousarray(vis[y0:y0 + H, x0:x0 + W]).astype(np.uint16)
        colors = rp.raw_colors_visible[y0:y0 + 2, x0:x0 + 2]   # the cropped data's 2x2 pattern, indices into color_desc
        desc = rp.color_desc.decode()
        cfa = np.array([[{"R": 0, "G": 1, "B": 2}[desc[c]] for c in row] for row in colors], np.uint8)
        black = np.array([[rp.black_level_per_channel[c] for c in row] for row in colors]).ravel()
        white = int(rp.white_level)
        cm = np.asarray(rp.rgb_xyz_matrix, float)[:3]
        mul = np.asarray(rp.camera_whitebalance, float)
        neutral = mul[1] / mul[:3]
    tags = common_tags(cm, neutral, cfa, black, white)
    write_cfa(out / "cfa_plain.dng", cfa_img, tags, tile=(TILE, TILE))
    write_cfa(out / "cfa_deflate_int.dng", cfa_img, tags, tile=(TILE, TILE), compression=tifffile.COMPRESSION.ADOBE_DEFLATE)
    # Float twins: (code - black) / (white - black), the black level 0 and the white level 1
    blk = np.tile(black.reshape(2, 2), (H // 2, W // 2))
    flt = np.clip((cfa_img.astype(np.float32) - blk) / np.float32(white - blk.mean()), 0, None).astype(np.float32)
    ftags = common_tags(cm, neutral, cfa, 0, 1)
    write_cfa(out / "cfa_float.dng", flt, ftags, tile=(TILE, TILE))
    ftiles = [fp_tile(flt[ty:ty + TILE, tx:tx + TILE]) for ty in range(0, H, TILE) for tx in range(0, W, TILE)]
    write_cfa(out / "cfa_deflate.dng", iter(ftiles), ftags + [(317, D.SHORT, 1, 3, True)], tile=(TILE, TILE), shape=(H, W),
              dtype=np.float32, compression=tifffile.COMPRESSION.ADOBE_DEFLATE)

    # The same scene, half size, as 8-bit sRGB-ish RGB, cut into 256 x 256 JPEG tiles.
    with rawpy.imread(str(out / "cfa_plain.dng")) as rp:
        rgb = rp.postprocess(half_size=True, output_bps=8, use_camera_wb=True, no_auto_bright=True)
    h, w = rgb.shape[:2]
    padded = np.pad(rgb, ((0, -h % TILE), (0, -w % TILE), (0, 0)), mode="edge")
    tiles, decoded = [], np.zeros_like(padded)
    for ty in range(0, padded.shape[0], TILE):
        for tx in range(0, padded.shape[1], TILE):
            buf = io.BytesIO()
            Image.fromarray(padded[ty:ty + TILE, tx:tx + TILE]).save(buf, "JPEG", quality=95, subsampling=0)
            tiles.append(buf.getvalue())
            decoded[ty:ty + TILE, tx:tx + TILE] = np.asarray(Image.open(io.BytesIO(buf.getvalue())).convert("RGB"))
    decoded = decoded[:h, :w]
    # LibRaw reads a lossy DNG through its own sRGB curve (lossy_dng_load_raw: gamma_curve(1 / 2.4, 12.92, 1, 255)) and ignores the
    # table there; the uncompressed twin does use the table, so the table is that same curve.
    srgb = np.arange(256) / 255.0
    table = tuple(int(round(65535 * (v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4))) for v in srgb)
    ltags = common_tags(SRGB_XYZ_TO_RGB, (1, 1, 1), None, 0, 65535) + [(50712, D.SHORT, 256, table, True)]
    kw = dict(photometric=tifffile.PHOTOMETRIC.LINEAR_RAW, extratags=ltags, tile=(TILE, TILE), planarconfig="contig", shape=(h, w, 3),
              dtype=np.uint8)
    # The tiles are already JPEG: tifffile writes iterator bytes as they are, but without imagecodecs it still wants an encoder
    # for the tag; give it one that is never called.
    tifffile.TIFF.COMPRESSORS._codecs[tifffile.COMPRESSION.JPEG_LOSSY] = lambda data, **kwargs: data
    tifffile.imwrite(out / "linear_jpeg.dng", iter(tiles), compression=tifffile.COMPRESSION.JPEG_LOSSY, **kw)
    tifffile.imwrite(out / "linear_plain.dng", decoded, photometric=tifffile.PHOTOMETRIC.LINEAR_RAW, extratags=ltags,
                     tile=(TILE, TILE), planarconfig="contig")
    ops = opcode_list3()
    otags = ltags + [(51022, D.UNDEFINED, len(ops), ops, True)]   # OpcodeList3
    tifffile.imwrite(out / "linear_opcodes.dng", decoded, photometric=tifffile.PHOTOMETRIC.LINEAR_RAW, extratags=otags,
                     tile=(TILE, TILE), planarconfig="contig")
    tifffile.imwrite(out / "linear_opcodes_rot.dng", decoded, photometric=tifffile.PHOTOMETRIC.LINEAR_RAW,
                     extratags=otags + [(274, D.SHORT, 1, 6, True)], tile=(TILE, TILE), planarconfig="contig")   # Orientation 6
    stags = [t for t in otags if t[0] != 271] + [(271, D.ASCII, 0, "SONY", True)]   # Make SONY, no Sony entries
    tifffile.imwrite(out / "linear_opcodes_sony.dng", decoded, photometric=tifffile.PHOTOMETRIC.LINEAR_RAW, extratags=stags,
                     tile=(TILE, TILE), planarconfig="contig")
    ops2 = opcode_list2()
    tifffile.imwrite(out / "linear_opcodes2.dng", decoded, photometric=tifffile.PHOTOMETRIC.LINEAR_RAW,
                     extratags=ltags + [(51009, D.UNDEFINED, len(ops2), ops2, True)], tile=(TILE, TILE), planarconfig="contig")   # OpcodeList2
    return 0


if __name__ == "__main__":
    sys.exit(main())
