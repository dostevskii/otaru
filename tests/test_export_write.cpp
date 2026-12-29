// export_write (plan 31 task 2, R6, R7, R13): pixels to a file as Ctrl+E and an export of many photos both do it. The bytes write_image gives,
// the resize and the watermark, the same-name rule, a cancel and a failure that leave nothing half done. Synthetic pictures; no window, no GPU;
// every file is in a QTemporaryDir.
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <QTemporaryDir>

#include "app/export_write.hpp"
#include "app/reduce.hpp"
#include "app/strings.hpp"
#include "engine/paths.hpp"
#include "export/image_writer.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

fs::path g_dir;
std::unique_ptr<const Baked> g_baked;
constexpr int W = 90, H = 60;

std::string bytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
void put(const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; }
size_t files_in(const fs::path& d) { return size_t(std::distance(fs::directory_iterator(d), {})); }
fs::path dir(const std::string& name) {
    const fs::path d = g_dir / name;
    fs::create_directories(d);
    return d;
}

std::vector<float> picture() {
    std::vector<float> v(size_t(W) * H * 3);
    for (size_t i = 0; i < v.size(); ++i) v[i] = float(0.5 + 0.55 * std::sin(double(i) * 0.37));   // a little outside 0..1 too
    return v;
}
ExportSettings settings(ImageFormat f, int bits = 8, ExportSpace space = ExportSpace::sRGB) {
    ExportSettings es;
    es.format = f, es.bits = bits, es.space = space, es.quality = 90;
    es.resize.ppi = 240;
    return es;
}
ExportMetaOut meta() {
    ExportMetaOut m;
    raw::ExifTag make;
    make.ifd0 = true, make.id = 0x010F, make.type = 2, make.count = 5, make.raw = {'T', 'E', 'S', 'T', 0};
    m.exif = raw::ExifTags{make};
    m.xmp = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\" "
            "xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:format>test</dc:format></rdf:Description></rdf:RDF></x:xmpmeta>";
    return m;
}
ExportWrite job(const ExportSettings& es, const std::vector<float>& v, Collision decided = Collision::Skip) {
    ExportWrite w;
    w.px.rgb = std::make_unique_for_overwrite<float[]>(v.size());
    std::copy(v.begin(), v.end(), w.px.rgb.get());
    w.px.w = W, w.px.h = H;
    w.settings = es;
    w.meta = meta();
    w.target = [decided](const fs::path& p) { return collision_target(p, decided); };
    return w;
}
ExportDone run(ExportWrite w, const fs::path& path) {
    ExportDone d;
    d.path = path;
    write_export(std::move(w), *g_baked, d);
    return d;
}
bool written(const ExportDone& d) { return d.error.empty() && !d.skipped && !d.cancelled; }
// What write_image gives for px at w x h
std::string direct(const fs::path& path, const std::vector<float>& px, int w, int h, const ExportSettings& es) {
    const ExportMetaOut m = meta();
    WriteSpec s;
    s.format = es.format, s.bits = file_bits(es), s.quality = es.quality, s.space = file_space(es), s.icc_dir = data_dir() / "icc", s.dpi = es.resize.ppi;
    s.exif = &*m.exif, s.xmp = m.xmp;
    write_image(path, px, w, h, s);
    const std::string b = bytes(path);
    fs::remove(path);
    return b;
}
// The file write_export makes is byte for byte write_image's of px at w x h (DateTime is the clock's: again when a second went by between them)
bool same_as_direct(const std::string& name, const std::function<ExportWrite()>& make, const std::vector<float>& px, int w, int h, const ExportSettings& es) {
    const fs::path d = dir("same");
    for (int i = 0; i < 3; ++i) {
        const std::string want = direct(d / ("want_" + name), px, w, h, es);
        const ExportDone done = run(make(), d / name);
        const std::string got = bytes(d / name);
        fs::remove(d / name);
        if (!written(done) || done.path != d / name || want.empty()) return false;
        if (got == want) return files_in(d) == 0;
    }
    return false;
}

void same_file_as_before() {
    const std::vector<float> v = picture();
    const struct {
        const char* name;
        ExportSettings es;
    } cases[] = {
        {"a.jpg", settings(ImageFormat::Jpeg)},
        {"b.tif", settings(ImageFormat::Tiff, 8)},
        {"c.tif", settings(ImageFormat::Tiff, 16, ExportSpace::AdobeRGB)},
        {"d.png", settings(ImageFormat::Png, 8, ExportSpace::DisplayP3)},
        {"e.png", settings(ImageFormat::Png, 16, ExportSpace::ProPhotoRGB)},
        {"f.jpg", settings(ImageFormat::Jpeg, 16, ExportSpace::ProPhotoRGB)},   // the dialog's rows as they are: a JPEG is 8 bit and sRGB then
    };
    for (const auto& c : cases) CHECK(same_as_direct(c.name, [&] { return job(c.es, v); }, v, W, H, c.es));
    // Rec.709 Gamma 2.4: the sRGB render, each value decoded with sRGB's curve and encoded with the 2.4 power
    std::vector<float> g24 = v;
    for (float& x : g24) {
        x = std::clamp(x, 0.f, 1.f);
        x = float(std::pow(x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4), 1 / 2.4));
    }
    for (const ImageFormat f : {ImageFormat::Tiff, ImageFormat::Jpeg}) {
        const ExportSettings es = settings(f, f == ImageFormat::Tiff ? 16 : 8, ExportSpace::Rec709G24);
        CHECK(same_as_direct(f == ImageFormat::Tiff ? "g.tif" : "g.jpg", [&] { return job(es, v); }, g24, W, H, es));
    }
}

void reduce_enlarge_watermark() {
    const std::vector<float> v = picture();
    ExportSettings es = settings(ImageFormat::Tiff, 16);
    es.resize.mode = ResizeMode::LongEdge;
    es.resize.edge = 45;
    CHECK(same_as_direct("small.tif", [&] { return job(es, v); }, reduce_rgb(v, W, H, 45, 30), 45, 30, es));
    const auto sized = [&] {   // Keep grain size: the pixels are the file's already, whatever the resize says
        ExportWrite w = job(es, v);
        w.px.sized = true;
        return w;
    };
    CHECK(same_as_direct("sized.tif", sized, v, W, H, es));
    es.resize.edge = 180;
    CHECK(same_as_direct("large.tif", [&] { return job(es, v); }, enlarge_rgb(v, W, H, 180, 120), 180, 120, es));

    es.resize.edge = 45;
    es.space = ExportSpace::AdobeRGB;
    auto png = std::make_shared<WatermarkPng>();
    png->w = 16, png->h = 16;
    png->rgba.assign(16 * 16 * 4, 200);
    ExportWatermark wm;
    wm.image = "mark.png";
    wm.opacity = 60;
    const std::vector<float> bare = reduce_rgb(v, W, H, 45, 30);
    std::vector<float> marked = bare;
    composite_watermark(marked, 45, 30, make_watermark_layer(*png, wm, {45, 30}, *g_baked, ExportSpace::AdobeRGB));
    CHECK(marked != bare);
    const auto with_mark = [&] {
        ExportWrite w = job(es, v);
        w.watermark = wm;
        w.watermark_png = png;
        return w;
    };
    CHECK(same_as_direct("mark.tif", with_mark, marked, 45, 30, es));

    es.resize.edge = 70000;   // too large: refused before anything is written
    const fs::path d = dir("large");
    CHECK(!run(job(es, v), d / "x.tif").error.empty() && files_in(d) == 0);
}

void same_name_rules() {
    const std::vector<float> v = picture();
    const ExportSettings es = settings(ImageFormat::Png);
    const fs::path d = dir("names"), p = d / "a.png";
    put(p, "old");
    ExportDone done = run(job(es, v, Collision::Skip), p);
    CHECK(done.skipped && !done.error.empty() && bytes(p) == "old" && files_in(d) == 1);
    done = run(job(es, v, Collision::NewName), p);
    CHECK(written(done) && done.path == d / "a-2.png" && bytes(p) == "old" && files_in(d) == 2);
    done = run(job(es, v, Collision::Overwrite), p);
    CHECK(written(done) && done.path == p && bytes(p) == bytes(d / "a-2.png") && files_in(d) == 2);
}

void cancel_new_file() {
    const std::vector<float> v = picture();
    const fs::path d = dir("cancel_new"), p = d / "a.jpg";
    ExportWrite w = job(settings(ImageFormat::Jpeg), v);
    bool stood = false;
    w.cancelled = [&] { return stood = fs::exists(p); };   // true once the file is there: the cancel comes after the write
    ExportDone done = run(std::move(w), p);
    CHECK(stood && done.cancelled && done.error.empty() && !done.skipped && files_in(d) == 0);
    w = job(settings(ImageFormat::Jpeg), v);
    w.cancelled = [] { return true; };   // before the write: no name is asked for
    bool asked = false;
    w.target = [&](const fs::path& q) {
        asked = true;
        return CollisionTarget{q};
    };
    done = run(std::move(w), p);
    CHECK(done.cancelled && done.error.empty() && !asked && files_in(d) == 0);
    w = job(settings(ImageFormat::Jpeg), v);
    w.cancelled = [] { return false; };
    CHECK(written(run(std::move(w), p)) && files_in(d) == 1);
}

void cancel_keeps_old_file() {
    const std::vector<float> v = picture();
    const fs::path d = dir("cancel_old"), p = d / "a.tif";
    fs::path sibling = p;
    sibling += ".otaru-replace";
    put(p, "old bytes");
    ExportWrite w = job(settings(ImageFormat::Tiff, 16), v, Collision::Overwrite);
    bool beside = false;
    w.cancelled = [&] { return beside = fs::exists(sibling); };   // the new file is whole beside it, the swap has not happened
    const ExportDone done = run(std::move(w), p);
    CHECK(beside && done.cancelled && done.error.empty() && bytes(p) == "old bytes" && files_in(d) == 1);
}

void original_before_swap() {
    const std::vector<float> v = picture();
    const fs::path d = dir("original"), p = d / "a.png";
    fs::path sibling = p;
    sibling += ".otaru-replace";
    put(p, "a photo");
    ExportWrite w = job(settings(ImageFormat::Png), v, Collision::Overwrite);
    w.is_original = [&](const fs::path& q) { return q == p && fs::exists(sibling); };   // it came into the library while the file was written
    ExportDone done = run(std::move(w), p);
    CHECK(done.error == tr(Str::ErrorExportIsPhoto) && !done.cancelled && bytes(p) == "a photo" && files_in(d) == 1);
    w = job(settings(ImageFormat::Png), v, Collision::Overwrite);
    w.is_original = [&](const fs::path& q) { return q == p; };   // one from the start: nothing is written
    done = run(std::move(w), p);
    CHECK(done.error == tr(Str::ErrorExportIsPhoto) && bytes(p) == "a photo" && files_in(d) == 1);
}

void write_error_reported() {
    const std::vector<float> v = picture();
    const fs::path d = dir("errors");
    ExportDone done = run(job(settings(ImageFormat::Jpeg), v), d / "no such folder" / "a.jpg");
    CHECK(!done.error.empty() && !done.cancelled && files_in(d) == 0);
    ExportWrite w = job(settings(ImageFormat::Jpeg), v);
    w.target = [](const fs::path&) -> CollisionTarget { throw std::runtime_error("no name left"); };
    done = run(std::move(w), d / "a.jpg");
    CHECK(done.error.find(L"no name left") != std::wstring::npos && files_in(d) == 0);
    // Overwrite: the write beside the old file fails half way (a JPEG's XMP splice), or its name is taken: the old file is untouched
    const fs::path p = d / "b.jpg";
    put(p, "old");
    wic::splice_fail_for_test();
    done = run(job(settings(ImageFormat::Jpeg), v, Collision::Overwrite), p);
    CHECK(!done.error.empty() && bytes(p) == "old" && files_in(d) == 1);
    fs::path sibling = p;
    sibling += ".otaru-replace";
    put(sibling, "someone's");
    done = run(job(settings(ImageFormat::Jpeg), v, Collision::Overwrite), p);
    CHECK(!done.error.empty() && bytes(p) == "old" && bytes(sibling) == "someone's" && files_in(d) == 2);
}

// Plan 35: the photo inside its border, as the file has them. The picture write_export should make: the border's own colours in the
// file's space where it is opaque, the photo's values untouched in the opening.
std::vector<float> bordered(const std::vector<float>& v, int w, int h, const BorderSettings& b, ExportSpace space, int& fw, int& fh) {
    const BorderPicture p = draw_border(w, h, b, "kodak_portra_400");
    const int mx = (p.w - w) / 2, my = (p.h - h) / 2;
    const SpaceConversion to(space, *g_baked);
    std::vector<float> out(size_t(p.w) * size_t(p.h) * 3, 0.f);
    for (int y = 0; y < p.h; ++y)
        for (int x = 0; x < p.w; ++x) {
            float* o = &out[(size_t(y) * size_t(p.w) + size_t(x)) * 3];
            if (x >= mx && x < mx + w && y >= my && y < my + h) std::copy_n(&v[(size_t(y - my) * size_t(w) + size_t(x - mx)) * 3], 3, o);
            const uint8_t* c = &p.rgba[(size_t(y) * size_t(p.w) + size_t(x)) * 4];
            if (!c[3]) continue;
            const std::array<float, 3> rgb = to(c);
            for (int k = 0; k < 3; ++k) o[k] = c[3] == 255 ? rgb[k] : rgb[k] * (c[3] / 255.f) + o[k] * (1 - c[3] / 255.f);
        }
    fw = p.w, fh = p.h;
    return out;
}

ExportWrite bordered_job(const ExportSettings& es, const std::vector<float>& v, const BorderSettings& b, size_t room = 0) {
    ExportWrite w = job(es, v);
    if (room) {   // as export_pixels hands them over: allocated with room for the border
        w.px.rgb = std::make_unique_for_overwrite<float[]>(room);
        std::copy(v.begin(), v.end(), w.px.rgb.get());
        w.px.cap = room;
    }
    w.px.border = b;
    w.px.film = "kodak_portra_400";
    return w;
}

void film_borders() {
    const std::vector<float> v = picture();
    for (const char* style : {"black", "white", "film35", "film", "film120", "slide"})
        for (ExportSpace space : {ExportSpace::sRGB, ExportSpace::DisplayP3}) {
            const BorderSettings b{style, 0.08};
            const ExportSettings es = settings(ImageFormat::Png, 16, space);
            int fw = 0, fh = 0;
            const std::vector<float> want = bordered(v, W, H, b, space, fw, fh);
            CHECK(fw > W && fh > H);
            CHECK(same_as_direct("border.png", [&] { return bordered_job(es, v, b); }, want, fw, fh, es));
            // in place
            CHECK(same_as_direct("roomy.png", [&] { return bordered_job(es, v, b, size_t(fw) * size_t(fh) * 3); }, want, fw, fh, es));
        }
    const std::array<float, 3> white = SpaceConversion(ExportSpace::DisplayP3, *g_baked)(std::array<uint8_t, 3>{240, 240, 235}.data());
    CHECK(std::abs(white[0] - 240 / 255.f) < 0.01f && std::abs(white[2] - 235 / 255.f) < 0.01f);

    // sizes: the asked size is the file's, border included
    const auto size = [&](const char* style, ResizeMode mode, double edge, int w, int h) {
        ExportResize r;
        r.mode = mode, r.edge = edge;
        return framed_export_size(w, h, r, {style, 0.05}, "kodak_portra_400");
    };
    CHECK(size("none", ResizeMode::LongEdge, 45, W, H).file == std::pair(45, 30) && size("none", ResizeMode::LongEdge, 45, W, H).photo == std::pair(45, 30));
    CHECK(size("white", ResizeMode::Original, 0, 900, 600).photo == std::pair(900, 600) && size("white", ResizeMode::Original, 0, 900, 600).file == std::pair(960, 660));
    for (const char* style : {"black", "white", "film35", "film", "film120", "slide"})
        for (const auto& [w, h] : {std::pair{900, 600}, {600, 900}, {700, 700}, {1800, 600}, {900, 1600}, {200, 150}})
            for (double edge : {240.0, 1000.0, 2048.0}) {
                const FramedSize s = size(style, ResizeMode::LongEdge, edge, w, h);
                const int longest = std::max(s.file.first, s.file.second);
                const bool squarer = std::string_view(style) == "slide" || (std::string_view(style) == "film35" && std::max(w, h) * 8 < std::min(w, h) * 11);
                CHECK(squarer ? longest <= int(edge) && longest >= int(edge) - 2 : longest == int(edge));
                CHECK(std::abs(double(s.photo.first) / s.photo.second - double(w) / h) < 0.03 * w / h);
            }
    const FramedSize shortest = size("white", ResizeMode::ShortEdge, 500, 900, 600);
    CHECK(std::min(shortest.file.first, shortest.file.second) == 500);

    ExportSettings es = settings(ImageFormat::Tiff, 16);
    es.resize.mode = ResizeMode::LongEdge;
    es.resize.edge = 45;
    const BorderSettings b{"white", 0.08};
    const FramedSize s = framed_export_size(W, H, es.resize, b, "kodak_portra_400");
    int fw = 0, fh = 0;
    const std::vector<float> small = bordered(reduce_rgb(v, W, H, s.photo.first, s.photo.second), s.photo.first, s.photo.second, b, ExportSpace::sRGB, fw, fh);
    CHECK(std::pair(fw, fh) == s.file && fw == 45);
    CHECK(same_as_direct("bsmall.tif", [&] { return bordered_job(es, v, b); }, small, fw, fh, es));
    // Keep grain size: the pixels are the photo's size in the file already
    const auto sized = [&] {
        ExportWrite w = bordered_job(es, reduce_rgb(v, W, H, s.photo.first, s.photo.second), b);
        w.px.w = s.photo.first, w.px.h = s.photo.second, w.px.sized = true;
        return w;
    };
    CHECK(same_as_direct("bsized.tif", sized, small, fw, fh, es));

    // Canvas: exactly its size; the whole photo with its border in the middle, never over the margin, on the ground
    for (const char* style : {"none", "black", "white", "film35", "film", "film120", "slide"})
        for (const auto& [w, h] : {std::pair{6000, 4000}, {4000, 6000}, {5000, 5000}, {9000, 3000}, {300, 200}})
            for (const auto& [cw, ch] : {std::pair{1080, 1440}, {1080, 1350}, {1080, 1920}, {1350, 1920}, {1920, 1080}})
                for (double margin : {0.0, 3.0, 20.0}) {
                    ExportResize r;
                    r.mode = ResizeMode::Canvas, r.canvas_w = cw, r.canvas_h = ch, r.canvas_margin = margin;
                    const BorderSettings bs{style, 0.05};
                    const FramedSize f = framed_export_size(w, h, r, bs, "kodak_portra_400");
                    const auto [aw, ah] = bordered_size(f.photo.first, f.photo.second, bs, "kodak_portra_400");
                    const int m = canvas_margin_px(r), left = cw - 2 * m - aw, above = ch - 2 * m - ah;
                    CHECK(f.file == std::pair(cw, ch) && left >= 0 && above >= 0 && std::min(left, above) <= 6);
                    CHECK(std::abs(double(f.photo.first) / f.photo.second - double(w) / h) < 0.03 * w / h);
                }
    for (const char* style : {"none", "white", "film"})
        for (const bool black : {false, true}) {
            ExportSettings on = settings(ImageFormat::Png, 16, ExportSpace::DisplayP3);
            on.resize.mode = ResizeMode::Canvas;
            on.resize.canvas_w = 320, on.resize.canvas_h = 400, on.resize.canvas_margin = 5, on.resize.canvas_black = black;
            const BorderSettings bs{style, 0.08};
            const FramedSize f = framed_export_size(W, H, on.resize, bs, "kodak_portra_400");
            int aw = f.photo.first, ah = f.photo.second;
            std::vector<float> inside = aw <= W && ah <= H ? reduce_rgb(v, W, H, aw, ah) : enlarge_rgb(v, W, H, aw, ah);
            const std::vector<float> direct = inside;
            if (std::string_view(style) != "none") inside = bordered(inside, f.photo.first, f.photo.second, bs, ExportSpace::DisplayP3, aw, ah);
            const std::array<float, 3> g = SpaceConversion(ExportSpace::DisplayP3, *g_baked)(canvas_ground(on.resize, bs).data());
            std::vector<float> want(320 * 400 * 3);
            for (size_t i = 0; i < want.size(); ++i) want[i] = g[i % 3];
            for (int y = 0; y < ah; ++y)
                std::copy_n(&inside[size_t(y) * size_t(aw) * 3], size_t(aw) * 3, &want[size_t(((400 - ah) / 2 + y) * 320 + (320 - aw) / 2) * 3]);
            CHECK(same_as_direct("canvas.png", [&] { return bordered_job(on, v, bs); }, want, 320, 400, on));
            const auto made = [&] {   // Keep grain size
                ExportWrite j = bordered_job(on, direct, bs);
                j.px.w = f.photo.first, j.px.h = f.photo.second, j.px.sized = true;
                return j;
            };
            CHECK(same_as_direct("canvas-sized.png", made, want, 320, 400, on));
        }

    // the watermark lies on the finished picture, border included
    auto png = std::make_shared<WatermarkPng>();
    png->w = 16, png->h = 16;
    png->rgba.assign(16 * 16 * 4, 200);
    ExportWatermark wm;
    wm.image = "mark.png";
    std::vector<float> marked = small;
    composite_watermark(marked, fw, fh, make_watermark_layer(*png, wm, {fw, fh}, *g_baked, ExportSpace::sRGB));
    const auto with_mark = [&] {
        ExportWrite w = bordered_job(es, v, b);
        w.watermark = wm;
        w.watermark_png = png;
        return w;
    };
    CHECK(same_as_direct("bmark.tif", with_mark, marked, fw, fh, es));
}

}  // namespace

int main() {
    const QTemporaryDir tmp;
    if (!tmp.isValid()) return 2;
    g_dir = fs::path(tmp.path().toStdWString()).make_preferred();
    g_baked = std::make_unique<const Baked>(load_baked(data_root()));
    same_file_as_before();
    reduce_enlarge_watermark();
    same_name_rules();
    cancel_new_file();
    cancel_keeps_old_file();
    original_before_swap();
    write_error_reported();
    film_borders();
    return check_result();
}
