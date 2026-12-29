"""White-balance reference values for the C++ engine (engine/white_balance.cpp), from colour-science.

  wb_reference.py OUT.json

Inputs are fixed here: the as-shot xy of the four test photos (Task 1 of plan 6) x five targets
{as-shot +1000 K, -1000 K, tint +20, daylight D65, tungsten (spektrafilm 2850 K, Kang 2002)}, plus CCT/Duv round
trips. The JSON holds the inputs and the reference results (full double precision); test_white_balance --oracle compares.
W (ACES2065-1) = X2A . matrix_chromatic_adaptation_VonKries(XYZ(target), XYZ(as_shot), 'CAT02') . A2X, whites at Y = 1.
"""
import json
import os
import sys

import colour
import numpy as np
from colour.adaptation import matrix_chromatic_adaptation_VonKries

ACES = colour.RGB_COLOURSPACES['ACES2065-1']
A2X, X2A = ACES.matrix_RGB_to_XYZ, ACES.matrix_XYZ_to_RGB
TINT_SCALE = 3000.0
PHOTOS = {
    '_DSC3615': [0.341570178713, 0.359063729458],
    '_DSC5615': [0.33953936546, 0.357359849187],
    '_DSC3772': [0.402036563218, 0.395182460936],
    '_DSC7166': [0.422876030148, 0.406988749027],
}
DAYLIGHT = [0.3127, 0.3290]
TUNGSTEN = [float(v) for v in colour.CCT_to_xy(2850.0, method='Kang 2002')]


def cct_duv(xy):
    cct, duv = colour.uv_to_CCT(colour.xy_to_UCS_uv(np.asarray(xy, float)), method='Robertson 1968')
    return float(cct), float(duv)


def cct_duv_to_xy(cct, duv):
    return [float(v) for v in colour.UCS_uv_to_xy(colour.CCT_to_uv([cct, duv], method='Robertson 1968'))]


def wb(as_shot, target):
    cat = matrix_chromatic_adaptation_VonKries(colour.xy_to_XYZ(np.asarray(target, float)),
                                               colour.xy_to_XYZ(np.asarray(as_shot, float)), transform='CAT02')
    return (X2A @ cat @ A2X).ravel().tolist()


def main():
    out = {'photos': {}, 'xy_points': [], 'cct_duv_points': []}
    for name, xy in PHOTOS.items():
        cct, duv = cct_duv(xy)
        targets = {
            'plus1000K': cct_duv_to_xy(cct + 1000, duv),
            'minus1000K': cct_duv_to_xy(cct - 1000, duv),
            'tint_plus20': cct_duv_to_xy(cct, duv + 20 / TINT_SCALE),
            'daylight': DAYLIGHT,
            'tungsten': TUNGSTEN,
        }
        out['photos'][name] = {'xy': xy, 'cct': cct, 'duv': duv,
                               'targets': {k: {'xy': t, 'W': wb(xy, t)} for k, t in targets.items()}}
    pts = list(PHOTOS.values()) + [DAYLIGHT, TUNGSTEN]
    for xy in pts:
        cct, duv = cct_duv(xy)
        out['xy_points'].append({'xy': xy, 'cct': cct, 'duv': duv})
    for cct in (1700.0, 2850.0, 4000.0, 5154.5, 6500.0, 10000.0, 24000.0):
        for duv in (-0.02, 0.0, 0.0173):
            out['cct_duv_points'].append({'cct': cct, 'duv': duv, 'xy': cct_duv_to_xy(cct, duv)})
    os.makedirs(os.path.dirname(os.path.abspath(sys.argv[1])), exist_ok=True)
    with open(sys.argv[1], 'w', encoding='utf-8') as f:
        json.dump(out, f, indent=1)


if __name__ == '__main__':
    main()
