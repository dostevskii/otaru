#pragma once
#include "engine/ndarray.hpp"
#include <array>

namespace otaru {

using Vec2 = std::array<double, 2>;
using Vec3 = std::array<double, 3>;
struct Mat3 {
    std::array<std::array<double, 3>, 3> m{};
    friend bool operator==(const Mat3&, const Mat3&) = default;
};

Mat3 operator*(const Mat3& a, const Mat3& b);
Vec3 operator*(const Mat3& a, const Vec3& v);
Mat3 inverse(const Mat3& a);
Mat3 mat3_from(const NdArray& a);   // shape {3,3}
Vec3 xy_to_XYZ(Vec2 xy);            // (x/y, 1, (1-x-y)/y)
Vec2 XYZ_to_xy(Vec3 XYZ);
// primaries and white (Y = 1) -> RGB -> XYZ (raw/image_meta.cpp's, on Mat3)
Mat3 rgb_to_xyz(Vec2 r, Vec2 g, Vec2 b, Vec2 white);
// inv(M) . diag((M.dst)/(M.src)) . M
Mat3 von_kries(const Mat3& cat, Vec3 src_white_XYZ, Vec3 dst_white_XYZ);
// spektrafilm _illuminant_to_xy: (sum I.x, sum I.y) / sum I.(x+y+z) over the CMF samples
Vec2 spd_xy(const NdArray& spd, const NdArray& cmfs);
// Reinhard knee: identity for d <= t, else t + (l-t) x / (1+x^p)^(1/p), x = (d-t)/(l-t)
double reinhard_knee(double d, double t, double l, double p);

// colour MATRIX_1_XYZ_TO_LMS (colour/models/oklab.py), OkLab's XYZ -> LMS
inline constexpr Mat3 kOklabM1{{{{0.8189330101, 0.3618667424, -0.1288597137},
                                 {0.0329845436, 0.9293118715, 0.0361456387},
                                 {0.0482003018, 0.2643662691, 0.6338517070}}}};
// colour MATRIX_2_LMS_TO_LAB (colour/models/oklab.py): OkLab's LMS' -> Lab; the inverse is np.linalg.inv of it there.
inline constexpr Mat3 kOklabM2{{{{0.2104542553, 0.7936177850, -0.0040720468},
                                 {1.9779984951, -2.4285922050, 0.4505937099},
                                 {0.0259040371, 0.7827717662, -0.8086757660}}}};

}  // namespace otaru
