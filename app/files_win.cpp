// Files and folders on Windows: files.hpp, and the functions of library.hpp that depend on the system.
#include "app/files.hpp"
#include "app/library.hpp"

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <string_view>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <nmmintrin.h>   // _mm_crc32_u64 (SSE4.2)

namespace otaru::app {

namespace fs = std::filesystem;

namespace {
// The length of \\server\share in p's text (either slash); 0 for any other path, a device path too.
size_t share_length(const std::wstring& s) {
    const auto sep = [](wchar_t c) { return c == L'\\' || c == L'/'; };
    if (s.size() < 5 || !sep(s[0]) || !sep(s[1]) || sep(s[2]) || s[2] == L'?' || s[2] == L'.') return 0;
    const size_t server = s.find_first_of(L"\\/", 2);
    if (server == std::wstring::npos || server + 1 >= s.size() || sep(s[server + 1])) return 0;
    return std::min(s.find_first_of(L"\\/", server + 1), s.size());
}
}  // namespace

fs::path disk_root(const fs::path& p) {
    const size_t n = share_length(wide(p));
    return n ? fs::path(wide(p).substr(0, n) + L"\\").make_preferred() : p.root_path();
}

std::wstring network_place(const fs::path& p) {
    if (!network_path(p)) return {};
    return share_length(wide(p)) ? root_text(p) : wide(p.parent_path());
}

std::optional<uint64_t> free_bytes(const fs::path& folder) {
    ULARGE_INTEGER n{};
    const std::wstring at = wide(folder) + L"\\";   // a share path must end in one
    if (!GetDiskFreeSpaceExW(at.c_str(), &n, nullptr, nullptr)) return std::nullopt;
    return n.QuadPart;
}

fs::path normal_path(const fs::path& p) {
    if (const size_t n = share_length(wide(p))) {   // libstdc++ knows no \\server root: absolute() would put the path on this drive
        const fs::path below = fs::path(L"\\" + wide(p).substr(n)).lexically_normal().make_preferred();   // rooted: ".." stops at the share
        const std::wstring share = wide(fs::path(wide(p).substr(0, n)).make_preferred());
        return below.has_relative_path() ? share + wide(below) : share;
    }
    std::wstring s = wide(fs::absolute(p).lexically_normal().make_preferred());
    if (s.size() > 1 && s[1] == L':') s[0] = wchar_t(std::towupper(s[0]));
    return s;
}

std::wstring real_folder(const fs::path& p) {
    const HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::wstring s(32768, L'\0');
    s.resize(std::min<size_t>(GetFinalPathNameByHandleW(h, s.data(), DWORD(s.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_NT), s.size()));
    CloseHandle(h);
    while (s.ends_with(L'\\')) s.pop_back();
    return fold_case(std::move(s));
}

fs::path long_path(const fs::path& p) {
    std::wstring s(32768, L'\0');
    const DWORD got = GetLongPathNameW(p.c_str(), s.data(), DWORD(s.size()));
    return got > 0 && got < s.size() ? fs::path(s.substr(0, got)) : fs::path();
}

// SSE4.2's CRC32 instruction is CRC-32C; Windows 11 24H2 needs SSE4.2, so there is no other path.
__attribute__((target("sse4.2"))) uint32_t crc32c(std::span<const std::byte> bytes, uint32_t crc) {
    const std::byte* p = bytes.data();
    size_t n = bytes.size();
    uint64_t c = uint32_t(~crc);
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t v;
        std::memcpy(&v, p, 8);
        c = _mm_crc32_u64(c, v);
    }
    auto c32 = uint32_t(c);
    for (; n > 0; ++p, --n) c32 = _mm_crc32_u8(c32, uint8_t(*p));
    return ~c32;
}

// QSaveFile keeps only the system's text for the error (GetLastError is long overwritten).
bool in_use(const fs::path& file, const QString& why, bool at_commit) {
    if (why == qt_error_string(ERROR_SHARING_VIOLATION) || why == qt_error_string(ERROR_LOCK_VIOLATION)) return true;
    // QSaveFile's own look at the file before it opens anything: read-only, or a file taken away on a network share while a reader still holds it
    if (why.endsWith(QLatin1String("is not writable"))) {
        const DWORD a = GetFileAttributesW(file.c_str());
        return a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_READONLY);
    }
    // "Access denied" at open is the folder's rights. At commit it is a reader or the file's rights: asked for with every sharing allowed, DELETE (what a
    // rename over it needs) is denied again only when the rights are missing.
    if (!at_commit || why != qt_error_string(ERROR_ACCESS_DENIED)) return false;
    // ponytail: a path past MAX_PATH cannot be opened here, so it is not waited for (the failure of before); the \\?\ form if one ever matters
    const HANDLE h = CreateFileW(file.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(h);
    return true;
}

bool read_passes(const QString& why) {   // the last: there by now
    return why == qt_error_string(ERROR_SHARING_VIOLATION) || why == qt_error_string(ERROR_FILE_NOT_FOUND);
}

bool being_saved(const fs::path& file) {
    WIN32_FIND_DATAW d;
    const HANDLE h = FindFirstFileW((file.wstring() + L".*").c_str(), &d);   // ponytail: nothing past MAX_PATH, as in in_use
    if (h == INVALID_HANDLE_VALUE) return false;
    const size_t name = file.filename().wstring().size();
    bool found = false;
    do found = std::wstring_view(d.cFileName).size() > name;   // Windows matches "<name>.*" with the name alone too
    while (!found && FindNextFileW(h, &d));
    FindClose(h);
    return found;
}

void* hold_name(const std::wstring& name) {
    // The mutex is only looked at for its being there: a name that is taken means another program holds it, and it ends with that process
    const HANDLE m = CreateMutexW(nullptr, FALSE, (L"Global\\" + name).c_str());
    if (!m || GetLastError() != ERROR_ALREADY_EXISTS) return m;
    CloseHandle(m);
    return nullptr;
}

void release_name(void* held) { CloseHandle(held); }

}  // namespace otaru::app
