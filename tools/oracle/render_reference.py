"""render_reference.py IN OUT [--film F --print P]: spektrafilm (28bf883) reference render -> float32 npy. Refuses to
overwrite OUT. Library path (use_fast_stats False, P10-R8); AE off and the input multiplied by 2**ae, ae =
measure_raw_autoexposure_ev of the film raw of _compute_small_preview(input), as dump_taps.py and grain_stats.py."""
import argparse
import sys
import time
from pathlib import Path

import numpy as np


def main():
    p = argparse.ArgumentParser()
    p.add_argument("input")
    p.add_argument("output")
    p.add_argument("--film", default="kodak_portra_400")
    p.add_argument("--print", dest="print_profile", default="kodak_portra_endura")
    p.add_argument("--luts", action="store_true",
                   help="use enlarger/scanner LUTs like the upstream GUI; the exact spectral path needs >8 GB per array at 12 MP")
    args = p.parse_args()
    out = Path(args.output)
    if out.exists():
        print(f"refusing to overwrite {out}", file=sys.stderr)
        return 2
    if out.resolve().drive.upper() == "D:":
        print("refusing to write under D:", file=sys.stderr)
        return 2
    from spektrafilm import digest_params, init_params, simulate
    from spektrafilm.runtime.pipeline import SimulationPipeline
    from spektrafilm.runtime.services.resize import _compute_small_preview
    from spektrafilm.utils.autoexposure import measure_raw_autoexposure_ev
    from spektrafilm.utils.raw_file_processor import load_and_process_raw_file

    t0 = time.time()
    image = load_and_process_raw_file(args.input, "as_shot", output_colorspace="ProPhoto RGB")
    params = init_params(args.film, args.print_profile)
    params.settings.use_fast_stats = False
    params.camera.auto_exposure = False
    if args.luts:
        params.settings.use_enlarger_lut = True
        params.settings.use_scanner_lut = True
    params = digest_params(params)
    assert params.settings.use_fast_stats is False
    filming = SimulationPipeline(params)._filming_stage
    ae = float(measure_raw_autoexposure_ev(
        filming._rgb_to_film_raw(_compute_small_preview(np.double(image)), color_space=params.io.input_color_space,
                                 apply_cctf_decoding=params.io.input_cctf_decoding),
        method=params.camera.auto_exposure_method))
    result = np.asarray(simulate(image * 2.0 ** ae, params, digest_params_first=False), dtype=np.float32)
    out.parent.mkdir(parents=True, exist_ok=True)
    np.save(out, result)
    print(f"ae={ae!r}, elapsed_s={time.time() - t0:.1f} shape={result.shape} min={result.min()} max={result.max()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
