#include "engine/paths.hpp"

#include <mach-o/dyld.h>

#include <cstdint>

namespace otaru {

std::filesystem::path exe_dir() {
    uint32_t n = 0;
    _NSGetExecutablePath(nullptr, &n);   // gives the size, the final 0 included
    std::string buf(n, '\0');
    if (_NSGetExecutablePath(buf.data(), &n) != 0) return {};
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::canonical(buf.c_str(), ec);
    return ec ? std::filesystem::path() : p.parent_path();
}

std::string utf8_of(std::wstring_view text) {   // wchar_t is UTF-32 here
    std::string s;
    for (const wchar_t w : text) {
        uint32_t c = uint32_t(w);
        if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) c = 0xFFFD;
        if (c < 0x80) {
            s += char(c);
            continue;
        }
        const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
        s += char(((0xFF00 >> (more + 1)) & 0xFF) | (c >> (6 * more)));   // 0xC0, 0xE0, 0xF0
        for (int k = more - 1; k >= 0; --k) s += char(0x80 | ((c >> (6 * k)) & 0x3F));
    }
    return s;
}

}  // namespace otaru
