"""check_reference_bands.py: render_reference_full.py's band path against its whole path (plan 17b review I2).

For every case of cases.json that render_reference_full.py takes (exposure_ev 0) and whose pipeline has nodes in band_nodes, a
small random ACES picture (157 x 211, so neighbours differ everywhere) goes through three fresh pipelines, each with tile_spectral
at 23 rows (seven bands and a short last one):
  - walk with the case's band_nodes (the band path render_reference_full.py takes),
  - walk with no node banded (the whole path),
  - pipe.process (spektrafilm's own run_topology),
and all three must be the same bits. Prints one line a case; exit 1 on any difference.
"""
import sys
from pathlib import Path

import numpy as np
import colour
from spektrafilm.runtime.pipeline import SimulationPipeline

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I drops the script dir from sys.path
from render_reference_full import band_nodes, load_cases, oracle_params, tile_spectral, walk  # noqa: E402

H, W, ROWS = 157, 211, 23


def render(p, pp, how):
    pipe = SimulationPipeline(p)
    undo = tile_spectral(pipe, ROWS)
    try:
        if how == "process":
            return pipe.process(pp.copy(), inject="rgb_in", collect="rgb_out"), set()
        banded = band_nodes(pipe) if how == "bands" else set()
        return walk(pipe, [pp.copy()], ROWS, banded), banded
    finally:
        undo()


def same_bits(a, b):
    return a.shape == b.shape and a.dtype == b.dtype and np.array_equal(np.ascontiguousarray(a).view(np.uint8),
                                                                        np.ascontiguousarray(b).view(np.uint8))


def main():
    rng = np.random.default_rng(17)
    aces = rng.uniform(0.0, 1.5, (H, W, 3)) ** 2   # dark to bright, every pixel unlike its neighbours
    aces[40:60, 50:90] = 12.0                     # highlights
    pp = colour.RGB_to_RGB(aces, "ACES2065-1", "ProPhoto RGB")
    bad = checked = 0
    for name, s in load_cases().items():
        if s["exposure_ev"] != 0:
            continue
        p = oracle_params(s)
        p.camera.auto_exposure = True   # as render_reference_full.py
        if not band_nodes(SimulationPipeline(p)):
            continue
        banded_out, banded = render(p, pp, "bands")
        whole, _ = render(p, pp, "whole")
        process, _ = render(p, pp, "process")
        ok = same_bits(banded_out, whole) and same_bits(whole, process)
        checked += 1
        bad += not ok
        print(f"{name}: banded {sorted(banded)}: {'same bits' if ok else 'DIFFERENT'}", flush=True)
    print(f"check_reference_bands: {checked} cases, {bad} different")
    return 1 if bad or not checked else 0


if __name__ == "__main__":
    sys.exit(main())
