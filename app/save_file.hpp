#pragma once
// The one way the app writes its own files (plan 33 task 0), and reads those another program may be saving (task 1). Qt Core; any thread; no lock of its own.
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace otaru::app {

// How long a save waits, in all, for a program that has the file open. Backup, antivirus and sync programs (and OTARU's own read-only helper) hold a
// small file for milliseconds; most saves are made on the UI thread, where a longer wait would look like a hang. It is also well under the 2 s another
// window waits for a record's lock (edits.cpp kLockWaitMs), which is held meanwhile.
inline constexpr std::chrono::milliseconds kSavePatience{500};

struct Saved {
    enum class Failed { No, Write, Commit } failed = Failed::No;   // Write: the temp file could not be made or written
    std::string why;                                              // never empty after a failure
    std::chrono::milliseconds waited{0};                          // since the first try that failed; more than `patience` by one try at most
    bool ok() const { return failed == Failed::No; }
};

// QSaveFile: `text` into a temp file beside `file` (<name>.XXXXXX), renamed over it at commit, so a crash leaves the old file or the new one, never half
// of one, and a failure leaves the old one and no temp file. Windows refuses that rename while another program has `file` open (error 5, or 32), however
// it shares it: then, and only then, the whole write is tried again after a short wait, for up to `patience` (0: one try). A read-only file, no rights, a
// missing folder and a full disk are no reader's doing and fail at once.
Saved save_file(const std::filesystem::path& file, const std::string& text, std::chrono::milliseconds patience = kSavePatience);

// The whole of `file`, let go at once. While another program's save renames over the file, Windows refuses a reader ("in use", error 32: QSaveFile holds the
// new file alone until it is closed) or shows no file at all for some ms. Then, and only then, it is opened again until `patience` is over: a missing file
// is waited for only while a save's temp or lock file is beside it. nullopt: `why` is empty when there is no such file, else it says why.
std::optional<std::string> read_file(const std::filesystem::path& file, std::string& why, std::chrono::milliseconds patience = kSavePatience);

// `text` itself, or "" (which no parser takes) when its lists and objects are nested more than 64 deep: OTARU writes none deeper than ten or so, and
// copying or writing a JSON value recurses, so a file somebody sent could end the program. For every JSON file of a catalog.
std::string_view shallow_json(std::string_view text);

}  // namespace otaru::app
