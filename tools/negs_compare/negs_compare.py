"""OTARU vs negs vs Python spektrafilm 28bf883: the same linear input, the same film/paper, deterministic settings.

Run with the oracle venv's python, -I:
  negs_compare.py prep                    ACES npy (otaru-cli decode) -> stride-decimated ACES npy + ProPhoto float TIFF
  negs_compare.py run IMG PAIR [--pass2]  OTARU (full RAW, then decimated), negs (CLI) and Python renders; skips existing
  negs_compare.py report                  dE2000 tables (JSON + markdown on stdout) and side-by-side pictures

pass 1: grain, glare, halation, mist, blurs, unsharp off; DIR couplers on without diffusion (Python's
deactivate_spatial_effects). Every stage is then per pixel, so OTARU's full-resolution render decimated equals a render
of the decimated input. pass 2 (--pass2): halation and a black pro-mist added, DIR diffusion on, at full resolution,
OTARU vs negs only (Python's spectral path does not fit 24 MP in memory).
Outputs go to C:\\tmp\\otaru-negs-cmp; pictures to test-renders/. Every negs/OTARU output is read as data."""
import json
import subprocess
import sys
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "oracle"))   # python -I drops the script dir from sys.path
WORK = Path(r"C:\tmp\otaru-negs-cmp")
OTARU_CLI = ROOT / "build" / "release" / "bin" / "otaru-cli.exe"
NEGS_DIR = Path.home() / "AppData/Local/Programs/Negs"
STRIDE = 6

IMAGES = {   # CC0, raw.pixls.us (C:\tmp\otaru-raw-samples\manifest.json)
    "z62": r"C:\tmp\otaru-raw-samples\Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF",
    "em1": r"C:\tmp\otaru-raw-samples\Olympus_E-M1MarkIII_16bit_43.ORF",
}
# name: (film, print or None for a film scan)
PAIRS = {
    "portra400_endura": ("kodak_portra_400", "kodak_portra_endura"),
    "vision3_250d_2383": ("kodak_vision3_250d", "kodak_2383"),
    "velvia100_scan": ("fujifilm_velvia_100", None),
    "doublex_2302": ("kodak_doublex", "kodak_2302"),
    "cinestill800t_endura": ("cinestill_800t", "kodak_portra_endura"),
    "eterna250d_3521xd": ("fujifilm_eterna_250d", "fujifilm_eterna_cp_3521xd"),
    "velvia50_scan": ("fujifilm_velvia_50", None),
    "superia200_crystal": ("fujifilm_superia_200", "fujifilm_crystal_archive_typeii"),
    "kodachrome25_scan": ("kodak_kodachrome_25", None),
    "vision3_500t_cp30": ("kodak_vision3_500t", "agfa_print_cp30"),
    "hp5_mgrc": ("ilford_hp5_plus", "ilford_mgrc_deluxe_grade2"),
}
PASS2_PAIRS = ["portra400_endura", "cinestill800t_endura", "velvia100_scan"]
# A fixed exposure per photo (AE stays off): OTARU's Portra 400 AE of the photo, rounded. OTARU takes it as exposure_ev,
# Python and negs as the input times 2**ev (rgb_pre = ProPhoto * 2**exposure_ev, dump_taps.py).
EV = {"z62": 0.83, "em1": 1.13}


def otaru_settings(film, prn, pass2, ev):
    s = {"film": film, "print": prn or "kodak_portra_endura", "scan_film": prn is None, "auto_exposure": False,
         "exposure_ev": ev, "stochastic_effects": False, "spatial_effects": pass2}
    if pass2:   # halation (and its scatter) and a camera black pro-mist on; every blur and the unsharp mask off
        s.update(halation_active=True, halation_amount=1.0, halation_spatial_scale=1.0, mist_active=True,
                 mist_family="black_pro_mist", mist_strength=0.5, lens_blur_um=0.0, scanner_lens_blur=0.0,
                 unsharp_sigma=0.0, unsharp_amount=0.0)
    return s


def negs_params(pass2, boundary="upstream"):
    dc = {} if pass2 else {"diffusion_size_um": 0.0, "diffusion_tail_um": 0.0}   # Python's spatial-off DIR
    return {
        "camera": {"auto_exposure": False, "exposure_compensation_ev": 0.0, "lens_blur_um": 0.0,
                   "diffusion_filter": {"active": pass2, "filter_family": "black_pro_mist", "strength": 0.5,
                                        "spatial_scale": 1.0, "halo_warmth": 0.0}},
        "film_render": {"grain": {"active": False}, "glare": {"active": False}, "dir_couplers": dc,
                        "halation": {"active": pass2, "halation_amount": 1.0, "halation_spatial_scale": 1.0}},
        "print_render": {"glare": {"active": False}},
        "enlarger": {"lens_blur": 0.0},
        "scanner": {"lens_blur": 0.0, "unsharp_mask": [0.0, 0.0]},
        "io": {"input_color_space": "ProPhoto RGB", "input_cctf_decoding": False,   # manual: the values as they are
               "output_color_space": "sRGB", "output_cctf_encoding": True},
        "settings": {"use_enlarger_lut": False, "use_scanner_lut": False, "spectral_boundary": boundary},
    }


def aces_to_prophoto(aces):
    import colour
    return colour.RGB_to_RGB(np.float64(aces), "ACES2065-1", "ProPhoto RGB")   # as dump_taps.py makes rgb_pre


def write_tiff(path, rgb):
    import tifffile
    tifffile.imwrite(path, np.ascontiguousarray(rgb, dtype=np.float32), photometric="rgb")


def prep():
    for img in IMAGES:
        full = np.load(WORK / "in" / f"{img}.npy")
        small = np.ascontiguousarray(full[::STRIDE, ::STRIDE])
        np.save(WORK / "in" / f"{img}_s{STRIDE}.npy", small)
        g = 2.0 ** EV[img]
        write_tiff(WORK / "in" / f"{img}_s{STRIDE}_prophoto.tif", aces_to_prophoto(small) * g)
        write_tiff(WORK / "in" / f"{img}_full_prophoto.tif", aces_to_prophoto(full) * g)
        print(img, full.shape, "->", small.shape)


def sh(cmd, **kw):
    print(">", " ".join(str(c) for c in cmd), flush=True)
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, **kw)
    print(r.stdout.strip(), r.stderr.strip()[-2000:], sep="\n")
    if r.returncode:
        raise SystemExit(f"exit {r.returncode}")


def run_otaru(img, pair, pass2, out, taps=False):
    film, prn = PAIRS[pair]
    sj = out.with_suffix(".settings.json")
    sj.write_text(json.dumps(otaru_settings(film, prn, pass2, EV[img]), indent=1))
    full = out.with_name(out.stem + "_full.npy")
    cmd = [OTARU_CLI, "render", IMAGES[img], full, "--settings", sj]
    if taps:
        cmd += ["--dump-taps", out.with_name(out.stem + "_taps")]
    sh(cmd)
    a = np.load(full)
    np.save(out, a if pass2 else np.ascontiguousarray(a[::STRIDE, ::STRIDE]))
    if not pass2:
        full.unlink()


def run_negs(img, pair, pass2, out, boundary="upstream", exe="spektrafilm.exe", env=None):
    import os
    film, prn = PAIRS[pair]
    pj = out.with_suffix(".params.json")
    pj.write_text(json.dumps(negs_params(pass2, boundary), indent=1))
    tif = WORK / "in" / (f"{img}_full_prophoto.tif" if pass2 else f"{img}_s{STRIDE}_prophoto.tif")
    raw = out.with_suffix(".f64")
    cmd = [NEGS_DIR / exe, "process", tif, "-o", out.with_suffix(".png"), "--film", film, "--params", pj,
           "--raw-out", raw, "--data-dir", NEGS_DIR / "data", "--timings"]
    cmd += ["--scan-film"] if prn is None else ["--paper", prn]
    sh(cmd, cwd=WORK, env={**os.environ, **(env or {})})
    h, w = np.load(WORK / "in" / f"{img}_s{STRIDE}.npy", mmap_mode="r").shape[:2] if not pass2 else \
        np.load(WORK / "in" / f"{img}.npy", mmap_mode="r").shape[:2]
    np.save(out, np.fromfile(raw, dtype=np.float64).reshape(h, w, 3).astype(np.float32))
    raw.unlink()


def use_fotufilm_data():
    """data/fotufilm/profiles (negs's Fotufilm conversions, e.g. ilford_hp5_plus) laid under spektrafilm 28bf883 the way
    oracle_common.use_negs_data lays data/negs: upstream wins, the files are read as data. 28bf883 has no such stock."""
    import spektrafilm.data.profiles_loader as PL
    upstream = PL._profile_resources

    def resources(package=PL.DEFAULT_PROFILES_PACKAGE):
        r = upstream(package)
        if package == PL.DEFAULT_PROFILES_PACKAGE:
            for f in (ROOT / "data" / "fotufilm" / "profiles").glob("*.json"):
                r.setdefault(f.stem, f)
        return dict(sorted(r.items()))
    PL._profile_resources = resources


def run_python(img, pair, out):
    from spektrafilm.runtime.pipeline import SimulationPipeline
    from oracle_common import RENDER_SETTINGS_DEFAULTS, oracle_params
    film, prn = PAIRS[pair]
    if (ROOT / "data" / "fotufilm" / "profiles" / f"{film}.json").exists():
        import oracle_common
        oracle_common.use_negs_data()   # first, so it wraps the loader before the fotufilm layer does
        use_fotufilm_data()
    s = {**RENDER_SETTINGS_DEFAULTS, **otaru_settings(film, prn, False, EV[img])}
    p = oracle_params(s)
    pipe = SimulationPipeline(p)
    pipe._resize_service.pixel_size_um = s["film_format_mm"] * 1000 / 4256   # unused with spatial effects off
    taps = {"rgb_pre": aces_to_prophoto(np.load(WORK / "in" / f"{img}_s{STRIDE}.npy")) * 2.0 ** s["exposure_ev"]}
    names = ["rgb_pre", "log_e_film", "cmy_film"] + ([] if p.workflow.scan_film else ["log_e_print", "cmy_print"]) + ["rgb_out"]
    for prev, cur in zip(names, names[1:]):   # dump_taps.py's inject/collect chain
        taps[cur] = pipe.process(taps[prev].copy(), inject=prev, collect=cur)
    np.save(out, np.asarray(taps["rgb_out"], dtype=np.float32))
    tdir = out.with_name(out.stem + "_taps")
    tdir.mkdir(exist_ok=True)
    for k, v in taps.items():
        np.save(tdir / f"{k}.npy", np.asarray(v, dtype=np.float32))


def run(img, pair, pass2=False, which="onp"):
    tag = f"{img}_{pair}" + ("_p2" if pass2 else "")
    for d in ("otaru", "negs", "py"):
        (WORK / d).mkdir(exist_ok=True)
    jobs = [("o", WORK / "otaru" / f"{tag}.npy", lambda o: run_otaru(img, pair, pass2, o)),
            ("n", WORK / "negs" / f"{tag}.npy", lambda o: run_negs(img, pair, pass2, o))]
    if not pass2:
        jobs.append(("p", WORK / "py" / f"{tag}.npy", lambda o: run_python(img, pair, o)))
    for key, out, fn in jobs:
        if key in which and not out.exists():
            fn(out)


# ---------------------------------------------------------------- metrics

def to_lab(rgb_encoded):
    import colour
    v = np.clip(np.asarray(rgb_encoded, dtype=np.float64), 0.0, 1.0)   # what an integer file holds
    lin = np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)
    xyz = colour.RGB_to_XYZ(lin, colour.RGB_COLOURSPACES["sRGB"], apply_cctf_decoding=False)
    return colour.XYZ_to_Lab(xyz, colour.CCS_ILLUMINANTS["CIE 1931 2 Degree Standard Observer"]["D65"])


def de2000(a, b):
    import colour
    la, lb = to_lab(a), to_lab(b)
    return colour.delta_E(la, lb, method="CIE 2000"), (la[..., 0] + lb[..., 0]) / 2


def stats(de, L):
    r = {"mean": float(de.mean()), "p99": float(np.percentile(de, 99)), "max": float(de.max()),
         "gt1": float((de > 1).mean() * 100)}
    for band, m in (("shadows", L < 30), ("mid", (L >= 30) & (L < 70)), ("high", L >= 70)):
        r[band] = float(de[m].mean()) if m.any() else None
        r[band + "_n"] = float(m.mean() * 100)
    return r


def side_by_side(a, b, de, path, vmax=5.0, b_label="negs"):
    from matplotlib import colormaps
    from PIL import Image, ImageDraw
    enc = lambda x: (np.clip(x, 0, 1) * 255 + 0.5).astype(np.uint8)
    heat = (colormaps["magma"](np.clip(de / vmax, 0, 1))[..., :3] * 255).astype(np.uint8)
    gap = np.full((a.shape[0], 8, 3), 255, np.uint8)
    im = Image.fromarray(np.concatenate([enc(a), gap, enc(b), gap, heat], axis=1))
    d = ImageDraw.Draw(im)
    w = a.shape[1] + 8
    for i, t in enumerate(("OTARU", b_label, f"dE2000 0..{vmax:g}")):
        d.rectangle([i * w + 4, 4, i * w + 12 + 9 * len(t), 20], fill=(0, 0, 0))
        d.text((i * w + 8, 6), t, fill=(255, 255, 255))
    im.save(path)


def report():
    rows = {}
    for p2 in (False, True):
        for img in IMAGES:
            for pair in (PASS2_PAIRS if p2 else PAIRS):
                tag = f"{img}_{pair}" + ("_p2" if p2 else "")
                f = {k: WORK / d / f"{tag}.npy" for k, d in (("o", "otaru"), ("n", "negs"), ("p", "py"))}
                if not (f["o"].exists() and f["n"].exists()):
                    continue
                o, n = np.load(f["o"]), np.load(f["n"])
                if p2:   # 24 MP: every 2nd pixel for the statistics
                    o, n = o[::2, ::2], n[::2, ::2]
                de, L = de2000(o, n)
                r = {"otaru_negs": stats(de, L)}
                if f["p"].exists():
                    py = np.load(f["p"])
                    for k, x in (("otaru_py", o), ("negs_py", n)):
                        d2, L2 = de2000(x, py)
                        r[k] = stats(d2, L2)
                rows[tag] = r
                print(tag, {k: round(v["mean"], 3) for k, v in r.items()}, flush=True)
    (WORK / "report.json").write_text(json.dumps(rows, indent=1))


def picture(tag, vmax=5.0, other="negs"):
    """OTARU | other | dE map. other: "negs", or a py/ file stem such as "z62_hp5_mgrc" (Python 28bf883)."""
    p2 = tag.endswith("_p2")
    o = np.load(WORK / "otaru" / f"{tag}.npy")
    n = np.load(WORK / "negs" / f"{tag}.npy") if other == "negs" else np.load(WORK / "py" / f"{other}.npy")
    if p2:   # 24 MP: decimate for the picture
        o, n = o[::5, ::5], n[::5, ::5]
    de, _ = de2000(o, n)
    suffix = "" if other == "negs" else "_vs_python"
    side_by_side(o, n, de, ROOT / "test-renders" / f"2026-12-05_negs-compare_{tag}{suffix}.png", vmax,
                 "negs" if other == "negs" else "Python 28bf883")


def selftest():
    a = np.full((2, 2, 3), 0.5)
    de, L = de2000(a, a)
    assert de.max() == 0 and abs(L[0, 0] - 53.39) < 0.05   # sRGB 0.5 grey: L* 53.39
    b = a.copy()
    b[..., 0] = 0.52
    assert 0.5 < de2000(a, b)[0].max() < 3
    s = stats(np.array([0.0, 1.0, 2.0]), np.array([10.0, 50.0, 90.0]))
    assert s["shadows"] == 0 and s["high"] == 2 and abs(s["gt1"] - 100 / 3) < 1e-9
    print("selftest ok")


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[0] == "prep":
        prep()
    elif a[0] == "run":
        run(a[1], a[2], "--pass2" in a, next((x[8:] for x in a if x.startswith("--which=")), "onp"))
    elif a[0] == "report":
        report()
    elif a[0] == "picture":
        picture(a[1], float(a[2]) if len(a) > 2 else 5.0, a[3] if len(a) > 3 else "negs")
    elif a[0] == "selftest":
        selftest()
