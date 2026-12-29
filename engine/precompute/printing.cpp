#include "engine/precompute/printing.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace otaru {

namespace {

constexpr size_t kNl = 81;

// DichroicFilters.apply_cc on the enlarger light (model/color_filters.py:13-63, 125-131); cc in CMY order.
NdArray enlarger_light(const NdArray& source, const NdArray& dichroic, Vec3 cc) {
    NdArray out = source;
    for (size_t l = 0; l < kNl; ++l) {
        double total = 1.0;
        for (size_t k = 0; k < 3; ++k)
            total *= 1.0 - (1.0 - dichroic.at(l, k)) * (1.0 - std::pow(10.0, -(cc[k] / 100.0)));
        out.data[l] = source.data[l] * total;
    }
    return out;
}

NdArray sensitivity(const NdArray& log_sensitivity) {   // nan_to_num(10**log_sensitivity)
    NdArray s = log_sensitivity;
    for (double& v : s.data) {
        v = std::pow(10.0, v);
        if (std::isnan(v)) v = 0.0;
    }
    return s;
}

// density_to_light: 10^-d * light, NaN -> 0, then contracted with the sensitivities.
Vec3 expose(const NdArray& density, const NdArray& light, const NdArray& sens) {
    Vec3 raw{};
    for (size_t l = 0; l < kNl; ++l) {
        double t = std::pow(10.0, -density.at(l)) * light.at(l);
        if (std::isnan(t)) t = 0.0;
        for (size_t c = 0; c < 3; ++c) raw[c] += t * sens.at(l, c);
    }
    return raw;
}

// _exposure_factor (runtime/stages/printing.py:116-124): 1 / geometric mean of fmax(raw, 1e-10)
double exposure_factor(const NdArray& sens, const NdArray& light, const NdArray& density) {
    const Vec3 raw = expose(density, light, sens);
    double s = 0;
    for (double v : raw) s += std::log(std::fmax(v, 1e-10));
    return 1.0 / std::exp(s / 3.0);
}

}  // namespace

// The film raw of one sRGB grey level (_rgb_to_film_raw(rgb_midgray), its default colour space sRGB, no decoding,
// runtime/stages/filming.py:143-150@28bf883).
Vec3 midgrey_raw(const Baked& b, const FilmingConstants& f, double grey) {
    const ColourSpace& srgb = b.outputs.at("sRGB").space;
    const Mat3 cat = von_kries(b.cat16, xy_to_XYZ(srgb.whitepoint), xy_to_XYZ(f.xy_ref));
    const Vec3 xyz = cat * (srgb.rgb_to_xyz * Vec3{grey, grey, grey});
    const double sum = xyz[0] + xyz[1] + xyz[2];
    const Vec2 tc = tri2quad({xyz[0] / std::fmax(sum, 1e-10), xyz[1] / std::fmax(sum, 1e-10)});
    const Vec3 lut = lookup_tc_lut(f.tc_lut, tc);
    const double scale = std::isnan(sum) ? 0.0 : sum;
    return {lut[0] * scale, lut[1] * scale, lut[2] * scale};
}

namespace {

// _raw_to_density_spectral (runtime/stages/filming.py:172-186@28bf883) of a mid-grey raw times the auto-exposure scale.
NdArray midgrey_density(const Digested& d, Vec3 raw, double ae_scale) {
    const NdArray& le = d.film.data.log_exposure;
    const NdArray& curves = d.film.data.density_curves;   // un-normalised, from the model (digest)
    const NdArray& cd = d.film.data.channel_density;
    const NdArray& base = d.film.data.base_density;
    const size_t n = le.size();
    Vec3 cmy;
    for (size_t c = 0; c < 3; ++c) {
        const double x = std::log10(raw[c] * ae_scale + 1e-10);
        auto ax = [&](size_t i) { return le.at(i); };   // fast_interp (utils/fast_interp.py:6-84)
        if (x <= ax(0)) {
            cmy[c] = curves.at(0, c);
        } else if (x >= ax(n - 1)) {
            cmy[c] = curves.at(n - 1, c);
        } else {
            size_t lo = 0, hi = n;   // searchsorted(side='right') - 1
            while (lo < hi) {
                const size_t mid = (lo + hi) / 2;
                if (ax(mid) <= x) lo = mid + 1;
                else hi = mid;
            }
            const size_t k = lo - 1;
            const double dx = ax(k + 1) - ax(k);
            const double t = (x - ax(k)) * (dx != 0 ? 1.0 / dx : 0.0);
            cmy[c] = curves.at(k, c) + t * (curves.at(k + 1, c) - curves.at(k, c));
        }
    }
    NdArray dens;
    dens.shape = {kNl};
    dens.data.resize(kNl);
    for (size_t l = 0; l < kNl; ++l)
        dens.data[l] = (cmy[0] * cd.at(l, 0) + cmy[1] * cd.at(l, 1) + cmy[2] * cd.at(l, 2)) + base.at(l);
    return dens;
}

}  // namespace

PrintConstants precompute_printing(const Digested& d, const Baked& b, const FilmingConstants& f) {
    PrintConstants r;
    const auto src = b.illuminants.find(d.enlarger_illuminant);
    if (src == b.illuminants.end()) throw std::runtime_error("enlarger illuminant not baked: " + d.enlarger_illuminant);
    const auto& fd = d.film.data;
    const auto& pd = d.print.data;
    if (src->second.size() != kNl || b.dichroic.shape != std::vector<size_t>{kNl, 3} ||
        pd.log_sensitivity.shape != std::vector<size_t>{kNl, 3} ||
        fd.channel_density.shape != std::vector<size_t>{kNl, 3} || fd.base_density.size() != kNl)
        throw std::runtime_error("precompute_printing: unexpected shapes for film '" + d.film.info.stock +
                                 "' / print '" + d.print.info.stock + "'");

    // I_print: cc = [c, m + m_shift, y + y_shift] (runtime/services/filter_enlarger_source.py:14-20)
    r.i_print = enlarger_light(src->second, b.dichroic,
                               {d.c_filter_neutral, d.m_filter_neutral + d.s.m_filter_shift,
                                d.y_filter_neutral + d.s.y_filter_shift});
    const NdArray sens = sensitivity(pd.log_sensitivity);
    r.print_weights.shape = {kNl, 3};
    r.print_weights.data.resize(kNl * 3);
    for (size_t l = 0; l < kNl; ++l)
        for (size_t c = 0; c < 3; ++c) r.print_weights.data[l * 3 + c] = r.i_print.data[l] * sens.at(l, c);

    // Mid-grey density and the exposure factor branch table (printing.py:107-124). With auto exposure on, both mid-grey
    // raws are scaled by _midgray_autoexposure_scale (runtime/stages/filming.py:152, 163-170@28bf883): 2^ev of
    // measure_raw_autoexposure_ev of the 1x1 mid-grey raw, i.e. -log2(mean of its channels / 1) (one pixel's centre
    // weight is 1), 0 when infinite (utils/autoexposure.py:99-123).
    const Vec3 raw_mid = midgrey_raw(b, f, 0.184);
    double ae_scale = 1.0;
    if (d.s.auto_exposure) {
        const double ev = -std::log2((raw_mid[0] + raw_mid[1] + raw_mid[2]) / 3);
        ae_scale = std::pow(2.0, std::isinf(ev) ? 0.0 : ev);
    }
    const NdArray d_plain = midgrey_density(d, raw_mid, ae_scale);
    const bool comp = d.print_exposure_compensation, norm = d.normalize_print_exposure;
    r.d_mid = comp ? midgrey_density(d, midgrey_raw(b, f, 0.184 * f.film_gain), ae_scale) : d_plain;
    const double f_plain = exposure_factor(sens, r.i_print, d_plain);
    const double f_comp = comp ? exposure_factor(sens, r.i_print, r.d_mid) : 1.0;
    if (comp && !norm) r.f_mid = f_comp / f_plain;
    else if (comp && norm) r.f_mid = f_comp;
    else if (norm) r.f_mid = f_plain;
    else r.f_mid = 1.0;

    // Preflash (printing.py:97-105); the preflash filter shifts are not settings of this app (0).
    r.preflash = {0, 0, 0};
    if (d.preflash_exposure > 0) {
        const NdArray light = enlarger_light(src->second, b.dichroic,
                                             {d.c_filter_neutral, d.m_filter_neutral, d.y_filter_neutral});
        const Vec3 raw = expose(fd.base_density, light, sens);
        for (size_t c = 0; c < 3; ++c) r.preflash[c] = raw[c] * d.preflash_exposure;
    }

    // Fitted print curves (utils/morph_curves.py:155-173, 348-387@28bf883); the default print chemistry is the identity
    // and gives the same numbers (M7i research 1.1 row 12).
    r.print_log_exposure = pd.log_exposure;
    r.print_curves = model_curves(pd.density_curves_model, pd.log_exposure, d.print.info.type == "positive");

    // Film valid wavelength range
    std::vector<size_t> ok;
    for (size_t l = 0; l < kNl; ++l)
        if (std::isfinite(fd.channel_density.at(l, 0)) && std::isfinite(fd.channel_density.at(l, 1)) &&
            std::isfinite(fd.channel_density.at(l, 2)) && std::isfinite(fd.base_density.at(l)))
            ok.push_back(l);
    if (ok.empty() || ok.size() != ok.back() - ok.front() + 1)
        throw std::runtime_error("film '" + d.film.info.stock + "': valid wavelengths are not one contiguous range");
    r.film_lo = int(ok.front());
    r.film_hi = int(ok.back());
    return r;
}

}  // namespace otaru
