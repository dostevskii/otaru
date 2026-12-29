"""look_compare.py BEFORE_DIR AFTER_DIR | --self-test

Before/after dE2000 of the app-default look renders (plan 10, P10-R10). For every <stem>_look.npy in BEFORE_DIR the
same name in AFTER_DIR: dE2000 of compare_rgb.py's lab() in sRGB (H x W x 3 encoded sRGB, any float dtype).
Prints a Markdown table "| <stem> | mean | p99 | max |", then the mean of the means.
Exit 1 on a missing file, a shape mismatch or a non-finite value; else 0 (no threshold: the change is the goal).
Reads only the derived arrays, memory-mapped, in row chunks (the 50 MP samples stay under ~1 GB of temporaries).
"""
import sys
import tempfile
from pathlib import Path

import numpy as np
import colour

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I drops the script dir from sys.path
from compare_rgb import lab

ROWS = 128


def delta_e(a, b):
    """dE2000 per pixel, or a message when the shapes differ or a value is not finite."""
    if a.shape != b.shape or a.ndim != 3 or a.shape[2] != 3 or a.size == 0:
        return f"need two non-empty H x W x 3 arrays of the same shape, got {a.shape} and {b.shape}"
    de = np.empty(a.shape[:2])
    for y in range(0, a.shape[0], ROWS):
        pa, pb = np.asarray(a[y:y + ROWS], np.float64), np.asarray(b[y:y + ROWS], np.float64)
        if not (np.isfinite(pa).all() and np.isfinite(pb).all()):
            return f"non-finite input value in rows {y}..{y + len(pa) - 1}"
        de[y:y + ROWS] = colour.delta_E(lab(pa, "sRGB"), lab(pb, "sRGB"), method="CIE 2000")
    if not np.isfinite(de).all():
        return "non-finite dE"
    return de


def compare(before, after):
    """Prints the table; returns (exit code, {stem: mean})."""
    files = sorted(Path(before).glob("*_look.npy"))
    if not files:
        print(f"no *_look.npy in {before}")
        return 1, {}
    print("| stem | mean | p99 | max |\n|---|---|---|---|")
    means, ok = {}, True
    for f in files:
        stem, other = f.name[:-len("_look.npy")], Path(after) / f.name
        if not other.is_file():
            print(f"| {stem} | missing in {after} | | |")
            ok = False
            continue
        de = delta_e(np.load(f, mmap_mode="r"), np.load(other, mmap_mode="r"))
        if isinstance(de, str):
            print(f"| {stem} | {de} | | |")
            ok = False
            continue
        means[stem] = float(de.mean())
        print(f"| {stem} | {means[stem]:.4f} | {float(np.percentile(de, 99)):.4f} | {float(de.max()):.4f} |")
    if means:
        print(f"\nmean of the means ({len(means)} of {len(files)}): {sum(means.values()) / len(means):.4f}")
    return (0 if ok else 1), means


def self_test():
    rng = np.random.default_rng(0)
    img = rng.uniform(0.05, 0.95, (40, 30, 3)).astype(np.float32)
    with tempfile.TemporaryDirectory() as t:
        b, a = Path(t, "before"), Path(t, "after")
        b.mkdir()
        a.mkdir()
        np.save(b / "x_look.npy", img)
        np.save(a / "x_look.npy", img)
        code, means = compare(b, a)
        assert code == 0 and means["x"] == 0.0, (code, means)
        np.save(a / "x_look.npy", img + np.float32(0.01))
        code, means = compare(b, a)
        assert code == 0 and means["x"] > 0.0, (code, means)
        np.save(a / "x_look.npy", img[:, :29])
        assert compare(b, a)[0] == 1, "shape mismatch"
        bad = img.copy()
        bad[3, 4, 1] = np.nan
        np.save(a / "x_look.npy", bad)
        assert compare(b, a)[0] == 1, "non-finite"
        (a / "x_look.npy").unlink()
        assert compare(b, a)[0] == 1, "missing file"
    print("self-test ok")
    return 0


def main():
    if sys.argv[1:] == ["--self-test"]:
        return self_test()
    if len(sys.argv) != 3:
        print(__doc__)
        return 1
    return compare(sys.argv[1], sys.argv[2])[0]


if __name__ == "__main__":
    sys.exit(main())
