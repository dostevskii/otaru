// app_data_guard: the self-tests' --data-dir guard (plan 9 task 4 fix round 1, P9-R16, pre-flight F1). No window.
// argv[1]: a folder under the build tree; the test makes its files, folders and junctions (cmd's mklink /J) there and
// deletes only those, by exact name, never recursively (a junction is removed as itself, its target untouched).
#include <QCoreApplication>
#include <QDir>
#include <QProcess>
#include <QString>
#include <QStringList>

#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "app/app_config.hpp"
#include "app/data_guard.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

std::vector<fs::path> made;   // in the order made; removed newest first

fs::path dir(const fs::path& p) {
    fs::create_directories(p);
    made.push_back(p);
    return p;
}

fs::path file(const fs::path& p) {
    std::ofstream(p, std::ios::binary) << "test\n";
    made.push_back(p);
    return p;
}

QString native(const fs::path& p) { return QDir::toNativeSeparators(QString::fromStdWString(p.wstring())); }

// A junction at link to target (both under the scratch folder).
bool junction(const fs::path& link, const fs::path& target) {
    made.push_back(link);
#ifdef _WIN32
    return QProcess::execute(QStringLiteral("cmd.exe"),
                             {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), native(link),
                              native(target)}) == 0;
#else
    std::error_code ec;
    fs::create_directory_symlink(target, link, ec);
    return !ec;
#endif
}

void tidy() {
    std::error_code ec;
    for (auto it = made.rbegin(); it != made.rend(); ++it) fs::remove(*it, ec);   // never remove_all: no recursion
    made.clear();
}

bool refused_with(const std::string& why, const char* words) { return why.find(words) != std::string::npos; }

std::wstring upper_slashes(const fs::path& p) {   // the same folder spelled another way
    std::wstring s = p.wstring();
    for (wchar_t& c : s) c = c == L'\\' ? L'/' : wchar_t(std::towupper(c));
    return s;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc < 2) {
        std::fprintf(stderr, "usage: test_app_data_guard <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path s = fs::absolute(fs::path(argv[1])).lexically_normal();

    // (b) The build root: the folder holding CMakeCache.txt at or above the exe's (build\<preset>), holding the scratch
    // folder; a made-up tree's marker is found from below it; the drive's root holds none here.
    const fs::path root = build_root();
    CHECK(!root.empty() && fs::is_regular_file(root / L"CMakeCache.txt"));
    CHECK(data_dir_refusal(s / L"new", root, {}).empty());
    dir(s);
    const fs::path tree = dir(s / L"tree"), deep = dir(tree / L"x" / L"y");
    made.insert(made.end() - 1, tree / L"x");   // removed after y
    file(tree / L"CMakeCache.txt");
    CHECK(find_build_root(deep) == tree);
    CHECK(find_build_root(tree) == tree);
    const fs::path drive = root.root_path();
    if (!fs::exists(drive / L"CMakeCache.txt")) CHECK(find_build_root(drive).empty());
    // A root that is missing, a drive's root or fewer than three folders below one is refused.
    CHECK(refused_with(data_dir_refusal(s / L"new", fs::path(), {}), "no build tree"));
    CHECK(refused_with(data_dir_refusal(drive / L"a" / L"b" / L"c", drive, {}), "too near"));
    CHECK(refused_with(data_dir_refusal(drive / L"a" / L"b" / L"c", drive / L"a" / L"b", {}), "too near"));

    // Paths: '..' resolved before the test (an escape refused, a stay accepted); another case and '/' accepted.
    CHECK(refused_with(data_dir_refusal(root / L".." / L".." / L"x", root, {}), "is not inside the build tree"));
    CHECK(data_dir_refusal(root / L"a" / L".." / L"b", root, {}).empty());
    CHECK(data_dir_refusal(fs::path(upper_slashes(s / L"new")), root, {}).empty());
    CHECK(data_dir_refusal(s / L"new", fs::path(upper_slashes(root)), {}).empty());
    // Arguments: the same folder, inside one, holding one.
    CHECK(refused_with(data_dir_refusal(tree, root, {tree}), "is the argument"));
    CHECK(refused_with(data_dir_refusal(deep, root, {tree}), "is inside the argument"));
    CHECK(refused_with(data_dir_refusal(tree, root, {deep / L"photo.ARW"}), "holds the argument"));
    // The app's own data folder (%LOCALAPPDATA%\OTARU): a root that holds it stands in for a build tree there. Nothing
    // under it is read or written: only paths are compared (and links looked for on the way up).
    const fs::path app_data = app_config_path().parent_path(), local = app_data.parent_path();
    CHECK(refused_with(data_dir_refusal(app_data / L"x", local, {}), "is inside the app's data folder"));
    CHECK(data_dir_refusal(local / L"OTARU-not-it", local, {}).empty());   // a sibling with a longer name
    CHECK(refused_with(data_dir_refusal(local, local, {}), "holds the app's data folder"));
    // P9-R26: a self-test's data folder is a test catalog, its name ending in .otaru (any case); the guard's own
    // refusals come first.
    CHECK(catalog_dir_refusal(s / L"x.otaru", root, {}).empty());
    CHECK(catalog_dir_refusal(s / L"X.OTARU", root, {}).empty());
    CHECK(refused_with(catalog_dir_refusal(s / L"x", root, {}), "not a catalog folder (*.otaru)"));
    CHECK(refused_with(catalog_dir_refusal(s / L"x.otaru.bak", root, {}), "not a catalog folder (*.otaru)"));
    CHECK(refused_with(catalog_dir_refusal(root / L".." / L".." / L"x.otaru", root, {}),
                       "is not inside the build tree"));
    CHECK(refused_with(catalog_dir_refusal(tree / L"x.otaru", root, {tree / L"x.otaru" / L"p.ARW"}),
                       "holds the argument"));

    // (a) Links: a junction under the build tree to another folder there, itself or as an ancestor of d, is refused.
    const fs::path target = dir(s / L"target"), target_edits = dir(target / L"edits"),
                   target_file = file(target_edits / L"0123456789abcdef.json");
    const fs::path link = s / L"link";
    const bool made_link = junction(link, target);
    CHECK(made_link);
    CHECK(refused_with(data_dir_refusal(link, root, {}), "is a symbolic link or a junction"));
    CHECK(refused_with(data_dir_refusal(link / L"data", root, {}), "is a symbolic link or a junction"));

    // clean_data_dir: only lower-case 16-hex names with a dot, directly in edits\ and previews\ (P9-R26).
    const fs::path d = dir(s / L"clean"), edits = dir(d / L"edits"), thumbs = dir(d / L"previews"),
                   sub = dir(thumbs / L"sub");
    const fs::path gone1 = file(edits / L"0123456789abcdef.json"),
                   gone2 = file(thumbs / L"0123456789abcdef.jpg.otaru-tmp");
    // (Upper case: another name than the deleted one, which NTFS would take for the same file.)
    const fs::path kept[] = {file(edits / L"notes.txt"), file(edits / L"FEDCBA9876543210.json"),
                             file(edits / L"0123456789abcde.json"), file(edits / L"0123456789abcdef"),
                             file(sub / L"0123456789abcdef.jpg")};
    clean_data_dir(d, root);
    CHECK(!fs::exists(gone1) && !fs::exists(gone2));
    for (const fs::path& k : kept) CHECK(fs::exists(k));
    // P9-R26: a test catalog's own files directly in it (catalog.json, catalog.lock, and those two names followed by a
    // dot: QSaveFile's temp file, QLockFile's .rmlock) go too; then edits\, previews\ and the catalog itself when
    // empty.
    const fs::path cat = dir(s / L"clean.otaru"), cat_edits = dir(cat / L"edits"),
                   cat_previews = dir(cat / L"previews"), cat_library = dir(cat / L"library");
    dir(cat_library / L"steps");
    dir(cat_library / L"index");
    const fs::path cat_standard = dir(dir(cat_previews / L"standard") / L"01");   // plan 22 / 22c: the saved Standard Previews
    const fs::path cat_gone[] = {file(cat / L"catalog.json"),
                                 file(cat / L"catalog.lock"),
                                 file(cat / L"catalog.json.AbC123"),
                                 file(cat / L"catalog.lock.rmlock"),
                                 file(cat / L"collections.json"),            // plan 14c: the collections, and QSaveFile's temp file
                                 file(cat / L"collections.json.AbC123"),
                                 file(cat_edits / L"0123456789abcdef.json"),
                                 file(cat_previews / L"0123456789abcdef.jpg"),
                                 file(cat_standard / L"0123456789abcdef_00112233445566ff_40x30_20x15.otp"),   // plan 37
                                 file(cat_standard / L"0123456789abcdef_00112233445566ff_40x30_20x15.jxl"),   // plan 22c
                                 file(cat_standard / L"0123456789abcdef_00112233445566ff_40x30_20x15.png"),   // plan 22
                                 file(cat_standard / L"0123456789abcdef.3.tmp"),
                                 file(cat_library / L"photos.json"),
                                 file(cat_library / L"view.json"),           // plan 14c: the sorts
                                 file(cat_library / L"index" / L"0123456789abcdef.json"),   // and the folder index's shards
                                 file(cat_library / L"steps.json.AbC123"),   // plan 14: library\ (the photo list, the journal)
                                 file(cat_library / L"steps" / L"12.json"),   // plan 14b: library\steps\ (a file per group)
                                 file(cat_library / L"steps" / L"7.json.AbC123")};
    const fs::path cat_kept[] = {file(cat / L"keep.txt"), file(cat_previews / L"notes.txt"), file(cat_library / L"notes.txt"), file(cat_library / L"steps" / L"x12.json"),
                                 file(cat_standard / L"notes.otp"),
                                 file(cat / L"catalog.jsonx"), file(cat / L"0123456789abcdef.json"), file(cat / L"collections.jsonx")};
    clean_data_dir(cat, root);
    for (const fs::path& g : cat_gone) CHECK(!fs::exists(g));
    for (const fs::path& k : cat_kept) CHECK(fs::exists(k));
    CHECK(!fs::exists(cat_edits) && fs::exists(cat_previews) && fs::exists(cat_library));
    const fs::path whole = dir(s / L"whole.otaru"), whole_previews = dir(whole / L"previews");
    file(whole / L"catalog.json");
    file(whole_previews / L"0123456789abcdef.jpg");
    clean_data_dir(whole, root);
    CHECK(!fs::exists(whole));   // nothing else in it: gone
    // Checked where used: edits\ or previews\ being a junction (to a folder whose hex file must stay), or d outside the
    // root given, deletes nothing.
    const fs::path victim = dir(s / L"victim"), victim_thumbs = dir(victim / L"thumbs");
    const fs::path victim_files[] = {file(victim / L"0123456789abcdef.json"),
                                     file(victim_thumbs / L"0123456789abcdef.jpg"), file(victim / L"catalog.json")};
    const fs::path d2 = dir(s / L"clean2");
    CHECK(junction(d2 / L"edits", victim));
    CHECK(junction(d2 / L"previews", victim));
    clean_data_dir(d2, root);
    for (const fs::path& v : victim_files) CHECK(fs::exists(v));
    CHECK(fs::exists(d2 / L"edits") && fs::exists(d2 / L"previews"));   // the junctions themselves stay too
    const fs::path d3 = dir(s / L"clean3"), e3 = dir(d3 / L"edits"), f3 = file(e3 / L"0123456789abcdef.json"),
                   j3 = file(d3 / L"catalog.json");
    clean_data_dir(d3, tree);   // d3 is not inside this root
    CHECK(fs::exists(f3) && fs::exists(j3));
    const fs::path target_catalog = file(target / L"catalog.json");
    clean_data_dir(link, root);   // d itself a junction (to target, whose edits\ holds a hex file)
    CHECK(fs::exists(target_file) && fs::exists(target_catalog));

    tidy();
    CHECK(!fs::exists(link) && !fs::exists(s));   // every junction removed as itself; the folder gone
    return check_result();
}
