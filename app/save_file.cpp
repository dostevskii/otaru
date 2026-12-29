#include "app/save_file.hpp"

#include <windows.h>

#include <QFile>
#include <QSaveFile>
#include <QString>

#include <algorithm>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

// The failure `out` has is another program's handle on `file`. QSaveFile keeps only the system's text for the error (GetLastError is long overwritten).
bool in_use(const fs::path& file, const QSaveFile& out, Saved::Failed at) {
    const QString why = out.errorString();
    if (why == qt_error_string(ERROR_SHARING_VIOLATION) || why == qt_error_string(ERROR_LOCK_VIOLATION)) return true;
    // "Access denied" at open is the folder's rights. At commit it is a reader or the file's rights: asked for with every sharing allowed, DELETE (what a
    // rename over it needs) is denied again only when the rights are missing.
    if (at != Saved::Failed::Commit || why != qt_error_string(ERROR_ACCESS_DENIED)) return false;
    // ponytail: a path past MAX_PATH cannot be opened here, so it is not waited for (the failure of before); the \\?\ form if one ever matters
    const HANDLE h = CreateFileW(file.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(h);
    return true;
}

// "<name>.XXXXXX" (a save's temp file) or "<name>.lock" (a record's, held while it is written) beside `file`: a save of it is under way.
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

}  // namespace

Saved save_file(const fs::path& file, const std::string& text, std::chrono::milliseconds patience) {
    using Clock = std::chrono::steady_clock;
    using std::chrono::milliseconds;
    std::optional<Clock::time_point> first;   // the first try that failed
    for (milliseconds wait{1};; wait = std::min(wait * 2, milliseconds(16))) {
        Saved s;
        QSaveFile out(QString::fromStdWString(file.wstring()));
        if (!out.open(QIODevice::WriteOnly) || out.write(text.data(), qint64(text.size())) != qint64(text.size())) {
            s.failed = Saved::Failed::Write;
        } else if (out.commit()) {
            return s;
        } else {
            s.failed = Saved::Failed::Commit;
        }
        s.why = out.errorString().toStdString();
        if (s.why.empty()) s.why = "cannot write";
        const Clock::time_point now = Clock::now();
        if (!first) first = now;
        s.waited = std::chrono::duration_cast<milliseconds>(now - *first);
        if (s.waited + wait > patience || !in_use(file, out, s.failed)) return s;   // ~QSaveFile drops the temp file of a failed write
        std::this_thread::sleep_for(wait);
    }
}

std::optional<std::string> read_file(const fs::path& file, std::string& why, std::chrono::milliseconds patience) {
    why.clear();
    QFile in(QString::fromStdWString(file.wstring()));
    const auto end = std::chrono::steady_clock::now() + patience;
    for (bool looked_again = false; !in.open(QIODevice::ReadOnly);) {
        const QString e = in.errorString();
        const bool gone = !in.exists();
        const bool passing = gone ? being_saved(file) : e == qt_error_string(ERROR_SHARING_VIOLATION) || e == qt_error_string(ERROR_FILE_NOT_FOUND);   // the last: there by now
        if (passing && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        if (gone && !std::exchange(looked_again, true)) continue;   // the save may have ended between the two looks
        if (!gone) why = "cannot be opened: " + e.toStdString();
        return std::nullopt;
    }
    const QByteArray bytes = in.readAll();
    if (in.error() != QFileDevice::NoError) {
        why = "cannot be read: " + in.errorString().toStdString();
        return std::nullopt;
    }
    return bytes.toStdString();
}

std::string_view shallow_json(std::string_view text) {
    int depth = 0;
    bool quoted = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '\\') ++i;
            else if (c == '"') quoted = false;
        } else if (c == '"') quoted = true;
        else if (c == '[' || c == '{') {
            if (++depth > 64) return {};
        } else if (c == ']' || c == '}') --depth;
    }
    return text;
}

}  // namespace otaru::app
