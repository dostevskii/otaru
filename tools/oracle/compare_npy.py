"""compare_npy.py A B --max-abs X: exit 0 if shapes match and max |A-B| <= X, else 1."""
import argparse
import sys

import numpy as np


def main():
    p = argparse.ArgumentParser()
    p.add_argument("a")
    p.add_argument("b")
    p.add_argument("--max-abs", type=float, required=True)
    args = p.parse_args()
    a, b = np.load(args.a), np.load(args.b)
    if a.dtype != np.float32 or b.dtype != np.float32:
        print(f"dtype must be float32 for both, got {a.dtype} and {b.dtype}")
        return 1
    if a.shape != b.shape:
        print(f"shape mismatch {a.shape} vs {b.shape}")
        return 1
    if a.size == 0:
        print("empty arrays")
        return 1
    if not (np.isfinite(a).all() and np.isfinite(b).all()):
        print("non-finite values (NaN/Inf) present")
        return 1
    d = np.abs(a.astype(np.float64) - b.astype(np.float64))
    m = float(d.max())
    print(f"shape={a.shape} max_abs_diff={m!r}")
    if not (m <= args.max_abs):
        i = np.unravel_index(int(d.argmax()), d.shape)
        print(f"worst at (y, x, c)={tuple(int(v) for v in i)} a={a[i]!r} b={b[i]!r}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
