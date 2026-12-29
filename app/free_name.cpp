#include <stdexcept>
#include <string>
#include <system_error>

#include "app/import_copy.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

// Its own file (plan 30 task 1, fix round 1): the importer and the exporter name a file the same way, and a static library pulls in a whole object file,
// so this cannot sit next to copy_verified (import_copy.cpp) without dragging the platform library into every tool that links otaru_app_core.
fs::path free_name(const fs::path& wanted, const std::function<bool(const fs::path&)>& taken) {
    const auto free = [&](const fs::path& p) {
        std::error_code ec;
        return !fs::exists(p, ec) && !(taken && taken(p));
    };
    if (free(wanted)) return wanted;
    const std::wstring stem = wanted.stem().wstring(), ext = wanted.extension().wstring();
    for (int n = 2; n <= kFreeNameMax; ++n) {
        const fs::path p = wanted.parent_path() / (stem + L"-" + std::to_wstring(n) + ext);
        if (free(p)) return p;
    }
    throw std::runtime_error("no free name up to -" + std::to_string(kFreeNameMax));
}

}  // namespace otaru::app
