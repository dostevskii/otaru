#include "app/export_write.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <exception>
#include <span>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

#include "app/platform.hpp"
#include "app/reduce.hpp"
#include "app/strings.hpp"
#include "engine/lut_bake.hpp"
#include "engine/parallel.hpp"
#include "engine/paths.hpp"
#include "export/image_writer.hpp"

namespace otaru::app {
namespace {

// Plan 35: the w x h photo in rgb (cap floats allocated) laid into its border: rgb becomes the finished picture and w, h its size. In
// place where it fits. The border's colours go from sRGB to the file's space; where it is opaque it covers, at a soft edge it blends.
void lay_border(std::unique_ptr<float[]>& rgb, size_t cap, int& w, int& h, const BorderSettings& b, const std::string& film, const Baked& baked,
                ExportSpace space, bool black_ground) {
    const BorderPicture p = draw_border(w, h, b, film, 0, black_ground);
    const size_t need = size_t(p.w) * size_t(p.h) * 3, row = size_t(w) * 3, mx = size_t(p.w - w) / 2, my = size_t(p.h - h) / 2;
    std::unique_ptr<float[]> larger = need > cap ? std::make_unique_for_overwrite<float[]>(need) : nullptr;
    float* out = larger ? larger.get() : rgb.get();
    for (size_t y = size_t(h); y-- > 0;)   // bottom up: a row only moves down, never onto one still to move
        std::memmove(out + ((y + my) * size_t(p.w) + mx) * 3, rgb.get() + y * row, row * sizeof(float));
    if (larger) rgb = std::move(larger);
    const SpaceConversion to(space, baked);
    parallel_chunks(p.h, 0, [&](int from, int end) {
        for (size_t i = size_t(from) * size_t(p.w); i < size_t(end) * size_t(p.w); ++i) {
            const uint8_t* c = &p.rgba[i * 4];
            if (!c[3]) continue;
            const std::array<float, 3> v = to(c);
            float* o = rgb.get() + i * 3;
            const float a = c[3] / 255.f;
            for (int k = 0; k < 3; ++k) o[k] = c[3] == 255 ? v[k] : v[k] * a + o[k] * (1 - a);   // (outside the photo o holds nothing)
        }
    });
    w = p.w, h = p.h;
}

}  // namespace

void write_export(ExportWrite&& write, const Baked& baked, ExportDone& done) {
    const auto start = std::chrono::steady_clock::now();
    ExportWrite w = std::move(write);   // the pixels go with this call, on every way out
    const auto stopped = [&] { return w.cancelled && w.cancelled(); };
    const auto photo = [&] { return w.is_original && w.is_original(done.path); };
    try {
        const ExportSettings& es = w.settings;
        const ExportSpace space = render_space(file_space(es));   // the picture is finished in it
        const size_t n = size_t(w.px.w) * size_t(w.px.h) * 3;
        // plan 15b task 2 (P15b-R1): reduced here, on the writer thread, with the area average the thumbnails use;
        // Original (or a size at least the photo's) writes the render as it is; plan 16b task 3b: already reduced on the GPU.
        // Plan 35: the photo's size is the one inside its border, the asked size the finished file's
        FramedSize size{{w.px.w, w.px.h}, {w.px.w, w.px.h}};
        if (!w.px.sized) size = framed_export_size(w.px.w, w.px.h, es.resize, w.px.border, w.px.film);
        else size.file = finished_size(w.px.w, w.px.h, es.resize, w.px.border, w.px.film);
        auto [w2, h2] = size.photo;
        if (!export_size_allowed(w.px.w, w.px.h, size.file)) throw std::runtime_error(narrow(tr(Str::ErrorExportTooLarge)));
        std::vector<float> resized;
        if (w2 != w.px.w || h2 != w.px.h) {   // plan 16b (R20): smaller in both sides: the area average as before; else Lanczos-3 up, clamped
            resized = w2 <= w.px.w && h2 <= w.px.h ? reduce_rgb({w.px.rgb.get(), n}, w.px.w, w.px.h, w2, h2)
                                                   : enlarge_rgb({w.px.rgb.get(), n}, w.px.w, w.px.h, w2, h2);
            w.px.rgb.reset();
        }
        std::span<float> px = resized.empty() ? std::span<float>(w.px.rgb.get(), n) : std::span<float>(resized);
        const bool on_black = es.resize.mode == ResizeMode::Canvas && es.resize.canvas_black;   // a slide mount lies on the canvas's ground
        std::unique_ptr<float[]> framed;   // a resized photo in its border
        if (w.px.border.style != "none") {
            if (resized.empty()) {
                lay_border(w.px.rgb, std::max(w.px.cap, n), w2, h2, w.px.border, w.px.film, baked, space, on_black);
                px = {w.px.rgb.get(), size_t(w2) * size_t(h2) * 3};
            } else {
                framed = std::make_unique_for_overwrite<float[]>(size_t(size.file.first) * size_t(size.file.second) * 3);
                std::memcpy(framed.get(), resized.data(), resized.size() * sizeof(float));
                resized = {};
                lay_border(framed, size_t(size.file.first) * size_t(size.file.second) * 3, w2, h2, w.px.border, w.px.film, baked, space, on_black);
                px = {framed.get(), size_t(w2) * size_t(h2) * 3};
            }
        }
        std::unique_ptr<float[]> canvas;
        if (es.resize.mode == ResizeMode::Canvas) {   // the photo with its border in the middle of the ground
            const auto [cw, ch] = size.file;
            const std::array<float, 3> ground = SpaceConversion(space, baked)(canvas_ground(es.resize, w.px.border).data());
            canvas = std::make_unique_for_overwrite<float[]>(size_t(cw) * size_t(ch) * 3);
            for (size_t i = 0; i < size_t(cw) * size_t(ch) * 3; ++i) canvas[i] = ground[i % 3];
            const size_t x = size_t(cw - w2) / 2, y = size_t(ch - h2) / 2, row = size_t(w2) * 3;
            for (size_t j = 0; j < size_t(h2); ++j) std::memcpy(&canvas[((y + j) * size_t(cw) + x) * 3], &px[j * row], row * sizeof(float));
            w2 = cw, h2 = ch;
            px = {canvas.get(), size_t(w2) * size_t(h2) * 3};
            w.px.rgb.reset(), framed.reset();
        }
        if (w.watermark_png)   // plan 16b (R19): last, on the finished picture at the file's real size (w2 x h2), before the 8 or 16 bit codes
            composite_watermark(px, w2, h2, make_watermark_layer(*w.watermark_png, w.watermark, {w2, h2}, baked, space));
        if (file_space(es) == ExportSpace::Rec709G24)
            parallel_chunks(int(px.size() / 3), 0, [&](int from, int end) {
                for (size_t i = size_t(from) * 3; i < size_t(end) * 3; ++i)
                    px[i] = float(lut_encode(LutSpace::Rec709G24, lut_decode(LutSpace::Srgb, std::clamp(px[i], 0.f, 1.f))));
            });
        WriteSpec ws;
        ws.format = es.format, ws.bits = file_bits(es), ws.quality = es.quality, ws.space = file_space(es);
        ws.icc_dir = data_dir() / "icc";   // P10-R24: the space's profile
        ws.dpi = es.resize.ppi;            // F2: in every mode, Original too (the pixels are the same; only the density header differs)
        ws.exif = w.meta.exif ? &*w.meta.exif : nullptr;
        ws.xmp = w.meta.xmp;
        if (stopped()) {
            done.cancelled = true;
        } else {
            // plan 30 R6: the same-name rule again, right before writing: a file made since the post is met here (a new name is always a free one)
            const CollisionTarget target = w.target(done.path);
            done.path = target.path;   // what was really written (or would have been)
            if (target.skip) {
                done.skipped = true;
                done.error = std::wstring(tr(Str::ErrorExportExists));   // nothing is written
            } else if (photo()) {
                done.error = std::wstring(tr(Str::ErrorExportIsPhoto));   // T6-R1: asked again now, on the final path, the folder may have changed since the post
            } else if (!target.replace) {
                write_image(done.path, px, w2, h2, ws);   // the writer refuses an existing file too
                std::error_code ec;
                if (stopped()) done.cancelled = std::filesystem::remove(done.path, ec);   // this call's own file; one that will not go is whole: written
            } else {   // P8-R33: written beside it first; the old file goes only once the new one is whole
                std::filesystem::path sibling = done.path;
                sibling += ".otaru-replace";
                write_image(sibling, px, w2, h2, ws);   // one that existed before throws here, left alone (pre-flight 3 F52)
                const struct Beside {   // from here on it is this call's own: gone on every way out (after the swap there is none)
                    const std::filesystem::path& p;
                    ~Beside() {
                        std::error_code ec;
                        std::filesystem::remove(p, ec);
                    }
                } beside{sibling};
                std::wstring error;
                if (stopped()) done.cancelled = true;
                else if (photo()) done.error = std::wstring(tr(Str::ErrorExportIsPhoto));   // asked once more right before the swap: a photo added to the library while the file was written is never replaced
                else if (!replace_file(sibling, done.path, error)) done.error = std::wstring(tr(Str::ErrorExport)) + error;   // the old file untouched
            }
        }
    } catch (const std::exception& e) {
        done.error = std::wstring(tr(Str::ErrorExport)) + widen(e.what());
    }
    done.write_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

}  // namespace otaru::app
