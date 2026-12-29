#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace otaru {

// Folder containing the running executable.
std::filesystem::path exe_dir();

// exe_dir() / "data" / "spektrafilm"
std::filesystem::path data_dir();

// UTF-8 of any Windows text, a file name's too (p.native()). Never throws on it: an unpaired surrogate (NTFS names may hold one) becomes
// U+FFFD. path::u8string() throws there, and QString::toUtf8() drops it (Qt 6.11.3), which gives "a\xD800.ARW" the text of a real "a.ARW".
std::string utf8_of(std::wstring_view text);

}  // namespace otaru
