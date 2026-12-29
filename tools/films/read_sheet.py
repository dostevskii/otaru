"""Step 1 of tools/films: the curves of a data sheet's graphs into the film's input file (README.md).

  read_sheet.py view PDF PAGE OUT.png [--dpi 150] [--box X0 Y0 X1 Y1]
      a page (or a part of it) as a picture. PAGE counts from 1; a box is in points from the page's top left.
  read_sheet.py list PDF PAGE OUT.png [--box X0 Y0 X1 Y1]
      the page's drawn lines, numbered, with where each starts and ends; OUT.png shows the numbers of the curves.
  read_sheet.py read FILM.json PDF [--check DIR]
      reads every curve that FILM.json names in "figures" and writes its points into "curves". --check writes
      a picture of each figure with the points read from it drawn on top: look at them.

A figure of FILM.json: {"page": n, "x": [[page point, value], ...], "y": [[page point, value], ...],
"curves": {name: C, ...}}. x and y are the graph's ticks or grid lines, at least two each, and a straight axis is
fitted through them; on a scanned graph that stands askew give [page x, page y, value] instead. C is
{"path": number of `list`} for a line drawn as a vector, or {"trace": [[x, y], ...]} for a graph that is a bitmap:
a few points of the curve read by eye, in the graph's own units; the line's middle is then measured on the page
rendered at 1200 dpi, close to the line through those points.

The PDF is untrusted: run this with python -I from another folder. PDFs are never committed.
"""
import argparse
import hashlib
import json
import re
import sys
import zlib
from pathlib import Path

try:
    import numpy as np
    from PIL import Image, ImageDraw
    from PySide6.QtCore import QSize
    from PySide6.QtGui import QImage
    from PySide6.QtPdf import QPdfDocument
except ImportError as e:
    sys.exit(f"tools/films needs the oracle's Python ({e}); see tools/films/README.md, 'Python'")


# ------------------------------------------------------------------ the page as a picture

def render(pdf, page, dpi, box=None):
    doc = QPdfDocument()
    if doc.load(str(pdf)) != QPdfDocument.Error.None_ or not 1 <= page <= doc.pageCount():
        sys.exit(f"cannot open page {page} of {pdf}")
    s, k = doc.pagePointSize(page - 1), dpi / 72
    im = doc.render(page - 1, QSize(round(s.width() * k), round(s.height() * k))).convertToFormat(
        QImage.Format.Format_RGBA8888)
    a = np.frombuffer(im.constBits(), np.uint8).reshape(im.height(), im.width(), 4)
    out = Image.new("RGB", (im.width(), im.height()), "white")
    layer = Image.fromarray(a.copy(), "RGBA")
    out.paste(layer, (0, 0), layer)
    return out.crop([round(v * k) for v in box]) if box else out


# ------------------------------------------------------------------ the page's vector lines

def objects(data):
    return {int(m[1]): m[2] for m in re.finditer(rb"(?:^|[\r\n\s])(\d+) 0 obj(.*?)endobj", data, re.S)}


def page_content(data, page):
    """(content stream, page height) of a page. Only plain PDFs: Flate streams, no encryption, no object streams."""
    if b"/Encrypt" in data:
        sys.exit("an encrypted PDF: read its graphs as bitmaps (\"trace\")")
    obj = objects(data)
    root = next((o for o in obj.values() if re.search(rb"/Type\s*/Pages\b", o) and b"/Parent" not in o), None)
    if root is None:
        sys.exit("no plain page tree in this PDF: read its graphs as bitmaps (\"trace\")")

    def pages(node):
        kids = re.search(rb"/Kids\s*\[(.*?)\]", node, re.S)
        if not kids:
            return [node]
        return [p for n in re.findall(rb"(\d+) 0 R", kids[1]) for p in pages(obj[int(n)])]
    node = pages(root)[page - 1]
    c = re.search(rb"/Contents\s*(\[.*?\]|\d+ 0 R)", node, re.S)[1]
    out = b""
    for n in re.findall(rb"(\d+) 0 R", c):
        o = obj[int(n)]
        raw = o[re.search(rb"stream\r?\n", o).end():]
        out += (zlib.decompressobj().decompress(raw) if b"FlateDecode" in o else raw) + b"\n"
    box = re.search(rb"/MediaBox\s*\[([^\]]*)\]", node + root)
    return out, float(box[1].split()[3])


def bezier(p, n=40):
    t = np.linspace(0, 1, n)[1:, None]
    p = np.asarray(p, float)
    return (1 - t) ** 3 * p[0] + 3 * (1 - t) ** 2 * t * p[1] + 3 * (1 - t) * t ** 2 * p[2] + t ** 3 * p[3]


def paths(pdf, page):
    """Every stroked path of the page, its points in page points from the top left."""
    content, height = page_content(Path(pdf).read_bytes(), page)
    # strings may hold anything: drop them, then the operators are plain words
    content = re.sub(rb"\((?:\\.|[^\\()])*\)", b" ", content)
    ctm, stack, args, out = np.eye(3), [], [], []
    subs, cur = [], None

    def at(x, y):
        v = np.array([x, y, 1.0]) @ ctm
        return np.array([v[0], height - v[1]])
    for w in content.split():
        w = w.decode("latin1")
        try:
            args.append(float(w))
            continue
        except ValueError:
            pass
        a, args = args, []
        if w == "q":
            stack.append(ctm)
        elif w == "Q" and stack:
            ctm = stack.pop()
        elif w == "cm":
            ctm = np.array([[a[0], a[1], 0], [a[2], a[3], 0], [a[4], a[5], 1]]) @ ctm
        elif w == "m":
            cur = at(*a[-2:])
            subs.append([cur])
        elif w == "l":
            cur = at(*a[-2:])
            subs[-1].append(cur)
        elif w in ("c", "v", "y"):
            p = [at(a[i], a[i + 1]) for i in range(0, len(a), 2)]
            p = {"c": [cur] + p, "v": [cur, cur] + p, "y": [cur] + p + p[-1:]}[w]
            subs[-1].extend(bezier(p))
            cur = p[3]
        elif w == "re":
            x, y, dx, dy = a[-4:]
            subs.append([at(x, y), at(x + dx, y), at(x + dx, y + dy), at(x, y + dy), at(x, y)])
        elif w in ("S", "s", "B", "b", "B*", "b*"):
            out += [np.array(s) for s in subs if len(s) > 1]
            subs = []
        elif w in ("f", "F", "f*", "n"):
            subs = []
    return out


# ------------------------------------------------------------------ reading

def axis(ticks, across):
    """The axis value as a plane over the page (three numbers for x, y, 1), and the worst tick's error as a part of the
    axis. A tick is [page point, value], or [page x, page y, value] on a scanned graph that stands a little askew."""
    t = np.array(ticks, float)
    v = t[:, -1]
    if t.shape[1] == 2:
        k = np.polyfit(t[:, 0], v, 1)
        row = np.array([k[0], 0, k[1]] if across else [0, k[0], k[1]])
        q = np.stack([t[:, 0], t[:, 0], np.ones(len(t))], 1)
    else:
        q = np.stack([t[:, 0], t[:, 1], np.ones(len(t))], 1)
        row = np.linalg.lstsq(q, v, rcond=None)[0]
    return row, np.abs(q @ row - v).max() / np.ptp(v)


def through(M, x, y):
    q = np.stack([np.asarray(x, float), np.asarray(y, float), np.ones(np.size(x))]).T @ M.T
    return q[:, :2]


def trace(grey, k, guide, M):
    """The middle of the dark line near `guide` (data units) in the page picture `grey` (k pixels per point); M takes
    page points to data units."""
    from scipy.interpolate import PchipInterpolator
    g = np.array(guide, float)
    px, py = through(np.linalg.inv(M), g[:, 0], g[:, 1]).T * k
    s = np.r_[0, np.cumsum(np.hypot(np.diff(px), np.diff(py)))]
    t = np.arange(0, s[-1], 2.0)
    cx, cy = PchipInterpolator(s, px), PchipInterpolator(s, py)
    reach = 0.045 * np.hypot(np.ptp(px), np.ptp(py))
    for _ in range(2):   # the second pass goes along the first one's line, so the guide may be rough
        rows, d = [], np.arange(-reach, reach, 0.5)
        for ti in t:
            tx, ty = cx(ti, 1), cy(ti, 1)
            n = np.array([-ty, tx]) / np.hypot(tx, ty)
            xs, ys = cx(ti) + d * n[0], cy(ti) + d * n[1]
            dark = grey[np.clip(ys.round().astype(int), 0, grey.shape[0] - 1),
                        np.clip(xs.round().astype(int), 0, grey.shape[1] - 1)] < 128
            edge = np.flatnonzero(np.diff(np.r_[0, dark.astype(int), 0]))
            for a, b in zip(edge[::2], edge[1::2]):
                rows.append((ti, (d[a] + d[b - 1]) / 2, (b - a) * 0.5))
        r = np.array(rows)
        # the curve is the thick line: its width is the commonest one near the guide; grid lines are thinner,
        # crossings and letters wider
        near = r[np.abs(r[:, 1]) < reach / 2]
        h, e = np.histogram(near[:, 2], np.arange(0, 40, 1.0), weights=near[:, 2])
        width = e[h.argmax()] + 0.5
        r = r[np.abs(r[:, 2] - width) < 0.3 * width]
        # a smooth offset from the guide, refitted without what lies off it
        off = np.zeros(t.size)
        for tol in (reach, reach / 3, width, width / 2):
            keep = np.abs(r[:, 1] - np.interp(r[:, 0], t, off)) < tol
            q = r[keep]
            win = max(20.0, s[-1] / 40)
            off = np.array([np.average(q[:, 1], weights=np.exp(-((q[:, 0] - ti) / win) ** 2 / 2) + 1e-12) for ti in t])
        scatter = np.std(q[:, 1] - np.interp(q[:, 0], t, off)) / k
        x, y = [], []
        for ti, o in zip(t, off):
            tx, ty = cx(ti, 1), cy(ti, 1)
            n = np.array([-ty, tx]) / np.hypot(tx, ty)
            x.append(cx(ti) + o * n[0])
            y.append(cy(ti) + o * n[1])
        x, y = np.array(x), np.array(y)
        s = np.r_[0, np.cumsum(np.hypot(np.diff(x), np.diff(y)))]
        cx, cy = PchipInterpolator(s, x), PchipInterpolator(s, y)
        t, reach = np.arange(0, s[-1], 2.0), reach / 3
    return through(M, x / k, y / k), scatter


def thin(points, step):
    """Sorted by x, the points at least `step` apart in x."""
    p = points[np.argsort(points[:, 0], kind="stable")]
    keep = [0]
    for i in range(1, len(p)):
        if p[i, 0] - p[keep[-1], 0] >= step:
            keep.append(i)
    if keep[-1] != len(p) - 1:
        keep[-1 if p[-1, 0] - p[keep[-1], 0] < step / 2 else len(keep):] = [len(p) - 1]
    return p[keep]


def read(film_path, pdf, check=None):
    film = json.loads(Path(film_path).read_text(encoding="utf-8"))
    sha = hashlib.sha256(Path(pdf).read_bytes()).hexdigest()
    if film["sheet"].setdefault("sha256", sha) != sha:
        sys.exit(f"{pdf} is not the data sheet of {film_path} (SHA-256 differs)")
    for name, fig in film["figures"].items():
        (fx, ex), (fy, ey) = axis(fig["x"], True), axis(fig["y"], False)
        M = np.array([fx, fy, [0, 0, 1]])
        print(f"{name}: ticks off a straight axis by at most x {ex * 100:.2f} %, y {ey * 100:.2f} % of the axis")
        vec = paths(pdf, fig["page"]) if any("path" in c for c in fig["curves"].values()) else None
        k = 1200 / 72
        grey = np.asarray(render(pdf, fig["page"], 1200).convert("L")) if any(
            "trace" in c for c in fig["curves"].values()) else None
        xs, ys = [t[0] for t in fig["x"]], [t[-2] for t in fig["y"]]
        for cname, c in fig["curves"].items():
            if "path" in c:
                p = through(M, *vec[c["path"]].T)
                note = f"path {c['path']}"
            else:
                p, scatter = trace(grey, k, c["trace"], M)
                note = f"traced, the line's middle scatters by {scatter:.2f} pt"
            q = thin(p, np.ptp([t[-1] for t in fig["x"]]) / 200)
            entry = film["curves"].setdefault(cname, {})
            entry.setdefault("from", "data")
            entry["points"] = [[round(float(a), 4), round(float(b), 4)] for a, b in q]
            print(f"  {cname}: {note}; {len(q)} points, x {q[0, 0]:.4g}..{q[-1, 0]:.4g}, y {q[:, 1].min():.3f}..{q[:, 1].max():.3f}")
        if check:
            Path(check).mkdir(parents=True, exist_ok=True)
            on_page = [through(np.linalg.inv(M), *np.array(film["curves"][n]["points"]).T) for n in fig["curves"]]
            ends = np.concatenate(on_page + [np.array([[min(xs), min(ys)], [max(xs), max(ys)]])])
            box, z = [*(ends.min(0) - 40), *(ends.max(0) + 40)], 5
            im = render(pdf, fig["page"], 72 * z, box)
            dr = ImageDraw.Draw(im)
            for i, q in enumerate(on_page):
                for X, Y in (q - box[:2]) * z:
                    dr.ellipse([X - 3, Y - 3, X + 3, Y + 3], outline=["red", "green", "blue", "magenta", "orange"][i % 5])
            im.save(Path(check) / f"{film['info']['stock']}_{name}.png")
    save(film, film_path)


def save(film, path):
    """One list of points per line, the rest indented."""
    text = json.dumps(film, indent=1, ensure_ascii=False)
    num = r"-?[\d.e-]+"
    text = re.sub(rf"\[\s*({num}(?:,\s*{num})*)\s*\]", lambda m: "[" + ", ".join(m[1].replace(",", " ").split()) + "]", text)
    for a, b in ((r"\],\s+\[", "], ["), (r"\[\s+\[", "[["), (r"\]\s+\]", "]]")):
        text = re.sub(a, b, text)
    Path(path).write_text(text + "\n", encoding="utf-8", newline="\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for cmd in ("view", "list"):
        s = sub.add_parser(cmd)
        s.add_argument("pdf")
        s.add_argument("page", type=int)
        s.add_argument("out")
        s.add_argument("--dpi", type=float, default=150)
        s.add_argument("--box", type=float, nargs=4)
    s = sub.add_parser("read")
    s.add_argument("film")
    s.add_argument("pdf")
    s.add_argument("--check")
    a = ap.parse_args()
    if a.cmd == "read":
        return read(a.film, a.pdf, a.check)
    im = render(a.pdf, a.page, a.dpi, a.box)
    if a.cmd == "list":
        dr, k = ImageDraw.Draw(im), a.dpi / 72
        ox, oy = a.box[:2] if a.box else (0, 0)
        for i, p in enumerate(paths(a.pdf, a.page)):
            lo, hi, bends = p.min(0), p.max(0), len(p) > 8   # a curve is a Bezier or many short lines
            if a.box and (hi[0] < a.box[0] or lo[0] > a.box[2] or hi[1] < a.box[1] or lo[1] > a.box[3]):
                continue
            print(f"{i:4d} {'curve' if bends else 'line '} ({p[0][0]:.2f}, {p[0][1]:.2f}) -> ({p[-1][0]:.2f}, {p[-1][1]:.2f})"
                  f"  x {lo[0]:.2f}..{hi[0]:.2f}  y {lo[1]:.2f}..{hi[1]:.2f}")
            if bends:
                dr.line([((x - ox) * k, (y - oy) * k) for x, y in p], fill="red")
                m = p[len(p) // 3]
                dr.text(((m[0] - ox) * k + 3, (m[1] - oy) * k - 12), str(i), fill="blue")
    im.save(a.out)


if __name__ == "__main__":
    main()
