"""The outlines of the letters Kodak's 35 mm film carries (plan 35), traced from scans of the film. Run once; the result is in git.

    python tools/make_edge_font_35.py [sheet.png]    app/edge_font_35.inc from data/borders/scans/ (the owner's, not in git)

Three faces, in thousandths of a mm: Maker (the word KODAK), Word (the film's name and speed), Number (the frame numbers, wide).
A letter the scans have is the average of its prints there, its outline followed as it is: strokes, counters and proportions. A
letter they do not have is Inter SemiBold's (OFL, third_party/inter), brought to the traced letters' width and stroke, or is made
of a traced one. The sheet shows every letter; the traced ones are white. Needs PIL and numpy.
"""
import math
import pathlib
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = pathlib.Path(__file__).resolve().parent.parent
PX = 256   # px per mm of the masks
PAD = 24
FILMS = {"400": ("kodak_portra_400", 127.96), "160": ("kodak_portra_160", 96.88), "800": ("kodak_portra_800", 128.5)}
# face, letters, film, edge (top, or bottom: from 2.5 mm above it), the letters' first and last mm, their upper and lower limit
ROWS = [
    ("Maker", "KODAK", "400", 0, 1.6, 8.3, 0.70, 2.02), ("Maker", "KODAK", "160", 0, 8.6, 15.3, 0.74, 2.10), ("Maker", "KODAK", "800", 0, 6.0, 12.7, 0.62, 1.95),
    ("Word", "PORTRA", "400", 0, 8.85, 15.9, 0.72, 2.02), ("Word", "PORTRA", "160", 0, 15.82, 22.8, 0.74, 2.10), ("Word", "PORTRA", "800", 0, 13.25, 20.25, 0.62, 1.95),
    ("Word", "400", "400", 0, 16.35, 19.2, 0.78, 2.06), ("Word", "160", "160", 0, 23.3, 26.1, 0.80, 2.10), ("Word", "800-3", "800", 0, 20.7, 25.2, 0.62, 1.95),
    ("Number", "4", "400", 0, 31.4, 32.7, 0.78, 2.04), ("Number", "11", "800", 0, 35.25, 36.85, 0.62, 1.90), ("Number", "3", "160", 1, 36.15, 37.66, 0.80, 2.36),
    ("Half", "3A", "400", 1, 9.8, 13.6, 0.72, 1.74), ("Half", "10A", "800", 1, 14.2, 18.05, 0.70, 1.72), ("Half", "31A", "160", 1, 16.6, 20.5, 0.70, 1.70),
]
CAP = {"Maker": 1.13, "Word": 1.09, "Number": 1.06}   # the height of a flat letter, mm
# the room beside a letter, mm: beside an upright stroke, a round one, and a slanted or open side; fitted to the scans' gaps
ROOM = {"Maker": (0.17, 0.12, 0.10), "Word": (0.17, 0.12, 0.07), "Number": (0.15, 0.12, 0.10)}
SIDES = {**{c: "ss" for c in "HIMN"}, **{c: "sr" for c in "BDP"}, **{c: "so" for c in "EFKLR"}, **{c: "rr" for c in "OQSU"}, "C": "ro", "G": "rs", "J": "os",
         **{c: "oo" for c in "ATVWXYZ-."}}


def scan_row(film, bottom, x0, x1, y0, y1):
    name, s = FILMS[film]
    image = np.asarray(Image.open(ROOT / "data" / "borders" / "scans" / f"{name}.png").convert("RGB")).astype(float)[..., 1]
    off = image.shape[0] / s - 2.5 if bottom else 0
    row = image[int((y0 + off) * s):int((y1 + off) * s), max(0, int(x0 * s)):int(x1 * s)]
    low, high = np.percentile(row, 12), np.percentile(row, 93)
    row = Image.fromarray((np.clip((row - low) / (high - low), 0, 1) * 255).astype("uint8"))
    return np.asarray(row.resize((round(row.width * PX / s), round(row.height * PX / s)), Image.BICUBIC)) / 255


def pieces(mask):
    """the connected marks of a mask, left to right"""
    on = mask > 0.5
    label = np.zeros(on.shape, int)
    out = []
    for y, x in zip(*np.where(on)):
        if label[y, x]:
            continue
        label[y, x] = len(out) + 1
        stack, box = [(y, x)], [x, x, y, y]
        while stack:
            cy, cx = stack.pop()
            box = [min(box[0], cx), max(box[1], cx), min(box[2], cy), max(box[3], cy)]
            for ny, nx in ((cy + 1, cx), (cy - 1, cx), (cy, cx + 1), (cy, cx - 1)):
                if 0 <= ny < on.shape[0] and 0 <= nx < on.shape[1] and on[ny, nx] and not label[ny, nx]:
                    label[ny, nx] = len(out) + 1
                    stack.append((ny, nx))
        out.append((box, len(out) + 1))
    big = [(b, n) for b, n in out if (b[1] - b[0]) * (b[3] - b[2]) > 0.02 * PX * PX and b[1] - b[0] > 0.2 * PX and b[3] - b[2] > 0.1 * PX]
    for b, n in sorted(big):
        keep = np.where((label == n) | (label == 0), mask, 0)
        x0, x1, y0, y1 = b
        yield np.pad(keep, PAD)[y0:y1 + 1 + 2 * PAD, x0:x1 + 1 + 2 * PAD]


def average(masks):
    h, w = (round(np.mean([m.shape[i] for m in masks])) for i in (0, 1))
    return np.mean([np.asarray(Image.fromarray((m * 255).astype("uint8")).resize((w, h), Image.BICUBIC)) / 255 for m in masks], 0)


def blurred(mask, sigma):
    return np.asarray(Image.fromarray((np.clip(mask, 0, 1) * 255).astype("uint8")).filter(ImageFilter.GaussianBlur(sigma))) / 255


def box(mask):
    on = mask > 0.5
    r, c = np.where(on.any(1))[0], np.where(on.any(0))[0]
    return c[0], c[-1] + 1, r[0], r[-1] + 1


def sized(mask, w, h):
    """the letter of a mask, w x h mm"""
    x0, x1, y0, y1 = box(mask)
    letter = Image.fromarray((np.clip(mask, 0, 1) * 255).astype("uint8")).crop((x0, y0, x1, y1)).resize((round(w * PX), round(h * PX)), Image.BICUBIC)
    return np.pad(np.asarray(letter) / 255, PAD)


def contours(mask):
    """marching squares at 0.5, in px"""
    m = np.pad(mask, 1)
    on = m > 0.5
    lines = {}
    at = lambda a, b: (0.5 - a) / (b - a)
    for y, x in zip(*np.where((on[:-1, :-1] != on[1:, 1:]) | (on[:-1, 1:] != on[1:, :-1]) | (on[:-1, :-1] != on[:-1, 1:]))):
        a, b, c, d = m[y, x], m[y, x + 1], m[y + 1, x + 1], m[y + 1, x]
        top, right = (x + at(a, b), y) if (a > .5) != (b > .5) else None, (x + 1, y + at(b, c)) if (b > .5) != (c > .5) else None
        low, left = (x + at(d, c), y + 1) if (c > .5) != (d > .5) else None, (x, y + at(a, d)) if (a > .5) != (d > .5) else None
        # from the edge entered to the edge left, the ink on the left hand
        case = (a > .5) + 2 * (b > .5) + 4 * (c > .5) + 8 * (d > .5)
        for p, q in {1: [(top, left)], 2: [(right, top)], 3: [(right, left)], 4: [(low, right)], 5: [(top, left), (low, right)], 6: [(low, top)], 7: [(low, left)],
                     8: [(left, low)], 9: [(top, low)], 10: [(right, top), (left, low)], 11: [(right, low)], 12: [(left, right)], 13: [(top, right)],
                     14: [(left, top)]}.get(case, []):
            lines[p] = q
    out = []
    while lines:
        start, p = next(iter(lines.items()))
        del lines[start]
        path = [start]
        while p != start:
            path.append(p)
            p = lines.pop(p)
        if len(path) > 40:
            out.append(np.array(path) - 1 - PAD)
    return out


def simplified(path, tolerance):
    """Douglas and Peucker on a closed path"""
    far = max(range(len(path)), key=lambda i: math.dist(path[0], path[i]))

    def cut(points):
        if len(points) < 3:
            return [points[0]]
        a, b = points[0], points[-1]
        d = b - a
        away = np.abs(d[0] * (points[:, 1] - a[1]) - d[1] * (points[:, 0] - a[0])) / max(np.hypot(*d), 1e-9)
        i = int(np.argmax(away))
        return cut(points[:i + 1]) + cut(points[i:]) if away[i] > tolerance else [points[0]]
    return cut(path[:far + 1]) + cut(np.vstack([path[far:], path[:1]]))


def stroke(mask):
    """the width of the upright stroke of a T, or of the first stroke of an H or an L, mm"""
    x0, _, y0, y1 = box(mask)
    row = mask[y0 + (y1 - y0) * 7 // 10] > 0.5
    first = int(np.argmax(row))
    return int(np.argmin(row[first:])) / PX


def inter(c, w_ratio, cap, grow):
    font = ImageFont.truetype(str(ROOT / "third_party" / "inter" / "Inter-SemiBold.otf"), 1200)
    flat = font.getbbox("H")
    image = Image.new("L", (2000, 2000))
    ImageDraw.Draw(image).text((300, 300), c, font=font, fill=255)
    if c == "G":   # these letters' G stands on a spur
        x0, y0, x1, y1 = image.getbbox()
        ImageDraw.Draw(image).rectangle((x1 - 150, (y0 + y1) // 2 + 30, x1, y1 - 14), fill=255)
    x0, y0, x1, y1 = image.getbbox()
    scale = cap / (flat[3] - flat[1])
    mask = sized(np.asarray(image) / 255, (x1 - x0) * scale * w_ratio - 2 * grow, (y1 - y0) * scale - 2 * grow)
    n = round(grow * PX)
    if n:
        mask = np.asarray(Image.fromarray((mask * 255).astype("uint8")).filter(ImageFilter.MaxFilter(2 * n + 1))) / 255
    return blurred(mask, 0.022 * PX)   # corners as round as the print's


def main():
    if sys.argv[1:] in (["-h"], ["--help"]):
        sys.exit(__doc__)
    seen = {}
    for face, letters, *where in ROWS:
        found = list(pieces(scan_row(*where)))
        if len(found) != len(letters):
            sys.exit(f"{face} {letters} {where[0]}: {len(found)} marks")
        for c, mask in zip(letters, found):
            seen.setdefault((face, c), []).append(mask)
    faces = {"Maker": {}, "Word": {}, "Number": {}}
    traced = set()
    for (face, c), masks in seen.items():
        if face == "Half":   # the small numbers: the wide face's 0 and A
            if c not in "0A":
                continue
            mask = average(masks)
            x0, x1, y0, y1 = box(mask)
            grow = CAP["Number"] / 0.84
            faces["Number"][c] = sized(mask, (x1 - x0) / PX * grow, (y1 - y0) / PX * grow)
        else:
            faces[face][c] = average(masks)
            if face == "Number":
                x0, x1, y0, y1 = box(faces[face][c])
                h = CAP["Number"] * (1.03 if c == "3" else 1)
                faces[face][c] = sized(faces[face][c], (x1 - x0) / (y1 - y0) * h, h)
        traced.add(("Number" if face == "Half" else face, c))

    word, number = faces["Word"], faces["Number"]
    size = lambda m: ((box(m)[1] - box(m)[0]) / PX, (box(m)[3] - box(m)[2]) / PX)
    ratio = np.mean([size(word[c])[0] / size(inter(c, 1, CAP["Word"], 0))[0] for c in "PORTA068"])
    plain = stroke(inter("T", ratio, CAP["Word"], 0))
    grow = (stroke(word["T"]) - plain) / 2
    print(f"Inter: {ratio:.3f} as wide, stroke {plain:.3f} -> {stroke(word['T']):.3f} mm")
    wide = np.mean([size(number[c])[0] / size(word[c])[0] for c in "0134"])
    word["9"] = np.rot90(word["6"], 2)
    for c in "BCDEFGHIJKLMNQSUVWXYZ257.":
        word[c] = inter(c, ratio, CAP["Word"], max(grow, 0))
    for c in "256789":
        w, h = size(word[c])
        number[c] = sized(word[c], w * wide, h * CAP["Number"] / CAP["Word"])

    text = ["// Made by tools/make_edge_font_35.py. Traced from scans of Kodak's film; the letters the scans do not have are Inter SemiBold's (Copyright",
            "// (c) 2016 The Inter Project Authors, SIL Open Font License 1.1: third_party/inter/LICENSE.txt), fitted to them. Do not edit."]
    sheet = []
    for face, glyphs in faces.items():
        points, table, line = [], [], []
        flat = CAP[face]
        for c in " " + "".join(sorted(glyphs)):
            if c == " ":
                table.append(f"    {{' ', {round(0.5 * flat / 1.09 * 1000) - (120 if face == 'Word' else 0)}, 0, 0}},")
                continue
            mask = blurred(glyphs[c], 1.2) if (face, c) in traced else glyphs[c]
            x0, x1, y0, y1 = box(mask)
            sides = SIDES.get(c, "rr" if face == "Maker" else "88")
            room = dict(zip("sro8", (*ROOM[face], 0.08 if face == "Word" else 0.11)))
            base = y1 - 0.5 * max(0, (y1 - y0) - flat * PX) if c not in "-Q" else None
            if c == "-":   # in the middle of the figures' height
                base = (y0 + y1) / 2 + 0.405 * flat * PX
            if c == "Q":
                base = y0 + flat * PX
            paths = [simplified(p, 0.0024 * PX) for p in contours(mask)]
            to = lambda p: (round((p[0] + PAD - x0) / PX * 1000 + room[sides[0]] * 1000), round((base - p[1] - PAD) / PX * 1000))
            table.append(f"    {{'{c}', {round((x1 - x0) / PX * 1000 + (room[sides[0]] + room[sides[1]]) * 1000)}, {len(points)}, {len(paths)}}},")
            for path in paths:
                points.append(len(path))
                points += [v for p in path for v in to(p)]
            line.append((c, mask, (face, c) in traced))
        sheet.append(line)
        lines = [", ".join(map(str, points[i:i + 20])) + "," for i in range(0, len(points), 20)]
        text += [f"constexpr EdgeGlyph kEdge{face}Glyphs[] = {{", *table, "};", f"constexpr short kEdge{face}Points[] = {{", *("    " + s for s in lines), "};"]
        print(face, len(glyphs), "letters", len(points), "numbers; traced:", "".join(c for c in sorted(glyphs) if (face, c) in traced))
    (ROOT / "app" / "edge_font_35.inc").write_text("\n".join(text) + "\n", encoding="utf-8", newline="\r\n")

    if len(sys.argv) > 1:
        rows = []
        for line in sheet:
            for i in range(0, len(line), 12):
                part = line[i:i + 12]
                row = Image.new("RGB", (12 * 400, 380), (12, 16, 24))
                for j, (c, mask, own) in enumerate(part):
                    m = Image.fromarray((mask * 255).astype("uint8"))
                    row.paste((240, 240, 240) if own else (240, 180, 90), (j * 400 + 10, 20), m)
                rows.append(row)
        out = Image.new("RGB", (4800, 380 * len(rows)))
        for i, row in enumerate(rows):
            out.paste(row, (0, 380 * i))
        out.resize((2000, out.height * 2000 // 4800), Image.LANCZOS).save(sys.argv[1])


if __name__ == "__main__":
    main()
