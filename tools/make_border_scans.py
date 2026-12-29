"""Evens the owner's bought film scans: the reference tools/make_edge_font_35.py traces the 35 mm letters from.

    python tools/make_border_scans.py <source folder> <out folder>

The source files are portrait RGBA PNGs, the opening transparent. Each is turned 90 degrees clockwise, its margins are made
even (left = right, top = bottom: the narrower side grows by film like its own, see even()), and written as <film id>.png, with the
opening's rectangle in scans.json. The out folder is data/borders/scans/, which stays out of git: the files are bought.
The source folder is only read. The app and its installer never hold the scans: app/film_border.cpp draws every border.
"""
import json
import pathlib
import sys

import numpy as np
from PIL import Image

# the file's number -> the film its edge print names (the file name's "3200" is wrong)
SCANS = {8: "kodak_portra_400", 10: "kodak_portra_160", 17: "kodak_portra_800", 6: "fujifilm_pro_400h", 5: "cinestill_800t"}
EDGE, BARE = 23, 8   # lines: the scan's bright edge above the name; film without print under it


def opening(alpha):
    """[x0, x1) x [y0, y1): the box of every alpha < 255 pixel joined to the picture's centre."""
    h, w = alpha.shape
    clear = alpha < 255
    if not clear[h // 2, w // 2]:
        sys.exit("no opening at the centre")
    x0, y0, x1, y1 = w // 2, h // 2, w // 2 + 1, h // 2 + 1
    while True:
        box = (x0, y0, x1, y1)
        while x0 > 0 and clear[y0:y1, x0 - 1].any():
            x0 -= 1
        while x1 < w and clear[y0:y1, x1].any():
            x1 += 1
        while y0 > 0 and clear[y0 - 1, x0:x1].any():
            y0 -= 1
        while y1 < h and clear[y1, x0:x1].any():
            y1 += 1
        if box == (x0, y0, x1, y1):
            return box


def smooth(a, sigma):
    """a blurred along its second axis (Gaussian, the ends repeated)."""
    r = int(3 * sigma) + 1
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / sigma) ** 2)
    k /= k.sum()
    wide = np.pad(a, ((0, 0), (r, r)) + ((0, 0),) * (a.ndim - 2), mode="edge")
    return np.apply_along_axis(np.convolve, 1, wide, k, mode="valid")


def film(bare, n, sigma, rng):
    """n lines of film to put before bare (lines x length x 3): its mean line blurred by sigma, with grain of the same strength,
    colour and size as bare's own."""
    bare = bare.astype(np.float64)
    grain = bare - bare.mean(0)   # across the lines: a bar of the code runs along them and is no grain
    rough = (grain ** 2).mean((0, 2))
    grain = grain[:, rough <= 1.5 * np.median(rough)]   # without the places where print or a hole begins
    near = (grain[:, 1:] * grain[:, :-1]).mean() / (grain ** 2).mean()   # neighbours' correlation gives the grain's size
    size = np.sqrt(-1 / (4 * np.log(np.clip(near, 0.05, 0.95))))
    noise = rng.standard_normal((n, bare.shape[1], 3))
    noise = smooth(smooth(noise, size).swapaxes(0, 1), size).swapaxes(0, 1)
    values, axes = np.linalg.eigh(np.cov(grain.reshape(-1, 3).T))
    noise = noise / noise.std() @ (axes * np.sqrt(np.maximum(values, 0))).T
    return np.clip(smooth(bare.mean(0)[None], sigma) + noise + 0.5, 0, 255).astype(np.uint8)


def even(rgba):
    """rgba with even margins round its opening, and the opening's box in it. The narrower side grows by film(): what stands at
    the edge goes on (a bar of the code), and where much is missing above the film's name its bright scan edge goes first."""
    rng = np.random.default_rng(35)
    x0, y0, x1, y1 = opening(rgba[:, :, 3])
    h, w = rgba.shape[:2]
    left, right, top, bottom = x0, w - x1, y0, h - y1
    if bottom - top > 20:
        rgba, edge = rgba[EDGE:], EDGE
        y0, y1, top = y0 - edge, y1 - edge, top - edge
    grow = (bottom - top, top - bottom, right - left, left - right)   # above, below, left, right
    dy, dx = max(0, grow[0]), max(0, grow[2])
    for n, turns in zip(grow, (0, 2, 3, 1)):   # each side turned to the top, grown, turned back
        if n <= 0:
            continue
        r = np.rot90(rgba, turns)
        new = np.full((n, r.shape[1], 4), 255, np.uint8)
        new[:, :, :3] = film(r[:BARE, :, :3], n, 40 if n > 20 and turns == 0 else 1.5, rng)
        rgba = np.rot90(np.concatenate([new, r]), -turns)
    return rgba, (x0 + dx, y0 + dy, x1 + dx, y1 + dy)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    table = {}
    for n, film in SCANS.items():
        rgba = np.rot90(np.array(Image.open(src / f"KODAK 3200  ({n}).png").convert("RGBA")), -1)
        rgba, (x0, y0, x1, y1) = even(rgba)
        Image.fromarray(np.ascontiguousarray(rgba)).save(out / f"{film}.png")
        h, w = rgba.shape[:2]
        table[film] = {"w": w, "h": h, "x0": x0, "y0": y0, "x1": x1, "y1": y1}
        print(f"{film}: {w}x{h}, opening {x0} {y0} {x1} {y1} ({x1 - x0}x{y1 - y0})")
    (out / "scans.json").write_text(json.dumps(table, indent=1) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
