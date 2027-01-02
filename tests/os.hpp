#pragma once
// What the tests ask of the system, where Windows and the Mac differ.
#include <filesystem>
#include <string>
#ifdef _WIN32
#include <fstream>
#else
#include <cctype>
#endif

// The tests' paths are written as Windows ones, "C:\a\b". here() gives them as this system writes an absolute path: unchanged on Windows,
// "/C/a/b" on a Mac (the drive letter a capital, as normal_path makes it on Windows). In a text that holds such paths (JSON, its \\ too) only the paths change.
template <class C>
std::basic_string<C> here_text(std::basic_string<C> text) {
#ifndef _WIN32
    std::basic_string<C> out;
    size_t done = 0;
    for (size_t i = 0; i + 2 < text.size(); ++i) {
        const C d = text[i];
        if (!((d >= C('A') && d <= C('Z')) || (d >= C('a') && d <= C('z'))) || text[i + 1] != C(':') || (text[i + 2] != C('\\') && text[i + 2] != C('/')))
            continue;
        if (i > 0 && text[i - 1] >= 0 && text[i - 1] < 128 && std::isalnum(int(text[i - 1]))) continue;
        out.append(text, done, i - done);
        out += C('/');
        out += C(std::toupper(int(d)));
        size_t k = i + 2;   // the path goes on to the end of its JSON string or line
        for (; k < text.size() && text[k] != C('"') && text[k] != C('\n'); ++k)
            if (text[k] != C('\\') && text[k] != C('/')) out += text[k];
            else if (out.back() != C('/')) out += C('/');
        done = k;
        i = k - 1;
    }
    out.append(text, done, text.size() - done);
    return out;
#else
    return text;
#endif
}
inline std::string here(const std::string& text) { return here_text(text); }
inline std::wstring here(const std::wstring& text) { return here_text(text); }

// While it lives, a save cannot replace `file`: on Windows a reader holds it open without delete sharing; on a Mac its folder takes no new file.
struct NoReplace {
#ifdef _WIN32
    std::ifstream hold;
    explicit NoReplace(const std::filesystem::path& file) : hold(file, std::ios::binary) {}
#else
    std::filesystem::path dir;
    explicit NoReplace(const std::filesystem::path& file) : dir(file.parent_path()) {
        std::filesystem::permissions(dir, std::filesystem::perms::owner_write, std::filesystem::perm_options::remove);
    }
    ~NoReplace() { std::filesystem::permissions(dir, std::filesystem::perms::owner_write, std::filesystem::perm_options::add); }
#endif
};
