#include "cli/cli.hpp"

#include "engine/autoexposure.hpp"
#include "engine/baked.hpp"
#include "engine/geometry.hpp"
#include "engine/lens.hpp"
#include "engine/lut_bake.hpp"
#include "engine/mask_planes.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/npy.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/profile.hpp"
#include "engine/settings.hpp"
#include "export/png.hpp"
#include "raw/image_decode.hpp"
#include "raw/lens_read.hpp"
#include "raw/raw_decode.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace otaru::cli {
namespace {

fs::path from_utf8(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}

// A profile of the three profile folders (P13b-R3); std::runtime_error("unknown profile '<stock>'") if none has it.
Profile bundled(const std::string& stock) {
    for (const auto& p : list_all_profiles(data_dir()))
        if (p.stock == stock) return load_profile(p.dir, stock);
    throw std::runtime_error("unknown profile '" + stock + "'");
}

int usage(std::ostream& err) {
    err << "usage:\n"
           "  otaru-cli info\n"
           "  otaru-cli raw-info <file>\n"
           "  otaru-cli lens <file>\n"
           "  otaru-cli decode <in.raw|in.jpg|in.tif|in.png|in.heic> <out.npy> [--codes <codes.npy> | --lens]\n"
           "  otaru-cli render <in.ARW> <out.png|out.npy> [--film S|none] [--print S] [--ev X] [--no-auto-exposure] "
           "[--film-ev X] [--print-exposure X] [--y-shift X] [--m-shift X] [--settings FILE] [--dump-taps DIR] [--timings] "
           "[--output-gamut oklch|cam16_classic]\n"
           "  otaru-cli bench <in.ARW|in.npy> [--settings FILE] [--runs N] [--size L | --keep-grain L] "
           "[--drag exposure_ev|print_exposure|halation_amount|glare_percent|wb_temperature_k [--steps N] [--lite [--area WxH]]] "
           "[--output-gamut oklch|cam16_classic]\n";
    return 2;
}

int cmd_info(std::ostream& out) {
    gpu::Context ctx(false);
    const fs::path data = data_dir();
    out << "GPU: " << ctx.device_name() << "\n"
        << "LibRaw: " << raw::libraw_version() << "\n"
        << "Data: " << utf8_of(data.native()) << " (" << list_all_profiles(data).size() << " profiles)\n";
    return 0;
}

int cmd_raw_info(const std::string& file, std::ostream& out) {
    const auto i = raw::read_info(from_utf8(file));
    out << i.make << " " << i.model << " " << i.width << "x" << i.height << " flip=" << i.flip << "\n";
    return 0;
}

// Plan 20 task 2: the file's own lens profile (raw::read_lens: one LibRaw open, no decode), a line each. A component is its knot count or
// "none"; ca is red's and blue's. Sony's entries as read (the counts first, so the knots are one less) and the camera's own settings.
int cmd_lens(const std::string& file, std::ostream& out) {
    const raw::LensFileInfo f = raw::read_lens(from_utf8(file));
    const auto& p = f.profile;
    const auto knots = [](const std::optional<Radial>& r) { return r ? std::to_string(r->r.size()) : std::string("none"); };
    const auto source = [](LensSource s) {
        switch (s) {
            case LensSource::SonyEmbedded: return "sony-embedded";
            case LensSource::DngOpcodes: return "dng-opcodes";
            case LensSource::Olympus: return "olympus";
            case LensSource::Panasonic: return "panasonic";
            case LensSource::Fujifilm: return "fujifilm";
        }
        return "?";
    };
    out << "source " << (!p ? "none" : source(p->source)) << "\n";
    out << "distortion " << (p ? knots(p->distortion) : "none") << "\n";
    out << "ca " << (p && (p->red || p->blue) ? knots(p->red) + " " + knots(p->blue) : "none") << "\n";
    out << "vignetting " << (p ? knots(p->vignetting) : "none") << "\n";
    if (p) out << "centre " << std::fixed << std::setprecision(6) << p->centre[0] << " " << p->centre[1] << std::defaultfloat << "\n";
    if (p && p->radius > 0) out << "radius " << std::fixed << std::setprecision(6) << p->radius << std::defaultfloat << "\n";   // plan 20b
    const auto& t = f.tags;
    const auto set = [](const std::optional<int>& v) { return v ? std::to_string(*v) : std::string("none"); };
    if (!t.sony_dist.empty() || !t.sony_vig.empty() || !t.sony_ca.empty() || t.sony_vig_set || t.sony_ca_set || t.sony_dist_set) {
        out << "settings 0x7031=" << set(t.sony_vig_set) << " 0x7034=" << set(t.sony_ca_set) << " 0x7036=" << set(t.sony_dist_set) << "\n";
        out << "entries 0x7032=" << t.sony_vig.size() << " 0x7035=" << t.sony_ca.size() << " 0x7037=" << t.sony_dist.size() << "\n";
    }
    if (f.tangential) out << "tangential dropped\n";
    {   // plan 22d: the camera, lens model (0xA434) and focal length (0x920A) of the EXIF, for the lens-jump measurement
        const raw::RawHeader h = raw::read_header(from_utf8(file));
        std::string lens = "none", focal = "none";
        for (const raw::ExifTag& t : h.exif) {
            if (t.ifd0) continue;
            if (t.id == 0xA434 && t.type == 2) lens = std::string(t.raw.begin(), std::find(t.raw.begin(), t.raw.end(), uint8_t(0)));
            if (t.id == 0x920A && t.type == 5 && t.raw.size() >= 8) {
                const auto u32 = [&](size_t i) {
                    const uint8_t* p = t.raw.data() + i;
                    return t.little_endian ? uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24
                                           : uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
                };
                if (u32(4) != 0) focal = std::to_string(double(u32(0)) / u32(4));
            }
        }
        out << "camera " << h.info.make << " " << h.info.model << "\nlens " << lens << "\nfocal_mm " << focal << "\n";
    }
    if (!f.ignored.empty()) {   // plan 20b (P20b-R7)
        out << "ignored:";
        for (size_t i = 0; i < f.ignored.size(); ++i) out << (i ? ", " : " ") << f.ignored[i];
        out << " (present, not applied)\n";
    }
    return 0;
}

// Refusal rules shared by decode and render, applied before anything is decoded. Returns 0 when `outp` may be written.
int check_output(const fs::path& in, const fs::path& outp, std::ostream& err) {
    if (fs::exists(outp)) {
        err << "refusing to overwrite " << utf8_of(outp.native()) << "\n";
        return 2;
    }
    const fs::path in_parent = in.parent_path();
    const fs::path in_dir = in_parent.empty() ? fs::current_path() : in_parent;
    std::error_code ec;   // error_code overloads: the guard fails open if the input folder or an ancestor cannot be stat'd (decode of an unreadable input fails before any write)
    if (!fs::exists(in_dir, ec)) return 0;
    fs::path p = fs::absolute(outp).lexically_normal();
    if (!p.has_filename()) p = p.parent_path();   // a trailing separator names the folder itself
    // Any existing ancestor of the output that is the input's folder means the write would land under the RAW folder.
    for (fs::path d = p;; d = d.parent_path()) {
        if (fs::exists(d, ec) && fs::equivalent(d, in_dir, ec)) {
            err << "refusing to write into the RAW folder\n";
            return 2;
        }
        if (d == d.parent_path()) break;
    }
    return 0;
}

// has_codes (plan 17 task 3, P17-R12): the image file's own codes, upright, as uint16 H x W x 3 beside the linear result;
// only an image file has them (a RAW is usage, exit 2).
// lens (plan 20 task 3, P20-R13; not with has_codes): the photo's own lens profile at the default amounts (LensCorrection{}) applied,
// apply_lens_geometry with no geometry; a photo without one writes the same bytes as without --lens.
int cmd_decode(const std::string& in_s, const std::string& out_s, const std::string& codes_s, bool has_codes, bool lens, std::ostream& out,
               std::ostream& err) {
    const fs::path in = from_utf8(in_s), outp = from_utf8(out_s), codes_p = from_utf8(codes_s);
    if (has_codes && (codes_s.empty() || !raw::is_image_file(in) || codes_s == out_s)) return usage(err);
    if (const int rc = check_output(in, outp, err)) return rc;
    if (has_codes)
        if (const int rc = check_output(in, codes_p, err)) return rc;
    const auto t0 = std::chrono::steady_clock::now();
    raw::LinearImage img;
    if (!has_codes) {
        img = raw::decode_as_shot(in);
    } else {
        const auto codes = raw::decode_image_codes(in);
        img = raw::linear_from_codes(in, codes);
        write_npy(codes_p, {size_t(codes.height), size_t(codes.width), 3}, codes.rgb);
    }
    const std::optional<LensMap> map = lens ? lens_map(img.lens, LensCorrection{}, img.width, img.height) : std::nullopt;
    write_npy(outp, {size_t(img.height), size_t(img.width), 3},
              map ? raw::with_samples(img, [&](auto px) { return apply_lens_geometry(px, img.width, img.height, &*map, Geometry{}, Transform{}); })
                  : raw::aces_floats(img));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
    out << "decoded " << img.width << "x" << img.height << " in " << ms.count() << " ms\n";
    return 0;
}

bool parse_number(const std::string& s, double& v) {
    const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    return ec == std::errc() && p == s.data() + s.size() && std::isfinite(v);
}

bool parse_gamut(const std::string& s, OutputGamut& g) {
    try {
        g = output_gamut_from(s);
        return true;
    } catch (const std::invalid_argument&) {
        return false;
    }
}

bool has_ext(const fs::path& p, const char* ext) {
    std::string e = utf8_of(p.extension().native());
    for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    return e == ext;
}

}  // namespace

std::optional<RenderOptions> parse_render_options(const std::vector<std::string>& a) {
    RenderOptions r;
    // --settings first, so every other flag overrides it wherever it stands.
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i] == "--settings") {
            if (i + 1 >= a.size()) return std::nullopt;
            r.settings = load_render_settings(from_utf8(a[i + 1]));
            break;
        }
    RenderSettings& s = r.settings;
    for (size_t i = 0; i < a.size(); ++i) {
        const std::string& o = a[i];
        if (o == "--no-auto-exposure") { s.auto_exposure = false; continue; }
        if (o == "--timings") { r.timings = true; continue; }
        if (i + 1 >= a.size()) return std::nullopt;   // every other option takes a value
        const std::string& v = a[++i];
        double* num = o == "--ev" ? &s.exposure_ev : o == "--film-ev" ? &s.film_exposure_ev
                    : o == "--print-exposure" ? &s.print_exposure : o == "--y-shift" ? &s.y_filter_shift
                    : o == "--m-shift" ? &s.m_filter_shift : nullptr;
        if (num) {
            if (!parse_number(v, *num)) return std::nullopt;
        } else if (o == "--film") s.film = v == "none" ? "" : v;   // "none": film None (P-N1)
        else if (o == "--print") s.print = v;
        else if (o == "--dump-taps") { r.dump_dir = v; r.dump_taps = true; }
        else if (o == "--output-gamut") {
            if (!parse_gamut(v, r.output_gamut)) return std::nullopt;
        } else if (o != "--settings") return std::nullopt;   // handled above
    }
    return r;
}

namespace {

int cmd_render(const std::vector<std::string>& a, std::ostream& out, std::ostream& err) {
    if (a.size() < 3) return usage(err);
    const fs::path in = from_utf8(a[1]), outp = from_utf8(a[2]);
    const auto opts = parse_render_options(std::vector<std::string>(a.begin() + 3, a.end()));
    if (!opts) return usage(err);
    RenderSettings s = opts->settings;
    const bool dump_taps = opts->dump_taps, timings = opts->timings;
    const bool png = has_ext(outp, ".png");
    if (!png && !has_ext(outp, ".npy")) return usage(err);
    // plan 15c task 3: the crop and rotate of the settings, on the host input; plan 21 (P21-R16): a transform takes the same branch, so the
    // film meters the lens-only whole picture and the transformed one is the input
    const bool geo = !s.geometry.identity() || s.transform.acts();
    if (geo && dump_taps) return usage(err);   // the taps are of the uncropped render's own size
    if (const int rc = check_output(in, outp, err)) return rc;
    fs::path dump_dir;
    if (dump_taps) {
        dump_dir = from_utf8(opts->dump_dir);
        if (const int rc = check_output(in, dump_dir, err)) return rc;
    }

    const auto t0 = std::chrono::steady_clock::now();
    auto t = t0;
    std::ostringstream tm;   // --timings: one line per phase, ms since the previous phase
    tm << std::fixed << std::setprecision(1);
    const auto lap = [&](const char* name) {
        const auto now = std::chrono::steady_clock::now();
        tm << "  " << std::left << std::setw(16) << name << std::right << std::setw(10)
           << std::chrono::duration<double, std::milli>(now - t).count() << "\n";
        t = now;
    };
    s.scan_film = s.has_film() && bundled(s.film).info.type == "positive";
    lap("profile_load");
    const auto img = raw::decode_as_shot(in);
    // plan 20 task 3 (P20-R4): the photo's lens profile at the settings' amounts, with the geometry in one resample; plan 21 (P21-R3): and
    // the transform. Neither: today's path
    const std::optional<LensMap> lens = lens_map(img.lens, s.lens, img.width, img.height);
    const bool warp = warp_acts(img.lens.get(), s.lens, s.transform);
    const auto lens_resample = [&](const Geometry& g, const Transform& t) {
        return raw::with_samples(img, [&](auto px) { return apply_lens_geometry(px, img.width, img.height, lens ? &*lens : nullptr, g, t); });
    };
    const bool meter = geo && s.auto_exposure && s.has_film();   // the film meters the whole (corrected) picture
    std::vector<float> rgb;   // the whole picture: the input without geometry, the AE's with it (lens only, P21-R16)
    if (!lens) rgb = raw::aces_floats(img);
    else if (!geo || meter) rgb = lens_resample(Geometry{}, Transform{});
    lap("decode");
    if (warp && timings) {   // lens_ms: the input's resample (lens + transform) once more as a warm-up, then three timed (bench's apply_geometry_ms)
        std::vector<double> runs;
        for (int i = 0; i <= 3; ++i) {
            const auto t1 = std::chrono::steady_clock::now();
            const auto once = lens_resample(s.geometry, s.transform);
            if (i > 0 && !once.empty()) runs.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count());
        }
        std::sort(runs.begin(), runs.end());
        if (runs.size() >= 2) tm << "  " << std::left << std::setw(16) << "lens_ms" << std::right << std::setw(10) << runs[1] << "\n";
        t = std::chrono::steady_clock::now();
    }
    gpu::Context ctx(false);
    lap("gpu_init");
    const auto baked = load_baked(data_root());
    lap("baked_load");
    MaskPlanes planes(ctx);   // the settings' masks (plan 24), from the RAW's full size as the app's (P24-R3); none: no pass; outlives pipe
    Pipeline pipe(ctx, baked);
    lap("kernels");
    pipe.configure(s);
    pipe.set_output_gamut(opts->output_gamut);
    set_masks_of(pipe, &planes, s, img.width, img.height, false);
    lap("configure");
    int out_w = img.width, out_h = img.height;
    Pipeline::Result r;
    if (!geo) {
        r = pipe.render(rgb, img.width, img.height, dump_taps, 0, nullptr, img.as_shot_xy, img.toned);
    } else {   // P15c-R2: the film meters the whole picture; the crop is then the input, its pixels the film's frame over the uncropped long side
        if (meter) {   // clamped as the app's meter_ae (and bench) do
            r.ae_ev = std::clamp(auto_exposure_ev(rgb, img.width, img.height, baked.aces_to_prophoto, pipe.filming()), -20.0, 20.0);
            s.ae_ev = r.ae_ev;
            pipe.configure(s);
        }
        const PxSize o = geometry_size(img.width, img.height, s.geometry);
        out_w = o.w, out_h = o.h;
        pipe.set_input(warp ? lens_resample(s.geometry, s.transform) : apply_geometry<float>(rgb, img.width, img.height, 3, s.geometry), o.w,
                       o.h, img.as_shot_xy, img.toned);
        pipe.render_gpu(pixel_size_um(s.film_format_mm, img.width, img.height));   // the input is the crop: its pixels are the full picture's
        r.rgb_out.resize(size_t(o.w) * size_t(o.h) * 3);
        pipe.read_output(r.rgb_out);
    }
    lap("render");
    for (const auto& [name, ms] : r.timings_ms)
        tm << "    " << std::left << std::setw(14) << name << std::right << std::setw(10) << ms << "\n";
    if (s.scan_film) tm << "    print_expose, print_develop: skipped (scan_film)\n";
    if (png) write_png8(outp, r.rgb_out, out_w, out_h);
    else write_npy(outp, {size_t(out_h), size_t(out_w), 3}, r.rgb_out);
    lap(png ? "write_png" : "write_npy");
    if (dump_taps) {
        fs::create_directories(dump_dir);
        for (const auto& [name, data] : r.taps)
            write_npy(dump_dir / from_utf8(name + ".npy"), {size_t(img.height), size_t(img.width), 3}, data);
        lap("write_taps");
    }
    const auto t_end = std::chrono::steady_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t_end - t0);
    out << "rendered " << out_w << "x" << out_h << " film=" << (s.has_film() ? s.film : "none") << " print="
        << (!s.has_film() ? std::string("none") : s.scan_film ? std::string("scan") : s.print) << " ae=" << r.ae_ev
        << " in " << ms.count() << " ms\n";
    if (timings) {
        tm << "  " << std::left << std::setw(16) << "total" << std::right << std::setw(10)
           << std::chrono::duration<double, std::milli>(t_end - t0).count() << "\n"
           << std::defaultfloat << std::setprecision(std::numeric_limits<double>::max_digits10) << "ae=" << r.ae_ev << "\n";
        err << "timings (ms):\n" << tm.str();
    }
    return 0;
}

// The slider fields of bench --drag; nullptr for another name.
double* drag_field(RenderSettings& s, const std::string& name) {
    return name == "exposure_ev" ? &s.exposure_ev : name == "print_exposure" ? &s.print_exposure
         : name == "halation_amount" ? &s.halation_amount : name == "glare_percent" ? &s.glare_percent
         : name == "wb_temperature_k" ? &s.wb_temperature_k : nullptr;
}

// bench: one warm-up render, then N timed renders with the GPU profiler on. Reads the input, writes nothing but stdout.
// Every line is "key value"; the scope lines group the GPU time by the first two path parts of the profile label.
// The AE is measured once (as the app stores it) into the settings' ae_ev. "phase set_input", "phase render_gpu" and
// "phase read_output" time the split API N x (set_input, render_gpu, read_output): each render_gpu is the first after
// a set_input, a full render (no stage cache) including the upload or downscale GPU work; --drag measures the caches.
// --drag <field>: a slider instead (profiler off): set_input + render_gpu once, then per step the field grows by 0.01
// and configure + render_gpu are timed (nothing is read back): "drag <field> <median ms> (p90 <ms>)" and
// "drag_configure_ms <median>".
// --size L: a preview (P5-R6, P5-R7). A full-size Pipeline takes the input and renders it once; a preview Pipeline on
// the same context is measured instead, its input set_input_downscaled(full, L) (each timed render: downscale,
// render_gpu, read_output). "size" is the preview's; device_peak_mib and budget_usage_mib count both pipelines.
// "phase downscale" is host recording only: the GPU downscale time is in "scope downscale/..." and inside
// "phase render" (its submit). --output-gamut: the output gamut of every pipeline (default oklch, P10-R2).
// --keep-grain L (plan 16b task 3b, not with --size): each render is the full pipeline's render_reduced_grain to preview_size(L), the
// export with "Keep grain size" ("phase render_gpu" times it with its readback; "phase read_output" is then 0).
int cmd_bench(const std::vector<std::string>& a, std::ostream& out, std::ostream& err) {
    if (a.size() < 2) return usage(err);
    RenderSettings s;
    int runs = 3, steps = 30, size = 0, keep_grain = 0;
    std::string drag;
    OutputGamut gamut = OutputGamut::Oklch;
    bool lite = false;   // --lite (plan 23 task 1): the drag steps render as the app's Drag frames (set_drag_lite)
    int area_w = 0, area_h = 0;   // --area WxH: the steps with set_drag_area of a centred window
    for (size_t i = 2; i < a.size(); i += 2) {
        double v = 0;
        if (a[i] == "--lite") { lite = true; --i; continue; }
        if (i + 1 >= a.size()) return usage(err);
        if (a[i] == "--area" && std::sscanf(a[i + 1].c_str(), "%dx%d", &area_w, &area_h) == 2 && area_w > 0 && area_h > 0) continue;
        const auto count = [&](double max) { return parse_number(a[i + 1], v) && v >= 1 && v == std::floor(v) && v <= max; };
        if (a[i] == "--settings") s = load_render_settings(from_utf8(a[i + 1]));
        else if (a[i] == "--runs" && count(1000)) runs = int(v);
        else if (a[i] == "--steps" && count(1000)) steps = int(v);
        else if (a[i] == "--size" && count(65535)) size = int(v);
        else if (a[i] == "--keep-grain" && count(65535)) keep_grain = int(v);
        else if (a[i] == "--drag" && drag_field(s, a[i + 1])) {
            drag = a[i + 1];
            if (drag == "wb_temperature_k") s.wb_custom = true;   // the temperature only counts with a custom white balance
        }
        else if (a[i] == "--output-gamut" && parse_gamut(a[i + 1], gamut)) {}
        else return usage(err);
    }
    if (keep_grain && (size || !drag.empty())) return usage(err);
    if ((lite && drag.empty()) || (area_w && !lite)) return usage(err);
    const fs::path in = from_utf8(a[1]);
    int width = 0, height = 0;
    std::vector<float> rgb;
    std::optional<Vec2> as_shot;   // the decoded photo's light (wb_custom); none for an npy
    std::optional<std::array<double, 9>> toned;   // LinearImage::toned
    if (has_ext(in, ".npy")) {
        const NdArray arr = read_npy(in);
        if (arr.shape.size() != 3 || arr.shape[2] != 3) throw std::runtime_error("bench: the npy must be H x W x 3");
        height = int(arr.shape[0]);
        width = int(arr.shape[1]);
        rgb.assign(arr.data.begin(), arr.data.end());
    } else {
        auto img = raw::decode_as_shot(in);
        width = img.width;
        height = img.height;
        rgb = raw::aces_floats(img);
        as_shot = img.as_shot_xy;
        toned = img.toned;
    }
    if (!s.geometry.identity()) {   // plan 15c task 6: apply_geometry's CPU time on this input (the host step before set_input), one warm-up then N runs
        std::vector<double> t;
        for (int r = 0; r <= runs; ++r) {
            const auto t0 = std::chrono::steady_clock::now();
            const auto g = apply_geometry<float>(rgb, width, height, 3, s.geometry);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (r > 0 && !g.empty()) t.push_back(ms);
        }
        std::sort(t.begin(), t.end());
        out << std::fixed << std::setprecision(3) << "apply_geometry_ms " << t[t.size() / 2] << "\n";
    }
    s.scan_film = s.has_film() && bundled(s.film).info.type == "positive";   // as render's
    gpu::Context ctx(false);
    const auto baked = load_baked(data_root());
    Pipeline pipe(ctx, baked);   // the measured pipeline: the preview with --size
    pipe.configure(s);
    pipe.set_output_gamut(gamut);
    if (s.auto_exposure && s.has_film()) {   // AE measured once (film None meters 0 EV, P-N4: ae_ev as given) and stored in the settings, as the app stores it (P11-R8)
        // clamped to the settings' range as the app's meter_ae (a near-black frame meters past it, digest throws)
        s.ae_ev = std::clamp(auto_exposure_ev(rgb, width, height, baked.aces_to_prophoto, pipe.filming()), -20.0, 20.0);
        pipe.configure(s);
    }
    std::unique_ptr<Pipeline> full;   // --size: the full-size pipeline that holds the input
    if (size) {
        full = std::make_unique<Pipeline>(ctx, baked);
        full->configure(s);
        full->set_output_gamut(gamut);
        full->set_input(rgb, width, height, as_shot, toned);
        full->render_gpu();   // its working buffers count in the device peak
    }
    const auto load = [&] {   // the measured pipeline's input
        if (full) pipe.set_input_downscaled(*full, size);
        else pipe.set_input(rgb, width, height, as_shot, toned);
    };
    // one timed render: (phase, wall ms) in order
    const auto [kw, kh] = preview_size(width, height, keep_grain ? keep_grain : std::max(width, height));
    const auto keep_render = [&](std::vector<float>& read_back) {   // --keep-grain
        read_back.resize(size_t(kw) * size_t(kh) * 3);
        pipe.render_reduced_grain(kw, kh, read_back);
    };
    const auto render_once = [&](std::vector<float>& read_back) -> std::vector<std::pair<std::string, double>> {
        if (keep_grain) {
            const auto t0 = std::chrono::steady_clock::now();
            pipe.set_input(rgb, width, height, as_shot, toned);
            const auto t1 = std::chrono::steady_clock::now();
            keep_render(read_back);
            const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
            return {{"set_input", ms(t0, t1)}, {"render_reduced_grain", ms(t1, std::chrono::steady_clock::now())}};
        }
        if (!full) return pipe.render(rgb, width, height, false, 0, nullptr, as_shot, toned).timings_ms;
        std::vector<std::pair<std::string, double>> t;
        auto t0 = std::chrono::steady_clock::now();
        const auto lap = [&](const char* name) {
            const auto now = std::chrono::steady_clock::now();
            t.emplace_back(name, std::chrono::duration<double, std::milli>(now - t0).count());
            t0 = now;
        };
        load();
        read_back.resize(size_t(pipe.width()) * size_t(pipe.height()) * 3);
        lap("downscale");
        pipe.render_gpu();
        lap("render");
        pipe.read_output(read_back);
        lap("readback");
        return t;
    };
    const auto median = [](std::vector<double> v) {
        std::sort(v.begin(), v.end());
        return v[v.size() / 2];
    };
    if (!drag.empty()) {
        double* field = drag_field(s, drag);
        load();
        pipe.set_drag_lite(lite);
        pipe.render_gpu();   // the first render fills the stage caches
        const int aw = std::min(area_w, pipe.width()), ah = std::min(area_h, pipe.height());
        const int ax = (pipe.width() - aw) / 2, ay = (pipe.height() - ah) / 2;
        if (area_w) pipe.set_drag_area(Rect{ax, ay, ax + aw, ay + ah});
        std::vector<double> total, conf;
        for (int i = 0; i < steps; ++i) {
            *field += 0.01;
            const auto t0 = std::chrono::steady_clock::now();
            pipe.configure(s);
            const auto t1 = std::chrono::steady_clock::now();
            pipe.render_gpu();
            const auto t2 = std::chrono::steady_clock::now();
            conf.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
            total.push_back(std::chrono::duration<double, std::milli>(t2 - t0).count());
        }
        std::vector<double> sorted = total;
        std::sort(sorted.begin(), sorted.end());
        const double p90 = sorted[size_t(std::ceil(0.9 * double(sorted.size()))) - 1];   // nearest rank
        out << std::fixed << std::setprecision(3) << "size " << pipe.width() << "x" << pipe.height() << "\n"
            << "drag " << drag << " " << median(total) << " (p90 " << p90 << ")\n"
            << "drag_configure_ms " << median(conf) << "\n";
        // plan 23 task 1: the GPU time per scope (expose/mist, print_expose/mist ...) of a few more steps, profiled apart so the timing above is untouched
        ctx.set_profiling(true);
        ctx.take_profile();
        std::map<std::string, std::vector<double>> scopes;
        std::vector<std::string> scope_order;
        for (int i = 0; i < 5; ++i) {
            *field += 0.01;
            pipe.configure(s);
            pipe.render_gpu();
            std::map<std::string, double> sum;
            for (const auto& rec : ctx.take_profile()) {
                size_t cut = rec.label.find('/');
                if (cut != std::string::npos) cut = rec.label.find('/', cut + 1);
                sum[rec.label.substr(0, cut)] += rec.gpu_ms;
            }
            for (const auto& [label, ms] : sum) {
                if (!scopes.count(label)) scope_order.push_back(label);
                scopes[label].push_back(ms);
            }
        }
        for (const auto& label : scope_order) out << "scope " << label << " " << median(scopes[label]) << "\n";
        if (area_w) {   // the last step's window against the whole render of the same settings from the input (set_input drops the caches), bit by bit
            std::vector<float> part(size_t(pipe.width()) * size_t(pipe.height()) * 3), whole(part.size());
            pipe.read_output(part);
            pipe.set_drag_lite(false);
            load();
            pipe.render_gpu();
            pipe.read_output(whole);
            size_t inside = 0, all = 0;
            for (size_t i = 0; i < part.size(); ++i) {
                if (std::bit_cast<uint32_t>(part[i]) == std::bit_cast<uint32_t>(whole[i])) continue;
                const int x = int(i / 3 % size_t(pipe.width())), y = int(i / 3 / size_t(pipe.width()));
                ++all;
                inside += x >= ax && x < ax + aw && y >= ay && y < ay + ah;
            }
            out << "area " << aw << "x" << ah << " differing_values_inside " << inside << " outside " << all - inside << "\n";
        }
        return 0;
    }
    ctx.set_profiling(true);
    std::vector<float> read_back(rgb.size());   // render_once resizes it to the preview
    render_once(read_back);   // warm-up: allocations, pipeline caches
    ctx.take_profile();

    std::vector<std::pair<std::string, std::vector<double>>> phases;   // in pipeline order
    std::map<std::string, std::vector<double>> scopes;
    std::vector<std::string> scope_order;
    std::vector<double> wall, busy;
    gpu::Counters per_run{};
    std::vector<double> t_set, t_gpu, t_read;   // the split API: set_input, render_gpu, read_output
    for (int r = 0; r < runs; ++r) {
        const gpu::Counters before = ctx.counters();
        ctx.reset_peaks();
        const auto t0 = std::chrono::steady_clock::now();
        const auto timings = render_once(read_back);
        wall.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        const gpu::Counters& after = ctx.counters();
        per_run.submits = after.submits - before.submits;
        per_run.dispatches = after.dispatches - before.dispatches;
        per_run.copies = after.copies - before.copies;
        per_run.device_peak = after.device_peak;
        for (size_t i = 0; i < timings.size(); ++i) {
            if (phases.size() <= i) phases.push_back({timings[i].first, {}});
            phases[i].second.push_back(timings[i].second);
        }
        double total = 0;
        std::map<std::string, double> sum;
        for (const auto& rec : ctx.take_profile()) {
            total += rec.gpu_ms;
            size_t cut = rec.label.find('/');
            if (cut != std::string::npos) cut = rec.label.find('/', cut + 1);
            sum[rec.label.substr(0, cut)] += rec.gpu_ms;
        }
        busy.push_back(total);
        for (const auto& [label, ms] : sum) {
            if (!scopes.count(label)) scope_order.push_back(label);
            scopes[label].push_back(ms);
        }
    }
    {   // the split API: N x (set_input, render_gpu, read_output); profiling output is dropped
        const auto since = [](auto t0) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
        for (int r = 0; r < runs; ++r) {
            auto t1 = std::chrono::steady_clock::now();
            load();
            t_set.push_back(since(t1));
            t1 = std::chrono::steady_clock::now();
            if (keep_grain) keep_render(read_back);
            else pipe.render_gpu();
            t_gpu.push_back(since(t1));
            t1 = std::chrono::steady_clock::now();
            if (!keep_grain) pipe.read_output(read_back);
            t_read.push_back(since(t1));
        }
        ctx.take_profile();
    }
    uint64_t usage = 0, budget = 0;
    const bool have_budget = ctx.memory_budget(usage, budget);
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof pmc;
    GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc);
    constexpr double mib = 1024.0 * 1024.0;

    out << std::fixed << std::setprecision(1);
    out << "size " << pipe.width() << "x" << pipe.height() << "\n";
    {   // plan 15d task 1: the profile search (list_all_profiles + load_profile of every profile), once
        const auto t0 = std::chrono::steady_clock::now();
        for (const auto& p : list_all_profiles(data_dir())) load_profile(p.dir, p.stock);
        out << "profiles_ms=" << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() << "\n";
    }
    for (const auto& [name, v] : phases) {
        out << "phase " << name << " " << median(v) << " (";
        for (size_t i = 0; i < v.size(); ++i) out << (i ? " / " : "") << v[i];
        out << ")\n";
    }
    for (const auto& [name, v] : {std::pair{"set_input", &t_set}, {"render_gpu", &t_gpu}, {"read_output", &t_read}}) {
        out << "phase " << name << " " << median(*v) << " (";
        for (size_t i = 0; i < v->size(); ++i) out << (i ? " / " : "") << (*v)[i];
        out << ")\n";
    }
    out << "wall_ms " << median(wall) << "\n" << "gpu_busy_ms " << median(busy) << "\n";
    for (const auto& label : scope_order) out << "scope " << label << " " << median(scopes[label]) << "\n";
    out << "submits " << per_run.submits << "\n" << "dispatches " << per_run.dispatches << "\n"
        << "copies " << per_run.copies << "\n" << "device_peak_mib " << per_run.device_peak / mib << "\n"
        << "budget_usage_mib ";
    if (have_budget) out << usage / mib << "\n";
    else out << "n/a\n";
    out << "peak_working_set_mib " << double(pmc.PeakWorkingSetSize) / mib << "\n";
    return 0;
}

// lut (plan 15 task 2): the photo settings of --settings baked into a .cube (P15-R2, R3). --ev defaults to the settings'
// exposure_ev, --size to 33, both spaces to srgb; scan_film from the film's profile as for render. Never overwrites.
int cmd_lut(const std::vector<std::string>& a, std::ostream& out, std::ostream& err) {
    if (a.size() < 2 || !has_ext(from_utf8(a[1]), ".cube")) return usage(err);
    const fs::path outp = from_utf8(a[1]);
    std::optional<std::string> settings;
    LutSpec spec;
    std::optional<double> ev;
    OutputGamut gamut = OutputGamut::Oklch;
    for (size_t i = 2; i < a.size(); i += 2) {
        if (i + 1 >= a.size()) return usage(err);
        const std::string &o = a[i], &v = a[i + 1];
        double x = 0;
        if (o == "--settings") settings = v;
        else if (o == "--size") {
            if (!parse_number(v, x) || x != std::floor(x) || x < 2 || x > 129) return usage(err);
            spec.size = int(x);
        } else if (o == "--input" || o == "--output") {
            try {
                (o == "--input" ? spec.input_space : spec.output_space) = lut_space_from(v);
            } catch (const std::invalid_argument&) {
                return usage(err);
            }
        } else if (o == "--ev") {
            if (!parse_number(v, x)) return usage(err);
            ev = x;
        } else if (o == "--output-gamut") {
            if (!parse_gamut(v, gamut)) return usage(err);
        } else return usage(err);
    }
    if (!settings || spec.output_space == LutSpace::DwgIntermediate) return usage(err);
    if (fs::exists(outp)) {
        err << "refusing to overwrite " << utf8_of(outp.native()) << "\n";
        return 2;
    }
    RenderSettings s = load_render_settings(from_utf8(*settings));
    s.scan_film = s.has_film() && bundled(s.film).info.type == "positive";
    spec.exposure_ev = ev.value_or(s.exposure_ev);
    check_lut_spec(spec);
    gpu::Context ctx(false);
    const auto baked = load_baked(data_root());
    Pipeline pipe(ctx, baked);
    const auto t0 = std::chrono::steady_clock::now();
    const Lut lut = bake_lut(pipe, s, spec, baked, gamut,
                             (s.has_film() ? s.film : std::string("none")) + " / " +
                                 (!s.has_film() ? std::string("none") : s.scan_film ? std::string("scan") : s.print));
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const std::string text = cube_text(lut, lut_comment(s, spec, gamut, OTARU_VERSION));
    if (outp.has_parent_path()) fs::create_directories(outp.parent_path());
    {
        std::ofstream f(outp, std::ios::binary | std::ios::trunc);
        f << text;
        if (!f.flush()) throw std::runtime_error("writing " + utf8_of(outp.native()) + " failed");
    }
    out << "lut " << spec.size << "^3 " << lut_space_name(spec.input_space) << " -> " << lut_space_name(spec.output_space)
        << " ev=" << spec.exposure_ev << " baked in " << std::fixed << std::setprecision(1) << ms << " ms\n";
    return 0;
}

}  // namespace

int run(const std::vector<std::string>& args, std::ostream& out, std::ostream& err) {
    try {
        if (args.empty()) return usage(err);
        const std::string& cmd = args[0];
        if (cmd == "info" && args.size() == 1) return cmd_info(out);
        if (cmd == "raw-info" && args.size() == 2) return cmd_raw_info(args[1], out);
        if (cmd == "lens" && args.size() == 2) return cmd_lens(args[1], out);
        if (cmd == "decode" && args.size() == 3) return cmd_decode(args[1], args[2], "", false, false, out, err);
        if (cmd == "decode" && args.size() == 4 && args[3] == "--lens") return cmd_decode(args[1], args[2], "", false, true, out, err);
        if (cmd == "decode" && args.size() == 5 && args[3] == "--codes") return cmd_decode(args[1], args[2], args[4], true, false, out, err);
        if (cmd == "render") return cmd_render(args, out, err);
        if (cmd == "bench") return cmd_bench(args, out, err);
        if (cmd == "lut") return cmd_lut(args, out, err);
        return usage(err);
    } catch (const raw::RawError& e) {
        err << e.what() << "\n";
        return 1;
    } catch (const std::exception& e) {
        err << e.what() << "\n";
        return 1;
    }
}

}  // namespace otaru::cli
