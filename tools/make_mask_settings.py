# Writes the masks settings files of the drag tests (plan 24 task 11; task 13 adds more to SETTINGS): tests/settings/<name>.json, "masks" only.
# Usage: python tools/make_mask_settings.py
import base64
import json
import math
import pathlib
import struct

OUT = pathlib.Path(__file__).resolve().parent.parent / "tests" / "settings"

HSL = ["red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"]
GRADE = ["global", "shadows", "midtones", "highlights"]


def edit(**values):
    e = {k: 0 for k in ["contrast", "brightness", "highlights", "shadows", "whites", "blacks", "saturation", "vibrance", "texture", "clarity"]}
    for h in HSL:
        for p in ["hue", "saturation", "luminance"]:
            e[f"hsl_{h}_{p}"] = 0
    for g in GRADE:
        for p in ["hue", "saturation", "luminance"]:
            e[f"grade_{g}_{p}"] = 0
    e.update(blending=50, balance=0, points=[])
    e.update(values)
    return e


def curve(points=((0, 0), (1, 1))):
    return {"points": [list(p) for p in points], "highlights": 0, "lights": 0, "darks": 0, "shadows": 0, "splits": [0.25, 0.5, 0.75]}


def stroke(points, r=0.05, feather=50, flow=100, density=100, erase=False):
    raw = b"".join(struct.pack("<HH", round(min(max(x, 0), 1) * 65535), round(min(max(y, 0), 1) * 65535)) for x, y in points)
    return {"r": r, "feather": feather, "flow": flow, "density": density, "erase": erase, "pts": base64.b64encode(raw).decode("ascii")}


def part(pid, kind, join="add", a=(0.5, 0.5), b=(0.5, 0.5), strokes=()):
    return {"id": pid, "kind": kind, "join": join, "invert": False, "a": list(a), "b": list(b), "centre": [0.5, 0.5], "rx": 0.25, "ry": 0.25,
            "angle": 0, "feather": 0.5, "strokes": list(strokes)}


def mask(mid, parts, rgb_points=((0, 0), (1, 1)), **edits):
    tc = {c: curve() for c in ["rgb", "luma", "red", "green", "blue"]}
    tc["rgb"] = curve(rgb_points)
    return {"id": mid, "name": "", "show": True, "amount": 100, "edit": edit(**edits), "tone_curve": tc, "parts": parts}


def line(x0, y0, x1, y1, n):
    return [(x0 + (x1 - x0) * i / (n - 1), y0 + (y1 - y0) * i / (n - 1)) for i in range(n)]


def wave(x0, x1, y, amp, n):
    return [(x0 + (x1 - x0) * i / (n - 1), y + amp * math.sin(i / 6)) for i in range(n)]


def worst_mask(mid):
    # the worst tail of one mask: brush + linear + radial parts; Contrast, a Tone Curve, one HSL row, one wheel, Clarity
    dy = 0.04 * (mid - 4.5)
    b = 3 * (mid - 1)   # part ids are unique in the whole photo
    radial = part(b + 3, "radial", join="subtract")
    radial["centre"] = [0.3 + 0.05 * mid, 0.5]
    return mask(mid, [part(b + 1, "brush", strokes=[stroke(line(0.2, 0.5 + dy, 0.7, 0.45 + dy, 60), r=0.06)]),
                      part(b + 2, "linear", a=(0.5, 0.9), b=(0.5, 0.6)), radial],
                rgb_points=((0, 0), (0.5, 0.56), (1, 1)),
                contrast=20, clarity=20, hsl_red_saturation=20, grade_shadows_hue=220, grade_shadows_saturation=0.4, grade_shadows_luminance=0.1)


def full_mask(mid):
    # 16 parts, the odd ones brushes (8 per mask, 64 planes in all)
    parts = []
    for i in range(1, 17):
        pid = 16 * (mid - 1) + i   # part ids are unique in the whole photo
        if i % 2:
            y = 0.1 + 0.05 * (i // 2) + 0.01 * mid
            parts.append(part(pid, "brush", strokes=[stroke(line(0.1, y, 0.9, y, 40), r=0.05)]))
        else:
            parts.append(part(pid, "linear", a=(0.5, 0.2 + 0.05 * i), b=(0.5, 0.3 + 0.05 * i)))
    return mask(mid, parts, contrast=10)


TWO = {"mist_active": True, "mist_family": "cinebloom", "mist_strength": 0.5, "enlarger_mist_active": True, "enlarger_mist_family": "pro_mist", "enlarger_mist_strength": 0.5}
MASK8 = {"masks": [worst_mask(i) for i in range(1, 9)]}

SETTINGS = {
    "mask8": MASK8,
    "mask8_two": {**MASK8, **TWO},
    "mask_full": {"masks": [full_mask(i) for i in range(1, 9)]},
    # one mask: a brush part of three strokes and a linear part; Contrast +30, Clarity +30
    "mask1": {"masks": [mask(1, [part(1, "brush", strokes=[stroke(line(0.2, 0.3, 0.7, 0.35, 60)),
                                                            stroke(wave(0.2, 0.7, 0.5, 0.03, 80), r=0.08, feather=70),
                                                            stroke(line(0.3, 0.7, 0.6, 0.6, 40), r=0.03, flow=60, density=80)]),
                                 part(2, "linear", a=(0.5, 0.9), b=(0.5, 0.6))],
                             contrast=30, clarity=30)]},
}

# plan 25b task 4: mask1 with Moire 60 (the key is written only when non-zero, like the app); moire1_two adds both mists
SETTINGS["moire1"] = {"masks": [{**SETTINGS["mask1"]["masks"][0], "moire": 60}]}
SETTINGS["moire1_two"] = {**SETTINGS["moire1"], **TWO}

for name, s in SETTINGS.items():
    with open(OUT / f"{name}.json", "w", encoding="utf-8", newline="\n") as f:
        json.dump(s, f, indent=1)
        f.write("\n")
