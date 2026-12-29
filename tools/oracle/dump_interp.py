"""np.interp samples on axes that do not increase (plan 11 task 6b, P11-R23): the oracle's numpy, bit for bit.

  dump_interp.py OUT_DIR

Writes OUT_DIR/np_interp.json: a list of {"name", "x", "xp", "fp", "y"}, every number a float.hex string ("nan",
"inf" and "-inf" included), y = np.interp(x, xp, fp) with the default left and right. The samples: the DIR inversion
axes of couplers.py:120-139@28bf883 (log_exposure - the inhibitor curves) for six colour films and the two BW films
(one channel, plan 13) at DIR amounts 1, 1.5, 2 and 3,
whose axes fold back at the high amounts (a positive also with -dcn, as :137 calls it); then seeded random axes that
go up and down, of 1 to 256 points, with repeated points, x outside the range, x on the points, x NaN, a NaN or inf in
fp (numpy's "nan in one direction, try the other" path) and x in rising, falling and random order (numpy carries its
search guess from one x to the next). Refuses to overwrite (exit 2).
"""
import json
import sys
from pathlib import Path

import numpy as np
from opt_einsum import contract
from spektrafilm import init_params
from spektrafilm.model.couplers import (
    compute_dir_couplers_matrix,
    langmuir_donor,
    langmuir_donor_params,
    receiver_langmuir,
    receiver_langmuir_params,
)
from spektrafilm.runtime.params_builder import digest_params
from spektrafilm.runtime.pipeline import SimulationPipeline

FILMS = ["kodak_portra_400", "kodak_portra_800_push2", "kodak_vision3_500t", "kodak_gold_200", "fujifilm_velvia_100",
         "kodak_ektachrome_100", "kodak_doublex", "kodak_trix"]
AMOUNTS = [1.0, 1.5, 2.0, 3.0]


def hexes(a):
    return [float(v).hex() for v in np.asarray(a, dtype=np.float64).ravel()]


def sample(name, x, xp, fp):
    x, xp, fp = (np.ascontiguousarray(a, dtype=np.float64) for a in (x, xp, fp))
    return {"name": name, "x": hexes(x), "xp": hexes(xp), "fp": hexes(fp), "y": hexes(np.interp(x, xp, fp))}


def dir_axes(stock):
    """(log_exposure, {amount: le0}, dcn, positive): compute_density_curves_before_dir_couplers's interp inputs at each
    of AMOUNTS (one pipeline per film: its curves do not depend on the amount)."""
    p = digest_params(init_params(stock, "kodak_portra_endura"))
    dc = p.film_render.dir_couplers
    film = SimulationPipeline(p).film.data   # the pipeline's curves: refreshed from the model
    dcn = film.density_curves - np.nanmin(film.density_curves, axis=0)
    positive = p.film.is_positive
    n_ch = dcn.shape[1]   # 1: a BW film
    m_unit = compute_dir_couplers_matrix(dc, n_ch=n_ch)
    k, d_ref = langmuir_donor_params(dcn, dc.langmuir_donor_k_rgb, n_ch=n_ch)
    kr, c_ref = receiver_langmuir_params(d_ref, m_unit, dc.langmuir_receiver_k_rgb, n_ch=n_ch)
    silver = np.nanmax(dcn, axis=0) - dcn if positive else dcn
    donor = silver if positive else langmuir_donor(silver, k, d_ref)
    le0 = {}
    for amount in AMOUNTS:
        inhibitor = contract("jk, km->jm", donor, m_unit * amount)
        if positive:
            inhibitor = receiver_langmuir(inhibitor, kr, c_ref)
        le0[amount] = film.log_exposure[:, None] - inhibitor
    return film.log_exposure, le0, dcn, positive


def random_samples(rng):
    out = []
    for n in [1, 2, 3, 4, 5, 6, 9, 17, 64, 256]:
        for k in range(6):
            steps = rng.normal(0.1, 0.25, n)          # up and down
            if k % 3 == 1:
                steps[rng.integers(0, n, max(1, n // 4))] = 0.0   # repeated points
            xp = np.cumsum(steps)
            fp = rng.normal(0, 1, n)
            if k == 4 and n > 2:
                fp[rng.integers(0, n)] = np.inf
            if k == 5 and n > 2:
                fp[rng.integers(0, n)] = np.nan
                xp[rng.integers(0, n)] = xp[rng.integers(0, n)]
            lo, hi = np.min(xp), np.max(xp)
            x = np.concatenate([rng.uniform(lo - 0.3, hi + 0.3, 3 * n + 5), xp[rng.integers(0, n, n)], [np.nan, lo, hi]])
            for order in ("rising", "falling", "random"):
                xs = np.sort(x) if order == "rising" else np.sort(x)[::-1] if order == "falling" else rng.permutation(x)
                out.append(sample(f"random n{n} k{k} {order}", xs, xp, fp))
    return out


def main():
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    out_dir = Path(sys.argv[1])
    if out_dir.resolve().drive.upper() == "D:":
        print("refusing to write under D:", file=sys.stderr)
        return 2
    f = out_dir / "np_interp.json"
    if f.exists():
        print(f"refusing to overwrite {f}", file=sys.stderr)
        return 2
    samples = []
    folded = 0
    for stock in FILMS:
        log_e, le0s, dcn, positive = dir_axes(stock)
        for amount, le0 in le0s.items():
            for c in range(dcn.shape[1]):
                folded += int(np.any(np.diff(le0[:, c]) < 0))
                samples.append(sample(f"{stock} amount {amount} channel {c}", log_e, le0[:, c], dcn[:, c]))
                if positive:
                    samples.append(sample(f"{stock} amount {amount} channel {c} -dcn", log_e, le0[:, c], -dcn[:, c]))
    samples += random_samples(np.random.default_rng(20261121))
    out_dir.mkdir(parents=True, exist_ok=True)
    f.write_text(json.dumps(samples) + "\n", encoding="utf-8")
    print(f"{len(samples)} np.interp samples ({folded} DIR axes that do not increase) in {f}, numpy {np.__version__}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
