#include "mcp/render.hpp"

#include <algorithm>
#include <chrono>
#include <future>
#include <iostream>
#include <set>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

#include "app/library.hpp"
#include "app/render_thread.hpp"
#include "app/strings.hpp"

#include <windows.h>

namespace otaru::mcp {

namespace fs = std::filesystem;
using namespace app;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// ---- R11: the export folder

namespace {

std::wstring plain_text(const fs::path& p) {   // as written, without a look at the disk
    std::wstring s = fold_case(normal_path(p).wstring());
    while (s.ends_with(L'\\')) s.pop_back();
    return s;
}

bool in_folder(const std::wstring& what, const std::wstring& folder) {   // the folder itself, or inside it
    return !folder.empty() && what.starts_with(folder) && (what.size() == folder.size() || what[folder.size()] == L'\\');
}

}  // namespace

std::optional<std::string> export_dir_problem(const fs::path& dir, const Catalog& catalog) {
    if (network_path(dir)) return "the export folder is a network folder, which OTARU cannot use";   // before any look at it
    if (!dir.is_absolute()) return "the export folder must be given with its full path";
    std::error_code ec;
    if (!fs::exists(dir, ec)) return "the export folder is not there; its drive may be disconnected";
    if (!fs::is_directory(dir, ec)) return "the export folder is not a folder";
    const std::wstring real = real_folder(dir), text = plain_text(dir);
    if (real.empty()) return "the export folder cannot be opened";
    if (real.starts_with(fold_case(L"\\Device\\Mup\\"))) return "the export folder is a network folder, which OTARU cannot use";   // a mapped drive, a link
    const auto inside = [&](const fs::path& folder) { return in_folder(text, plain_text(folder)) || in_folder(real, real_folder(folder)); };
    if (inside(catalog.dir())) return "the export folder is inside the catalog's own folder; choose another one";
    std::set<fs::path> folders;
    for (const PhotoRef& p : catalog.photos()) folders.insert(p.path.parent_path());
    for (const fs::path& f : folders)
        if (!network_path(f) && inside(f)) return "the export folder holds original photos, or is inside a folder that does; choose another one";
    return std::nullopt;
}

// ---- R13: one server renders at a time

Turn::Turn(const std::atomic<bool>& cancelled) : mutex_(CreateMutexW(nullptr, FALSE, L"Local\\OTARU-mcp-render")) {
    if (!mutex_) throw std::system_error(int(GetLastError()), std::system_category(), "CreateMutex");
    for (;;) {
        if (cancelled) break;
        const DWORD r = WaitForSingleObject(mutex_, 50);
        if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED) return;   // abandoned: its holder was killed. What it guards is the GPU's load, nothing half written
        if (r == WAIT_FAILED) {
            const std::system_error e(int(GetLastError()), std::system_category(), "WaitForSingleObject");
            CloseHandle(mutex_);
            throw e;
        }
    }
    CloseHandle(mutex_);
    throw Refusal("cancelled");
}

Turn::~Turn() {
    ReleaseMutex(mutex_);
    CloseHandle(mutex_);
}

// ---- the hidden window and the render thread

namespace {
constexpr UINT kEnd = WM_APP + 1;

LRESULT CALLBACK window_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_CLOSE: return 0;   // another program's (taskkill without /F): stdin's end ends the server
        case kEnd: DestroyWindow(h); return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        default: return DefWindowProcW(h, m, w, l);
    }
}
}  // namespace

// The window lives on a thread of its own that does nothing but take messages: a window whose thread waits elsewhere makes every program that sends to all
// windows wait too, and this one stays for as long as the AI program runs.
struct Renderer::Host {
    HWND hwnd = nullptr;
    std::thread window;
    std::unique_ptr<RenderThread> rt;

    Host() {
        const auto made = std::make_shared<std::promise<HWND>>();   // shared: the thread may still be inside set_value when this end has the answer
        window = std::thread([made] {
            WNDCLASSW wc{};
            wc.lpfnWndProc = window_proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"otaru_mcp_render";
            RegisterClassW(&wc);   // fails when it is there from an earlier Host: the same class
            const HWND h = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"OTARU MCP", WS_OVERLAPPEDWINDOW, 0, 0, 800, 600, nullptr,
                                           nullptr, wc.hInstance, nullptr);
            made->set_value(h);
            MSG msg;
            while (h && GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
        });
        hwnd = made->get_future().get();
        try {
            if (!hwnd) throw std::runtime_error("the render window could not be made");
            RenderEvents ev;   // nothing is shown
            ev.frame = [](const FrameTimes&) {};
            ev.unshown = [] {};
            ev.status = [](const std::wstring& t) { std::cerr << "otaru-mcp: " + narrow(t) + "\n" << std::flush; };
            ev.export_started = [] {};
            ev.export_done = [](const ExportDone&) {};
            ev.navigator = [](const NavImage&) {};
            ev.scope = [](const ScopeData&) {};
            ev.card = [](const CardImage&) {};
            ev.thumb = [](const ThumbImage&) {};
            rt = std::make_unique<RenderThread>(reinterpret_cast<uintptr_t>(hwnd), std::move(ev), false);
            Job v;   // minimised: no job presents anything
            v.kind = JobKind::View;
            v.view.minimised = true;
            rt->post(std::move(v));
        } catch (...) {
            end_window();
            throw;
        }
    }
    ~Host() {
        rt.reset();   // before the window, whose thread takes messages all the while
        end_window();
    }
    void end_window() {
        if (hwnd) PostMessageW(hwnd, kEnd, 0, 0);
        window.join();
    }
};

Renderer::Renderer() = default;
Renderer::~Renderer() = default;

BatchResult Renderer::run(std::vector<BatchItem> items, const ExportSettings& es, OutputGamut gamut, std::function<bool(const fs::path&)> is_original,
                          BatchHooks hooks, std::function<void(const Job&)> rendering, ToolContext& context) {
    if (!host_) host_ = std::make_unique<Host>();
    RenderThread& rt = *host_->rt;
    const Clock::time_point give_up = Clock::now() + 60s;
    while (!rt.ready()) {
        if (context.cancelled) throw Refusal("cancelled");
        if (rt.finished() || Clock::now() > give_up) {   // the next call starts afresh
            host_.reset();
            throw Refusal("the graphics card could not be used; close other programs that use it and try again");
        }
        std::this_thread::sleep_for(10ms);
    }
    hooks.post = [&rt, rendering = std::move(rendering)](Job&& j) {
        if (rendering) rendering(j);
        rt.post(std::move(j));
    };
    hooks.drop = [&rt] { rt.drop_batches(); };
    std::optional<BatchResult> r;
    {
        BatchRun run(std::move(items), es, {}, nullptr, gamut, rt.baked(), std::move(is_original), std::move(hooks));
        Clock::time_point next = Clock::now() + 1s;
        while (!(r = run.result())) {
            if (context.cancelled) run.cancel();
            if (Clock::now() >= next) {
                const BatchProgress p = run.progress();
                context.progress(double(p.done), double(p.total));
                next = Clock::now() + 1s;
            }
            std::this_thread::sleep_for(10ms);
        }
    }
    if (r->stop == BatchStop::GpuEnded) host_.reset();
    if (context.cancelled) throw Refusal("cancelled");
    return std::move(*r);
}

}  // namespace otaru::mcp
