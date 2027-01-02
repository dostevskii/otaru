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

#include "mcp/system.hpp"

namespace otaru::mcp {

namespace fs = std::filesystem;
using namespace app;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// ---- R11: the export folder

namespace {

std::wstring plain_text(const fs::path& p) {   // as written, without a look at the disk
    std::wstring s = fold_case(normal_path(p).wstring());
    while (s.size() > 1 && s.ends_with(kSlash)) s.pop_back();
    return s;
}

bool in_folder(const std::wstring& what, const std::wstring& folder) {   // the folder itself, or inside it
    return !folder.empty() && what.starts_with(folder) && (what.size() == folder.size() || what[folder.size()] == kSlash);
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

Turn::Turn(const std::atomic<bool>& cancelled) : held_(take_turn(cancelled)) {
    if (!held_) throw Refusal("cancelled");
}

Turn::~Turn() { end_turn(held_); }

// ---- the hidden window and the render thread

struct Renderer::Host {
    HiddenWindow window;   // outlives rt
    std::unique_ptr<RenderThread> rt;

    Host() {
        if (!window.native) throw std::runtime_error("the render window could not be made");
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
        rt = std::make_unique<RenderThread>(window.native, std::move(ev), false);
        Job v;   // minimised: no job presents anything
        v.kind = JobKind::View;
        v.view.minimised = true;
        rt->post(std::move(v));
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
