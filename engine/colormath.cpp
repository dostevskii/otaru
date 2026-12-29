#include "engine/colormath.hpp"

#include <cmath>
#include <stdexcept>

namespace otaru {

Mat3 operator*(const Mat3& a, const Mat3& b) {
    Mat3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    return r;
}

Vec3 operator*(const Mat3& a, const Vec3& v) {
    Vec3 r;
    for (int i = 0; i < 3; ++i) r[i] = a.m[i][0] * v[0] + a.m[i][1] * v[1] + a.m[i][2] * v[2];
    return r;
}

Mat3 inverse(const Mat3& a) {
    const auto& m = a.m;
    double c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1];
    double c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2];
    double c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    double det = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
    if (det == 0.0) throw std::runtime_error("inverse: singular matrix");
    Mat3 r;
    r.m[0] = {c00 / det, (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det, (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det};
    r.m[1] = {c01 / det, (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det, (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det};
    r.m[2] = {c02 / det, (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det, (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det};
    return r;
}

Mat3 mat3_from(const NdArray& a) {
    if (a.shape != std::vector<size_t>{3, 3}) throw std::runtime_error("mat3_from: shape must be {3,3}");
    Mat3 r;
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) r.m[i][j] = a.at(i, j);
    return r;
}

Vec3 xy_to_XYZ(Vec2 xy) { return {xy[0] / xy[1], 1.0, (1.0 - xy[0] - xy[1]) / xy[1]}; }

Vec2 XYZ_to_xy(Vec3 XYZ) {
    double s = XYZ[0] + XYZ[1] + XYZ[2];
    return {XYZ[0] / s, XYZ[1] / s};
}

Mat3 rgb_to_xyz(Vec2 r, Vec2 g, Vec2 b, Vec2 white) {
    const Vec3 c[3] = {xy_to_XYZ(r), xy_to_XYZ(g), xy_to_XYZ(b)};
    Mat3 p;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) p.m[i][j] = c[j][size_t(i)];
    const Vec3 s = inverse(p) * xy_to_XYZ(white);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) p.m[i][j] *= s[size_t(j)];
    return p;
}

Mat3 von_kries(const Mat3& cat, Vec3 src_white_XYZ, Vec3 dst_white_XYZ) {
    Vec3 s = cat * src_white_XYZ, d = cat * dst_white_XYZ;
    Mat3 diag;
    for (int i = 0; i < 3; ++i) diag.m[i][i] = d[i] / s[i];
    return inverse(cat) * diag * cat;
}

Vec2 spd_xy(const NdArray& spd, const NdArray& cmfs) {
    if (cmfs.shape.size() != 2 || cmfs.shape[1] != 3 || spd.size() != cmfs.shape[0])
        throw std::runtime_error("spd_xy: spd must be {n} and cmfs {n,3}");
    double X = 0, Y = 0, Z = 0;
    for (size_t i = 0; i < spd.size(); ++i) {
        X += spd.data[i] * cmfs.at(i, 0);
        Y += spd.data[i] * cmfs.at(i, 1);
        Z += spd.data[i] * cmfs.at(i, 2);
    }
    return XYZ_to_xy({X, Y, Z});
}

double reinhard_knee(double d, double t, double l, double p) {
    if (d <= t) return d;
    double x = (d - t) / (l - t);
    return t + (l - t) * x / std::pow(1.0 + std::pow(x, p), 1.0 / p);
}

}  // namespace otaru
