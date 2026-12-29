"""Per-pixel stage taps from spektrafilm (28bf883) for one case and one input (research H, B, C; plan 10 task 1).

  dump_taps.py OUT_DIR --case NAME (--synthetic W H SEED | --input ACES_NPY [--crop Y X H W])

Writes OUT_DIR/<case>_<input-id>/ with input-id = synth<W>x<H>s<SEED>, <npy stem> or <npy stem>_<Y>_<X>_<H>x<W>:
  aces_in.npy     float32 H x W x 3, the ACES2065-1 input OTARU gets
  settings.json   the case's RenderSettings
  ae.json         {"ev": AE of the whole (uncropped) input, "source": absolute path of that ACES npy}: 28bf883's
                  measure_raw_autoexposure_ev of the film raw of _compute_small_preview(ProPhoto of the input) (P10-R17)
  pixel.json      {"pixel_size_um": film_format_mm*1000/4256} (P3-R7), also set on the Python pipeline
  float64 taps    rgb_pre, log_e_film, cmy_film, [log_e_print, cmy_print], rgb_lin, rgb_compressed, rgb_out
                  (no print taps when scan_film)
  float64 stochastic taps cmy_pre_grain (develop output before grain; = cmy_film with grain off), xyz_pre_glare,
                  xyz_glare (= xyz_pre_glare with glare off or film scan); with the grain on grain_pre_usm and
                  grain_usm (grain_taps.IO: after the grain blur, after the multiplicative unsharp mask)
  recorded draws  grain_counts.npy uint16 H x W x 3 x 3 [y, x, sub-layer l, channel c] (binomial counts K; only with
                  grain on; a BW film: H x W x 3 x 1), glare_field.npy float64 H x W (lognormal field before the blur;
                  only with glare drawn)
A BW film (P13-R8) runs one channel: raw_*, log_e_film, cmy_film, dir_corr*, cmy_pre_grain, grain_* are H x W x 1, and
with a BW print also log_e_print, cmy_print; rgb_* and xyz_* stay H x W x 3. The engine tests compare such a tap with
OTARU's lane 0 and assert lanes 1 and 2 equal to it (P13-R2).
  float64 sub-taps raw_film, raw_boost, raw_mist, raw_lens, raw_scatter, raw_halation, dir_corr, dir_corr_blur,
                  [raw_print, raw_print_mist], rgb_scan_blur, rgb_unsharp (spatial_taps.TapRecorder; an inactive
                  effect's output is a copy of its input; no DIR blur: dir_corr = dir_corr_blur = log_e_film - log_e_dir,
                  for a positive film the correction before the receiver Langmuir S; DIR off: both zero, as upstream
                  makes no correction, P11-R23)
  synthetic input only: rgb_compressed_classic.npy = compress_rgb(rgb_lin) with the 3bb2c2d output gamut spec
                  (cam16ucs, knee (0, 1, 6), lightness (0.7, 1, 2.2)): the cam16_classic reference (P10-R22, F4)
rgb_pre = RGB_to_RGB(aces, ACES2065-1 -> ProPhoto RGB) * 2**exposure_ev. The pipeline taps are chained
inject/collect runs; rgb_lin repeats scanning.py:82-99@28bf883 with the pipeline's own objects; rgb_compressed is
_density_to_rgb(cmy, use_lut=False). Every random draw of grain and glare is recorded on the first chain (library
path, P4-R2; grain_taps.DrawRecorder; the glare field drawn seeded by crc32 of the case folder name) and replayed
everywhere else: both glare calls here and the sub-tap chain.
Asserts compress_rgb(rgb_lin) == rgb_compressed and encode(rgb_compressed) == rgb_out bit for bit (the latter on the
last scanner tap), the replayed chain equals the recorded one and the sub-taps chain into the pipeline taps bit for bit
(DIR: log_e_film - dir_corr_blur == log_e_dir, for a positive film log_e_film - S(dir_corr_blur), P10-R15). The
cases run with AE off and the case's exposure_ev, as before. Refuses an existing case folder and any path on D: (exit 2).
"""
import argparse
import json
import sys
import zlib
from pathlib import Path

import numpy as np
import colour
from opt_einsum import contract
from spektrafilm.config import STANDARD_OBSERVER_CMFS
from spektrafilm.model.couplers import receiver_langmuir
from spektrafilm.model.glare import add_glare
from spektrafilm.model.illuminants import standard_illuminant
from spektrafilm.runtime.pipeline import SimulationPipeline
from spektrafilm.runtime.services.resize import _compute_small_preview
from spektrafilm.utils.autoexposure import measure_raw_autoexposure_ev
from spektrafilm.utils.gamut_compression import OutputGamutCompressSpec, compress_rgb
from spektrafilm.utils.spectral_upsampling import _rgb_to_tc_b

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I drops the script dir from sys.path
from grain_taps import DrawRecorder, IO, grain_counts
from oracle_common import engine_settings, load_cases, oracle_params
from spatial_taps import TapRecorder

FULL_LONG_SIDE_PX = 4256   # FX3 full frame long side: the pixel size of every dump (P3-R7)

SUB_TAPS = ["raw_film", "raw_boost", "raw_mist", "raw_lens", "raw_scatter", "raw_halation", "dir_corr",
            "dir_corr_blur", "raw_print", "raw_print_mist", "rgb_scan_blur", "rgb_unsharp"]
N_NEGATIVE_SUM = 2   # synthetic special pixels 1..2: X+Y+Z <= 0 after the ProPhoto conversion
# The 3bb2c2d defaults of OutputGamutCompressSpec (utils/gamut_compression.py:198-213@3bb2c2d): OTARU's cam16_classic
CLASSIC_COMPRESS = OutputGamutCompressSpec(algorithm="cam16ucs", knee=(0.0, 1.0, 6.0), lightness_compression=(0.7, 1.0, 2.2))


def synthetic_aces(w, h, seed):
    """Seeded ACES2065-1 test image (research G.3 E8): EV -8..+4 around mid-grey, saturated chromaticities.
    The first pixels are special: black, two with X+Y+Z <= 0 after the ProPhoto conversion, EV +6 bright ones."""
    rng = np.random.default_rng(seed)
    n = w * h
    ev = rng.uniform(-8, 4, n)
    chroma = rng.dirichlet([0.7, 0.7, 0.7], n) * 3
    aces = (0.184 * 2 ** ev)[:, None] * chroma
    bright = 0.184 * 2 ** 6
    special = np.array([
        [0.0, 0.0, 0.0],
        [-0.02, -0.01, -0.03],
        [0.01, -0.05, 0.0],
        [bright, bright, bright],
        [3 * bright, 0.0, 0.0],
        [0.0, 0.0, 3 * bright],
    ])
    k = min(len(special), n)
    aces[:k] = special[:k]
    return aces.reshape(h, w, 3).astype(np.float32)


def bit_equal(name, a, b):
    a, b = np.ascontiguousarray(a), np.ascontiguousarray(b)
    if a.shape != b.shape or a.dtype != b.dtype or a.tobytes() != b.tobytes():
        d = np.abs(a.astype(np.float64) - b.astype(np.float64)) if a.shape == b.shape else None
        raise SystemExit(f"{name}: NOT bit-identical (shapes {a.shape} {b.shape}, dtypes {a.dtype} {b.dtype}"
                         + (f", max |d| = {np.nanmax(d)!r})" if d is not None else ")"))
    print(f"  assert {name}: bit-identical")


def on_d(p):
    return Path(p).resolve().drive.upper() == "D:"


def main():
    cases = load_cases()
    ap = argparse.ArgumentParser()
    ap.add_argument("out_dir", type=Path)
    ap.add_argument("--case", required=True, choices=list(cases))
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--synthetic", nargs=3, type=int, metavar=("W", "H", "SEED"))
    src.add_argument("--input", type=Path, metavar="ACES_NPY")
    ap.add_argument("--crop", nargs=4, type=int, metavar=("Y", "X", "H", "W"))
    args = ap.parse_args()
    if args.crop and not args.input:
        ap.error("--crop needs --input")
    if on_d(args.out_dir) or (args.input and on_d(args.input)):
        print("refusing any path on D:", file=sys.stderr)
        return 2
    s = cases[args.case]
    if s["auto_exposure"]:
        raise SystemExit(f"case {args.case}: auto_exposure cases are not supported (rgb_pre has no AE gain)")

    if args.synthetic:
        w, h, seed = args.synthetic
        if w <= 0 or h <= 0:
            ap.error("--synthetic W and H must be positive")
        input_id = f"synth{w}x{h}s{seed}"
    else:
        input_id = args.input.stem
        if args.crop:
            input_id += "_{}_{}_{}x{}".format(*args.crop)
    case_dir = args.out_dir / f"{args.case}_{input_id}"
    if case_dir.exists():
        print(f"refusing to overwrite {case_dir}", file=sys.stderr)
        return 2

    if args.synthetic:
        full = synthetic_aces(w, h, seed)
        source = case_dir / "aces_in.npy"
    else:
        full = np.load(args.input)
        if full.ndim != 3 or full.shape[2] != 3:
            raise SystemExit(f"{args.input}: expected H x W x 3, got {full.shape}")
        source = args.input
    aces = full
    if args.crop:
        y, x, ch, cw = args.crop
        if y < 0 or x < 0 or ch <= 0 or cw <= 0 or y + ch > full.shape[0] or x + cw > full.shape[1]:
            raise SystemExit(f"crop {args.crop} outside the {full.shape[0]}x{full.shape[1]} input")
        aces = full[y:y + ch, x:x + cw]
    aces = np.ascontiguousarray(aces, dtype=np.float32)

    p = oracle_params(s)
    pixel_size_um = s["film_format_mm"] * 1000 / FULL_LONG_SIDE_PX

    def make_pipe():
        pp = SimulationPipeline(p)
        pp._resize_service.pixel_size_um = pixel_size_um   # inject='rgb_pre' skips _preprocess
        return pp
    pipe = make_pipe()

    # AE on the film raw of the whole input's ProPhoto preview, as the 28bf883 pipeline meters it (filming.py:79-105).
    pp_full = colour.RGB_to_RGB(np.float64(full), "ACES2065-1", "ProPhoto RGB")
    raw_preview = pipe._filming_stage._rgb_to_film_raw(_compute_small_preview(pp_full), color_space=p.io.input_color_space,
                                                       apply_cctf_decoding=p.io.input_cctf_decoding)
    ae = float(measure_raw_autoexposure_ev(raw_preview, method=p.camera.auto_exposure_method))
    if not np.isfinite(ae):
        raise SystemExit(f"AE is not finite: {ae}")
    del pp_full
    pipe._resize_service.pixel_size_um = pixel_size_um

    taps = {"rgb_pre": colour.RGB_to_RGB(np.float64(aces), "ACES2065-1", "ProPhoto RGB") * 2.0 ** s["exposure_ev"]}
    names = ["rgb_pre", "log_e_film", "cmy_film"] + ([] if p.workflow.scan_film else ["log_e_print", "cmy_print"]) + ["rgb_out"]

    def chain(pp):
        out = {"rgb_pre": taps["rgb_pre"]}
        for prev, cur in zip(names, names[1:]):
            out[cur] = pp.process(out[prev].copy(), inject=prev, collect=cur)
        return out
    # The recorded chain: every random draw of grain and glare is stored (library path, P4-R2).
    rec = DrawRecorder("record", seed=zlib.crc32(case_dir.name.encode())).install()
    io = IO().install()
    try:
        taps.update(chain(pipe))
    finally:
        io.restore()
        rec.restore()
    draws = rec.draws
    taps["cmy_pre_grain"] = io.t["cmy_pre_grain"]
    if p.film_render.grain.active:
        taps["grain_pre_usm"], taps["grain_usm"] = io.t["grain_pre_usm"], io.t["grain_usm"]

    # The same chain with the sub-tap recorder, replaying the recorded draws (a fresh pipeline; research E.1).
    wrapped_pipe = make_pipe()
    replay = DrawRecorder("replay", draws).install()
    trec = TapRecorder().install()
    try:
        wrapped = chain(wrapped_pipe)
        sub = trec.finish(p)
    finally:
        trec.restore()
        replay.restore()
    if not replay.consumed():
        raise SystemExit(f"replay did not use every recorded draw: {replay.pos} of {[len(v) for v in draws.values()]}")

    # scanning.py:82-99@28bf883 with the pipeline's objects (use_lut=False: spectral_compute_scanner is cmy_to_log_xyz).
    # Both glare calls replay the recorded field.
    st = pipe._scanning_stage
    cmy = taps["cmy_film" if p.workflow.scan_film else "cmy_print"]
    medium = p.film if p.workflow.scan_film else p.print
    glare = None if p.workflow.scan_film else p.print_render.glare
    scan_illuminant = standard_illuminant(medium.info.viewing_illuminant)
    normalization = np.sum(scan_illuminant * STANDARD_OBSERVER_CMFS[:, 1], axis=0)
    xyz = 10 ** st.cmy_to_log_xyz(cmy)
    xyz = st._color_reference_service.black_white_xyz_correction(xyz)
    illuminant_xyz = contract("k,kl->l", scan_illuminant, STANDARD_OBSERVER_CMFS[:]) / normalization
    illuminant_xy = colour.XYZ_to_xy(illuminant_xyz)
    taps["xyz_pre_glare"] = xyz
    replay = DrawRecorder("replay", {"glare": draws["glare"]}).install()
    try:
        xyz = add_glare(xyz, illuminant_xyz, glare)
    finally:
        replay.restore()
    taps["xyz_glare"] = xyz
    taps["rgb_lin"] = colour.XYZ_to_RGB(xyz, colourspace=p.io.output_color_space, apply_cctf_encoding=False,
                                        illuminant=illuminant_xy)
    replay = DrawRecorder("replay", {"glare": draws["glare"]}).install()
    io2 = IO().install()
    try:
        taps["rgb_compressed"] = st._density_to_rgb(cmy, use_lut=False)
    finally:
        io2.restore()
        replay.restore()

    if args.synthetic:
        taps["rgb_compressed_classic"] = compress_rgb(taps["rgb_lin"], CLASSIC_COMPRESS, output_color_space=s["output_space"])

    print(f"{case_dir.name}: input HxW {full.shape[0]}x{full.shape[1]}, taps HxW {aces.shape[0]}x{aces.shape[1]}, ae {ae!r}")
    bit_equal("compress_rgb(rgb_lin) == rgb_compressed",
              compress_rgb(taps["rgb_lin"], p.io.output_gamut_compress, output_color_space=p.io.output_color_space),
              taps["rgb_compressed"])
    for name in names[1:]:
        bit_equal(f"replayed chain {name} == recorded chain", wrapped[name], taps[name])
    bit_equal("replayed glare xyz_pre_glare == explicit", io2.t["xyz_pre_glare"], taps["xyz_pre_glare"])
    bit_equal("replayed glare xyz_glare == explicit", io2.t["xyz_glare"], taps["xyz_glare"])
    if not p.film_render.grain.active:
        bit_equal("cmy_pre_grain == cmy_film (grain off)", taps["cmy_pre_grain"], taps["cmy_film"])
    bit_equal("recorder rgb_compressed == _density_to_rgb", sub["rgb_compressed"], taps["rgb_compressed"])
    # Sub-taps: an inactive effect's output is a copy of its input (the recorder only sees the calls that ran).
    for chain_names in (["raw_film", "raw_boost", "raw_mist", "raw_lens", "raw_scatter", "raw_halation"],
                        ["raw_print", "raw_print_mist"], ["rgb_compressed", "rgb_scan_blur", "rgb_unsharp"]):
        if chain_names[0] not in sub:
            continue
        for prev, cur in zip(chain_names, chain_names[1:]):
            sub.setdefault(cur, sub[prev].copy())
    dir_on = p.film_render.dir_couplers.active
    if not dir_on:   # couplers.py:241-242@28bf883: no correction at all (P11-R23); OTARU's dir_corr is then 0
        sub["dir_corr"] = np.zeros_like(taps["log_e_film"])
        sub["dir_corr_blur"] = np.zeros_like(taps["log_e_film"])
    dir_blur_ran = "dir_corr_blur" in sub
    receiver = sub.get("_receiver")   # positive film: the receiver Langmuir S after the blur (P10-R15)
    if receiver is not None and dir_blur_ran:
        bit_equal("dir_corr_blur == input of the receiver Langmuir", sub["dir_corr_blur"], sub["_dir_pre_s"])
    if not dir_blur_ran:
        sub["dir_corr"] = sub["dir_corr_blur"] = (sub["_dir_pre_s"] if receiver is not None
                                                 else taps["log_e_film"] - sub["log_e_dir"])
    taps.update({k: sub[k] for k in SUB_TAPS if k in sub})
    bw = pipe._filming_stage._color_reference_service.black_white_filming_exposure_correction()
    bit_equal("log10(fmax(raw_halation * bw, 0) + 1e-10) == log_e_film",
              np.log10(np.fmax(sub["raw_halation"] * bw, 0.0) + 1e-10), taps["log_e_film"])
    if not dir_on:
        pass
    elif receiver is not None:
        bit_equal("log_e_film - S(dir_corr_blur) == log_e_dir",
                  taps["log_e_film"] - receiver_langmuir(sub["dir_corr_blur"], *receiver), sub["log_e_dir"])
    elif dir_blur_ran:
        bit_equal("log_e_film - dir_corr_blur == log_e_dir", taps["log_e_film"] - sub["dir_corr_blur"], sub["log_e_dir"])
    if not dir_on:   # develop_simple only: cmy_pre_grain is the curves at log_e_film (P11-R23)
        print("  DIR off: dir_corr = dir_corr_blur = 0")
    if not p.workflow.scan_film:
        bit_equal("log10(fmax(raw_print_mist, 0) + 1e-10) == log_e_print",
                  np.log10(np.fmax(sub["raw_print_mist"], 0.0) + 1e-10), taps["log_e_print"])
    bit_equal("encode(last scanner tap) == rgb_out", st._apply_cctf_encoding(sub["rgb_unsharp"]), taps["rgb_out"])
    if args.synthetic:
        neg = taps["rgb_pre"].reshape(-1, 3)[1:1 + N_NEGATIVE_SUM]
        _, b = _rgb_to_tc_b(neg, color_space=p.io.input_color_space, apply_cctf_decoding=p.io.input_cctf_decoding,
                            reference_illuminant=p.film.info.reference_illuminant)
        if len(neg) and not np.all(b <= 0):
            raise SystemExit(f"special pixels: X+Y+Z = {b}, expected <= 0")
        print(f"  assert special pixels X+Y+Z <= 0: {b.tolist()}")

    case_dir.mkdir(parents=True)
    np.save(case_dir / "aces_in.npy", aces)
    (case_dir / "settings.json").write_text(json.dumps(engine_settings(s), indent=2) + "\n", encoding="utf-8")
    ae_json = {"ev": ae, "source": str(Path(source).resolve())}
    (case_dir / "pixel.json").write_text(json.dumps({"pixel_size_um": pixel_size_um}, indent=2) + "\n", encoding="utf-8")
    (case_dir / "ae.json").write_text(json.dumps(ae_json, indent=2) + "\n", encoding="utf-8")
    one_channel = aces.shape[:2] + (1,)   # a tap of a BW film or print
    bw = p.film.is_bw or (p.print.is_bw and not p.workflow.scan_film)
    for name, a in taps.items():
        a = np.ascontiguousarray(a, dtype=np.float64)
        if a.shape != aces.shape and not (bw and a.shape == one_channel):
            raise SystemExit(f"tap {name}: shape {a.shape}, expected {aces.shape}")
        np.save(case_dir / f"{name}.npy", a)
        print(f"  {name}.npy min {a.min():.6g} max {a.max():.6g}")
    # Recorded draws, written only when the effect drew: the injected inputs of grain and glare.
    if p.film_render.grain.active:
        k = grain_counts(draws, *aces.shape[:2], n_ch=1 if p.film.is_bw else 3)
        np.save(case_dir / "grain_counts.npy", k)
        print(f"  grain_counts.npy uint16 {k.shape} min {k.min()} max {k.max()}")
    if draws["glare"]:
        if len(draws["glare"]) != 1:
            raise SystemExit(f"expected one glare field, got {len(draws['glare'])}")
        f = np.ascontiguousarray(draws["glare"][0], dtype=np.float64)
        np.save(case_dir / "glare_field.npy", f)
        print(f"  glare_field.npy {f.shape} min {f.min():.6g} max {f.max():.6g}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
