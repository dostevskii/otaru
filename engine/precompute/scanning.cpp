#include "engine/precompute/scanning.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace otaru {

namespace {

constexpr size_t kNl = 81;
constexpr double kLA = 64.0, kYb = 20.0;   // gamut_compression _CAM16UCS_L_A / _CAM16UCS_Y_B (research A.5)
constexpr double kF = 1.0;                 // CIECAM02 "Average" surround F; c = 0.69, N_c = 1 do not enter the white constants

// Post-adaptation non-linear compression + achromatic response (colour/appearance/ciecam02.py:855, 1163).
double post_adapt(double rgb, double F_L) {
    const double x = std::pow(F_L * std::fabs(rgb) / 100.0, 0.42);
    return std::copysign(400.0 * x / (27.13 + x), rgb) + 0.1;
}

Cam16 cam16_constants(const Mat3& cat16, Vec2 white_xy) {
    Cam16 c;
    c.XYZ_w = xy_to_XYZ(white_xy);
    for (double& v : c.XYZ_w) v *= 100.0;   // XYZ_to_UCS_Li2017 scales XYZ_w by 100
    const double Y_w = c.XYZ_w[1];
    c.D = std::clamp(kF * (1.0 - (1.0 / 3.6) * std::exp((-kLA - 42.0) / 92.0)), 0.0, 1.0);
    const double k = 1.0 / (5.0 * kLA + 1.0), k4 = k * k * k * k;
    c.F_L = 0.2 * k4 * (5.0 * kLA) + 0.1 * (1.0 - k4) * (1.0 - k4) * std::cbrt(5.0 * kLA);
    c.n = kYb / Y_w;
    c.z = 1.48 + std::sqrt(c.n);
    c.N_bb = c.N_cb = 0.725 * std::pow(1.0 / c.n, 0.2);
    const Vec3 rgb_w = cat16 * c.XYZ_w;
    Vec3 a;
    for (int i = 0; i < 3; ++i) {
        c.D_RGB[i] = c.D * Y_w / rgb_w[i] + 1.0 - c.D;
        a[i] = post_adapt(c.D_RGB[i] * rgb_w[i], c.F_L);
    }
    c.A_w = (2.0 * a[0] + a[1] + a[2] / 20.0 - 0.305) * c.N_bb;
    // The white has A = A_w, so J = 100; UCS lightness J' = (1 + 100 c1) J / (1 + c1 J), c1 = 0.007 (cam02_ucs.py:125)
    c.Jp_w = (1.0 + 100.0 * 0.007) * 100.0 / (1.0 + 0.007 * 100.0);
    return c;
}

}  // namespace

ScanConstants precompute_scanning(const Digested& d, const Baked& b) {
    const auto out = b.outputs.find(d.s.output_space);
    if (out == b.outputs.end()) throw std::invalid_argument("output space not supported yet: " + d.s.output_space);

    const Profile& medium = d.s.scan_film ? d.film : d.print;
    const auto v = b.illuminants.find(medium.info.viewing_illuminant);
    if (v == b.illuminants.end()) throw std::runtime_error("viewing illuminant not baked: " + medium.info.viewing_illuminant);
    const NdArray& V = v->second;
    const NdArray& cmf = b.cmfs;
    const auto& md = medium.data;
    if (V.size() != kNl || cmf.shape != std::vector<size_t>{kNl, 3} || md.channel_density.shape != std::vector<size_t>{kNl, 3} ||
        md.base_density.size() != kNl)
        throw std::runtime_error("precompute_scanning: unexpected shapes for '" + medium.info.stock + "'");

    ScanConstants r;
    r.output_space = d.s.output_space;
    double N = 0;
    for (size_t l = 0; l < kNl; ++l) N += V.at(l) * cmf.at(l, 1);
    r.weights.shape = {kNl, 3};
    r.weights.data.resize(kNl * 3);
    Vec3 white{};
    for (size_t l = 0; l < kNl; ++l)
        for (size_t c = 0; c < 3; ++c) {
            const double w = V.at(l) * cmf.at(l, c) / N;
            if (!std::isfinite(w)) throw std::runtime_error("precompute_scanning: non-finite scan weight");
            r.weights.data[l * 3 + c] = w;
            white[c] += w;
        }
    r.channel_density = md.channel_density;
    r.base_density = md.base_density;

    std::vector<size_t> ok;
    for (size_t l = 0; l < kNl; ++l)
        if (std::isfinite(md.channel_density.at(l, 0)) && std::isfinite(md.channel_density.at(l, 1)) &&
            std::isfinite(md.channel_density.at(l, 2)) && std::isfinite(md.base_density.at(l)))
            ok.push_back(l);
    if (ok.empty() || ok.size() != ok.back() - ok.front() + 1)
        throw std::runtime_error("'" + medium.info.stock + "': valid wavelengths are not one contiguous range");
    r.lo = int(ok.front());
    r.hi = int(ok.back());

    r.illuminant_xyz = white;
    r.illuminant_xy = XYZ_to_xy(white);
    const ColourSpace& cs = out->second.space;
    const Vec3 w_xyz = xy_to_XYZ(cs.whitepoint);
    r.m_scan = cs.xyz_to_rgb * von_kries(b.cat02, xy_to_XYZ(r.illuminant_xy), w_xyz);
    r.m_out_to_out = out->second.out_to_out;
    const Mat3 cat_ww = von_kries(b.cat02, w_xyz, w_xyz);
    r.m_rgb_to_xyz_w = cat_ww * cs.rgb_to_xyz;
    r.m_xyz_w_to_rgb = cs.xyz_to_rgb * cat_ww;
    // compress_rgb_oklch_chroma (utils/gamut_compression.py:887@28bf883): colour.RGB_to_XYZ then XYZ_to_Oklab's
    // MATRIX_1_XYZ_TO_LMS; back through MATRIX_1_LMS_TO_XYZ = inv(M1) and colour.XYZ_to_RGB.
    r.m_rgb_to_lms = kOklabM1 * r.m_rgb_to_xyz_w;
    r.m_lms_to_rgb = r.m_xyz_w_to_rgb * inverse(kOklabM1);
    r.cam16 = cam16_constants(b.cat16, cs.whitepoint);
    r.cmax_oklch = out->second.cmax_oklch;
    r.cmax_cam16 = out->second.cmax_cam16;
    r.oetf = output_oetf(d.s.output_space);
    return r;
}

Vec3 scan_rgb(const ScanConstants& sc, Vec3 cmy) {
    Vec3 xyz{};
    for (int l = sc.lo; l <= sc.hi; ++l) {
        double dens = sc.base_density.at(size_t(l));
        for (size_t c = 0; c < 3; ++c) dens += cmy[c] * sc.channel_density.at(size_t(l), c);
        const double t = std::pow(10.0, -dens);
        for (size_t c = 0; c < 3; ++c) xyz[c] += t * sc.weights.at(size_t(l), c);
    }
    for (double& v : xyz) v = std::max(v, 0.0) + 1e-10;   // as scan_a.comp
    return sc.m_scan * xyz;
}

InvertConstants precompute_invert(const Digested& d, const ScanConstants& sc, const DevelopConstants& dev, Vec3 raw_mid) {
    InvertConstants r;
    if (!d.s.scan_film || !d.s.invert || d.film.info.type == "positive") return r;
    r.on = true;
    r.base = scan_rgb(sc, {0, 0, 0});
    const double mean = (raw_mid[0] + raw_mid[1] + raw_mid[2]) / 3;
    const auto grey = [&](double scale) {   // the developed cmy of a uniform patch at raw_mid / mean * scale
        Vec3 cmy;
        for (size_t c = 0; c < 3; ++c) {
            std::vector<double> col(dev.log_exposure.size());
            for (size_t i = 0; i < col.size(); ++i) col[i] = dev.dcn.at(i, c);
            cmy[c] = np_interp({std::log10(raw_mid[c] / mean * scale)}, dev.log_exposure.data, col)[0];
        }
        return scan_rgb(sc, cmy);
    };
    const Vec3 mid = grey(1), hi = grey(4);
    Vec3 dmax{};   // the largest developed density of each channel (D-max over fog)
    for (size_t c = 0; c < 3; ++c)
        for (size_t i = 0; i < dev.log_exposure.size(); ++i)
            if (const double v = dev.dcn.at(i, c); std::isfinite(v)) dmax[c] = std::max(dmax[c], v);
    const Vec3 dense = scan_rgb(sc, dmax);
    for (size_t c = 0; c < 3; ++c) {
        const double d_mid = std::log10(r.base[c] / mid[c]), d_hi = std::log10(r.base[c] / hi[c]);
        const double gamma = (d_hi - d_mid) / std::log10(4.0);
        if (!std::isfinite(gamma) || gamma <= 0)
            throw std::runtime_error("precompute_invert: '" + d.film.info.stock + "' has no positive gamma in channel " + std::to_string(c));
        r.g[c] = 1 / gamma;
        r.k[c] = 0.184 / (std::pow(mid[c] / r.base[c], -r.g[c]) - 1);
        if (const double t = dense[c] / r.base[c]; std::isfinite(t) && t > 1e-4) r.tmin[c] = t;
    }
    return r;
}

TransferFunction output_oetf(const std::string& name) {
    // colour.RGB_COLOURSPACES[name].cctf_encoding (models/rgb/datasets/*.py, colour 0.4.7): Display P3 eotf_inverse_sRGB,
    // Adobe RGB (1998) gamma_function(1 / (563/256)), ProPhoto RGB cctf_encoding_ROMMRGB (P10-R23)
    if (name == "sRGB" || name == "Display P3") return TransferFunction::sRGB;
    if (name == "Adobe RGB (1998)") return TransferFunction::AdobeRGB;
    if (name == "ProPhoto RGB") return TransferFunction::ProPhotoRGB;
    throw std::invalid_argument("output space not supported yet: " + name);   // baked, but no curve here
}

}  // namespace otaru
