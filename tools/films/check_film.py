# SPDX-License-Identifier: GPL-3.0-only
"""Step 3 of tools/films: is a made profile right? (README.md)

  check_film.py film FILM.json DIR [--beside STOCK ...]
      the profile and filters that make_film.py put into DIR: against the data sheet, on the grey ramp, and the same
      numbers of the shipped films named with --beside. DIR/<stock>_check.png shows the grey ramp and the 24 patches
      of a ColorChecker of all of them.
  check_film.py reproduce FILM.json DIR
      the same for a film that OTARU ships already (validation/*.json), and how far it is from the shipped profile.
  check_film.py sheet OUT.jpg [--columns N] [--width W] LABEL=PICTURE ...
      pictures side by side with their labels.

The runtime is spektrafilm 28bf883 on the CPU, not OTARU: the app's own rendering is looked at with `sheet`.
"""
import argparse
import json
import sys
from pathlib import Path

import make_film as mf
import numpy as np
from PIL import Image, ImageDraw, ImageFont


def of(profile, key):
    return np.array(profile["data"][key], float)   # null -> NaN


def model_curves(p, le):
    return mf.curves(p["data"]["density_curves_model"], le, p["info"]["type"] == "positive")[0]


def against_sheet(film, p):
    """The largest density difference per channel between the data sheet's characteristic curves and what a densitometer
    reads of the made film, each laid over its own by an exposure shift; and the shifts of red and blue against green
    (the grey ramp's correction moves the channels, and the zero of the sheet's exposure is its own)."""
    le = np.linspace(-6, 5, 2201)
    spectra = of(p, "base_density") + model_curves(p, le) @ of(p, "channel_density").T
    see = mf.load_densitometer_data(p["info"]["densitometer"])
    ok = np.isfinite(spectra).all(0)
    made = -np.log10(10 ** -spectra[:, ok] @ see[ok] / see[ok].sum(0))
    shifts, offs = np.linspace(-4, 4, 3201), []
    for i, ch in enumerate("rgb"):
        x, y = np.array(film["curves"][f"density_{ch}"]["points"], float).T
        s, off = min(((d, np.interp(x + d, le, made[:, i]) - y) for d in shifts), key=lambda t: np.mean(t[1] ** 2))
        offs.append((s, round(float(np.abs(off).max()), 3)))
    return f"{[o for _, o in offs]} D; red and blue moved by {[round(float(offs[i][0] - offs[1][0]), 3) for i in (0, 2)]} log E"


def couplers(p):
    """The film's DIR couplers, its own or its class's, and their matrix."""
    i = p["info"]
    g = mf.COUPLER_PRESETS["defaults"]["color"][i["type"]]
    if i["type"] == "negative" and i["use"] == "cine":
        g = g["cine"]["tungsten" if i["reference_illuminant"].startswith("T") else "daylight"]
    g = {**{k: g[k] for k in g if k != "cine"}, **mf.COUPLER_PRESETS.get(i["stock"], {})}
    s, r, gg, b = (g[k] for k in ("gamma_samelayer_rgb", "gamma_interlayer_r_to_gb", "gamma_interlayer_g_to_rb",
                                  "gamma_interlayer_b_to_rg"))
    return g, np.array([[s[0], r[0], r[1]], [gg[0], s[1], gg[1]], [b[0], b[1], s[2]]])


def coupler_slope(p):
    """The smallest slope, per channel, of the exposure axis after the couplers are taken out of the curves. Below 0 the
    axis folds and the film cannot be rendered right."""
    le = np.linspace(-3, 4, 256)
    y = model_curves(p, le)
    y = y - y.min(0)
    silver = y.max(0) - y if p["info"]["type"] == "positive" else y
    return (np.diff(le[:, None] - silver @ couplers(p)[1], axis=0) / np.diff(le)[:, None]).min(0).round(2).tolist()


CHECKER = mf.colour.CCS_COLOURCHECKERS["ColorChecker24 - After November 2014"]
EVS = [-3, -2, -1, 0, 1, 2, 3]


def look(p, filters):
    """(grey ramp, ColorChecker), linear sRGB, of the film with its own print."""
    paper = mf.load_profile(p["info"]["target_print"]) if p["info"]["target_print"] else None
    c = mf.colour
    xyz = c.xyY_to_XYZ(np.array(list(CHECKER.data.values())))
    light = c.XYZ_to_sRGB(xyz, CHECKER.illuminant, apply_cctf_encoding=False)
    ramp = np.concatenate([[mf.GREY * 2.0 ** ev] * 3 for ev in EVS]).reshape(-1, 3)
    patches = mf.grey_ramp(p, paper, filters, evs=[0], light=np.concatenate([ramp, np.clip(light, 0, None)]))[0]
    return patches[:len(EVS)], patches[len(EVS):], mf.colour_of(mf.grey_ramp(p, paper, filters))


def lab(rgb):
    return mf.colour.XYZ_to_Lab(mf.colour.sRGB_to_XYZ(rgb, apply_cctf_decoding=False))


def shipped(stock):
    p = mf.load_profile(stock)
    prn = p["info"]["target_print"]
    return p, mf.print_filters()[prn][stock] if prn else None


def film(args):
    f = mf.load_film(args.film)
    stock = f["info"]["stock"]
    p = json.loads((args.dir / "profiles" / f"{stock}.json").read_text(encoding="utf-8"))
    prn = p["info"]["target_print"]
    filters = json.loads((args.dir / "filters" / "neutral_print_filters.json").read_text(encoding="utf-8"))[
        prn][mf.LAMP][stock] if prn else None
    dc = model_curves(p, np.linspace(-3, 4, 256))
    way = -1 if p["info"]["type"] == "positive" else 1
    bad = [k for k in ("density_curves", "log_exposure", "density_curves_layers") if not np.isfinite(of(p, k)).all()]
    print(f"{stock}: {'NOT FINITE ' + str(bad) if bad else 'finite'}, "
          f"{'monotone' if (np.diff(dc, axis=0) * way >= 0).all() else 'NOT MONOTONE'}")
    if "density_g" in f["curves"]:
        print("  data sheet's curves against the made film, largest difference R G B:", against_sheet(f, p))
        if args.cmd == "reproduce":
            print("  the same of the shipped film:", against_sheet(f, mf.load_profile(stock)))
    steep = 1 - min(coupler_slope(p))
    if args.cmd == "film" and steep > 0.92:   # as negs does for its steep films: the class's couplers, scaled to a slope of 0.1
        row = {k: [round(v * 0.9 / steep, 4) for v in g] for k, g in couplers(p)[0].items()}
        print('  the couplers fold or nearly fold the curves; put this into the input file and make the film again:\n'
              f'    "couplers": {json.dumps(row)}')
    rows = [(stock, p, filters)] + [(s, *shipped(s)) for s in args.beside]
    if args.cmd == "reproduce":
        rows.append((stock + " (shipped)", *shipped(stock)))
    looks = []
    for name, q, cmy in rows:
        ramp, chart, tint = look(q, cmy)
        looks.append((name, ramp, chart))
        L = lab(ramp)
        gamma = np.gradient(model_curves(q, np.array([-0.3, 0.3])), 0.6, axis=0)[0].round(2).tolist()
        print(f"  {name}: colour of the ramp {tint:.4f}; couplers' slope {coupler_slope(q)}; curve slope at grey {gamma}; "
              f"filters {np.round(cmy, 1).tolist() if cmy else None}\n    L* at {EVS} EV {L[:, 0].round(1).tolist()}, "
              f"C* {np.hypot(L[:, 1], L[:, 2]).round(1).tolist()}; mean C* of the chart's 18 colours "
              f"{np.hypot(*lab(chart)[:18, 1:].T).mean():.1f}")
    if args.cmd == "reproduce":
        a, b = p, rows[-1][1]
        sa, sb = of(a, "log_sensitivity"), of(b, "log_sensitivity")
        near = sb > np.nanmax(sb, 0) - 2
        d = np.where(near, sa - sb, np.nan)
        le = np.linspace(-2.5, 2.5, 200)
        print("  against the shipped profile, R G B:")
        print("    log sensitivity within 2 of the peak, rms", np.sqrt(np.nanmean(d ** 2, 0)).round(4).tolist())
        print("    dyes, largest difference (D)", np.nanmax(np.abs(of(a, "channel_density") - of(b, "channel_density")), 0).round(4).tolist())
        print("    curves, log E -2.5..2.5, largest difference (D)", np.abs(model_curves(a, le) - model_curves(b, le)).max(0).round(4).tolist())
        e = mf.colour.delta_E(lab(looks[0][2]), lab(looks[-1][2]))
        print(f"    ColorChecker, delta E 2000: mean {e.mean():.2f}, largest {e.max():.2f}")
    picture(looks, args.dir / f"{stock}_check.png")


def picture(looks, path):
    w, font = 56, ImageFont.load_default(15)
    im = Image.new("RGB", (w * 24 + 10, 140 * len(looks)), (128, 128, 128))
    dr = ImageDraw.Draw(im)
    for k, (name, ramp, chart) in enumerate(looks):
        dr.text((5, 140 * k + 2), f"{name}: grey at {EVS[0]}..{EVS[-1]} EV, ColorChecker", fill="white", font=font)
        for row, patches in enumerate((ramp, chart)):
            for i, v in enumerate(np.clip(mf.colour.cctf_encoding(np.clip(patches, 0, 1)), 0, 1)):
                x, y = 5 + i * w, 140 * k + 22 + row * 57
                dr.rectangle([x, y, x + w - 1, y + 55], fill=tuple((v * 255).round().astype(int)))
    im.save(path)


def sheet(args):
    cells = [a.split("=", 1) for a in args.pictures]
    font = ImageFont.load_default(20)
    ims = []
    for label, path in cells:
        im = Image.open(path).convert("RGB")
        im = im.resize((args.width, round(im.height * args.width / im.width)), Image.Resampling.LANCZOS)
        cell = Image.new("RGB", (im.width, im.height + 30), "black")
        cell.paste(im, (0, 30))
        ImageDraw.Draw(cell).text((6, 3), label, fill="white", font=font)
        ims.append(cell)
    rows = [ims[i:i + args.columns] for i in range(0, len(ims), args.columns)]
    out = Image.new("RGB", (args.width * args.columns, sum(max(c.height for c in r) for r in rows)), "black")
    y = 0
    for r in rows:
        for i, c in enumerate(r):
            out.paste(c, (i * args.width, y))
        y += max(c.height for c in r)
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    out.save(args.out, quality=92)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for cmd in ("film", "reproduce"):
        s = sub.add_parser(cmd)
        s.add_argument("film")
        s.add_argument("dir", type=Path)
        s.add_argument("--beside", nargs="*", default=[])
        s.set_defaults(run=film)
    s = sub.add_parser("sheet")
    s.add_argument("out")
    s.add_argument("--columns", type=int, default=4)
    s.add_argument("--width", type=int, default=640)
    s.add_argument("pictures", nargs="+")
    s.set_defaults(run=sheet)
    a = ap.parse_args()
    a.run(a)


if __name__ == "__main__":
    sys.exit(main())
