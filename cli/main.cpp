#include "cli/cli.hpp"

#include <windows.h>
#include <shellapi.h>

#include <iostream>
#include <string>
#include <vector>

static std::string to_utf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    s.pop_back();
    return s;
}

int main() {
    const UINT old_cp = GetConsoleOutputCP();
    SetConsoleOutputCP(CP_UTF8);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        SetConsoleOutputCP(old_cp);
        return 1;
    }
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(to_utf8(argv[i]));
    LocalFree(argv);
    const int rc = otaru::cli::run(args, std::cout, std::cerr);
    SetConsoleOutputCP(old_cp);
    return rc;
}
