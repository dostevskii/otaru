// convert_xmp (plan 32 task 4): XMP sidecars the test writes itself, beside small files with photo names, in a QTemporaryDir only. Every run over a photo
// folder checks that the folder is as it was. No window.
#include <QCoreApplication>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include "app/catalog.hpp"
#include "app/edits.hpp"
#include "app/metadata_store.hpp"
#include "convert/resolve.hpp"
#include "convert/write_catalog.hpp"
#include "convert/xmp_read.hpp"
#include "tests/check.hpp"
#include "tests/convert_fixture.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace otaru::convert;
using convert_test::FolderStamp;
using convert_test::make_file;
namespace fs = std::filesystem;

namespace {

const std::string kNamespaces =
    R"(xmlns:xmp="http://ns.adobe.com/xap/1.0/" xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:lr="http://ns.adobe.com/lightroom/1.0/" )"
    R"(xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/" xmlns:xmpDM="http://ns.adobe.com/xmp/1.0/DynamicMedia/")";

std::string xmp(const std::string& attributes, const std::string& elements = {}) {
    return R"(<?xpacket begin="" id="x"?><x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">)"
           R"(<rdf:Description rdf:about="" )" +
           kNamespaces + " " + attributes + ">" + elements + "</rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>";
}
std::string bag(const std::string& property, const std::vector<std::string>& items) {
    std::string s = "<" + property + "><rdf:Bag>";
    for (const std::string& i : items) s += "<rdf:li>" + i + "</rdf:li>";
    return s + "</rdf:Bag></" + property + ">";
}
std::string alt(const std::string& property, const std::string& text) {
    return "<" + property + "><rdf:Alt><rdf:li xml:lang=\"x-default\">" + text + "</rdf:li></rdf:Alt></" + property + ">";
}
std::optional<XmpValues> read(const std::string& s) { return read_xmp(QByteArray::fromStdString(s)); }

struct Rig {
    QTemporaryDir tmp;
    fs::path base = fs::path(tmp.path().toStdWString()).make_preferred(), photos = base / L"photos";
    std::atomic<bool> stop{false};
    Report report;
    Rig() { fs::create_directories(photos); }
    void photo(const std::string& name) { make_file(photos / name, name); }
    // the folder read, which leaves it as it was (rule 23)
    SourceCatalog folder(bool subfolders = true) {
        const convert_test::Stamp before = FolderStamp(photos);
        SourceCatalog c = read_xmp_folder(photos, subfolders, report, stop, {});
        CHECK(FolderStamp(photos) == before);
        return c;
    }
};
const SourcePhoto* named(const SourceCatalog& c, const std::wstring& name) {
    for (const SourcePhoto& p : c.photos)
        if (fs::path(p.relative).filename().wstring() == name) return &p;
    return nullptr;
}
bool mentions(const Report& r, Loss k, const std::wstring& text) {
    return std::ranges::any_of(r.losses[size_t(k)],
                               [&](const LossItem& i) { return i.what.find(text) != std::wstring::npos || i.why.find(text) != std::wstring::npos; });
}

void forms_agree() {
    const auto attributes = read(xmp(R"(xmp:Rating="3" xmp:Label="Red" dc:title="Pier" dc:description="Winter sea")"));
    const auto elements = read(xmp("", "<xmp:Rating>3</xmp:Rating><xmp:Label>Red</xmp:Label>" + alt("dc:title", "Pier") + alt("dc:description", "Winter sea")));
    const auto prefixes = read(
        R"(<r:RDF xmlns:r="http://www.w3.org/1999/02/22-rdf-syntax-ns#" xmlns:a="http://ns.adobe.com/xap/1.0/" xmlns:b="http://purl.org/dc/elements/1.1/">)"
        R"(<r:Description a:Rating="3"><a:Label>Red</a:Label><b:title><r:Alt><r:li xml:lang="x-default">Pier</r:li></r:Alt></b:title>)"
        R"(</r:Description><r:Description><b:description><r:Alt><r:li xml:lang="x-default">Winter sea</r:li></r:Alt></b:description></r:Description></r:RDF>)");
    CHECK(attributes && elements && prefixes);
    if (!attributes || !elements || !prefixes) return;
    CHECK(*attributes == *elements);
    CHECK(*attributes == *prefixes);
    CHECK(attributes->rating == 3 && attributes->label == L"Red" && attributes->title == L"Pier" && attributes->caption == L"Winter sea");
    CHECK(!attributes->keywords && attributes->others.empty());
    const auto nothing = read(xmp(""));
    CHECK(nothing && *nothing == XmpValues{});
    // the x-default text, not the first; the other one is named
    const auto two = read(xmp("", R"(<dc:title><rdf:Alt><rdf:li xml:lang="ja">A</rdf:li><rdf:li xml:lang="x-default">B</rdf:li></rdf:Alt></dc:title>)"));
    CHECK(two && two->title == L"B" && two->more_languages == std::vector<MetaField>{MetaField::Title});
    CHECK(!read("<a/>"));
    CHECK(!read(""));
}

void hierarchy_first() {
    const auto both = read(xmp("", bag("dc:subject", {"Kyoto", "Japan", "Odd one"}) + bag("lr:hierarchicalSubject", {"Japan|Kyoto", "a&gt;b"})));
    CHECK(both && both->keywords == (std::vector<std::wstring>{L"Japan > Kyoto", L"a b"}));
    if (!both) return;
    CHECK(both->left_keywords == (std::vector<std::wstring>{L"Odd one"}));
    CHECK(both->changed_keywords.size() == 1 && both->changed_keywords[0] == std::pair(std::wstring(L"a>b"), std::wstring(L"a b")));
    const auto flat = read(xmp("", bag("dc:subject", {"Kyoto", "Japan"}) + bag("lr:hierarchicalSubject", {})));
    CHECK(flat && flat->keywords == (std::vector<std::wstring>{L"Kyoto", L"Japan"}) && flat->left_keywords.empty());
}

void rating_edges() {
    Rig rig;
    const std::vector<std::pair<std::string, std::string>> in{{"a", "-1"}, {"b", "5"}, {"c", "3.0"}, {"d", "9"}, {"e", ""}};
    for (const auto& [name, rating] : in) {
        rig.photo(name + ".arw");
        make_file(rig.photos / (name + ".xmp"), xmp("xmp:Rating=\"" + rating + R"(" crs:Exposure2012="1.5" crs:Rating="4")"));
    }
    const SourceCatalog c = rig.folder();
    const auto meta = [&](const wchar_t* n) { return named(c, n) ? named(c, n)->meta : PhotoMeta{.rating = 99}; };
    CHECK(meta(L"a.arw") == (PhotoMeta{.rating = 0, .flag = Flag::Reject}));
    CHECK(meta(L"b.arw") == PhotoMeta{.rating = 5});
    CHECK(meta(L"c.arw") == PhotoMeta{.rating = 3});
    CHECK(meta(L"d.arw") == PhotoMeta{});
    CHECK(meta(L"e.arw") == PhotoMeta{});
    CHECK_EQ(rig.report.count(Loss::OddValue), size_t(1));
    CHECK(mentions(rig.report, Loss::OddValue, L"d.xmp") && mentions(rig.report, Loss::OddValue, L"9"));
    CHECK(report_text(rig.report, Lang::En).find(L"Exposure") == std::wstring::npos);
    CHECK(c.photos[0].metadata.empty());
}

// M7l: the numbers of the new catalog are the numbers of the XMP files.
void folder_counts() {
    Rig rig;
    for (int i = 0; i < 12; ++i) {
        const std::string name = (i % 2 ? "sub/p" : "p") + std::to_string(i);
        rig.photo(name + ".arw");
        make_file(rig.photos / (name + ".xmp"),
                  xmp("xmp:Rating=\"" + std::to_string(i % 4) + "\"", bag("lr:hierarchicalSubject", i % 3 ? std::vector<std::string>{"Trip|Sea"} : std::vector<std::string>{"Trip|Sea", "Snow"})));
    }
    rig.photo("x.jpg");
    rig.photo("y.jpg");
    rig.photo("z.arw");
    const SourceCatalog c = rig.folder();
    CHECK_EQ(c.photos.size(), size_t(15));
    CHECK_EQ(c.roots.size(), size_t(1));
    CHECK(c.collections.empty() && c.source_folder == rig.photos);
    CHECK_EQ(rig.report.count(Loss::XmpInside), size_t(2));
    const Resolved r = resolve(c, rig.stop, {});
    CHECK_EQ(r.found, size_t(15));
    const fs::path dir = rig.base / L"out" / L"new.otaru";
    write_catalog(c, r, dir, rig.report, rig.stop, {});
    const auto cat = Catalog::open(dir, false);
    EditStore edits(cat->edits_dir());
    const MetadataStore metadata(cat->metadata_file());
    CHECK_EQ(cat->photos().size(), size_t(15));
    std::map<int, int> ratings;
    std::map<std::wstring, int> keywords;
    for (const PhotoRef& p : cat->photos()) {
        const auto record = edits.load(p);
        ++ratings[record ? record->start_meta.rating : 0];
        for (const std::wstring& k : metadata.get(p.path).keywords) ++keywords[k];
    }
    CHECK(ratings == (std::map<int, int>{{0, 6}, {1, 3}, {2, 3}, {3, 3}}));
    CHECK(keywords == (std::map<std::wstring, int>{{L"Trip > Sea", 12}, {L"Snow", 4}}));
    Rig top;   // without the subfolders
    top.photo("a.arw");
    top.photo("sub/b.arw");
    CHECK_EQ(top.folder(false).photos.size(), size_t(1));
    // a folder given with a separator at its end
    const SourceCatalog slash = read_xmp_folder(top.photos / L"", true, top.report, top.stop, {});
    CHECK(slash.source_folder == top.photos && named(slash, L"a.arw") && named(slash, L"a.arw")->relative == L"a.arw");
}

void pair_goes_to_raw() {
    Rig rig;
    rig.photo("a.arw");
    rig.photo("a.jpg");
    make_file(rig.photos / L"a.xmp", xmp(R"(xmp:Rating="4")"));
    rig.photo("b.ARW");
    rig.photo("b.jpg");
    make_file(rig.photos / L"B.XMP", xmp(R"(xmp:Rating="4")"));
    make_file(rig.photos / L"b.jpg.xmp", xmp(R"(xmp:Rating="2")"));
    rig.photo("c.jpg");
    make_file(rig.photos / L"c.xmp", xmp(R"(xmp:Rating="1" xmp:Label="purple")"));
    rig.photo("d.arw");   // both names: the file's own is used, the other is named
    make_file(rig.photos / L"d.xmp", xmp(R"(xmp:Rating="1")"));
    make_file(rig.photos / L"d.arw.xmp", xmp(R"(xmp:Rating="5" xmp:Label="To Print" xmpDM:pick="1")", "<dc:creator><rdf:Seq><rdf:li>me</rdf:li></rdf:Seq></dc:creator>"));
    const SourceCatalog c = rig.folder();
    const auto rating = [&](const wchar_t* n) { return named(c, n) ? named(c, n)->meta.rating : -1; };
    CHECK_EQ(c.photos.size(), size_t(6));
    CHECK_EQ(rating(L"a.arw"), 4);
    CHECK_EQ(rating(L"a.jpg"), 0);
    CHECK_EQ(rating(L"b.ARW"), 4);
    CHECK_EQ(rating(L"b.jpg"), 2);
    CHECK_EQ(rating(L"c.jpg"), 1);
    CHECK_EQ(rating(L"d.arw"), 5);
    CHECK(named(c, L"c.jpg") && named(c, L"c.jpg")->meta.label == Label::Purple);
    CHECK_EQ(rig.report.count(Loss::LabelName), size_t(1));
    CHECK(mentions(rig.report, Loss::LabelName, L"To Print"));
    CHECK(mentions(rig.report, Loss::XmpOther, L"d.xmp"));
    CHECK(mentions(rig.report, Loss::XmpOther, L"dc:creator") && mentions(rig.report, Loss::XmpOther, L"xmpDM:pick"));
    CHECK_EQ(rig.report.count(Loss::XmpOther), size_t(2));
}

// An XMP file that belongs to no photo is named, in every folder that was read.
void orphans_named() {
    Rig rig;
    rig.photo("a.arw");
    make_file(rig.photos / L"a.xmp", xmp(R"(xmp:Rating="4")"));
    for (const char* n : {"gone.xmp", "clip.xmp", "only/here.xmp", "a.jpg.xmp"}) make_file(rig.photos / n, xmp(R"(xmp:Rating="4")"));
    make_file(rig.photos / L"clip.mov", "a film");
    rig.folder();
    CHECK_EQ(rig.report.count(Loss::XmpOther), size_t(4));
    for (const wchar_t* n : {L"photos/gone.xmp", L"photos/clip.xmp", L"only/here.xmp", L"photos/a.jpg.xmp"}) CHECK(mentions(rig.report, Loss::XmpOther, fs::path(n).make_preferred().wstring()));
    for (const LossItem& i : rig.report.losses[size_t(Loss::XmpOther)]) CHECK(i.why == tr(Str::ConvertXmpNoPhoto));
    rig.report = {};
    rig.folder(false);
    CHECK_EQ(rig.report.count(Loss::XmpOther), size_t(3));   // not in the folder that was not read
}

void catalog_wins() {
    Rig rig;
    for (const char* n : {"a.arw", "b.arw", "c.arw", "d.arw"}) rig.photo(n);
    make_file(rig.photos / L"a.xmp", xmp(R"(xmp:Rating="2")"));
    make_file(rig.photos / L"b.xmp", xmp(R"(xmp:Rating="3")"));
    make_file(rig.photos / L"c.xmp", xmp(R"(xmp:Rating="5" xmp:Label="Red" dc:title="T")", bag("dc:subject", {"two", "one"})));
    make_file(rig.photos / L"d.xmp", "<broken");
    SourceCatalog c;
    c.roots.push_back({rig.photos.wstring(), rig.photos});
    const auto add = [&](const wchar_t* name, PhotoMeta meta, PhotoMetadata metadata = {}) {
        c.photos.push_back({int64_t(c.photos.size() + 1), 0, 0, name, meta, std::move(metadata)});
    };
    add(L"a.arw", {.rating = 4});
    add(L"b.arw", {});
    add(L"c.arw", {.rating = 5, .label = Label::Red}, {{L"one", L"two"}, {L"T"}});
    add(L"d.arw", {.rating = 1});
    add(L"gone.arw", {.rating = 1});
    const Resolved r = resolve(c, rig.stop, {});
    const convert_test::Stamp before = FolderStamp(rig.photos);
    apply_sidecars(c, r, rig.report, rig.stop, {});
    CHECK(FolderStamp(rig.photos) == before);
    CHECK_EQ(c.photos[0].meta.rating, 4);
    CHECK_EQ(c.photos[1].meta.rating, 0);
    CHECK_EQ(c.photos[2].meta.rating, 5);
    CHECK_EQ(rig.report.count(Loss::XmpDiffers), size_t(1));
    CHECK(mentions(rig.report, Loss::XmpDiffers, L"a.arw"));
    CHECK_EQ(rig.report.count(Loss::XmpOnly), size_t(1));
    CHECK(mentions(rig.report, Loss::XmpOnly, L"b.arw"));
    CHECK_EQ(rig.report.count(Loss::XmpUnreadable), size_t(1));
}

void broken_xmp() {
    Rig rig;
    const std::string good = xmp(R"(xmp:Rating="3")");
    std::string bomb = R"(<?xml version="1.0"?><!DOCTYPE r [<!ENTITY a "aaaaaaaaaa">)";
    for (char c = 'b'; c <= 'j'; ++c) {
        const std::string ref = std::string("&") + char(c - 1) + ";";
        bomb += std::string("<!ENTITY ") + c + " \"";
        for (int i = 0; i < 10; ++i) bomb += ref;
        bomb += "\">";
    }
    bomb += "]>" + xmp("", "<xmp:Label>&j;</xmp:Label>").substr(xmp("").find("<x:xmpmeta"));
    const std::vector<std::pair<std::string, std::string>> files{{"cut", good.substr(0, good.size() / 2)},
                                                                 {"noise", std::string("\x00\xff\xfe\x01garbage<<<", 14)},
                                                                 {"bomb", bomb},
                                                                 {"huge", good + std::string(size_t(kMaxXmp), ' ')}};
    for (const auto& [name, bytes] : files) {
        rig.photo(name + ".arw");
        make_file(rig.photos / (name + ".xmp"), bytes);
    }
    CHECK(!read(bomb));
    CHECK(!read(good + std::string(size_t(kMaxXmp), ' ')));
    const SourceCatalog c = rig.folder();
    CHECK_EQ(c.photos.size(), size_t(4));
    for (const SourcePhoto& p : c.photos) CHECK(p.meta == PhotoMeta{} && p.metadata.empty());
    CHECK_EQ(rig.report.count(Loss::XmpUnreadable), size_t(4));
}

void scan_capped() {
    Rig rig;
    for (const char* n : {"a.arw", "b.arw", "c.arw", "d.arw", "e.arw"}) rig.photo(n);
    const auto refused = [&](const fs::path& folder, size_t max) -> Str {
        try {
            read_xmp_folder(folder, true, rig.report, rig.stop, {}, max);
        } catch (const ConvertError& e) {
            return e.text;
        }
        return Str::Count;
    };
    CHECK(refused(rig.photos, 3) == Str::ConvertTooMany);
    CHECK(refused(rig.photos, 5) == Str::Count);
    CHECK(refused(rig.base / L"none", 5) == Str::ConvertFolderUnreadable);
    CHECK_EQ(kRelinkScanMax, size_t(200'000));
    rig.stop = true;
    bool cancelled = false;
    try {
        rig.folder();
    } catch (const Cancelled&) {
        cancelled = true;
    }
    CHECK(cancelled);
}

// An elevated shell hands a test the backup privilege, which reads past a deny entry: this process gives it up.
void drop_backup_privilege() {
#ifdef _WIN32
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) return;
    for (const wchar_t* name : {L"SeBackupPrivilege", L"SeRestorePrivilege"}) {
        TOKEN_PRIVILEGES p{1, {{{}, 0}}};   // no attributes: disabled
        if (LookupPrivilegeValueW(nullptr, name, &p.Privileges[0].Luid)) AdjustTokenPrivileges(token, FALSE, &p, 0, nullptr, nullptr);
    }
    CloseHandle(token);
#endif
}

// A folder that may be entered but not listed (may = false), or listed again
void may_list(const fs::path& dir, bool may) {
#ifdef _WIN32
    const std::wstring shut = L"\"" + dir.wstring() + L"\"";
    CHECK(_wsystem((L"icacls " + shut + (may ? L" /remove:d \"%USERNAME%\"" : L" /deny \"%USERNAME%:(RD)\"") + L" > nul").c_str()) == 0);
#else
    fs::permissions(dir, fs::perms::owner_read, may ? fs::perm_options::add : fs::perm_options::remove);
#endif
}

// The scan goes into no junction or link and cannot go into a folder it may not list: each is named, so no photo is left out without a word.
void folders_not_entered() {
    drop_backup_privilege();
    Rig rig;
    rig.photo("a.arw");
    make_file(rig.base / L"outside" / L"j.arw", "j");
    make_file(rig.photos / L"shut" / L"s.arw", "s");
    const std::wstring link = (rig.photos / L"linked").wstring(), shut = (rig.photos / L"shut").wstring();
#ifdef _WIN32
    const auto run = [](const std::wstring& command) { CHECK(_wsystem((command + L" > nul").c_str()) == 0); };
    run(L"mklink /J \"" + link + L"\" \"" + (rig.base / L"outside").wstring() + L"\"");
#else
    fs::create_directory_symlink(rig.base / L"outside", rig.photos / L"linked");
#endif
    may_list(rig.photos / L"shut", false);
    const SourceCatalog c = read_xmp_folder(rig.photos, true, rig.report, rig.stop, {});
    may_list(rig.photos / L"shut", true);
    CHECK_EQ(c.photos.size(), size_t(1));
    CHECK_EQ(rig.report.count(Loss::FolderNotEntered), size_t(2));
    CHECK(mentions(rig.report, Loss::FolderNotEntered, link));
    CHECK(mentions(rig.report, Loss::FolderNotEntered, shut));
    Report flat;   // without the subfolders nothing was asked for, so nothing is missing
    read_xmp_folder(rig.photos, false, flat, rig.stop, {});
    CHECK_EQ(flat.count(Loss::FolderNotEntered), size_t(0));
#ifdef _WIN32
    run(L"rmdir \"" + link + L"\"");   // the junction, not what is behind it
#else
    fs::remove(rig.photos / L"linked");
#endif
}

// A folder on the way that may be entered but not listed: a photo below it is found all the same.
void below_an_unlistable_folder() {
    drop_backup_privilege();
    Rig rig;
    make_file(rig.photos / L"shut" / L"in" / L"s.arw", "s");
    may_list(rig.photos / L"shut", false);
    SourceCatalog c;
    c.roots.push_back({L"x", rig.photos});
    c.photos.push_back({1, 0, 0, L"shut/in/s.arw", {}, {}});
    CHECK_EQ(resolve(c, rig.stop, {}).found, size_t(1));
    may_list(rig.photos / L"shut", true);
}

}  // namespace

int main(int argc, char** argv) {
    const QCoreApplication app(argc, argv);
    for (auto* test : {forms_agree, hierarchy_first, rating_edges, folder_counts, pair_goes_to_raw, catalog_wins, broken_xmp, scan_capped, folders_not_entered,
                       orphans_named, below_an_unlistable_folder}) {
        try {
            test();
        } catch (const ConvertError& e) {
            std::cerr << "ConvertError " << int(e.text) << ": " << e.what() << std::endl;
            ++check_failures();
        } catch (const std::exception& e) {
            std::cerr << "exception: " << e.what() << std::endl;
            ++check_failures();
        }
    }
    return check_result();
}
