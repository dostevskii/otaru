// console_render (plan 33 task 1; LABELS gui, a CC0 photo): what otaru-mcp.exe will be. A console program started with pipes for stdin, stdout and
// stderr renders a photo through RenderThread and BatchRun on a window that is never shown, on a thread that is not main, while main waits in a read of
// stdin. Not one byte may reach its stdout (it will carry protocol lines only), and the picture is the one that batch_render's path (Load, Export) gives
// in this process afterwards, to the last 16-bit code.
// argv: the photo, a scratch folder under the build tree (the files made here are removed by exact name); --render <photo> <file.tif>: the console program.
#include <windows.h>

#include <QCoreApplication>
#include <QProcess>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "app/batch_run.hpp"
#include "app/controls.hpp"
#include "app/platform.hpp"
#include "app/render_thread.hpp"
#include "app/strings.hpp"
#include "raw/raw_decode.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

namespace {

void pump() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

template <class Pred>
bool wait_for(Pred done, int seconds = 120) {
    const auto end = Clock::now() + std::chrono::seconds(seconds);
    while (!done()) {
        pump();
        if (Clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

RenderSettings settings() {
    RenderSettings s = app_default_settings();
    s.film = "kodak_portra_400";
    s.auto_exposure = true;
    s.ae_ev = 1;
    return s;
}

ExportSettings tiff16() {
    ExportSettings es;
    es.format = ImageFormat::Tiff, es.bits = 16;
    return es;
}

// The render thread on a window of its own that is never shown, both made, used and ended on one thread, in this order
struct Rig {
    raw::ComApartment com;
    HWND hwnd = nullptr;
    std::mutex mu;
    std::optional<ExportDone> done;
    bool loaded = false;   // the Load's full render is there
    std::unique_ptr<RenderThread> rt;

    bool start() {
        WNDCLASSW wc{};
        wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT { return DefWindowProcW(h, m, w, l); };
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"otaru_test_console_render";
        RegisterClassW(&wc);
        hwnd = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"OTARU console_render", WS_OVERLAPPEDWINDOW, 0, 0, 800, 600, nullptr, nullptr,
                               wc.hInstance, nullptr);
        if (!hwnd) return false;
        RenderEvents ev;
        ev.frame = [](const FrameTimes&) {};
        ev.unshown = [] {};
        ev.status = [](const std::wstring& t) { std::cerr << "console_render: status: " << narrow(t) << std::endl; };
        ev.export_started = [] {};
        ev.export_done = [this](const ExportDone& d) {
            const std::lock_guard lk(mu);
            done = d;
        };
        ev.navigator = [](const NavImage&) {};
        ev.scope = [](const ScopeData&) {};
        ev.card = [](const CardImage&) {};
        ev.thumb = [](const ThumbImage&) {};
        rt = std::make_unique<RenderThread>(reinterpret_cast<uintptr_t>(hwnd), std::move(ev), false);
        rt->on_full_pixels = [this](JobKind k, std::span<const float>) {
            const std::lock_guard lk(mu);
            loaded = loaded || k == JobKind::Load;
        };
        if (!wait_for([&] { return rt->ready() || rt->finished(); }, 60) || !rt->ready()) return false;
        Job v;   // minimised: no job presents anything
        v.kind = JobKind::View;
        v.view.minimised = true;
        rt->post(std::move(v));
        return true;
    }
    bool stop() {
        rt->stop();
        const bool ended = wait_for([&] { return rt->finished(); }, 60);
        rt.reset();
        return DestroyWindow(hwnd) && ended;
    }
};

// The console program's render: 0 when the file is written
int render(const fs::path& photo, const fs::path& file) {
    Rig rig;
    if (!rig.start()) return 3;
    BatchItem item;
    item.photo = photo_ref(photo);
    item.settings = settings();
    item.path = file;
    BatchHooks hooks;
    hooks.post = [&](Job&& j) { rig.rt->post(std::move(j)); };
    hooks.drop = [&] { rig.rt->drop_batches(); };
    std::optional<BatchResult> r;
    {
        BatchRun run({item}, tiff16(), {}, nullptr, OutputGamut::Oklch, rig.rt->baked(), [&](const fs::path& p) { return p == item.photo.path; }, std::move(hooks));
        wait_for([&] { return (r = run.result()).has_value(); });
    }   // before the render thread
    const bool stopped = rig.stop();
    if (r)
        for (const BatchFailure& f : r->failed) std::cerr << "console_render: " << narrow(f.why) << std::endl;
    return !r || r->written != 1 ? 4 : !stopped ? 5 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() == 4 && args[1] == QStringLiteral("--render")) {
        std::promise<int> ended;
        std::thread tool([&] {
            int rc = 9;
            try {
                rc = render(args[2].toStdWString(), args[3].toStdWString());
            } catch (const std::exception& e) {
                std::cerr << "console_render: " << e.what() << std::endl;
            }
            std::cerr << "rendered" << std::endl;   // the parent closes stdin now
            ended.set_value(rc);
        });
        std::string line;
        while (std::getline(std::cin, line)) {}   // main waits here all the while, as the server's reader will
        tool.join();
        return ended.get_future().get();
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: test_console_render <photo> <scratch folder>\n");
        return 2;
    }
    if (!claim_selftest_lock()) {   // one OTARU GPU test at a time
        std::fprintf(stderr, "console_render: another OTARU self-test holds the lock\n");
        return 1;
    }
    const fs::path photo = args[1].toStdWString(), scratch = args[2].toStdWString();
    const fs::path file = normal_path(scratch / L"console_render.tif"), single = normal_path(scratch / L"console_render_single.tif");
    fs::create_directories(scratch);
    fs::remove(file);
    fs::remove(single);

    // the console program, its three pipes ours
    const Clock::time_point t = Clock::now();
    QProcess p;
    p.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--render"), args[1], QString::fromStdWString(file.wstring())});
    CHECK(p.waitForStarted());
    QByteArray err;
    while (!err.contains("rendered") && p.state() == QProcess::Running && Clock::now() - t < std::chrono::seconds(240)) {
        p.waitForReadyRead(200);
        err += p.readAllStandardError();
    }
    CHECK(err.contains("rendered"));   // else it hangs: the render waits for the read of stdin
    p.closeWriteChannel();
    if (!p.waitForFinished(60000)) {
        CHECK(!"the console program does not end after its stdin is closed");
        p.kill();
        p.waitForFinished();
    }
    err += p.readAllStandardError();
    const QByteArray out = p.readAllStandardOutput();
    std::cerr << err.toStdString();
    std::printf("console_render: %.1f s, exit code %d, %lld bytes on stdout, %lld on stderr\n", std::chrono::duration<double>(Clock::now() - t).count(),
                p.exitCode(), (long long)out.size(), (long long)err.size());
    CHECK(p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0);
    if (!out.isEmpty()) std::cerr << "on stdout: " << out.left(2000).toStdString() << std::endl;
    CHECK(out.isEmpty());

    // the same photo opened alone and exported, as batch_render's `single`
    Rig rig;
    const bool gpu = rig.start();
    CHECK(gpu);
    if (!gpu) return check_result();
    auto loaded = std::make_shared<LoadedPhoto>();
    loaded->path = photo;
    loaded->image = raw::decode_as_shot(photo);
    Job load;
    load.kind = JobKind::Load;
    load.generation = 1;
    load.settings = settings();
    load.photo = std::move(loaded);
    rig.rt->post(std::move(load));
    CHECK(wait_for([&] {
        const std::lock_guard lk(rig.mu);
        return rig.loaded;
    }));
    const ExportSettings es = tiff16();
    Job j;
    j.kind = JobKind::Export;
    j.generation = 1;
    j.settings = settings();
    j.export_space = es.space, j.resize = es.resize, j.keep_grain = es.keep_grain;
    j.format = es.format, j.bits = es.bits;
    j.export_path = single;
    rig.rt->post(std::move(j));
    CHECK(wait_for([&] {
        const std::lock_guard lk(rig.mu);
        return rig.done.has_value();
    }));
    CHECK(rig.done && rig.done->error.empty());
    CHECK(rig.stop());

    if (fs::exists(file) && fs::exists(single)) {
        unsigned w = 0, h = 0, sw = 0, sh = 0;
        const std::vector<uint16_t> a = read_tiff16(file, w, h), b = read_tiff16(single, sw, sh);
        std::printf("console_render: %ux%u, %s\n", w, h, a == b ? "the same codes" : "DIFFERS");
        CHECK(w > 1000 && h > 1000 && w == sw && h == sh && a == b);
    } else {
        CHECK(!"both files are written");
    }
    fs::remove(file);
    fs::remove(single);
    return check_result();
}
