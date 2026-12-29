#pragma once
// otaru-mcp's pictures (plan 33 task 3): the app's own batch run (BatchRun, RenderThread) on a window that is never shown, one server at a time (R13),
// and the rule for the one folder it may write into (R11).
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/batch_run.hpp"
#include "app/catalog.hpp"
#include "mcp/tools.hpp"

namespace otaru::mcp {

// R11: why nothing may be exported into `dir`, in a sentence without a path; nullopt: it may. A full path of a folder that is there, on this PC, not the
// catalog's folder nor one that holds an original directly, nor inside one of those. The folders are compared as Windows itself resolves them, so a
// junction, "..", an 8.3 name and upper or lower case are seen through. It looks at the disk each time: ask right before each export.
std::optional<std::string> export_dir_problem(const std::filesystem::path& dir, const app::Catalog& catalog);

// R13: the right to render, held by one otaru-mcp.exe at a time. The constructor waits for it and throws Refusal when `cancelled` comes first. A server
// that was killed while it held it does not keep it. Made and destroyed on one thread.
class Turn {
public:
    explicit Turn(const std::atomic<bool>& cancelled);
    ~Turn();
    Turn(const Turn&) = delete;
    Turn& operator=(const Turn&) = delete;

private:
    void* mutex_;
};

// The hidden window and the render thread, made by the first run() and kept.
class Renderer {
public:
    Renderer();
    ~Renderer();
    // A BatchRun, waited for; hold a Turn. hooks: decode and info may be set; post and drop are set here, rendering is asked with each job first (a decoder's
    // thread). Refusal when the graphics card cannot be used, or when context.cancelled is set: every worker of the run has ended by then.
    app::BatchResult run(std::vector<app::BatchItem> items, const app::ExportSettings& es, OutputGamut gamut,
                         std::function<bool(const std::filesystem::path&)> is_original, app::BatchHooks hooks, std::function<void(const app::Job&)> rendering,
                         ToolContext& context);

private:
    struct Host;
    std::unique_ptr<Host> host_;
};

}  // namespace otaru::mcp
