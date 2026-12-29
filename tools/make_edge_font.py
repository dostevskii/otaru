"""The outlines of the letters the film border's edge print uses (plan 35). Run once; the results are in git.

    python tools/make_edge_font.py <BarlowCondensed-SemiBold.ttf>    app/edge_font.inc: 35 mm film, Barlow Condensed SemiBold (OFL,
                                                                     third_party/runtime-licenses/OFL-BarlowCondensed.txt;
                                                                     the TTF is not in git)
    python tools/make_edge_font.py                                   app/edge_font_120.inc: 120 film, Inter SemiBold, Medium and
                                                                     Regular (OFL, third_party/inter/LICENSE.txt)

Needs fontTools. Curves are cut into straight lines; app/film_border.cpp fills them.
"""
import pathlib
import string
import sys

from fontTools.pens.basePen import BasePen
from fontTools.ttLib import TTFont

CHARS = string.ascii_uppercase + string.digits + " -+."
STEPS = 6   # lines per curve
ROOT = pathlib.Path(__file__).resolve().parent.parent
# for each weight: its name in the .inc, the letters it sets
INTER = [("SemiBold", CHARS), ("Medium", CHARS), ("Regular", "ADEFHILOPRSTU" + string.digits + " ")]


class Flat(BasePen):
    def __init__(self, glyphs):
        super().__init__(glyphs)
        self.contours = []

    def _moveTo(self, p):
        self.contours.append([p])

    def _lineTo(self, p):
        self.contours[-1].append(p)

    def _qCurveToOne(self, c, p):
        a = self._getCurrentPoint()
        for i in range(1, STEPS + 1):
            t = i / STEPS
            self.contours[-1].append(tuple((1 - t) ** 2 * a[k] + 2 * (1 - t) * t * c[k] + t * t * p[k] for k in (0, 1)))

    def _curveToOne(self, b, c, p):
        a = self._getCurrentPoint()
        for i in range(1, STEPS + 1):
            t = i / STEPS
            self.contours[-1].append(tuple((1 - t) ** 3 * a[k] + 3 * (1 - t) ** 2 * t * b[k] + 3 * (1 - t) * t * t * c[k] + t ** 3 * p[k]
                                           for k in (0, 1)))


def tables(path, chars, name, struct):
    font = TTFont(path)
    glyphs, names = font.getGlyphSet(), font.getBestCmap()
    cap = font["OS/2"].sCapHeight
    points, table = [], []
    for c in chars:
        glyph = names[ord(c)]
        pen = Flat(glyphs)
        glyphs[glyph].draw(pen)
        table.append(f"    {{'{c}', {glyphs[glyph].width}, {len(points)}, {len(pen.contours)}}},")
        for contour in pen.contours:
            points.append(len(contour))
            points += [round(v) for p in contour for v in p]
    lines = [", ".join(map(str, points[i:i + 20])) + "," for i in range(0, len(points), 20)]
    return (f"constexpr int kEdge{name}Cap = {cap};   // the capitals' height, font units\n" + struct +
            f"constexpr EdgeGlyph kEdge{name}Glyphs[] = {{\n" + "\n".join(table) + "\n};\n"
            "// per contour: the number of points, then x, y each (y up)\n"
            f"constexpr short kEdge{name}Points[] = {{\n    " + "\n    ".join(lines) + "\n};\n")


def write(name, text):
    out = ROOT / "app" / name
    out.write_text(text, encoding="utf-8", newline="\r\n")
    print(out, len(text), "bytes")


def main():
    if len(sys.argv) > 2 or sys.argv[1:] in (["-h"], ["--help"]):
        sys.exit(__doc__)
    if len(sys.argv) == 2:
        write("edge_font.inc",
              "// Made by tools/make_edge_font.py from Barlow Condensed SemiBold (Copyright 2017 The Barlow Project Authors, SIL Open Font\n"
              "// License 1.1: third_party/runtime-licenses/OFL-BarlowCondensed.txt). Do not edit.\n" +
              tables(sys.argv[1], CHARS, "", "struct EdgeGlyph { char c; int advance, first, contours; };\n"))
        return
    write("edge_font_120.inc",
          "// Made by tools/make_edge_font.py from Inter SemiBold, Medium and Regular (Copyright 2016 The Inter Project Authors, SIL Open\n"
          "// Font License 1.1: third_party/inter/LICENSE.txt). Do not edit.\n" +
          "".join(tables(ROOT / "third_party" / "inter" / f"Inter-{w}.otf", chars, w, "") for w, chars in INTER))


if __name__ == "__main__":
    main()
