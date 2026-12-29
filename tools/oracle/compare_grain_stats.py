"""Judge OTARU's grain and glare noise statistics against the Python ensemble (P4-R7, research D.4).

  compare_grain_stats.py REF_JSON OURS_DIR [--report FILE]
  compare_grain_stats.py REF_JSON --self-check [--report FILE]
  compare_grain_stats.py --self-test

REF_JSON is tools/oracle/grain_stats.py's output. OURS_DIR holds test_grain_stats's nf / grain<s> / glare<s> npy files:
noise = (grainy - noise-free) of the same engine, statistics per seed (stats()), averaged over the seeds, then
deviation() against the mean of Python's 8 realizations, per tap and effect. Exit 0 when every ratio to its tolerance
is <= 1. Skew applies to grain only; the glare skew is reported (lognormal field, natural spread up to 0.23 in 0.05
units). A non-finite statistic or deviation is a failure; a channel without noise passes only when the reference
channel has none either (its shape statistics are skipped). A reference without glare runs (a film scan: no glare
upstream) passes the glare row only when OTARU's glare noise is exactly 0 too.
--self-test runs the judge on synthetic statistics.
--self-check judges each Python realization against the mean of the other seven (the judge must pass)."""
import argparse
import json
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I drops the script dir from sys.path
from grain_stats import PAIRS, deviation, ensemble, stats

STATS = ("std", "mean", "psd", "acf", "cc", "skew")
# (effect, tap): glare changes only rgb_out
CASES = (("grain", "cmy_film"), ("grain", "rgb_out"), ("glare", "rgb_out"))


def load_runs(ref, effect, tap):
    return [{k: np.asarray(v) for k, v in r.items()} for r in ref[effect][tap]]


def noise(ours, run, tap):
    return np.load(ours / f"{run}_{tap}.npy").astype(np.float64) - np.load(ours / f"nf_{tap}.npy").astype(np.float64)


def restrict(st, live):
    """st limited to the live channels (cc pairs only when both channels are live)."""
    keep = [k for k, (i, j) in enumerate(PAIRS) if live[i] and live[j]]
    return {k: (v[..., live] if k == "psd" else v[keep] if k == "cc" else v[live]) for k, v in st.items()}


def evaluate(st, ref):
    """(deviation dict, notes, errors) of `st` against the reference ensemble mean `ref`. A channel without noise
    (std exactly 0) passes only when it is exactly 0 in both; its shape statistics are then skipped (note). Any other
    non-finite statistic or deviation is an error, never a pass."""
    errors, notes = [], []
    for name, d in (("ours", st), ("reference", ref)):
        if not (np.all(np.isfinite(d["std"])) and np.all(np.isfinite(d["mean"]))):
            errors.append(f"{name}: non-finite std or mean")
    if errors:
        return None, notes, errors
    dead_st, dead_ref = st["std"] == 0, ref["std"] == 0
    for c in np.flatnonzero(dead_st != dead_ref):
        errors.append(f"channel {c}: std {st['std'][c]!r} (ours) vs {ref['std'][c]!r} (reference), only one has no noise")
    for c in np.flatnonzero(dead_st & dead_ref):
        notes.append(f"channel {c}: no noise in either, shape statistics skipped")
    live = ~(dead_st | dead_ref)
    if errors or not live.any():
        return None, notes, errors or ["no live channel to compare"]
    a, b = restrict(st, live), restrict(ref, live)
    for name, d in (("ours", a), ("reference", b)):
        bad = [k for k, v in d.items() if not np.all(np.isfinite(v))]
        if bad:
            errors.append(f"{name}: non-finite {bad}")
    if errors:
        return None, notes, errors
    dev = deviation(a, b)
    errors += [f"deviation {k} is not finite" for k in STATS if not np.isfinite(dev[k])]
    return dev, notes, errors


def judge(rows, report):
    """rows: [(effect, tap, dev, ref ensemble, notes, errors)]. Prints the table; returns True when all pass."""
    ok = True
    lines = [f"{'effect':6s} {'tap':9s} " + " ".join(f"{s:>7s}" for s in STATS)
             + "   (deviation / tolerance, worst over channels and bins; <= 1 passes; glare skew report-only)"]
    for effect, tap, dev, _, notes, errors in rows:
        fails = [] if dev is None else [s for s in STATS if not (dev[s] <= 1) and not (effect == "glare" and s == "skew")]
        ok = ok and not fails and not errors
        lines.append(f"{effect:6s} {tap:9s} "
                     + (" ".join(f"{dev[s]:7.3f}" for s in STATS) if dev else "      n/a" * len(STATS))
                     + ("   FAIL " + ",".join(fails) if fails else "") + ("   ERROR" if errors else ""))
        lines += [f"  note: {n}" for n in notes] + [f"  ERROR: {e}" for e in errors]
    for effect, tap, _, ref, _, _ in rows:
        if ref is None:
            continue
        lines.append(f"  {effect} {tap} reference: std {np.round(ref['std'], 6).tolist()} "
                     f"mean {np.round(ref['mean'], 6).tolist()} skew {np.round(ref['skew'], 3).tolist()}")
    text = "\n".join(lines)
    print(text)
    if report:
        Path(report).write_text(text + "\n", encoding="utf-8")
    return ok


def self_test():
    """The judge on synthetic statistics: NaN and no-noise channels must never pass silently."""
    rng = np.random.default_rng(1)
    with np.errstate(all="ignore"):
        base = stats(rng.normal(size=(64, 64, 3)))
        dead = rng.normal(size=(64, 64, 3))
        dead[..., 1] = 0
        dead_st = stats(dead)

        def passes(st, ref):
            dev, _, errors = evaluate(st, ref)
            return dev is not None and not errors and all(dev[s] <= 1 for s in STATS)
        nan_mean = {**base, "mean": base["mean"] * np.array([1, np.nan, 1])}
        nan_skew = {**base, "skew": base["skew"] * np.array([1, np.nan, 1])}
        zero_ref = {**base, "std": base["std"] * np.array([1, 0, 1])}
        cases = [("same stats pass", passes(base, base), True),
                 ("NaN mean fails", passes(nan_mean, base), False),
                 ("NaN in the reference fails", passes(base, nan_mean), False),
                 ("NaN skew in a live channel fails", passes(nan_skew, base), False),
                 ("both channels without noise pass", passes(dead_st, dead_st), True),
                 ("no noise in ours only fails", passes(dead_st, base), False),
                 ("no noise in the reference only fails", passes(base, dead_st), False),
                 ("zero reference std (finite shape) fails", passes(base, zero_ref), False)]
    bad = [name for name, got, want in cases if got != want]
    for name, got, want in cases:
        print(f"{'ok  ' if got == want else 'FAIL'} {name}")
    return 0 if not bad else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ref", type=Path, nargs="?")
    ap.add_argument("ours", type=Path, nargs="?")
    ap.add_argument("--self-check", action="store_true")
    ap.add_argument("--self-test", action="store_true", help="the judge on synthetic statistics (no reference needed)")
    ap.add_argument("--report")
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if not args.ref or bool(args.ours) == args.self_check:
        ap.error("give REF_JSON and OURS_DIR, or REF_JSON --self-check, or --self-test")
    ref = json.loads(args.ref.read_text(encoding="utf-8"))
    print(f"input: {ref['input']} (case {ref['case']})")
    rows = []
    with np.errstate(all="ignore"):   # a channel without noise divides by zero in stats(); evaluate() handles it
        for effect, tap in CASES:
            runs = load_runs(ref, effect, tap)
            if not runs:   # a film scan: no glare upstream (scanning.py), so none in OTARU either
                errors = [] if args.self_check or all(not np.any(noise(args.ours, f"{effect}{n}", tap)) for n in (1, 2)) \
                    else [f"{effect} {tap}: the reference has none, ours is not 0"]
                rows.append((effect, tap, None, None, [f"{effect} {tap}: no reference runs (film scan)"], errors))
                continue
            if args.self_check:
                evs = [evaluate(r, ensemble(runs[:i] + runs[i + 1:])) for i, r in enumerate(runs)]
                good = [e for e in evs if e[0] is not None]
                dev = {s: max(e[0][s] for e in good) for s in STATS} if good else None
                rows.append((effect, tap, dev, ensemble(runs), sorted({n for e in evs for n in e[1]}),
                             sorted({x for e in evs for x in e[2]})))
            else:
                ours = ensemble([stats(noise(args.ours, f"{effect}{n}", tap)) for n in (1, 2)])
                dev, notes, errors = evaluate(ours, ensemble(runs))
                rows.append((effect, tap, dev, ensemble(runs), notes, errors))
    return 0 if judge(rows, args.report) else 1


if __name__ == "__main__":
    sys.exit(main())
