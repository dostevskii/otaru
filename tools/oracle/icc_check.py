"""oracle_export_check: the generated sRGB ICC profile and the files written by tests/test_export.cpp.

usage: python -I icc_check.py <folder written by the export test>

- Every one of the 2^24 8-bit colours goes through LittleCMS (Pillow ImageCms, relative colorimetric) from our profile
  to Pillow's built-in sRGB and back. Not one colour may change.
- export_test.jpg is read with Pillow, export_test.tif with tifffile, both with exiv2: ICC bytes equal otaru-srgb.icc,
  the synthetic tags of the test come back, and the privacy-list tags are absent.
Exit code 1 on any mismatch; nothing is loosened.
"""
import struct
import sys
from pathlib import Path

import exiv2
import numpy as np
import tifffile
from PIL import Image, ImageCms

D = Path(sys.argv[1])
icc = (D / 'otaru-srgb.icc').read_bytes()
fails = []


def check(ok, what):
    print(('ok   ' if ok else 'FAIL ') + what)
    if not ok:
        fails.append(what)


# ---- 2^24 colours through LittleCMS, both directions
cube = np.stack(np.meshgrid(np.arange(256), np.arange(256), np.arange(256), indexing='ij'), -1).reshape(4096, 4096, 3)
cube_img = Image.fromarray(cube.astype(np.uint8), 'RGB')
ours = ImageCms.ImageCmsProfile(str(D / 'otaru-srgb.icc'))
ref = ImageCms.createProfile('sRGB')
for name, src, dst in (('ours -> lcms sRGB', ours, ref), ('lcms sRGB -> ours', ref, ours)):
    t = ImageCms.buildTransform(src, dst, 'RGB', 'RGB', renderingIntent=ImageCms.Intent.RELATIVE_COLORIMETRIC)
    out = np.asarray(ImageCms.applyTransform(cube_img, t)).astype(int)
    changed = int(np.count_nonzero(np.any(out != cube, -1)))
    check(changed == 0, f'2^24 colours {name}: {changed} change (max |diff| {np.abs(out - cube).max()} LSB)')
p = ours.profile
check(len(icc) == 2524 and p.version == 2.1 and p.is_matrix_shaper and p.profile_description == 'sRGB IEC61966-2.1',
      f'lcms reads it: {len(icc)} bytes, version {p.version}, matrix/shaper {p.is_matrix_shaper}, "{p.profile_description}"')

# ---- the synthetic tags of tests/test_export.cpp
W, H = 61, 37
# plan 30 task 2: Artist, Copyright and the two serial numbers are written when the caller passes them (the test does)
IFD0 = {0x010F: 'TESTMAKE', 0x0110: 'TESTMODEL', 0x0112: 1, 0x0131: 'OTARU', 0x013B: 'SOME ARTIST', 0x8298: '(c) SOME OWNER'}
EXIF = {0x9003: '2026:11:14 10:20:30', 0xA002: W, 0xA003: H, 0xA431: 'BODYSERIAL123', 0xA435: 'LENSSERIAL456'}
EXIV2 = {'Exif.Image.Make': 'TESTMAKE', 'Exif.Image.Model': 'TESTMODEL', 'Exif.Image.Orientation': '1',
         'Exif.Image.Software': 'OTARU', 'Exif.Photo.DateTimeOriginal': '2026:11:14 10:20:30',
         'Exif.Photo.ExposureTime': '1/60', 'Exif.Photo.FocalLength': '50/1',
         'Exif.Photo.LensSpecification': '24/1 70/1 28/10 28/10',
         'Exif.Photo.PixelXDimension': str(W), 'Exif.Photo.PixelYDimension': str(H),
         'Exif.Image.Artist': 'SOME ARTIST', 'Exif.Image.Copyright': '(c) SOME OWNER',
         'Exif.Photo.BodySerialNumber': 'BODYSERIAL123', 'Exif.Photo.LensSerialNumber': 'LENSSERIAL456'}
PRIVATE = ['Exif.Photo.ImageUniqueID', 'Exif.Photo.CameraOwnerName', 'Exif.Photo.MakerNote', 'Exif.Image.GPSTag']


def check_exiv2(f):
    img = exiv2.ImageFactory.open(str(f))
    img.readMetadata()
    data = img.exifData()
    for k, want in EXIV2.items():
        it = data.findKey(exiv2.ExifKey(k))
        got = it.toString() if it != data.end() else '(absent)'
        # exiv2 prints the stored numerator/denominator pairs unreduced
        check(got == want, f'exiv2 {f.name} {k} = {got!r} (want {want!r})')
    for k in PRIVATE:
        check(data.findKey(exiv2.ExifKey(k)) == data.end(), f'exiv2 {f.name} {k} absent')
    dt = data.findKey(exiv2.ExifKey('Exif.Image.DateTime'))
    check(dt != data.end() and len(dt.toString()) == 19, f'exiv2 {f.name} DateTime = {dt.toString() if dt != data.end() else None!r}')


jpg = D / 'export_test.jpg'
with Image.open(jpg) as im:
    check(im.size == (W, H) and im.mode == 'RGB', f'Pillow JPEG {im.size} {im.mode}')
    check(im.info.get('icc_profile') == icc, 'Pillow JPEG ICC bytes equal otaru-srgb.icc')
    ex = im.getexif()
    sub = ex.get_ifd(0x8769)
    for t, want in IFD0.items():
        check(ex.get(t) == want, f'Pillow JPEG IFD0 {t:#06x} = {ex.get(t)!r} (want {want!r})')
    for t, want in EXIF.items():
        check(sub.get(t) == want, f'Pillow JPEG EXIF {t:#06x} = {sub.get(t)!r} (want {want!r})')
    check(0x8825 not in ex and not ex.get_ifd(0x8825), 'Pillow JPEG GPS IFD absent')
    for t in (0xA420, 0xA430, 0x927C):
        check(t not in sub, f'Pillow JPEG EXIF {t:#06x} absent')
    check(len(str(ex.get(0x0132))) == 19, f'Pillow JPEG DateTime {ex.get(0x0132)!r}')
check_exiv2(jpg)

tif = D / 'export_test.tif'
with tifffile.TiffFile(tif) as t:
    page = t.pages[0]
    check(page.shape == (H, W, 3) and page.dtype == np.uint16, f'tifffile TIFF {page.shape} {page.dtype}')
    check(getattr(page.compression, 'name', page.compression) == 'NONE', f'tifffile compression {page.compression}')
    t34675 = page.tags.get(34675)
    check(t34675 is not None and bytes(t34675.value) == icc, 'tifffile TIFF ICC (34675) bytes equal otaru-srgb.icc')
    check(page.tags['Orientation'].value == 1 and page.tags['Software'].value == 'OTARU',
          f'tifffile Orientation {page.tags["Orientation"].value}, Software {page.tags["Software"].value!r}')
check_exiv2(tif)

print('FAILED' if fails else 'PASSED', len(fails))
sys.exit(1 if fails else 0)
