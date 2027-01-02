#include "engine/paths.hpp"

namespace otaru {

std::filesystem::path resource_dir() {
    const std::filesystem::path dir = exe_dir(), in_app = dir.parent_path() / "Resources";
    std::error_code ec;
    return kMac && std::filesystem::is_directory(in_app / "data", ec) ? in_app : dir;
}

std::filesystem::path data_dir() { return resource_dir() / "data" / "spektrafilm"; }

}  // namespace otaru
