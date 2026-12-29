"""Capture and replay of the random draws of spektrafilm's grain and glare (research C.4; ported from the plan-4
research g_common.py / g03_draws.py). Nothing in the spektrafilm checkout is modified; restore() undoes the patches.

DrawRecorder patches four names (all resolved at call time):
  grain.scipy (proxy: stats.poisson.rvs, stats.binom.rvs wrapped, use_fast_stats=False), grain.fast_poisson,
  grain.fast_binomial, glare.fast_lognormal_from_mean_std.
Mode 'record' stores every drawn array in call order (draws[kind], kind poisson/binom/glare); mode 'replay'
returns the stored arrays and draws nothing. In record mode the glare field comes from seeded_lognormal_from_mean_std
with the given seed, not from 28bf883's Numba draw (np.random.randn inside prange, unseeded: the taps varied ~1e-4
between runs); the engine replays the stored field, so the generator need not be Numba's. Grain stays the library's
own (seeded) draw. The grain micro-structure (28bf883: np.random.standard_normal in
add_micro_structure) only runs below 0.6 um pixels (sigma 0.03 / pixel um > 0.05) and is not recorded.
IO records the arrays around model.develop.apply_grain and runtime.stages.scanning.add_glare (cmy_pre_grain,
xyz_pre_glare, xyz_glare) and inside model.grain._finalize_grain (28bf883 model/grain.py:277-289): grain_pre_usm
after the grain blur (before the multiplicative unsharp mask, absolute density) and grain_usm after the unsharp mask
and its mass renormalization (before - density_min); without blur or mask the earlier value carries over.
grain_counts() turns the recorded binomial draws into the fixture grain_counts.npy.
"""
import types

import numpy as np
import scipy
import scipy.stats
import spektrafilm.model.develop as DV
import spektrafilm.model.glare as GLM
import spektrafilm.model.grain as GM
import spektrafilm.runtime.stages.scanning as SM


def seeded_lognormal_from_mean_std(rng):
    """fast_lognormal_from_mean_std (utils/fast_stats.py:130-218@28bf883) with NumPy's generator rng in place of Numba's
    unseeded randn: sigma = sqrt(ln(1 + s^2/m^2)), mu = ln(m) - sigma^2/2; m <= 0 gives mu = sigma = 0 (value 1);
    sigma < 1e-6 gives exp(mu)."""
    def draw(mean, std):
        m = np.asarray(mean, dtype=np.float64)
        s = np.asarray(std, dtype=np.float64)
        pos = m > 0
        safe_m = np.where(pos, m, 1.0)
        sigma2 = np.where(pos, np.log(1.0 + (s * s) / (safe_m * safe_m)), 0.0)
        sigma = np.sqrt(sigma2)
        mu = np.where(pos, np.log(safe_m) - sigma2 / 2.0, 0.0)
        z = rng.standard_normal(m.shape)
        return np.where(sigma < 1e-6, np.exp(mu), np.exp(mu + sigma * z))
    return draw


class DrawRecorder:
    def __init__(self, mode="record", draws=None, seed=None):
        if mode == "record" and seed is None:
            raise ValueError("record mode needs a seed for the glare field")
        self.mode = mode
        self.seed = seed
        self.draws = draws if draws is not None else {"poisson": [], "binom": [], "glare": []}
        self.pos = {k: 0 for k in self.draws}
        self._undo = []

    def _patch(self, mod, name, new):
        self._undo.append((mod, name, getattr(mod, name)))
        setattr(mod, name, new)

    def _take(self, kind, fn, *a, **k):
        if self.mode == "replay":
            y = self.draws[kind][self.pos[kind]]
            self.pos[kind] += 1
            return y.copy()
        y = fn(*a, **k)
        self.draws[kind].append(np.array(y, copy=True))
        return y

    def install(self):
        st = scipy.stats
        proxy = types.SimpleNamespace(
            stats=types.SimpleNamespace(
                poisson=types.SimpleNamespace(rvs=lambda mu, *a, **k: self._take("poisson", st.poisson.rvs, mu, *a, **k)),
                binom=types.SimpleNamespace(rvs=lambda n, p, *a, **k: self._take("binom", st.binom.rvs, n, p, *a, **k)),
                gamma=st.gamma, beta=st.beta),
            ndimage=scipy.ndimage)
        fp, fb = GM.fast_poisson, GM.fast_binomial
        gl = seeded_lognormal_from_mean_std(np.random.default_rng(self.seed)) if self.mode == "record" else None
        self._patch(GM, "scipy", proxy)
        self._patch(GM, "fast_poisson", lambda lam: self._take("poisson", fp, lam))
        self._patch(GM, "fast_binomial", lambda n, p: self._take("binom", fb, n, p))
        self._patch(GLM, "fast_lognormal_from_mean_std", lambda m, s: self._take("glare", gl, m, s))
        return self

    def consumed(self):
        """True when a replay used every stored draw (and no more: an over-read raises IndexError)."""
        return all(self.pos[k] == len(self.draws[k]) for k in self.draws)

    def restore(self):
        for mod, name, orig in reversed(self._undo):
            setattr(mod, name, orig)
        self._undo.clear()


class IO:
    """Arrays around develop.apply_grain (cmy_pre_grain), inside grain._finalize_grain (grain_pre_usm, grain_usm) and
    around scanning.add_glare (xyz_pre_glare, xyz_glare)."""
    def __init__(self):
        self.t = {}
        self._undo = []

    def install(self):
        ag, gl = DV.apply_grain, SM.add_glare

        def apply_grain(density_cmy, *a, **k):
            self.t["cmy_pre_grain"] = np.array(density_cmy, copy=True)
            return ag(density_cmy, *a, **k)

        def finalize_grain(density_cmy_out, density_min, grain_micro_structure, pixel_size_um,
                           grain_blur, usm_sigma=0.0, usm_amount=0.0):
            # The body of _finalize_grain (model/grain.py:277-289@28bf883) with two records; dump_taps.py asserts that
            # the chain with this wrapper equals the chain without it bit for bit.
            density_cmy_out = GM.add_micro_structure(density_cmy_out, grain_micro_structure, pixel_size_um)
            if grain_blur > 0:
                density_cmy_out = GM.fast_gaussian_filter(density_cmy_out, grain_blur)
            self.t["grain_pre_usm"] = np.array(density_cmy_out, dtype=np.float64, copy=True)
            if usm_amount > 0 and usm_sigma > 0:
                density_cmy_out = GM.apply_multiplicative_unsharp_mask(density_cmy_out, usm_sigma, usm_amount)
            self.t["grain_usm"] = np.array(density_cmy_out, dtype=np.float64, copy=True)
            density_cmy_out -= density_min
            return density_cmy_out

        def add_glare(xyz, ill, glare):
            self.t["xyz_pre_glare"] = np.array(xyz, copy=True)
            y = gl(xyz, ill, glare)
            self.t["xyz_glare"] = np.array(y, copy=True)
            return y
        for mod, name, f in ((DV, "apply_grain", apply_grain), (GM, "_finalize_grain", finalize_grain),
                             (SM, "add_glare", add_glare)):
            self._undo.append((mod, name, getattr(mod, name)))
            setattr(mod, name, f)
        return self

    def restore(self):
        for mod, name, f in reversed(self._undo):
            setattr(mod, name, f)
        self._undo.clear()


def grain_counts(draws, h, w, n_ch=3):
    """uint16 H x W x 3 x n_ch [y, x, sub-layer l, channel c]: the binomial counts K (n_ch 1: a BW film). apply_grain
    (28bf883) draws channel-major (ch outer, sub-layer inner), one Poisson then one binomial per layer."""
    b = draws["binom"]
    if len(b) != 3 * n_ch or any(a.shape != (h, w) for a in b):
        raise SystemExit(f"expected {3 * n_ch} binomial draws of {h}x{w}, got {[a.shape for a in b]}")
    k = np.stack(b).reshape(n_ch, 3, h, w)   # [c, l, y, x]
    if k.min() < 0 or k.max() > np.iinfo(np.uint16).max:
        raise SystemExit(f"counts outside uint16: {k.min()}..{k.max()}")
    return np.ascontiguousarray(k.transpose(2, 3, 1, 0), dtype=np.uint16)
