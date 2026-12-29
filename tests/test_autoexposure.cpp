// test_autoexposure [case_dir...]: the auto exposure of 28bf883 (P10-R17): measure_raw_autoexposure_ev on the film raw
// of the 256 px preview (film.m_first, film.tc_lut), the mean of the three channels, centre-weighted, target 1.
// Edge images always (the default film); per case folder of tools/oracle/dump_taps.py, the whole ACES source of ae.json
// (the synthetic image, or the full decoded photo of a crop) -> ProPhoto in double, with the film of the case's
// settings.json (digest + precompute_filming), against spektrafilm's AE: |d ev| <= 1e-9.
#include "check.hpp"
#include "engine/autoexposure.hpp"
#include "engine/baked.hpp"
#include "engine/code_value.hpp"
#include "engine/npy.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/filming.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

static std::string u8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

// auto_exposure_ev == measure_raw_autoexposure_ev(M . aces) with ==, for every thread count.
static void check_fused(const std::vector<float>& aces, int w, int h, const otaru::Mat3& m,
                        const otaru::FilmingConstants& film) {
    std::vector<double> pp(aces.size());
    for (size_t k = 0; k < pp.size(); k += 3) {
        const otaru::Vec3 v = m * otaru::Vec3{aces[k], aces[k + 1], aces[k + 2]};
        pp[k] = v[0];
        pp[k + 1] = v[1];
        pp[k + 2] = v[2];
    }
    const double ref = otaru::measure_raw_autoexposure_ev(pp, w, h, film);
    for (int t : {1, 3, 8, 0}) CHECK(otaru::auto_exposure_ev(aces, w, h, m, film, t) == ref);
}

// preview_equal (P11-R8): ae_preview's long side is <= 256, the same doubles for every thread count, and its metering is
// auto_exposure_ev bit for bit. Returns the preview of threads 0.
static otaru::AePreview check_preview(const std::vector<float>& aces, int w, int h, const otaru::Mat3& m,
                                      const otaru::FilmingConstants& film) {
    const otaru::AePreview p = otaru::ae_preview(aces, w, h, m);
    CHECK(p.width >= 1 && p.height >= 1 && p.width <= 256 && p.height <= 256);
    CHECK(p.prophoto.size() == size_t(p.width) * size_t(p.height) * 3);
    if (std::max(w, h) <= 256) CHECK(p.width == w && p.height == h);
    for (int t : {1, 2, 3, 8}) {   // 2: the Scene Curve plot's preview (Loader::meter)
        const otaru::AePreview q = otaru::ae_preview(aces, w, h, m, t);
        CHECK(q.width == p.width && q.height == p.height && q.prophoto.size() == p.prophoto.size() &&
              std::memcmp(q.prophoto.data(), p.prophoto.data(), p.prophoto.size() * sizeof(double)) == 0);
    }
    CHECK(otaru::measure_raw_autoexposure_ev(p.prophoto, p.width, p.height, film) ==
          otaru::auto_exposure_ev(aces, w, h, m, film));
    return p;
}

// ae_picture (plan 17d, P17d-R3): ae_preview of a picture's codes read through a random transform (tables -0.1..4, a matrix
// -2..2) gives the doubles of ae_preview of their floats (picture_value of each sample), bit for bit.
template <class T>
static void check_ae_picture(std::mt19937& rng, const otaru::Mat3& m) {
    otaru::PictureTransform pt;
    std::uniform_real_distribution<float> lut(-0.1f, 4.0f);
    std::uniform_real_distribution<double> mat(-2.0, 2.0);
    for (auto& l : pt.lut) {
        l.resize(size_t(std::numeric_limits<T>::max()) + 1);
        for (float& v : l) v = lut(rng);
    }
    for (double& v : pt.to_aces) v = mat(rng);
    std::uniform_int_distribution<int> u(0, int(std::numeric_limits<T>::max()));
    for (const auto& [w, h] : {std::pair{600, 400}, std::pair{200, 150}}) {   // the small preview's path, the image as it is
        std::vector<T> codes(size_t(w) * size_t(h) * 3);
        for (T& c : codes) c = T(u(rng));
        std::vector<float> f(codes.size());
        for (size_t i = 0; i < f.size(); ++i) f[i] = otaru::picture_value(pt, codes.data() + (i - i % 3), int(i % 3));
        for (int t : {1, 7}) {
            const otaru::AePreview pc = otaru::ae_preview(otaru::Samples<T>{codes, &pt}, w, h, m, t);
            const otaru::AePreview pf = otaru::ae_preview(std::span<const float>(f), w, h, m, t);
            CHECK(pc.width == pf.width && pc.height == pf.height && pc.prophoto.size() == pf.prophoto.size() &&
                  std::memcmp(pc.prophoto.data(), pf.prophoto.data(), pf.prophoto.size() * sizeof(double)) == 0);
        }
    }
}

int main(int argc, char** argv) {
    using otaru::measure_raw_autoexposure_ev;
    const auto baked = otaru::load_baked(otaru::data_root());
    const auto film_of = [&](const otaru::RenderSettings& s) {
        return otaru::precompute_filming(otaru::digest(s, otaru::data_dir()), baked);
    };
    const otaru::FilmingConstants film = film_of(otaru::RenderSettings{});
    {   // shared (P11-R8): one FilmingConstants per film name, whatever film_exposure_ev; precompute_filming's values
        otaru::RenderSettings sb, sg;
        sb.film_exposure_ev = 2;
        sg.film = "kodak_gold_200";
        const otaru::Digested da = otaru::digest(otaru::RenderSettings{}, otaru::data_dir());
        const otaru::Digested db = otaru::digest(sb, otaru::data_dir());
        const otaru::Digested dg = otaru::digest(sg, otaru::data_dir());
        const otaru::FilmingConstants& a = otaru::shared_filming(da, baked);
        CHECK(&a == &otaru::shared_filming(db, baked));
        CHECK(&a == &otaru::shared_filming(da, baked));
        const otaru::FilmingConstants& g = otaru::shared_filming(dg, baked);
        CHECK(&g != &a);
        CHECK(a.tc_lut.shape == film.tc_lut.shape && a.tc_lut.data.size() == film.tc_lut.data.size() &&
              std::memcmp(a.tc_lut.data.data(), film.tc_lut.data.data(), film.tc_lut.data.size() * sizeof(double)) == 0);
        CHECK(a.m_first.m == film.m_first.m);
        CHECK(a.xy_ref == film.xy_ref);
        CHECK(g.tc_lut.data != a.tc_lut.data);   // another film's table
    }
    // Edge images: nothing metered (all zero), a negative raw and a NaN pixel give 0.
    CHECK_EQ(measure_raw_autoexposure_ev(std::vector<double>(300 * 200 * 3, 0.0), 300, 200, film), 0.0);
    CHECK_EQ(measure_raw_autoexposure_ev(std::vector<double>(300 * 200 * 3, -0.1), 300, 200, film), 0.0);
    CHECK_EQ(measure_raw_autoexposure_ev(std::vector<double>(3, std::numeric_limits<double>::quiet_NaN()), 1, 1, film),
             0.0);
    // A 1x1 image is its own preview and its centre weight is 1: ev = -log2(mean of its film raw / 1), the raw being
    // tc_lut(tri2quad(xy)) * (X + Y + Z) of XYZ = m_first . rgb (rgb_to_raw_hanatos2025).
    const std::vector<double> one{0.1, 0.2, 0.3};
    const double ev1 = measure_raw_autoexposure_ev(one, 1, 1, film);
    const otaru::Vec3 xyz = film.m_first * otaru::Vec3{0.1, 0.2, 0.3};
    const double b = xyz[0] + xyz[1] + xyz[2];
    const otaru::Vec3 raw = otaru::lookup_tc_lut(film.tc_lut, otaru::tri2quad({xyz[0] / b, xyz[1] / b}));
    CHECK(std::isfinite(ev1));
    CHECK_NEAR(ev1, -std::log2((raw[0] + raw[1] + raw[2]) * b / 3), 1e-12);
    CHECK_NEAR(measure_raw_autoexposure_ev(std::vector<double>{0.2, 0.4, 0.6}, 1, 1, film), ev1 - 1, 1e-12);   // linear
    std::vector<double> sq(256 * 256 * 3);   // not downscaled
    for (size_t i = 0; i < sq.size(); ++i) sq[i] = 0.01 + 0.5 * double(i % 997) / 997;
    CHECK(std::isfinite(measure_raw_autoexposure_ev(sq, 256, 256, film)));

    {   // fused version: synthetic images (1x1, not downscaled, downscaled) and bad sizes
        std::mt19937 rng(7);
        std::uniform_real_distribution<float> u(0.0f, 1.5f);
        const otaru::Mat3 m{{{{1.3, -0.2, -0.1}, {-0.1, 1.1, 0.0}, {0.05, 0.0, 0.95}}}};
        for (const auto& [w, h] : {std::pair{1, 1}, std::pair{7, 5}, std::pair{517, 301}}) {
            std::vector<float> aces(size_t(w) * size_t(h) * 3);
            for (float& v : aces) v = u(rng);
            check_fused(aces, w, h, m, film);
            check_preview(aces, w, h, m, film);
        }
        {   // 517 x 301 and its transpose cross the 256 px edge on either axis
            std::vector<float> tall(size_t(301) * 517 * 3);
            for (float& v : tall) v = u(rng);
            const otaru::AePreview p = check_preview(tall, 301, 517, m, film);
            CHECK(p.height == 256 && p.width == 149);
        }
        const std::vector<float> three(3, 0.5f);
        for (const auto& [w, h] : {std::pair{0, 1}, std::pair{1, 2}}) {
            bool threw = false;
            try {
                otaru::auto_exposure_ev(three, w, h, m, film);
            } catch (const std::invalid_argument&) {
                threw = true;
            }
            CHECK(threw);
        }
    }
    {   // ae_codes (plan 17c, P17c-R5): the code overloads give the float overloads' doubles and EV of code_value of each code
        std::mt19937 rng(17);
        std::uniform_int_distribution<int> u(0, 65535);
        const otaru::Mat3 m{{{{1.3, -0.2, -0.1}, {-0.1, 1.1, 0.0}, {0.05, 0.0, 0.95}}}};
        for (const auto& [w, h] : {std::pair{600, 400}, std::pair{200, 150}}) {   // the small preview's path, the image as it is
            std::vector<uint16_t> codes(size_t(w) * size_t(h) * 3);
            for (uint16_t& c : codes) c = uint16_t(u(rng));
            std::vector<float> f(codes.size());
            for (size_t i = 0; i < f.size(); ++i) f[i] = otaru::code_value(codes[i]);
            for (int t : {1, 7}) {
                const otaru::AePreview pc = otaru::ae_preview(std::span<const uint16_t>(codes), w, h, m, t);
                const otaru::AePreview pf = otaru::ae_preview(std::span<const float>(f), w, h, m, t);
                CHECK(pc.width == pf.width && pc.height == pf.height && pc.prophoto.size() == pf.prophoto.size() &&
                      std::memcmp(pc.prophoto.data(), pf.prophoto.data(), pf.prophoto.size() * sizeof(double)) == 0);
                CHECK(otaru::auto_exposure_ev(std::span<const uint16_t>(codes), w, h, m, film, t) ==
                      otaru::auto_exposure_ev(std::span<const float>(f), w, h, m, film, t));
            }
        }
    }
    {   // ae_picture (plan 17d): 8- and 16-bit picture codes
        std::mt19937 rng(19);
        const otaru::Mat3 m{{{{1.3, -0.2, -0.1}, {-0.1, 1.1, 0.0}, {0.05, 0.0, 0.95}}}};
        check_ae_picture<uint8_t>(rng, m);
        check_ae_picture<uint16_t>(rng, m);
    }

    if (argc > 1) {
        // Case folders by source (the crop cases share photos): each source is read once and metered with the film of
        // every case that names it.
        struct Case {
            fs::path dir;
            std::string film;
            double ref;
        };
        std::map<fs::path, std::vector<Case>> by_source;
        std::map<std::string, otaru::FilmingConstants> films;
        for (int i = 1; i < argc; ++i) {
            const fs::path dir = argv[i];
            std::ifstream f(dir / "ae.json");
            const auto j = nlohmann::json::parse(f);
            const auto s = j.at("source").get<std::string>();
            const auto settings = otaru::load_render_settings(dir / "settings.json");
            const std::string key = settings.film + (settings.camera_filter == "none" ? "" : "|" + settings.camera_filter);   // plan 13: the metering is through the camera filter
            if (!films.count(key)) films.emplace(key, film_of(settings));
            by_source[fs::path(std::u8string(s.begin(), s.end()))].push_back(
                {dir, key, j.at("ev").get<double>()});
        }
        for (const auto& [src, cases] : by_source) {
            const auto aces = otaru::read_npy(src);
            CHECK(aces.shape.size() == 3 && aces.shape[2] == 3);
            if (aces.shape.size() != 3 || aces.shape[2] != 3) continue;
            const int w = int(aces.shape[1]), h = int(aces.shape[0]);
            std::vector<double> pp(aces.data.size());
            for (size_t k = 0; k < pp.size(); k += 3) {
                const otaru::Vec3 v =
                    baked.aces_to_prophoto * otaru::Vec3{aces.data[k], aces.data[k + 1], aces.data[k + 2]};
                pp[k] = v[0];
                pp[k + 1] = v[1];
                pp[k + 2] = v[2];
            }
            std::printf("source %s: %dx%d\n", u8(src).c_str(), w, h);
            const std::vector<float> af(aces.data.begin(), aces.data.end());
            // preview_equal: the preview is made once; its metering is auto_exposure_ev's EV for every film
            const otaru::AePreview pv = check_preview(af, w, h, baked.aces_to_prophoto, films.at(cases.front().film));
            std::map<std::string, double> evs;   // film -> ours
            for (const Case& c : cases) {
                if (!evs.count(c.film)) {
                    evs[c.film] = measure_raw_autoexposure_ev(pp, w, h, films.at(c.film));
                    const double from_preview =
                        measure_raw_autoexposure_ev(pv.prophoto, pv.width, pv.height, films.at(c.film));
                    CHECK(from_preview == evs[c.film]);
                    CHECK(from_preview == otaru::auto_exposure_ev(af, w, h, baked.aces_to_prophoto, films.at(c.film)));
                }
                const double ev = evs.at(c.film);
                std::printf("%s: film %s ev ours %.17g oracle %.17g |d| = %.3e\n", u8(c.dir.filename()).c_str(),
                            c.film.c_str(), ev, c.ref, std::abs(ev - c.ref));
                CHECK(std::abs(ev - c.ref) <= 1e-9);
            }
            check_fused(af, w, h, baked.aces_to_prophoto, films.at(cases.front().film));
        }
    }
    return check_result();
}
