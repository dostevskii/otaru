#pragma once
// A file that is there but cannot be opened while this lives: on Windows held open with no sharing (a backup client, an AV scan); on a Mac
// without the right to read it.
#include <filesystem>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

struct Held {
#ifdef _WIN32
    HANDLE h;
    explicit Held(const std::filesystem::path& f) : h(CreateFileW(f.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)) {}
    ~Held() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    bool held() const { return h != INVALID_HANDLE_VALUE; }
#else
    std::filesystem::path file;
    explicit Held(const std::filesystem::path& f) : file(f) {
        std::filesystem::permissions(file, std::filesystem::perms::none);
    }
    ~Held() { std::filesystem::permissions(file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write); }
    bool held() const { return access(file.c_str(), R_OK) != 0; }
#endif
};
