"""Sub-tap recorder for the spatial effects of spektrafilm (research E.1; ported from the plan-3 research sp_common.py).

TapRecorder monkeypatches the 15 names the stage modules call and records float64 copies of the arrays around each
spatial effect. Nothing in the spektrafilm checkout is modified; restore() undoes the patches.
  filming:  raw_film (input of boost_highlights) -> raw_boost -> raw_mist -> raw_lens -> raw_scatter -> raw_halation
            (the halation call is split into a scatter-only and a halation-only call of the original function)
  develop:  cmy_simple, dir_corr (before the blur), dir_corr_blur (after), log_e_dir; for a positive film (28bf883
            couplers.py:220-227) also _dir_pre_s, the input of the receiver Langmuir S inside the exposure correction
            (= dir_corr_blur, or the unblurred correction), and _receiver = (Kr, c_ref)
  printing: raw_print -> raw_print_mist
  scanning: rgb_compressed -> rgb_scan_blur -> rgb_unsharp
"""
import copy

import numpy as np
import spektrafilm.model.couplers as CM
import spektrafilm.runtime.stages.filming as FM
import spektrafilm.runtime.stages.printing as PM
import spektrafilm.runtime.stages.scanning as SM


class TapRecorder:
    def __init__(self):
        self.taps = {}
        self._undo = []

    def _patch(self, mod, name, new):
        self._undo.append((mod, name, getattr(mod, name)))
        setattr(mod, name, new)

    def _wrap_io(self, mod, name, tag_in, tag_out):
        orig = getattr(mod, name)

        def w(x, *a, **k):
            if tag_in:
                self.taps[tag_in] = np.array(x, dtype=np.float64, copy=True)
            y = orig(x, *a, **k)
            self.taps[tag_out] = np.array(y, dtype=np.float64, copy=True)
            return y
        self._patch(mod, name, w)

    def install(self):
        self._wrap_io(FM, "boost_highlights", "raw_film", "raw_boost")
        self._wrap_io(FM, "apply_diffusion_filter_um", None, "raw_mist")
        self._wrap_io(FM, "apply_gaussian_blur_um", None, "raw_lens")
        orig_hal = FM.apply_halation_um

        def hal(raw, halation, pixel_size_um):
            hs = copy.copy(halation)
            hs.halation_amount = 0.0
            hh = copy.copy(halation)
            hh.scatter_amount = 0.0
            r1 = orig_hal(raw, hs, pixel_size_um)
            self.taps["raw_scatter"] = np.array(r1, copy=True)
            r2 = orig_hal(r1, hh, pixel_size_um)
            self.taps["raw_halation"] = np.array(r2, copy=True)
            return r2
        self._patch(FM, "apply_halation_um", hal)

        orig_corr, orig_rl = CM.compute_exposure_correction_dir_couplers, CM.receiver_langmuir
        in_corr = [False]   # receiver_langmuir also bends the curves (compute_density_curves_before_dir_couplers)

        def corr(log_raw, density_cmy, *a, **k):
            self.taps["cmy_simple"] = np.array(density_cmy, copy=True)
            in_corr[0] = True
            try:
                y = orig_corr(log_raw, density_cmy, *a, **k)
            finally:
                in_corr[0] = False
            self.taps["log_e_dir"] = np.array(y, copy=True)
            return y

        def rl(c, kr, c_ref):
            if in_corr[0]:
                self.taps["_dir_pre_s"] = np.array(c, copy=True)
                self.taps["_receiver"] = (np.array(kr, copy=True), np.array(c_ref, copy=True))
            return orig_rl(c, kr, c_ref)
        self._patch(CM, "compute_exposure_correction_dir_couplers", corr)
        self._patch(CM, "receiver_langmuir", rl)
        orig_g, orig_e = CM.fast_gaussian_filter, CM.fast_exponential_filter

        def g(x, s, *a, **k):
            self.taps["dir_corr"] = np.array(x, copy=True)
            y = orig_g(x, s, *a, **k)
            self.taps["_dir_g"] = np.array(y, copy=True)
            return y

        def e(x, s, *a, **k):
            y = orig_e(x, s, *a, **k)
            self.taps["_dir_e"] = np.array(y, copy=True)
            return y
        self._patch(CM, "fast_gaussian_filter", g)
        self._patch(CM, "fast_exponential_filter", e)

        self._wrap_io(PM, "apply_diffusion_filter_um", "raw_print", "raw_print_mist")
        self._wrap_io(SM, "apply_gaussian_blur", "rgb_compressed", "rgb_scan_blur")
        self._wrap_io(SM, "apply_unsharp_mask", None, "rgb_unsharp")
        return self

    def finish(self, p):
        """Form dir_corr_blur exactly as couplers.py:220-222@28bf883 does from the recorded filter outputs."""
        if "_dir_g" in self.taps:
            w = p.film_render.dir_couplers.diffusion_tail_weight
            self.taps["dir_corr_blur"] = (1 - w) * self.taps.pop("_dir_g") + self.taps.pop("_dir_e") * w
        return self.taps

    def restore(self):
        for mod, name, orig in reversed(self._undo):
            setattr(mod, name, orig)
        self._undo.clear()
