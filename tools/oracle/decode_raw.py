"""decode_raw.py IN OUT: spektrafilm's as-shot ACES2065-1 linear decode -> float32 npy. Refuses to overwrite OUT."""
import sys
from pathlib import Path

import numpy as np


def main():
    if len(sys.argv) != 3:
        print("usage: decode_raw.py IN OUT", file=sys.stderr)
        return 2
    src, out = sys.argv[1], Path(sys.argv[2])
    if out.exists():
        print(f"refusing to overwrite {out}", file=sys.stderr)
        return 2
    if out.resolve().drive.upper() == "D:":
        print("refusing to write under D:", file=sys.stderr)
        return 2
    from spektrafilm.utils.raw_file_processor import load_and_process_raw_file

    img = load_and_process_raw_file(src, white_balance="as_shot", output_colorspace="ACES2065-1")
    out.parent.mkdir(parents=True, exist_ok=True)
    np.save(out, np.asarray(img, dtype=np.float32))
    return 0


if __name__ == "__main__":
    sys.exit(main())
