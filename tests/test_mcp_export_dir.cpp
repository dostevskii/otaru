// mcp_export_dir (plan 33 task 3, R11, R13): which folder otaru-mcp may export into, on folders, a junction and an 8.3 name made in a QTemporaryDir; and
// the named mutex: waited for, cancelled, taken over from a holder that is gone. No window, no GPU.
#include <QTemporaryDir>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <thread>

#include "app/catalog.hpp"
#include "app/library.hpp"
#include "app/strings.hpp"
#include "mcp/render.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <QString>
#endif

using namespace otaru;
using namespace otaru::app;
using otaru::mcp::export_dir_problem;
using otaru::mcp::Turn;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

fs::path root;

bool junction(const fs::path& link, const fs::path& target) {
#ifdef _WIN32
    return _wsystem((L"mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" > nul").c_str()) == 0;
#else
    std::error_code ec;
    fs::create_directory_symlink(target, link, ec);
    return !ec;
#endif
}

std::wstring upper(std::wstring s) {
#ifdef _WIN32
    CharUpperBuffW(s.data(), DWORD(s.size()));
    return s;
#else
    return QString::fromStdWString(s).toUpper().toStdWString();
#endif
}

void test_folders() {
    const fs::path raw = root / L"Project" / L"RAW long name", exports = root / L"Project" / L"Export", catalog = root / L"My.otaru";
    for (const fs::path& d : {raw / L"sub", exports / L"new", root / L"RAW long name 2"}) fs::create_directories(d);
    std::ofstream(raw / L"a.ARW") << "x";
    std::ofstream(root / L"file.txt") << "x";
    const std::unique_ptr<Catalog> c = Catalog::open(catalog, true);
    c->add_photos({photo_ref(raw / L"a.ARW"), {root / L"not there" / L"b.ARW", 1, 2, 0}, {here(L"Q:\\unplugged\\c.ARW"), 1, 2, 0}});

    const auto ok = [&](const fs::path& d) {
        const auto why = export_dir_problem(d, *c);
        if (why) std::printf("refused: %s: %s\n", narrow(d.wstring()).c_str(), why->c_str());
        CHECK(!why);
    };
    const auto refused = [&](const fs::path& d, const char* says) {
        const auto why = export_dir_problem(d, *c);
        if (!why || why->find(says) == std::string::npos) std::printf("%s: %s\n", narrow(d.wstring()).c_str(), why ? why->c_str() : "allowed");
        CHECK(why && why->find(says) != std::string::npos);
        CHECK(!why || (why->find('\\') == std::string::npos && why->find(':') == std::string::npos));   // R6: no path in it
    };
    ok(exports);
    ok(exports / L"new");
    ok(exports / L"");   // a separator at the end
    ok(root / L"Project");             // above the originals' folder
    ok(root / L"RAW long name 2");     // its name only begins as another's
    refused(L"", "full path");
    refused(L"Export", "full path");
    refused(L"C:Export", "full path");
    refused(L"\\Export", "full path");
#ifdef _WIN32
    refused(L"\\\\localhost\\c$", "network");
    refused(L"\\\\?\\" + exports.wstring(), "network");
#endif
    refused(root / L"missing", "not there");
    refused(root / L"not there", "not there");
    refused(here(L"Q:\\unplugged"), "not there");
    refused(root / L"file.txt", "not a folder");
    refused(catalog, "catalog");
    refused(catalog / L"library", "catalog");
    refused(raw, "original");
    refused(raw / L"sub", "original");
    refused(upper(raw.wstring()), "original");
    refused(upper(catalog.wstring()), "catalog");
    refused(exports / L".." / L"RAW long name", "original");
    refused(exports / L"." / L"new" / L".." / L".." / L"raw LONG name" / L"sub", "original");

    CHECK(junction(root / L"link", raw));
    refused(root / L"link", "original");
    refused(root / L"link" / L"sub", "original");
    CHECK(junction(root / L"link2", catalog));
    refused(root / L"link2", "catalog");
    CHECK(junction(root / L"link3", exports));
    ok(root / L"link3");

    // the other way round: the catalog knows its photo by a junction's path
    const std::unique_ptr<Catalog> by_link = Catalog::open(root / L"Link.otaru", true);
    by_link->add_photos({photo_ref(root / L"link" / L"a.ARW")});
    CHECK(export_dir_problem(raw, *by_link).has_value());
    CHECK(!export_dir_problem(exports, *by_link).has_value());

#ifdef _WIN32
    wchar_t sh[MAX_PATH];
    const DWORD n = GetShortPathNameW(raw.c_str(), sh, MAX_PATH);
    if (n && n < MAX_PATH && fold_case(sh) != fold_case(raw.wstring())) refused(sh, "original");
    else std::printf("8.3 names are off here: not tested\n");

    for (const wchar_t* link : {L"link", L"link2", L"link3"}) CHECK(RemoveDirectoryW((root / link).c_str()));   // the links alone, before the folder's clean-up walks them
#else
    for (const wchar_t* link : {L"link", L"link2", L"link3"}) CHECK(fs::remove(root / link));
#endif

    // a photo that comes into the folder later: the next look sees it
    std::ofstream(exports / L"b.ARW") << "x";
    c->add_photos({photo_ref(exports / L"b.ARW")});
    refused(exports, "original");
    refused(exports / L"new", "original");
}

void test_turn() {
    std::atomic<bool> no{false}, cancelled{false};
    std::promise<void> held, let_go;
    std::thread holder([&] {
        const Turn t(no);
        held.set_value();
        let_go.get_future().wait();
    });
    held.get_future().wait();
    std::atomic<bool> refused{false}, came{false};
    std::thread waits([&] {
        try {
            const Turn t(cancelled);
        } catch (const mcp::Refusal&) { refused = true; }
    });
    std::thread patient([&] {
        const Turn t(no);
        came = true;
    });
    std::this_thread::sleep_for(200ms);
    CHECK(!refused && !came);
    const auto t0 = std::chrono::steady_clock::now();
    cancelled = true;
    waits.join();
    CHECK(refused && std::chrono::steady_clock::now() - t0 < 500ms && !came);
    let_go.set_value();
    holder.join();
    patient.join();
    CHECK(came);

#ifdef _WIN32   // a Mac's lock is the process's: it ends with a killed server, not with a thread
    // a thread that ends holding the mutex leaves it abandoned, as a killed server does
    std::thread([&] { new Turn(no); }).join();
    const Turn after(no);
#endif
}

}  // namespace

int main() {
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    root = normal_path(tmp.path().toStdWString());
    test_folders();
    test_turn();
    return check_result();
}
