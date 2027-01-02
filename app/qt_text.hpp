#pragma once
// Small text helpers of the app's non-window files: a path as a QString, a name without the spaces around it, a name to compare without case.
#include <QString>

#include <cwctype>
#include <filesystem>
#include <string>
#include <string_view>

namespace otaru::app {

inline QString qpath(const std::filesystem::path& p) { return QString::fromStdWString(p.wstring()); }

inline std::wstring trimmed(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::iswspace(wint_t(s[a]))) ++a;
    while (b > a && std::iswspace(wint_t(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

inline QString folded(std::wstring_view s) { return QString::fromWCharArray(s.data(), qsizetype(s.size())).toCaseFolded(); }

}  // namespace otaru::app
