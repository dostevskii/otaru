"""Full-frame spektrafilm (28bf883) reference on the WHOLE frame (research E.3), spatial effects on or off.

  render_reference_full.py IN_ACES_NPY OUT_NPY --case NAME [--crop CX CY SX SY]

Row bands (render_reference_tiles.py) are wrong with spatial effects on (research E7c). Here the whole frame runs
through SimulationPipeline.process(inject='rgb_in', collect='rgb_out') and only the per-pixel spectral functions
(enlarger spectral, scanner spectral, output gamut compression) are row-tiled to at most 1 MP (tile_spectral, copied
from the research helper sp_common.py).
AE is always on (plan 10 F2): camera.auto_exposure True, so the pipeline meters the film raw of its own whole-frame
preview and also scales the print-balance mid-grey (runtime/stages/filming.py:79-105, 143-170@28bf883). The printed ae
is the same measurement made here, measure_raw_autoexposure_ev(film raw of _compute_small_preview(ProPhoto)), and the
script asserts that the pipeline's own value is bit-identical. The pixel size is the pipeline's own
(film_format_mm * 1000 / max(H, W)); it is printed.
--crop CX CY SX SY (plan 15c task 3, P15c-R2): the pipeline's own `io.crop` (crop_center = (CX, CY), crop_size = (SX, SY), fractions of the
frame's width and height for the centre, of its LONG side for the size). The pipeline crops in _preprocess, after it has taken the pixel
size and the AE preview from the whole frame (runtime/services/resize.py:21-38@28bf883), so both checks below stay the whole frame's.
The pixel rectangle crop_image takes is printed (crop=y0,x0,h,w) and written as the settings.json's "geometry" (turn 0, angle 0), the
exact rectangle in OTARU's terms: cx = (x0 + w/2) / W, w = w / W, ...
Plan 17b (owner 2026-12-06, the PC's memory): the topology's nodes are called here one after another (walk) instead of through
pipe.process, whose run_topology keeps every tap (seven whole-frame float64 arrays) until the end; each node's input goes once it
has run. The same calls with the same inputs in the same order: the same bits.
Row bands of nodes (band_nodes): without spatial and stochastic effects and with boost_ev 0 (e.g. portra400_endura), each node of a
whitelist runs on the same row bands that tile_spectral cuts, when its own operations that read neighbours or the whole image are
all off (plan 17b review I2, read in spektrafilm 28bf883's runtime/stages and model); its spectral functions see exactly the
slices they saw before, and only a band's temporaries exist at a time. Every other node (preprocess: the frame's size, AE preview
and crop; converting.convert, passthrough, any new one) runs whole: fail closed. check_reference_bands.py runs the band path and the
whole path of every case on a small picture and requires the same bits. The reference .npy of every case stays bit-identical
(checked against the plan 17 references).
Writes settings.json (the case's settings, auto_exposure true) next to OUT_NPY, saves rgb_out as float64 H x W x 3 and
prints `ae=<repr>,` like render_reference_tiles.py. Refuses an existing OUT_NPY and any path on D: (exit 2).
The case's exposure_ev must be 0 (AE is measured before it would apply; no spatial case uses it).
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
from spektrafilm.runtime.topology import Tap
import spektrafilm.runtime.stages.filming as FM
import spektrafilm.runtime.stages.scanning as SM

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I drops the script dir from sys.path
from oracle_common import load_cases, oracle_params

MAX_TILE_PIXELS = 1_000_000


def band_nodes(pipe):
    """The labels of pipe's nodes that may run in row bands (plan 17b review I2); empty unless spatial and stochastic effects are
    off. A node is listed only when every operation of it that reads neighbours or the whole image is off (spektrafilm 28bf883):
      filming.expose:  boost_highlights (np.max of the image; boost_ev), apply_diffusion_filter_um (camera mist),
                       apply_gaussian_blur_um (camera.lens_blur_um), apply_halation_um (scatter and halation blurs); the AE
                       meters the preview preprocess stashed
      filming.develop: apply_grain (random field, blurs), the DIR couplers' diffusion (gaussian and exponential filters)
      printing.expose: apply_diffusion_filter_um (enlarger mist)
      printing.develop: develop_simple / develop_print_morph (curve lookups only)
      scanning.scan_*: add_glare (random field; print scan only), apply_gaussian_blur (scanner.lens_blur), apply_unsharp_mask
    Any other label runs whole."""
    p = pipe._params
    if not (p.debug.deactivate_spatial_effects and p.debug.deactivate_stochastic_effects):
        return set()
    cam, fr, enl, prn, scn = pipe.camera, pipe.film_render, pipe.enlarger, pipe.print_render, pipe.scanner
    sigma, amount = scn.unsharp_mask
    ok = {
        "filming.expose": (fr.halation.boost_ev == 0 and not fr.halation.active and not cam.diffusion_filter.active
                           and cam.lens_blur_um <= 0),
        "filming.develop": not fr.grain.active and (not fr.dir_couplers.active or fr.dir_couplers.diffusion_size_um <= 0),
        "printing.expose": not enl.diffusion_filter.active,
        "printing.develop": True,
        "scanning.scan_film": scn.lens_blur <= 0 and not (sigma > 0 and amount > 0),
        "scanning.scan_print": (scn.lens_blur <= 0 and not (sigma > 0 and amount > 0)
                                and not (prn.glare.active and prn.glare.percent > 0)),
    }
    return {label for label, safe in ok.items() if safe}


def walk(pipe, held, rows, banded):
    """pipe.process(image, inject="rgb_in", collect="rgb_out"), one tap held at a time: the nodes called in order, each input
    dropped once its node has run; a node whose label is in `banded` runs on row bands of `rows` rows. held: [image], emptied
    here so the caller holds no reference to the input."""
    x, tap = held.pop(), Tap.RGB_IN
    for node in pipe._topology:
        if node.reads != (tap,) or len(node.writes) != 1:
            raise SystemExit(f"node {node.label!r} reads {node.reads}, writes {node.writes}: not a chain from {tap!r}")
        if node.label in banded and tap != Tap.RGB_IN:
            out = None
            for y in range(0, x.shape[0], rows):
                band = node.run(x[y:y + rows])
                if out is None:
                    out = np.empty((x.shape[0],) + band.shape[1:], band.dtype)
                out[y:y + rows] = band
                del band
            x, tap = out, node.writes[0]
            del out
        else:
            x, tap = node.run(x), node.writes[0]
        if tap == Tap.RGB_OUT:
            return x
    raise SystemExit(f"the topology ends at {tap!r}, not rgb_out")


def crop_rect(h, w, center, size):
    """The pixel rectangle (y0, x0, height, width) spektrafilm.utils.crop_resize.crop_image cuts, by the same expressions."""
    center = np.flip(center)
    shape = (h, w)
    cn = np.round(shape * np.array(center))
    sz = np.round(np.double(np.max(shape)) * np.flip(np.array(size)))
    x0 = np.round(cn - sz / 2)
    sz = np.int64(sz)
    x0 = np.int64(x0)
    x0[x0 < 0] = 0
    if x0[0] + sz[0] > shape[0]:
        x0[0] = shape[0] - sz[0]
    if x0[1] + sz[1] > shape[1]:
        x0[1] = shape[1] - sz[1]
    return int(x0[0]), int(x0[1]), int(sz[0]), int(sz[1])


def on_d(p):
    return Path(p).resolve().drive.upper() == "D:"


def tile_spectral(pipe, rows):
    """Row-tile the per-pixel heavy functions of one pipeline. Returns an undo callable."""
    def tiled(f):
        def g(x, *a, **k):
            return np.concatenate([f(x[y:y + rows], *a, **k) for y in range(0, x.shape[0], rows)], axis=0)
        return g
    ps, ss = pipe._printing_stage, pipe._scanning_stage
    ps._film_cmy_to_print_log_raw = tiled(type(ps)._film_cmy_to_print_log_raw.__get__(ps))
    orig_scan, orig_cmp = ss.cmy_to_log_xyz, SM.compress_rgb
    ss.cmy_to_log_xyz = tiled(orig_scan)
    SM.compress_rgb = tiled(orig_cmp)

    def undo():
        del ps._film_cmy_to_print_log_raw
        ss.cmy_to_log_xyz = orig_scan
        SM.compress_rgb = orig_cmp
    return undo


def main():
    cases = load_cases()
    ap = argparse.ArgumentParser()
    ap.add_argument("input", type=Path)
    ap.add_argument("output", type=Path)
    ap.add_argument("--case", required=True, choices=list(cases))
    ap.add_argument("--crop", type=float, nargs=4, metavar=("CX", "CY", "SX", "SY"))
    args = ap.parse_args()
    if on_d(args.input) or on_d(args.output):
        print("refusing any path on D:", file=sys.stderr)
        return 2
    if args.output.exists():
        print(f"refusing to overwrite {args.output}", file=sys.stderr)
        return 2
    s = cases[args.case]
    if s["exposure_ev"] != 0:
        raise SystemExit(f"case {args.case}: exposure_ev {s['exposure_ev']} != 0 is not supported here")
    t0 = time.perf_counter()
    aces = np.load(args.input)
    if aces.ndim != 3 or aces.shape[2] != 3:
        raise SystemExit(f"{args.input}: expected H x W x 3, got {aces.shape}")
    h, w = aces.shape[:2]

    p = oracle_params(s)
    pp = colour.RGB_to_RGB(np.float64(aces), "ACES2065-1", "ProPhoto RGB")
    del aces
    p.camera.auto_exposure = True   # the pipeline meters the AE itself on the rgb_in path (F2)
    geometry = None
    if args.crop:
        cx, cy, sx, sy = args.crop
        p.io.crop, p.io.crop_center, p.io.crop_size = True, (cx, cy), (sx, sy)
        y0, x0, ch, cw = crop_rect(h, w, (cx, cy), (sx, sy))
        if min(ch, cw) < 1 or ch > h or cw > w:
            raise SystemExit(f"--crop {args.crop}: the rectangle {(y0, x0, ch, cw)} is not inside {h}x{w}")
        geometry = {"turn": 0, "mirror": False, "angle": 0.0, "cx": (x0 + cw / 2) / w, "cy": (y0 + ch / 2) / h,
                    "w": cw / w, "h": ch / h}
    pipe = SimulationPipeline(p)
    ae = float(FM.measure_raw_autoexposure_ev(
        pipe._filming_stage._rgb_to_film_raw(_compute_small_preview(pp), color_space=p.io.input_color_space,
                                             apply_cctf_decoding=p.io.input_cctf_decoding),
        method=p.camera.auto_exposure_method))
    if not np.isfinite(ae):
        raise SystemExit(f"AE is not finite: {ae}")

    rows = max(1, MAX_TILE_PIXELS // w)
    undo = tile_spectral(pipe, rows)
    banded = band_nodes(pipe)
    metered, measure = [], FM.measure_raw_autoexposure_ev   # the pipeline's own AE (filming.py:86@28bf883)
    FM.measure_raw_autoexposure_ev = lambda *a, **k: metered.append(measure(*a, **k)) or metered[-1]
    try:
        held = [pp]
        del pp
        out = walk(pipe, held, rows, banded)
    finally:
        FM.measure_raw_autoexposure_ev = measure
        undo()
    if not metered or any(m != ae for m in metered):   # once per band when filming.expose runs in bands
        raise SystemExit(f"the pipeline metered {metered!r}, expected {ae!r} each time")
    pixel_um = pipe._resize_service.pixel_size_um
    want = s["film_format_mm"] * 1000 / max(h, w)
    if abs(pixel_um - want) > 1e-9 * want:
        raise SystemExit(f"pixel_size_um {pixel_um!r} != film_format_mm*1000/max(H,W) {want!r}")
    elapsed = time.perf_counter() - t0

    args.output.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.output.with_name(args.output.name + ".partial")
    with open(tmp, "xb") as f:   # "x": never replaces a leftover partial file
        np.save(f, out)
    os.rename(tmp, args.output)   # fails if OUT_NPY appeared meanwhile (Windows rename never replaces)
    if geometry is not None and out.shape[:2] != (ch, cw):
        raise SystemExit(f"the pipeline's crop is {out.shape[:2]}, crop_rect says {(ch, cw)}")
    args.output.with_name("settings.json").write_text(
        json.dumps({**s, "auto_exposure": True, **({"geometry": geometry} if geometry else {})}, indent=2) + "\n",
        encoding="utf-8")
    print(f"case {args.case}: {h}x{w}, spectral tiles of {rows} rows, banded {sorted(banded)}, pixel_size_um={pixel_um!r}, ae={ae!r}, "
          f"elapsed_s={elapsed:.1f}, rgb_out min {out.min():.6g} max {out.max():.6g}"
          + (f", crop={y0},{x0},{ch},{cw}" if geometry else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
