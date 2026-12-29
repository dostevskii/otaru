# SPDX-License-Identifier: GPL-3.0-only
"""OTARU's stand-in, not part of spektrafilm: profiles_factory imports these names at load time, but its own grey ramp
is out of step with this commit's runtime. make_film.py runs the ramp on spektrafilm 28bf883 instead."""


def photo_params(*args, **kwargs):
    raise NotImplementedError("the 9428440 runtime is not in tools/films/factory; see make_film.py")


photo_process = photo_params
