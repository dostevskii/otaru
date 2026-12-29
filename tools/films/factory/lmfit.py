# SPDX-License-Identifier: GPL-3.0-only
"""OTARU's stand-in for the two parts of lmfit that profiles_factory/reconstruct.py uses (not part of spektrafilm).

lmfit's method 'least_squares' hands the start values, the bounds and the tolerances straight to
scipy.optimize.least_squares, and its nan_policy 'omit' drops the residual's NaN values; so does this.
"""
from types import SimpleNamespace

import numpy as np
from scipy.optimize import least_squares


class Parameters(dict):
    def add(self, name, value, min=-np.inf, max=np.inf, vary=True):
        assert vary, "a fixed parameter is not supported here"
        self[name] = (float(value), min, max)


def minimize(fcn, params, args=(), nan_policy="raise", method="leastsq", **kws):
    assert method == "least_squares" and nan_policy == "omit"
    names = list(params)
    start, lower, upper = np.array([params[n] for n in names], float).T

    def residual(x):
        r = np.asarray(fcn(dict(zip(names, x)), *args), float)
        return r[~np.isnan(r)]
    fit = least_squares(residual, start, bounds=(lower, upper), **kws)
    return SimpleNamespace(params=dict(zip(names, fit.x)))
