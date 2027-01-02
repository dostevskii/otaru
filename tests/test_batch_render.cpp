// batch_render (plan 31 task 2, R7, R8, R9; LABELS gui, CC0 samples): JobKind::Batch on one RenderThread whose canvas is a window that is never
// shown (the view is minimised). A photo of a run is the same to the last 16-bit code as an Export of it opened alone; nothing of one photo
// stays for the next or for the photo on screen; the screen's memory comes first. argv: the CC0 folder, a scratch folder under the build tree
// (the files made here are removed by exact name).
#ifdef _WIN32
#include <windows.h>
#else
#include "mcp/system.hpp"   // HiddenWindow: a Metal layer of no window
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "app/controls.hpp"
#include "app/export_batch.hpp"
#include "app/platform.hpp"
#include "app/render_thread.hpp"
#include "app/strings.hpp"
#include "engine/geometry.hpp"
#include "engine/mist.hpp"
#include "raw/raw_decode.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

namespace {

constexpr double kMiB = 1024.0 * 1024.0;

void pump() {
#ifdef _WIN32
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
#endif
}

template <class Pred>
bool wait_for(Pred done, int seconds = 300) {
    const auto end = Clock::now() + std::chrono::seconds(seconds);
    while (!done()) {
        pump();
        if (Clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

#ifdef _WIN32
LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }
#endif

// A file's 16-bit codes: the size and a hash of every code (the codes of eleven 33 MP pictures would be 2 GB)
struct Codes {
    unsigned w = 0, h = 0;
    uint64_t hash = 0;
    friend bool operator==(const Codes&, const Codes&) = default;
};
Codes codes_of(const fs::path& file) {
    Codes c;
    const std::vector<uint16_t> px = read_tiff16(file, c.w, c.h);
    c.hash = 14695981039346656037ull;
    for (const uint16_t v : px) c.hash = (c.hash ^ v) * 1099511628211ull;
    fs::remove(file);
    return c;
}

struct Case {
    std::string name;
    RenderSettings settings;
    ExportSpace space = ExportSpace::sRGB;
    ExportResize resize{};
    bool keep_grain = false;
    OutputGamut gamut = OutputGamut::Oklch;   // a Batch's own (an Export takes the one set)
};

struct Answer {
    ExportPixels px;
    std::wstring error;
};

struct Rig {
    std::unique_ptr<RenderThread> rt;
    fs::path scratch;
    std::mutex mu;
    std::vector<JobKind> fulls;   // each new full render on screen
    std::vector<ExportDone> exports;
    std::vector<std::wstring> statuses;
    std::vector<std::pair<int, int>> inputs;   // each full input made
    std::atomic<int> scopes{0};   // counts sent
    std::atomic<int> thumbs{0};   // Thumb answers
    uint64_t gen = 0;

    size_t full_count() {
        std::lock_guard lk(mu);
        return fulls.size();
    }
    size_t status_count() {
        std::lock_guard lk(mu);
        return statuses.size();
    }
    bool screen(JobKind kind, const RenderSettings& s, std::shared_ptr<const LoadedPhoto> photo, bool crop_mode = false) {   // a Load or a Release, its full render awaited
        Job j;
        j.kind = kind;
        if (kind == JobKind::Load) ++gen;
        j.generation = gen;
        j.settings = s;
        j.photo = std::move(photo);
        j.crop_mode = crop_mode;
        const auto count = [&] {   // of its own kind: the screen's render after an Export comes after that export_done
            std::lock_guard lk(mu);
            return std::ranges::count(fulls, kind);
        };
        const auto n = count();
        rt->post(std::move(j));
        return wait_for([&] { return count() > n; });
    }
    void settle() { rt->pixel_at(gen, 1, 1, 0, 0); }   // the running job has ended, its numbers are in gpu_stats (batch_done comes before that)
    static void put(Job& j, const Case& c) {
        j.settings = c.settings;
        j.export_space = c.space;
        j.resize = c.resize;
        j.keep_grain = c.keep_grain;
        j.gamut = c.gamut;
    }
    static ExportSettings file_settings(const Case& c) {
        ExportSettings es;
        es.format = ImageFormat::Tiff, es.bits = 16, es.space = c.space, es.resize = c.resize;
        return es;
    }
    // Ctrl+E of the open photo; rendered: ExportDone::rendered (false: the screen's render was the export's)
    Codes single(const Case& c, bool* rendered = nullptr) {
        Job j;
        j.kind = JobKind::Export;
        j.generation = gen;
        put(j, c);
        j.format = ImageFormat::Tiff, j.bits = 16;
        j.export_path = scratch / "batch_render_single.tif";
        fs::remove(j.export_path);
        const fs::path file = j.export_path;
        size_t n;
        {
            std::lock_guard lk(mu);
            n = exports.size();
        }
        rt->post(std::move(j));
        ExportDone d;
        const bool came = wait_for([&] {
            std::lock_guard lk(mu);
            if (exports.size() <= n) return false;
            d = exports.back();
            return true;
        });
        CHECK(came && d.error.empty());
        if (!came || !d.error.empty()) return {};
        if (rendered) *rendered = d.rendered;
        return codes_of(file);
    }
    std::shared_ptr<std::optional<Answer>> post_batch(std::shared_ptr<const LoadedPhoto> photo, const Case& c) {
        auto got = std::make_shared<std::optional<Answer>>();
        Job j;
        j.kind = JobKind::Batch;
        j.photo = std::move(photo);
        put(j, c);
        j.batch_done = [this, got](ExportPixels&& px, const std::wstring& error) {
            std::lock_guard lk(mu);
            CHECK(!got->has_value());   // once
            got->emplace(Answer{std::move(px), error});
        };
        rt->post(std::move(j));
        return got;
    }
    std::optional<Answer> answer(const std::shared_ptr<std::optional<Answer>>& got) {
        if (!wait_for([&] {
                std::lock_guard lk(mu);
                return got->has_value();
            }))
            return std::nullopt;
        std::lock_guard lk(mu);
        return std::move(*got);
    }
    Codes file_of(std::optional<Answer> a, const Case& c) {   // the run's writer: write_export
        CHECK(a && a->error.empty() && a->px.rgb);
        if (!a || !a->px.rgb) return {};
        ExportWrite w;
        w.px = std::move(a->px);
        w.settings = file_settings(c);
        w.target = [](const fs::path& p) { return collision_target(p, Collision::Skip); };
        ExportDone d;
        d.path = scratch / "batch_render_batch.tif";
        fs::remove(d.path);
        write_export(std::move(w), rt->baked(), d);
        CHECK(d.error.empty() && !d.skipped);
        return d.error.empty() ? codes_of(d.path) : Codes{};
    }
    Codes batch(std::shared_ptr<const LoadedPhoto> photo, const Case& c) { return file_of(answer(post_batch(std::move(photo), c)), c); }
    // The screen's full output at a grid of points, as the eyedropper reads it (its settings must be their own pick_probe)
    std::vector<Vec3> screen_px(int w, int h) {
        std::vector<Vec3> v;
        for (int i = 1; i < 8; ++i)
            for (int k = 1; k < 8; ++k)
                if (const std::optional<Vec3> p = rt->pixel_at(gen, w, h, w * i / 8, h * k / 8)) v.push_back(*p);
        return v;
    }
};

std::shared_ptr<const LoadedPhoto> decode(const fs::path& file) {
    auto p = std::make_shared<LoadedPhoto>();
    p->path = file;
    p->image = raw::decode_as_shot(file);
    return p;
}

// Its top left w x h pixels as a photo of its own
std::shared_ptr<const LoadedPhoto> cut(const LoadedPhoto& photo, int w, int h) {
    auto p = std::make_shared<LoadedPhoto>(photo);
    std::vector<uint16_t> codes;   // a RAW's
    for (int y = 0; y < h; ++y) {
        const auto row = photo.image.codes.begin() + ptrdiff_t(y) * photo.image.width * 3;
        codes.insert(codes.end(), row, row + w * 3);
    }
    p->image.codes = std::move(codes);
    p->image.width = w, p->image.height = h;
    return p;
}

MistSettings mist(const char* family) {
    MistSettings m;
    m.active = true;
    m.family = family;
    return m;
}

std::vector<Mask> masks() {
    Mask a, b;
    a.id = 1, b.id = 2;
    a.exposure_ev = 1.5;
    b.edit.texture = 60;
    b.moire = 40;
    MaskPart brush, linear, radial;
    brush.id = 1;
    Stroke s;
    s.r = 0.08;
    s.pts = {pack_point({0.2, 0.3}), pack_point({0.5, 0.45}), pack_point({0.8, 0.6})};
    brush.strokes = {StrokeRef{s}};
    linear.id = 2;
    linear.kind = PartKind::linear;
    linear.a = {0.1, 0.1}, linear.b = {0.7, 0.8};
    radial.id = 3;
    radial.kind = PartKind::radial;
    a.parts = {brush, radial};
    b.parts = {linear};
    return {a, b};
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: test_batch_render <CC0 folder> <scratch folder>\n");
        return 2;
    }
    if (!claim_selftest_lock()) {   // one OTARU GPU test at a time
        std::fprintf(stderr, "batch_render: another OTARU self-test holds the lock\n");
        return 1;
    }
    raw::ComApartment com;
    const fs::path samples = argv[1];
    Rig rig;
    rig.scratch = argv[2];
    fs::create_directories(rig.scratch);

#ifdef _WIN32
    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"otaru_test_batch_render";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"OTARU batch_render", WS_OVERLAPPEDWINDOW, 0, 0, 800, 600, nullptr, nullptr,
                                wc.hInstance, nullptr);   // never shown
#else
    const otaru::mcp::HiddenWindow window;
    const uintptr_t hwnd = window.native;
#endif
    CHECK(hwnd);
    if (!hwnd) return check_result();

    const auto start = [&] {   // a render thread of its own (false: no GPU)
        RenderEvents ev;
        ev.frame = [](const FrameTimes&) {};
        ev.unshown = [] {};
        ev.status = [&](const std::wstring& t) {
            std::fprintf(stderr, "batch_render: status: %s\n", std::string(t.begin(), t.end()).c_str());
            std::lock_guard lk(rig.mu);
            rig.statuses.push_back(t);
        };
        ev.export_started = [] {};
        ev.export_done = [&](const ExportDone& d) {
            std::lock_guard lk(rig.mu);
            rig.exports.push_back(d);
        };
        ev.navigator = [](const NavImage&) {};
        ev.scope = [&](const ScopeData&) { ++rig.scopes; };
        ev.card = [](const CardImage&) {};
        ev.thumb = [&](const ThumbImage&) { ++rig.thumbs; };
        rig.rt = std::make_unique<RenderThread>(reinterpret_cast<uintptr_t>(hwnd), std::move(ev), false);
        rig.rt->on_full_pixels = [&](JobKind k, std::span<const float>) {
            std::lock_guard lk(rig.mu);
            rig.fulls.push_back(k);
        };
        rig.rt->set_on_full_input([&](int w, int h, std::span<const float>) {
            std::lock_guard lk(rig.mu);
            rig.inputs.emplace_back(w, h);
        });
        if (!wait_for([&] { return rig.rt->ready() || rig.rt->finished(); }, 60) || !rig.rt->ready()) return false;
        Job v;   // minimised: no job presents anything
        v.kind = JobKind::View;
        v.view.minimised = true;
        rig.rt->post(v);
        return true;
    };
    const bool gpu = start();
    CHECK(gpu);
    if (!gpu) return check_result();

    const auto sony = decode(samples / "Sony_ILCE-7M4_14bit_32.ARW"), canon26 = decode(samples / "Canon_EOS_6D_Mark_II_RAW_32.CR2"),
               fuji = decode(samples / "Fujifilm_X-T5_14bit_14bit_compressed_32.RAF"), olympus20 = decode(samples / "Olympus_E-M1MarkIII_16bit_43.ORF"),
               iphone = decode(samples / "Apple_iPhone_12_Pro_8bit_43.DNG");   // 33, 26, 40, 20 and 12 MP
    // Cut to sizes that a run's own pipeline has room for beside the 12 MP screen, with everything on (batch_gpu_bytes)
    const auto olympus = cut(*olympus20, 3600, 2700), canon = cut(*canon26, 4500, 3000);
    RenderSettings base = app_default_settings();
    base.film = "kodak_portra_400";
    base.auto_exposure = true;
    base.ae_ev = 1;
    const auto with = [&](const std::function<void(RenderSettings&)>& change) {
        RenderSettings s = base;
        change(s);
        return s;
    };
    ExportResize edge1500;
    edge1500.mode = ResizeMode::LongEdge;
    edge1500.edge = 1500;
    const Case plain{"plain", base};
    const RenderSettings rich = with([](RenderSettings& s) {   // A of no_leftover_state: everything that is a photo's own at once
        s.masks = masks();
        s.mist = mist("black_pro_mist");
        s.lens.manual_distortion = 30;
        s.marks.stamp.active = true;
        s.marks.border.style = "film35";
        s.geometry.angle = 3;
        s.geometry.w = 0.8, s.geometry.h = 0.7;
        s.grain_seed = 77;
        s.scene.dehaze = 30;
    });
    const std::vector<Case> cases{
        plain,
        {"geometry", with([](RenderSettings& s) { s.geometry = Geometry{1, true, 5, 0.5, 0.5, 0.6, 0.5}; })},
        {"lens", with([](RenderSettings& s) {
             s.lens.manual_distortion = 40;
             s.lens.manual_vignetting = -30;
             s.transform.vertical = 20;
         })},
        {"masks", with([](RenderSettings& s) {
             s.masks = masks();
             s.geometry = Geometry{0, false, 4, 0.45, 0.5, 0.7, 0.8};
         })},
        {"marks", with([](RenderSettings& s) {
             s.marks.border.style = "film35";
             s.marks.stamp.active = true;
             s.marks.leak.active = true;
             s.marks.leak.seed = 9;
         })},
        {"mist", with([](RenderSettings& s) {
             s.mist = mist("black_pro_mist");
             s.enlarger_mist = mist("glimmerglass");
         })},
        {"invert", with([](RenderSettings& s) { s.scan_film = s.invert = true; })},
        {"resize_keep_grain", base, ExportSpace::sRGB, edge1500, true},
        {"resize", base, ExportSpace::sRGB, edge1500, false},
        {"adobe16", base, ExportSpace::AdobeRGB},
        {"rich", rich},
    };

    // the single exports, each photo opened alone; no Batch has run yet
    std::vector<Codes> want;
    CHECK(rig.screen(JobKind::Load, base, olympus));
    for (const Case& c : cases) want.push_back(rig.single(c));
    for (size_t i = 1; i < want.size(); ++i) {   // each case is a picture of its own (else it proves nothing)
        std::printf("batch_render: single %s %ux%u\n", cases[i].name.c_str(), want[i].w, want[i].h);
        for (size_t k = 0; k < i; ++k) CHECK(!(want[i] == want[k]));
    }
    Case classic = plain;
    classic.gamut = OutputGamut::Cam16Classic;
    rig.rt->set_output_gamut(classic.gamut);
    const Codes want_classic = rig.single(classic);
    CHECK(!(want_classic == want[0]));
    rig.rt->set_output_gamut(OutputGamut::Oklch);
    CHECK(rig.screen(JobKind::Load, base, canon));
    const Codes canon_plain = rig.single(plain), canon_rich = rig.single(cases.back());
    CHECK(rig.screen(JobKind::Load, base, fuji));
    const Codes fuji_plain = rig.single(plain), fuji_geometry = rig.single(cases[1]), fuji_rich = rig.single(cases.back());

    // A render thread that never opened the large photos: the screen's pipeline keeps the size of the largest it held, and beside a 40 MP one
    // no run's pipeline has room (R9)
    rig.rt->stop();
    CHECK(wait_for([&] { return rig.rt->finished(); }, 60));
    rig.rt.reset();
    const bool again = start();
    CHECK(again);
    if (!again) return check_result();
    RenderThread& rt = *rig.rt;

    // the screen from here on: the small iPhone photo with settings of its own (their own pick_probe: screen_px reads the render itself)
    const Case shown{"screen", with([](RenderSettings& s) {
                         s.exposure_ev = 0.4;
                         s.grain_seed = 5;
                         s.geometry = Geometry{0, false, 2, 0.5, 0.5, 0.9, 0.8};
                         s.marks.stamp.active = true;
                     })};
    CHECK(rig.screen(JobKind::Load, base, iphone));
    const Codes iphone_plain = rig.single(plain);
    CHECK(rig.screen(JobKind::Release, shown.settings, nullptr));
    bool rendered = true;
    const Codes screen_file = rig.single(shown, &rendered);
    CHECK(!rendered);   // the screen's render is the export's: from here `rendered == false` and the same codes prove the full output was not touched
    rt.set_output_gamut(classic.gamut);
    const Codes screen_classic = rig.single(shown);
    CHECK(!(screen_classic == screen_file));
    rt.set_output_gamut(OutputGamut::Oklch);
    CHECK(rig.screen(JobKind::Release, shown.settings, nullptr));
    rig.settle();
    const double before_mib = rt.gpu_stats().device_now_mib;

    // gamut_mid_run (owner: the settings of the moment Export was pressed): the gamut is changed while a run goes on. Its later photos keep the
    // run's, the screen has the new one; and a run's own differs from the screen's either way round
    const auto gamut_mid_run = [&](const char* where) {
        CHECK(rig.batch(olympus, plain) == want[0]);
        CHECK(rig.batch(olympus, classic) == want_classic);
        CHECK(rig.single(shown, &rendered) == screen_file && !rendered);
        const int borrowed = rt.gpu_stats().batch_borrowed;
        rt.set_output_gamut(classic.gamut);
        const bool same = rig.batch(olympus, plain) == want[0];
        rig.settle();
        const bool restored = rt.gpu_stats().batch_borrowed > borrowed;   // the borrowed pipeline has the screen's render again, in the new gamut
        const bool screen = rig.single(shown, &rendered) == screen_classic && rendered == !restored;
        std::printf("batch_render: gamut_mid_run %s: the run %s, the screen %s\n", where, same ? "ok" : "DIFFERS", screen ? "ok" : "DIFFERS");
        CHECK(same && screen);
        rt.set_output_gamut(OutputGamut::Oklch);
        CHECK(rig.screen(JobKind::Release, shown.settings, nullptr));
    };

    // screen_untouched (three photos of a run), same_as_single_*
    {
        const auto inputs = rt.input_stats();
        const size_t fulls = rig.full_count();
        CHECK(rig.batch(canon, cases.back()) == canon_rich);
        CHECK(rig.batch(olympus, plain) == want[0]);
        CHECK(rig.batch(fuji, cases[1]) == fuji_geometry);
        CHECK(rt.input_stats().full == inputs.full && rt.input_stats().preview == inputs.preview && rig.full_count() == fulls);
        CHECK(rig.single(shown, &rendered) == screen_file && !rendered);
        std::printf("batch_render: screen_untouched ok=%d\n", !rendered);
    }
    for (size_t i = 0; i < cases.size(); ++i) {
        const bool same = rig.batch(olympus, cases[i]) == want[i];
        std::printf("batch_render: same_as_single_%s %s\n", cases[i].name.c_str(), same ? "ok" : "DIFFERS");
        CHECK(same);
    }
    CHECK(rig.batch(iphone, plain) == iphone_plain);   // the photo on screen, as a run's
    // no_leftover_state: the rich large one, a plain small one, the rich one again, all waiting at once on the one pipeline
    {
        const Case& a = cases.back();
        const auto a1 = rig.post_batch(canon, a), b = rig.post_batch(iphone, plain), a2 = rig.post_batch(canon, a), c = rig.post_batch(olympus, a);
        CHECK(rig.file_of(rig.answer(a1), a) == canon_rich);
        CHECK(rig.file_of(rig.answer(b), plain) == iphone_plain);
        CHECK(rig.file_of(rig.answer(a2), a) == canon_rich);
        CHECK(rig.file_of(rig.answer(c), a) == want.back());
    }
    gamut_mid_run("on the run's own pipeline");
    CHECK_EQ(rt.gpu_stats().batch_borrowed, 0);   // all of it on the run's own pipeline
    CHECK(rig.single(shown, &rendered) == screen_file && !rendered);

    // freed_at_end; and the waiting ones are dropped unrun
    {
        CHECK(rt.gpu_stats().device_now_mib > before_mib + 200);
        Job v;
        v.kind = JobKind::View;
        v.view.minimised = true;
        rt.post(v);   // the quiet time: neither of the two below starts before drop_batches
        const long held = olympus.use_count();
        const auto x = rig.post_batch(olympus, plain), y = rig.post_batch(olympus, plain);
        rt.drop_batches();
        CHECK(olympus.use_count() == held);   // their photos went with them
        CHECK(wait_for([&] { return rt.gpu_stats().device_now_mib <= before_mib + 16; }, 30));
        std::printf("batch_render: freed_at_end %.1f MiB -> %.1f MiB\n", before_mib, rt.gpu_stats().device_now_mib);
        CHECK(!wait_for([&] {
            std::lock_guard lk(rig.mu);
            return x->has_value() || y->has_value();
        }, 1));
        CHECK(rig.batch(olympus, plain) == want[0]);   // a new run makes a pipeline again
    }

    // screen_wins_memory: the run's pipeline is held, the screen's mist has no room beside it: the pipeline goes and the screen's render comes.
    // Before any photo borrows: the screen's pipeline then keeps a larger photo's size and the run gets none of its own
    {
        rt.drop_batches();
        CHECK(rig.batch(olympus, plain) == want[0]);
        rig.settle();
        const double held = rt.gpu_stats().device_now_mib;
        const size_t statuses = rig.status_count();
        rt.limit_gpu_budget_for_test(uint64_t(held * kMiB) + kGpuHeadroom);
        RenderSettings s = shown.settings;
        s.mist = mist("cinebloom");
        CHECK(rig.screen(JobKind::Release, s, nullptr));
        const double now = rt.gpu_stats().device_now_mib;
        std::printf("batch_render: screen_wins_memory %.0f MiB -> %.0f MiB\n", held, now);
        CHECK(rig.status_count() == statuses && now < held);
        rt.limit_gpu_budget_for_test(0);
        CHECK(rig.screen(JobKind::Release, shown.settings, nullptr));
        CHECK_EQ(rt.gpu_stats().batch_borrowed, 0);
    }

    // bytes_per_px: a fresh pipeline for each. One without room for that borrows and has no number; the small ones first, as they take the most
    // per pixel and a borrowed one leaves the screen's pipeline larger
    {
        const Geometry crop12{0, false, 0, 0.5, 0.5, 0.6, 0.6};
        const RenderSettings one = with([](RenderSettings& s) { s.mist = mist("cinebloom"); }), two = cases[5].settings;
        const RenderSettings all = with([](RenderSettings& s) {
            s.mist = mist("cinebloom"), s.enlarger_mist = mist("glimmerglass");
            s.masks = masks();
            s.scene.dehaze = 30, s.scene.nr_luminance = 40;
            s.sharpen.amount = 60;
            s.edit.clarity = 30;
        });
        RenderSettings no_mist = all;
        no_mist.mist = no_mist.enlarger_mist = {};
        int own = 0;
        for (const bool cropped : {true, false})
            for (const auto& [name, photo] : {std::pair{"olympus 20 MP", olympus20}, std::pair{"canon 26 MP", canon26}, std::pair{"sony 33 MP", sony}})
                for (const auto& [what, s] : {std::pair{"plain", base}, std::pair{"one mist", one}, std::pair{"two mists", two}, std::pair{"all but mist", no_mist},
                                              std::pair{"everything", all}}) {
                    const int before = rt.gpu_stats().batch_borrowed;
                    Case c{what, s};
                    if (cropped) c.settings.geometry = crop12;
                    rt.drop_batches();
                    const auto a = rig.answer(rig.post_batch(photo, c));
                    CHECK(a && a->error.empty());
                    rig.settle();
                    const auto st = rt.gpu_stats();
                    const double per_px = st.batch_borrowed > before ? 0 : st.batch_bytes_per_px;
                    own += per_px > 0;
                    const double n = a ? double(a->px.w) * a->px.h : 0, most = double(batch_gpu_bytes(uint64_t(n), s));
                    std::printf("batch_render: bytes_per_px %s%s %s: %dx%d, %.1f of %.1f%s, job max %.0f ms, used %.0f MiB\n", name, cropped ? " cropped" : "", what,
                                a ? a->px.w : 0, a ? a->px.h : 0, per_px, most / n, st.batch_borrowed > before ? " (borrowed)" : "", st.batch_job_max_ms, st.budget_usage_mib);
                    CHECK(per_px * n <= most);
                }
        CHECK(own > 0);
    }

    // borrow_restores_screen: no room at all for a pipeline of its own; also in crop mode, whose input is another
    rt.limit_gpu_budget_for_test(1);
    const PxSize real = geometry_size(iphone->image.width, iphone->image.height, shown.settings.geometry),
                 turned = turned_size(iphone->image.width, iphone->image.height, shown.settings.geometry);
    for (const bool crop_mode : {false, true}) {
        CHECK(rig.screen(JobKind::Release, shown.settings, nullptr, crop_mode));
        const PxSize size = crop_mode ? turned : real;
        const std::vector<Vec3> px = rig.screen_px(size.w, size.h);
        CHECK_EQ(int(px.size()), 49);
        const int borrowed = rt.gpu_stats().batch_borrowed;
        CHECK(rig.batch(canon, plain) == canon_plain);
        CHECK(rig.batch(fuji, plain) == fuji_plain);
        CHECK(rig.batch(fuji, cases[1]) == fuji_geometry);
        const bool same = rig.screen_px(size.w, size.h) == px;   // after the restore: a pixel request waits for the job's end
        std::printf("batch_render: borrow_restores_screen%s borrowed %d, screen %s\n", crop_mode ? " (crop mode)" : "", rt.gpu_stats().batch_borrowed - borrowed,
                    same ? "ok" : "DIFFERS");
        CHECK(same && rt.gpu_stats().batch_borrowed == borrowed + 3);
        {
            std::lock_guard lk(rig.mu);
            CHECK(rig.inputs.back() == std::pair(size.w, size.h));
        }
        const Codes file = rig.single(shown, &rendered);
        CHECK(file == screen_file && rendered == crop_mode);   // outside crop mode the restored render is the export's
    }
    CHECK(rig.screen(JobKind::Release, shown.settings, nullptr));
    gamut_mid_run("on the borrowed pipeline");

    // the rich one borrowed (its mist needs memory beyond the pipeline, which the 40 MP photo has grown): a limit one photo's estimate over what
    // is used refuses the run's own pipeline and leaves the mist its room. The screen has masks of its own: its part ids are the rich one's too
    {
        Case masked = shown;
        masked.settings.masks = masks();
        masked.settings.masks[0].exposure_ev = -1;
        CHECK(rig.screen(JobKind::Release, masked.settings, nullptr));
        const Codes masked_file = rig.single(masked, &rendered);
        CHECK(!rendered && !(masked_file == screen_file));
        rig.settle();
        const PxSize size = geometry_size(fuji->image.width, fuji->image.height, rich.geometry);
        const int borrowed = rt.gpu_stats().batch_borrowed;
        rt.limit_gpu_budget_for_test(uint64_t(rt.gpu_stats().device_now_mib * kMiB) + batch_gpu_bytes(uint64_t(size.w) * uint64_t(size.h), rich) + kGpuHeadroom);
        const bool same = rig.batch(fuji, cases.back()) == fuji_rich;
        const bool screen = rig.single(masked, &rendered) == masked_file && !rendered;
        std::printf("batch_render: rich borrowed %d: %s, the masked screen %s\n", rt.gpu_stats().batch_borrowed - borrowed, same ? "ok" : "DIFFERS",
                    screen ? "ok" : "DIFFERS");
        CHECK(same && screen && rt.gpu_stats().batch_borrowed == borrowed + 1);
        rt.limit_gpu_budget_for_test(1);
        CHECK(rig.screen(JobKind::Release, shown.settings, nullptr));
    }

    // too_short_fails_one: a mist fits neither the run's pipeline nor the screen's: this photo alone fails, the next is right, the screen is back
    {
        const auto bad = rig.post_batch(fuji, cases[5]), next = rig.post_batch(fuji, plain);
        const auto a = rig.answer(bad);
        CHECK(a && a->error == tr(Str::ErrorGpuMemory) && !a->px.rgb);
        CHECK(rig.file_of(rig.answer(next), plain) == fuji_plain);
        CHECK(rig.single(shown, &rendered) == screen_file && !rendered);
    }
    rt.limit_gpu_budget_for_test(0);

    // a photo whose settings throw: its own error, the next one is right
    {
        Case bad = plain;
        bad.settings.film = "no_such_film";
        const auto x = rig.post_batch(fuji, bad), y = rig.post_batch(fuji, plain);
        const auto a = rig.answer(x);
        CHECK(a && !a->error.empty() && !a->px.rgb);
        CHECK(rig.file_of(rig.answer(y), plain) == fuji_plain);
    }
    {
        std::lock_guard lk(rig.mu);
        CHECK(rig.statuses.empty());   // no Batch ever speaks on the status line
    }

    // closing with photos waiting: they are dropped, nothing hangs
    {
        for (int i = 0; i < 3; ++i) rig.post_batch(sony, plain);
        const auto t = Clock::now();
        rt.stop();
        CHECK(wait_for([&] { return rt.finished(); }, 60));
        rig.post_batch(sony, plain);   // after the stop: dropped too
        std::printf("batch_render: closed in %.0f ms\n", std::chrono::duration<double, std::milli>(Clock::now() - t).count());
        rig.rt.reset();
        CHECK(sony.use_count() == 1);
    }

    // screen_back_after_a_larger_photo: a mist on a 12 MP screen, and a limit under which that fits at its own size but not in a pipeline grown to
    // 40 MP (1.6 GB more). A run's 40 MP photo borrows and grows it: the screen's render is made again on new Vulkan objects. On a render thread
    // whose pipeline nothing has grown yet
    const bool third = start();
    CHECK(third);
    if (third) {
        RenderThread& rt3 = *rig.rt;
        Case misty = plain;
        misty.settings.mist = mist("cinebloom");
        CHECK(rig.screen(JobKind::Load, misty.settings, iphone));
        const Codes misty_file = rig.single(misty, &rendered);
        CHECK(!rendered);
        rig.settle();
        const auto st = rt3.gpu_stats();
        const double limit = st.device_peak_mib + std::max(0.0, st.budget_usage_mib - st.device_now_mib) + double(kGpuHeadroom) / kMiB + 512;
        rt3.limit_gpu_budget_for_test(uint64_t(limit * kMiB));
        const size_t statuses = rig.status_count();
        CHECK(rig.screen(JobKind::Load, misty.settings, iphone));   // it fits at its own size
        const auto inputs = rt3.input_stats().full;
        CHECK(rig.batch(fuji, plain) == fuji_plain);
        // the screen's input twice: in the grown pipeline, whose mist is short, then after the rebuild (the window pumps: a new swapchain)
        const bool rebuilt = wait_for([&] { return rt3.input_stats().full == inputs + 2; }, 60);
        const bool same = rig.single(misty, &rendered) == misty_file && !rendered;
        std::printf("batch_render: screen_back_after_a_larger_photo limit %.0f MiB, borrowed %d, rebuilt %d, screen %s\n", limit, rt3.gpu_stats().batch_borrowed,
                    rebuilt, same ? "ok" : "DIFFERS");
        CHECK(rebuilt && same && rt3.gpu_stats().batch_borrowed == 1 && rig.status_count() == statuses);
        // small_after_large: the same limit inside one run. The 40 MP photo has grown the borrowed pipeline; the 12 MP one with a mist fits at its own size
        rt3.lend_screen(true);
        CHECK(rig.batch(fuji, plain) == fuji_plain);
        const bool small = rig.batch(iphone, misty) == misty_file;
        rt3.lend_screen(false);
        std::printf("batch_render: small_after_large %s\n", small ? "ok" : "DIFFERS or failed");
        CHECK(small);
        rt3.stop();
        CHECK(wait_for([&] { return rt3.finished(); }, 60));
        rig.rt.reset();
    }

    // screen_grows_first (task 5, I1): a run's pipeline is held and the limit leaves 512 MiB beside it. A larger photo opened, or a mist turned on, asks
    // before it renders: the run's pipeline goes first. The same photo rendered again asks nothing, so it stays
    const bool fourth = start();
    CHECK(fourth);
    if (fourth) {
        RenderThread& rt4 = *rig.rt;
        const auto now = [&] {
            rig.settle();
            return rt4.gpu_stats().device_now_mib;
        };
        const auto held = [&] {   // the MiB of a run's pipeline: what goes with drop_batches
            const double with = now();
            rt4.drop_batches();
            return with - now();
        };
        RenderSettings misty = base;
        misty.mist = mist("cinebloom");
        for (const bool larger : {true, false}) {
            rt4.limit_gpu_budget_for_test(0);
            CHECK(rig.screen(JobKind::Load, base, iphone));
            CHECK(rig.answer(rig.post_batch(olympus, plain)).has_value());
            const double before = now();
            const auto st = rt4.gpu_stats();
            CHECK(st.batch_borrowed == 0);
            const double used = before + std::max(0.0, st.budget_usage_mib - st.device_peak_mib);   // with what the driver adds
            rt4.limit_gpu_budget_for_test(uint64_t((used + 512) * 4 / 3 * kMiB));   // batch_gpu_limit leaves a quarter
            for (int i = 0; i < 3; ++i) CHECK(rig.screen(JobKind::Release, base, nullptr));
            const double again = now();
            CHECK(larger ? rig.screen(JobKind::Load, base, sony) : rig.screen(JobKind::Release, misty, nullptr));
            const double left = held();
            const std::vector<Vec3> px = larger ? rig.screen_px(sony->image.width, sony->image.height) : rig.screen_px(iphone->image.width, iphone->image.height);
            rt4.limit_gpu_budget_for_test(0);
            CHECK(rig.screen(JobKind::Load, larger ? base : misty, larger ? sony : iphone));
            const bool same = px.size() == 49 && px == (larger ? rig.screen_px(sony->image.width, sony->image.height) : rig.screen_px(iphone->image.width, iphone->image.height));
            std::printf("batch_render: screen_grows_first %s: %.0f MiB, %.0f after three renders, %.0f of the run's left, screen %s\n",
                        larger ? "a larger photo" : "a mist", before, again, left, same ? "ok" : "DIFFERS");
            CHECK(again > before - 100 && left == 0 && same);
        }
        {   // final review I2: a mist that was on before the run's pipeline was made: its grid went after the last render, so the same render asks for it
            rt4.limit_gpu_budget_for_test(0);
            CHECK(rig.screen(JobKind::Load, misty, iphone));
            const std::vector<Vec3> px = rig.screen_px(iphone->image.width, iphone->image.height);
            CHECK(rig.answer(rig.post_batch(olympus, plain)).has_value());
            const double before = now();
            const auto st = rt4.gpu_stats();
            CHECK(st.batch_borrowed == 0);
            const double used = before + std::max(0.0, st.budget_usage_mib - st.device_peak_mib);
            rt4.limit_gpu_budget_for_test(uint64_t((used + 512) * 4 / 3 * kMiB));
            CHECK(rig.screen(JobKind::Release, misty, nullptr));
            const double left = held();
            const bool same = px.size() == 49 && px == rig.screen_px(iphone->image.width, iphone->image.height);
            std::printf("batch_render: screen_grows_first a mist that was on: %.0f MiB, %.0f of the run's left, screen %s\n", before, left, same ? "ok" : "DIFFERS");
            CHECK(left == 0 && same);
            rt4.limit_gpu_budget_for_test(0);
        }
        {   // with room both stay
            CHECK(rig.screen(JobKind::Load, base, iphone));
            CHECK(rig.answer(rig.post_batch(olympus, plain)).has_value());
            CHECK(rig.screen(JobKind::Release, misty, nullptr));
            const double left = held();
            std::printf("batch_render: screen_grows_first with room: %.0f MiB of the run's left\n", left);
            CHECK(left > 1000);
        }
        rt4.stop();
        CHECK(wait_for([&] { return rt4.finished(); }, 60));
        rig.rt.reset();
        CHECK_EQ(rig.status_count(), size_t(0));
    }

    // lent_screen (task 7): while a run blocks the app the borrowed pipeline is not given back between two photos, but exactly once at the switch to
    // the background, the end, a cancel, before a repaint and after a failure; a lost device makes everything new. The files and the screen are right
    const bool fifth = start();
    CHECK(fifth);
    if (fifth) {
        RenderThread& rt5 = *rig.rt;
        CHECK(rig.screen(JobKind::Load, shown.settings, iphone));
        rt5.limit_gpu_budget_for_test(1);   // every photo borrows
        const PxSize size = geometry_size(iphone->image.width, iphone->image.height, shown.settings.geometry);
        const std::vector<Vec3> px = rig.screen_px(size.w, size.h);
        CHECK_EQ(int(px.size()), 49);
        const auto inputs = [&] { return rt5.input_stats().full; };
        // `end` after two photos: the screen's input made once, by it, and the picture is the screen's
        const auto once = [&](const char* name, const std::function<void()>& end) {
            rt5.lend_screen(true);
            const auto before = inputs();
            const int borrowed = rt5.gpu_stats().batch_borrowed;
            const bool first = rig.batch(canon, plain) == canon_plain;
            Job t;   // task 8: the grid's thumbnails come between two photos and give nothing back
            t.kind = JobKind::Thumb;
            t.photo = iphone;
            t.settings = shown.settings;
            const int thumbs = rig.thumbs;
            rt5.post(std::move(t));
            CHECK(wait_for([&] { return rig.thumbs > thumbs; }));
            const bool files = first && rig.batch(fuji, cases[1]) == fuji_geometry;
            std::this_thread::sleep_for(std::chrono::milliseconds(300));   // time enough for a restore that must not come
            const bool none = inputs() == before;
            end();
            const bool came = wait_for([&] { return inputs() > before; }, 60);
            const bool same = rig.screen_px(size.w, size.h) == px;
            const auto made = inputs() - before;
            std::printf("batch_render: lent_screen %s: files %s, borrowed %d, inputs made %d, screen %s\n", name, files ? "ok" : "DIFFER",
                        rt5.gpu_stats().batch_borrowed - borrowed, int(made), same ? "ok" : "DIFFERS");
            CHECK(files && none && came && same && made == 1);
        };
        once("switch", [&] { rt5.lend_screen(false); });
        once("end", [&] { rt5.drop_batches(); });
        once("repaint", [&] {
            Job v;
            v.kind = JobKind::View;
            v.generation = rig.gen;
            v.view.minimised = true;
            rt5.post(std::move(v));
        });
        once("failure", [&] {
            Case bad = plain;
            bad.settings.film = "no_such_film";
            const auto a = rig.answer(rig.post_batch(fuji, bad));
            CHECK(a && !a->error.empty());
            rt5.drop_batches();
        });
        const size_t statuses = rig.status_count();
        once("lost device", [&] {   // batch_done's throw leaves the job where a render's does
            Job j;
            j.kind = JobKind::Batch;
            j.photo = canon;
            Rig::put(j, plain);
            j.batch_done = [](ExportPixels&&, const std::wstring&) { throw std::runtime_error("test: VkResult -4"); };
            rt5.post(std::move(j));
        });
        CHECK_EQ(statuses, size_t(0));
        {
            std::lock_guard lk(rig.mu);
            CHECK(rig.statuses.size() == 1 && rig.statuses[0] == tr(Str::StatusDeviceLost));   // rebuilt, and said so, as after any lost device
        }
        // photos still waiting at the switch and at a cancel
        for (const bool cancel : {false, true}) {
            rt5.limit_gpu_budget_for_test(1);
            rt5.lend_screen(true);
            const auto before = inputs();
            const auto a = rig.post_batch(canon, plain), b = rig.post_batch(fuji, plain), c = rig.post_batch(canon, plain);
            CHECK(rig.file_of(rig.answer(a), plain) == canon_plain);
            if (cancel) rt5.drop_batches();
            else rt5.lend_screen(false);
            if (!cancel) CHECK(rig.file_of(rig.answer(b), plain) == fuji_plain && rig.file_of(rig.answer(c), plain) == canon_plain);
            CHECK(wait_for([&] { return inputs() > before; }, 60));
            const bool same = rig.screen_px(size.w, size.h) == px;
            std::printf("batch_render: lent_screen %s with photos waiting: inputs made %d, screen %s\n", cancel ? "cancel" : "switch", int(inputs() - before),
                        same ? "ok" : "DIFFERS");
            CHECK(same && (!cancel || inputs() == before + 1));
        }
        // final review I1: the run ends (a writer's drop_batches) just while the screen is given back for a job taken: that job is done all the same
        std::atomic<bool> ends{false};
        std::atomic<double> at_input{0};   // our MiB when the screen's input has been made
        rt5.set_on_full_input([&](int, int, std::span<const float>) {
            at_input = rt5.gpu_stats().device_now_mib;
            if (ends.exchange(false)) rt5.drop_batches();
        });
        const auto during = [&](const char* name, const std::function<bool()>& answered) {
            rt5.limit_gpu_budget_for_test(1);
            rt5.lend_screen(true);
            const bool file = rig.batch(canon, plain) == canon_plain;
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            ends = true;
            const bool done = answered(), hit = !ends;
            const bool same = rig.screen_px(size.w, size.h) == px;
            std::printf("batch_render: lent_screen ended while given back for %s: %s, screen %s\n", name, done ? "answered" : "LOST", same ? "ok" : "DIFFERS");
            CHECK(file && hit && done && same);
        };
        during("a View", [&] {
            const int n = rig.scopes;
            rt5.set_scope(display::ScopePass::Histogram);
            Job v;
            v.kind = JobKind::View;
            v.generation = rig.gen;
            v.view.minimised = true;
            rt5.post(std::move(v));
            return wait_for([&] { return rig.scopes > n; }, 20);
        });
        rt5.set_scope(display::ScopePass::None);
        during("a pixel", [&] {
            try {
                return rt5.pixel_at(rig.gen, size.w, size.h, size.w / 8, size.h / 8) == px[0];
            } catch (const std::future_error&) {   // its promise went with it
                return false;
            }
        });
        during("a Load", [&] {
            Job j;
            j.kind = JobKind::Load;
            j.generation = ++rig.gen;
            j.settings = shown.settings;
            j.photo = iphone;
            const size_t n = rig.full_count();
            rt5.post(std::move(j));
            return wait_for([&] { return rig.full_count() > n; }, 20);
        });
        {   // I2: at the end the run's own pipeline goes first, then the screen is given back
            rt5.limit_gpu_budget_for_test(1);
            rt5.lend_screen(true);
            CHECK(rig.batch(canon, plain) == canon_plain);
            rt5.limit_gpu_budget_for_test(0);
            CHECK(rig.answer(rig.post_batch(olympus, plain)).has_value());
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            const double with = rt5.gpu_stats().device_now_mib;
            const auto before = inputs();
            rt5.drop_batches();
            CHECK(wait_for([&] { return inputs() > before; }, 60));
            const bool same = rig.screen_px(size.w, size.h) == px;
            std::printf("batch_render: lent_screen end with a pipeline of the run's own: %.0f MiB, %.0f at the screen's input, screen %s\n", with, double(at_input),
                        same ? "ok" : "DIFFERS");
            CHECK(with - at_input > 1000 && same);
        }
        rt5.stop();
        CHECK(wait_for([&] { return rt5.finished(); }, 60));
        rig.rt.reset();
    }

    // M2: a 40 MP photo borrowed a 12 MP screen's pipeline in a run that blocks the app: after it that is as small as before, the picture is the same
    const bool sixth = start();
    CHECK(sixth);
    if (sixth) {
        RenderThread& rt6 = *rig.rt;
        const auto device = [&] {   // our GPU MiB once the thread is idle (the preview's warm-up too): a View brings the number up to date
            std::this_thread::sleep_for(std::chrono::milliseconds(700));
            Job v;
            v.kind = JobKind::View;
            v.generation = rig.gen;
            v.view.minimised = true;
            rt6.post(std::move(v));
            rig.settle();
            return rt6.gpu_stats().device_now_mib;
        };
        CHECK(rig.screen(JobKind::Load, shown.settings, iphone));
        const PxSize size = geometry_size(iphone->image.width, iphone->image.height, shown.settings.geometry);
        const std::vector<Vec3> px = rig.screen_px(size.w, size.h);
        const double before = device();
        rt6.limit_gpu_budget_for_test(1);
        rt6.lend_screen(true);
        const auto inputs = rt6.input_stats().full;
        CHECK(rig.batch(fuji, plain) == fuji_plain);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const double grown = rt6.gpu_stats().device_now_mib;
        rt6.drop_batches();
        CHECK(wait_for([&] { return rt6.input_stats().full > inputs; }, 60));
        const double after = device();
        const bool same = px.size() == 49 && rig.screen_px(size.w, size.h) == px;
        std::printf("batch_render: lent_screen after a larger photo: %.0f MiB before, %.0f with it, %.0f after the run, screen %s\n", before, grown, after,
                    same ? "ok" : "DIFFERS");
        CHECK(grown > before + 1000 && std::abs(after - before) < 64 && same && rt6.input_stats().full == inputs + 1);
        rt6.stop();
        CHECK(wait_for([&] { return rt6.finished(); }, 60));
        rig.rt.reset();
    }
#ifdef _WIN32
    DestroyWindow(hwnd);
#endif
    return check_result();
}
