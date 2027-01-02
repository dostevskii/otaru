#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace otaru {

inline constexpr bool kMac =
#ifdef __APPLE__
    true;
#else
    false;
#endif
inline constexpr wchar_t kSlash = wchar_t(std::filesystem::path::preferred_separator);   // '\\' on Windows

// Folder containing the running executable.
std::filesystem::path exe_dir();

// The folder of data, shaders, fonts and licenses: exe_dir(); in a Mac's OTARU.app Contents/Resources (code signing allows only programs beside
// the program).
std::filesystem::path resource_dir();

// resource_dir() / "data" / "spektrafilm"
std::filesystem::path data_dir();

// UTF-8 of any Windows text, a file name's too (p.native()). Never throws on it: an unpaired surrogate (NTFS names may hold one) becomes
// U+FFFD. path::u8string() throws there, and QString::toUtf8() drops it (Qt 6.11.3), which gives "a\xD800.ARW" the text of a real "a.ARW".
std::string utf8_of(std::wstring_view text);
// macOS: p.native() is UTF-8 already
inline std::string utf8_of(std::string_view text) { return std::string(text); }

// A path's text as wide characters: on Windows the path's own (no copy), on macOS made from its UTF-8 (a view of it must not outlive the expression).
inline const std::wstring& wide(const std::basic_string<wchar_t>& native, const std::filesystem::path&) { return native; }
inline std::wstring wide(const std::string&, const std::filesystem::path& p) { return p.wstring(); }
inline decltype(auto) wide(const std::filesystem::path& p) { return wide(p.native(), p); }

}  // namespace otaru
