// convert_write (plan 32 task 1): a hand-made SourceCatalog and fake photo files into a new OTARU catalog, read back through OTARU's own stores.
// No window. Everything is inside a QTemporaryDir: no catalog, photo folder or settings of the user's is touched.
#include <QElapsedTimer>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/edited_marks.hpp"
#include "app/edits.hpp"
#include "app/export_batch.hpp"
#include "app/metadata_store.hpp"
#include "convert/write_catalog.hpp"
#include "engine/paths.hpp"
#include "engine/settings_json.hpp"
#include "tests/check.hpp"
#include "tests/convert_fixture.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace otaru::convert;
using convert_test::FolderStamp;
using convert_test::make_file;
namespace fs = std::filesystem;

namespace {

// <tmp>\source (the catalog's folder), <tmp>\photos (the one root), <tmp>\out (where catalogs go)
struct Rig {
    QTemporaryDir tmp;
    fs::path base = fs::path(tmp.path().toStdWString()), source = base / L"source", photos = base / L"photos", out = base / L"out",
             dir = out / L"new.otaru";
    SourceCatalog src;
    std::atomic<bool> stop{false};
    Report report;
    Rig() {
        for (const fs::path& p : {source, photos, out}) fs::create_directories(p);
        make_file(source / L"a.lrcat", "not opened here");
        src.source_folder = source;
        src.roots = {{L"C:/orig/", photos}};
    }
    // a row below root 0; `file`: its fake photo file is made
    SourcePhoto& add(int64_t id, const std::wstring& relative, bool file = true, int64_t master = 0) {
        if (file && !master) make_file(photos / relative, "photo " + std::to_string(id));
        SourcePhoto p;
        p.id = id;
        p.master = master;
        p.relative = relative;
        src.photos.push_back(p);
        return src.photos.back();
    }
    Resolved run(const fs::path& to, const Progress& progress = {}) {
        const Resolved r = resolve(src, stop, {});
        write_catalog(src, r, to, report, stop, progress);
        return r;
    }
    Resolved run() { return run(dir); }
};

struct Back {   // the written catalog, opened again
    std::unique_ptr<Catalog> cat;
    std::unique_ptr<EditStore> edits;
    MetadataStore metadata;
    CollectionStore collections;
    explicit Back(const fs::path& dir)
        : cat(Catalog::open(dir, false)), edits(std::make_unique<EditStore>(cat->edits_dir())), metadata(cat->metadata_file()),
          collections(cat->collections_file()) {}
    PhotoMeta meta(const PhotoRef& ref) {
        const auto r = edits->load(ref);
        return r ? r->start_meta : PhotoMeta{};
    }
    PhotoRef photo(const std::wstring& name, uint32_t copy = 0) const {
        for (const PhotoRef& p : cat->photos())
            if (p.path.filename().wstring() == name && p.copy == copy) return p;
        CHECK(!"photo not in the catalog");
        return {};
    }
    const Collection* named(const std::wstring& name) const {
        for (const Collection& c : collections.list())
            if (c.name == name) return &c;
        return nullptr;
    }
};

size_t records(const fs::path& dir) {
    size_t n = 0;
    if (fs::exists(dir / L"edits"))
        for (const auto& e : fs::directory_iterator(dir / L"edits")) n += e.path().extension() == L".json";
    return n;
}

bool mentions(const Report& r, Loss k, const std::wstring& text) {
    return std::ranges::any_of(r.losses[size_t(k)],
                               [&](const LossItem& i) { return i.what.find(text) != std::wstring::npos || i.why.find(text) != std::wstring::npos; });
}

void round_trip() {
    Rig rig;
    const std::vector<std::wstring> names{L"a.jpg", L"b.jpg", L"c.jpg", L"d.jpg", L"e.jpg", L"f.jpg"};
    const std::vector<PhotoMeta> meta{{},
                                      {1, Flag::Pick, Label::Red},
                                      {2, Flag::Reject, Label::Yellow},
                                      {3, Flag::None, Label::Green},
                                      {4, Flag::Pick, Label::Blue},
                                      {5, Flag::None, Label::Purple}};
    for (size_t i = 0; i < names.size(); ++i) rig.add(int64_t(i) + 1, names[i]).meta = meta[i];
    PhotoMetadata m;
    m.keywords = {L"여행 > 일본", L"sea"};
    m.fields = {L"Title", L"Caption", L"Creator", L"Copyright", L"Sub", L"City", L"State", L"Country"};
    rig.src.photos[1].metadata = m;
    rig.add(101, L"c.jpg", true, 3).meta = {1, Flag::None, Label::None};   // the second copy of c: ids out of order
    rig.add(100, L"c.jpg", true, 3).meta = {2, Flag::None, Label::None};
    rig.src.collections = {{{L"세트"}, L"one", {1, 2, 100}, {}}, {{}, L"two", {101}, {}}};
    SmartRules smart;
    smart.rules.push_back({RuleField::Rating, rule_ops(RuleField::Rating).front(), {}, 3});
    rig.src.collections.push_back({{}, L"smart", {}, smart});

    rig.run();
    CHECK_EQ(rig.report.photos, size_t(6));
    CHECK_EQ(rig.report.copies, size_t(2));
    CHECK_EQ(rig.report.found, size_t(6));
    CHECK_EQ(rig.report.collections, size_t(2));
    CHECK_EQ(rig.report.smart, size_t(1));

    Back back(rig.dir);
    CHECK_EQ(back.cat->photos().size(), size_t(8));
    for (size_t i = 0; i < names.size(); ++i) {
        const PhotoRef ref = back.photo(names[i]);
        CHECK(ref == photo_ref(rig.photos / names[i]));
        CHECK(back.meta(ref) == meta[i]);
    }
    CHECK(!back.edits->load(back.photo(L"a.jpg")));
    CHECK(back.meta(back.photo(L"c.jpg", 1)) == (PhotoMeta{2, Flag::None, Label::None}));   // id 100
    CHECK(back.meta(back.photo(L"c.jpg", 2)) == (PhotoMeta{1, Flag::None, Label::None}));
    CHECK_EQ(records(rig.dir), size_t(7));
    CHECK(back.metadata.get(rig.photos / L"b.jpg") == m);
    CHECK_EQ(back.metadata.all().size(), size_t(1));
    CHECK_EQ(back.collections.list().size(), size_t(3));
    const Collection* one = back.named(L"세트 > one");
    CHECK(one && back.collections.photos_of(one->id, back.cat->photos()).size() == 3);
    const Collection* two = back.named(L"two");
    CHECK(two && two->photos.size() == 1);
    const Collection* s = back.named(L"smart");
    CHECK(s && s->smart == smart);
}

void opens_like_untouched() {
    Rig rig;
    rig.add(1, L"a.jpg").meta.rating = 3;
    rig.run();
    Back back(rig.dir);
    const PhotoRef ref = back.photo(L"a.jpg");
    const auto r = back.edits->load(ref);
    CHECK(r.has_value());
    if (!r) return;
    bool meter = false;
    const RenderSettings plain = batch_settings(std::nullopt, ref, true, meter);
    CHECK(render_settings_json(r->start).dump() == render_settings_json(plain).dump());
    CHECK(r->start.auto_exposure);
    CHECK_EQ(r->start.grain_seed, grain_seed_of(ref));
    CHECK_EQ(r->start.marks.leak.seed, leak_seed_of(ref));
    CHECK(r->steps.empty() && r->position == 0);
    CHECK(!is_edited(*r));
}

void case_from_disk() {
    Rig rig;
    const fs::path file = rig.photos / L"2024" / L"trip" / L"dsc1.ARW";
    make_file(file, "raw bytes");
    rig.add(1, L"2024/Trip/DSC1.arw", false);
    const Resolved r = resolve(rig.src, rig.stop, {});
    CHECK_EQ(r.found, size_t(1));
    CHECK(r.refs[0] && r.refs[0]->path.native() == normal_path(file).native());
    CHECK(r.refs[0] && *r.refs[0] == photo_ref(file));
}

void missing_kept() {
    Rig rig;
    rig.add(1, L"here.jpg");
    SourcePhoto& gone = rig.add(2, L"no/such/gone.jpg", false);
    gone.meta.rating = 4;
    gone.metadata.keywords = {L"kept"};
    rig.src.collections = {{{}, L"c", {2}, {}}};
    const Resolved r = rig.run();
    CHECK_EQ(r.found, size_t(1));
    CHECK_EQ(r.total, size_t(2));
    CHECK(r.refs[1] && r.refs[1]->size == 0 && r.refs[1]->mtime_ms == 0);
    CHECK_EQ(rig.report.found, size_t(1));
    CHECK_EQ(rig.report.photos, size_t(2));
    CHECK_EQ(rig.report.count(Loss::MissingFile), size_t(1));
    CHECK(mentions(rig.report, Loss::MissingFile, L"gone.jpg"));
    Back back(rig.dir);
    const PhotoRef ref = back.photo(L"gone.jpg");
    CHECK(ref.size == 0 && ref.mtime_ms == 0);
    CHECK_EQ(back.meta(ref).rating, 4);
    CHECK(back.metadata.get(ref.path).keywords == std::vector<std::wstring>{L"kept"});
    const Collection* c = back.named(L"c");
    CHECK(c && back.collections.photos_of(c->id, back.cat->photos()).size() == 1);
}

void root_moved() {
    Rig rig;
    for (int i = 1; i <= 5; ++i) rig.add(i, std::to_wstring(i) + L".jpg");
    rig.src.roots[0].folder = rig.base / L"was here";
    Resolved r = resolve(rig.src, rig.stop, {});
    CHECK(r.found == 0 && r.total == 5 && r.roots[0].found == 0 && r.roots[0].total == 5);
    rig.src.roots[0].folder = rig.photos;
    r = resolve(rig.src, rig.stop, {});
    CHECK(r.found == 5 && r.total == 5 && r.roots[0].found == 5 && r.roots[0].total == 5);
}

void mac_root_needs_folder() {
    Rig rig;
    rig.src.roots = {{L"/Volumes/Photos/", {}}};
    for (int i = 1; i <= 3; ++i) rig.add(i, std::to_wstring(i) + L".jpg", false);
    rig.src.collections = {{{}, L"c", {1, 2}, {}}};
    const Resolved r = rig.run();
    for (const auto& ref : r.refs) CHECK(!ref);
    CHECK_EQ(r.total, size_t(3));
    CHECK_EQ(rig.report.photos, size_t(0));
    CHECK_EQ(rig.report.count(Loss::RootNotChosen), size_t(3));
    CHECK(mentions(rig.report, Loss::RootNotChosen, L"/Volumes/Photos/"));
    Back back(rig.dir);
    CHECK(back.cat->photos().empty());
    const Collection* c = back.named(L"c");
    CHECK(c && c->photos.empty());
}

void two_rows_one_file() {
    Rig rig;
    rig.add(1, L"a.jpg").meta.rating = 2;
    rig.add(2, L"A.JPG", false).meta.rating = 5;
    rig.src.collections = {{{}, L"c", {2, 1}, {}}};
    const Resolved r = rig.run();
    CHECK(r.refs[0] && !r.refs[1]);
    CHECK_EQ(r.total, size_t(1));
    CHECK_EQ(rig.report.count(Loss::SameFileTwice), size_t(1));
    Back back(rig.dir);
    CHECK_EQ(back.cat->photos().size(), size_t(1));
    CHECK_EQ(back.meta(back.photo(L"a.jpg")).rating, 2);
    const Collection* c = back.named(L"c");
    CHECK(c && c->photos.size() == 1);
}

void copies_in_collections() {
    Rig rig;
    rig.add(1, L"a.jpg");
    rig.add(10, L"a.jpg", true, 1);
    rig.src.collections = {{{}, L"c", {10}, {}}};
    rig.run();
    Back back(rig.dir);
    const Collection* c = back.named(L"c");
    CHECK(c != nullptr);
    if (!c) return;
    const std::vector<PhotoRef> in = back.collections.photos_of(c->id, back.cat->photos());
    CHECK(in.size() == 1 && in[0].copy == 1);
}

void long_names_survive_reopen() {
    CHECK(collection_name({L"a"}, L"b") == L"a > b");
    CHECK(collection_name({}, L"b") == L"b");
    const std::wstring set(20, L's'), name(30, L'n'), long_name(100, L'N');
    CHECK(collection_name({set, set, set}, name) == L"… > " + set + L" > " + name);
    CHECK(collection_name({set}, std::wstring(62, L'n')) == std::wstring(62, L'n'));
    CHECK(collection_name({set, set}, long_name) == std::wstring(64, L'N'));

    Rig rig;
    rig.add(1, L"a.jpg");
    const std::vector<std::wstring> sets{set + L"1", set + L"2", set + L"3", set + L"4", set + L"5"};
    for (int i = 0; i < 3; ++i) rig.src.collections.push_back({sets, long_name, {1}, {}});
    rig.run();
    Back back(rig.dir);
    CHECK_EQ(back.collections.list().size(), size_t(3));
    std::set<std::wstring> names;
    for (const Collection& c : back.collections.list()) {
        CHECK(c.name.size() <= 64 && c.photos.size() == 1);
        names.insert(c.name);
    }
    CHECK_EQ(names.size(), size_t(3));
    CHECK_EQ(rig.report.count(Loss::CollectionName), size_t(3));
    std::wstring full;
    for (const std::wstring& s : sets) full += s + L" > ";
    CHECK(mentions(rig.report, Loss::CollectionName, full + long_name));
}

void every_change_reported() {
    Rig rig;
    PhotoMetadata bad;
    bad.keywords = {L"a,b", std::wstring(101, L'k'), L"x >  > y", L"fine", L"parent > child"};
    bad.fields[size_t(MetaField::Title)] = std::wstring(257, L't');
    bad.fields[size_t(MetaField::Caption)] = std::wstring(2001, L'c');
    bad.fields[size_t(MetaField::Creator)] = L"me";
    PhotoMetadata many;
    for (int i = 0; i < 501; ++i) many.keywords.push_back(L"kw" + std::to_wstring(i));
    PhotoMetadata good;
    good.keywords = {L"fine", L"parent > child"};
    good.fields[size_t(MetaField::City)] = L"Otaru";
    rig.add(1, L"bad.jpg").metadata = bad;
    rig.add(2, L"many.jpg").metadata = many;
    rig.add(3, L"good.jpg").metadata = good;
    rig.add(30, L"good.jpg", true, 3).metadata = good;                  // as the file: nothing to say
    rig.add(31, L"good.jpg", true, 3).metadata.keywords = {L"own"};   // its own
    rig.run();
    const Report& r = rig.report;
    CHECK_EQ(r.count(Loss::KeywordChanged), size_t(1));
    CHECK(mentions(r, Loss::KeywordChanged, L"a,b"));
    CHECK(mentions(r, Loss::KeywordChanged, L"a b"));
    CHECK_EQ(r.count(Loss::KeywordDropped), size_t(3));
    CHECK(mentions(r, Loss::KeywordDropped, std::wstring(101, L'k')));
    CHECK(mentions(r, Loss::KeywordDropped, L"x >  > y"));
    CHECK(mentions(r, Loss::KeywordDropped, L"kw500"));
    CHECK_EQ(r.count(Loss::FieldCut), size_t(2));
    CHECK(mentions(r, Loss::FieldCut, L"bad.jpg"));
    CHECK(!mentions(r, Loss::FieldCut, L"good.jpg"));
    CHECK_EQ(r.count(Loss::CopyMetadata), size_t(1));
    CHECK(mentions(r, Loss::CopyMetadata, L"good.jpg"));
    Back back(rig.dir);
    CHECK(back.metadata.get(rig.photos / L"bad.jpg") == normalize(bad));
    CHECK(back.metadata.get(rig.photos / L"many.jpg") == normalize(many));
    CHECK(back.metadata.get(rig.photos / L"good.jpg") == good);
}

void junction(const fs::path& link, const fs::path& target) {
#ifdef _WIN32
    CHECK(_wsystem((L"mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" > nul").c_str()) == 0);
#else
    fs::create_directory_symlink(target, link);
#endif
}

void target_refused() {
    Rig rig;
    rig.add(1, L"sub/a.jpg");
    rig.add(2, L"not there/b.jpg", false);
    const fs::path full = rig.out / L"full.otaru", old = rig.out / L"old.otaru", file = rig.out / L"file.otaru", link = rig.out / L"link";
    make_file(full / L"x.txt", "x");
    { const auto c = Catalog::open(old, true); }
    make_file(file, "a file");
    junction(link, rig.photos);
    const Resolved r = resolve(rig.src, rig.stop, {});
    const convert_test::Stamp before = FolderStamp(rig.base);
    const auto refused = [&](const fs::path& to, Str why) {
        const auto got = target_refusal(to, rig.src, r);
        CHECK(got == why);
        try {
            write_catalog(rig.src, r, to, rig.report, rig.stop, {});
            CHECK(!"written");
        } catch (const ConvertError& e) {
            CHECK(e.text == why);
        }
    };
    refused(rig.out / L"plain", Str::ConvertNotOtaruName);
    refused(full, Str::ConvertTargetNotEmpty);
    refused(old, Str::ConvertTargetExists);
    refused(file, Str::ConvertTargetNotFolder);
    refused(rig.source / L"a.otaru", Str::ConvertTargetInSource);
    refused(rig.out / L".." / L"source" / L"deep" / L"a.otaru", Str::ConvertTargetInSource);
    refused(rig.base / L"SOURCE" / (std::wstring(L"a.otaru") + wchar_t(fs::path::preferred_separator)), Str::ConvertTargetInSource);
    refused(rig.photos / L"sub" / L"a.otaru", Str::ConvertTargetInPhotos);
    refused(rig.photos / L"sub" / L"deeper" / L"a.otaru", Str::ConvertTargetInPhotos);
    refused(rig.photos / L"not there" / L"a.otaru", Str::ConvertTargetInPhotos);
    refused(link / L"sub" / L"a.otaru", Str::ConvertTargetInPhotos);
    CHECK(FolderStamp(rig.base) == before);
    CHECK(!target_refusal(rig.base / L"photos2" / L"a.otaru", rig.src, r));   // a longer name is not inside
    CHECK(!target_refusal(rig.dir, rig.src, r));
    fs::create_directories(rig.dir);
    CHECK(!target_refusal(rig.dir, rig.src, r));   // an empty folder
    fs::remove(link);

    const fs::path documents = rig.base / L"Documents";
    CHECK(suggested_catalog(documents) == documents / L"OTARU" / L"Lightroom_Catalog.otaru");
    fs::create_directories(documents / L"OTARU" / L"Lightroom_Catalog.otaru");
    CHECK(suggested_catalog(documents) == documents / L"OTARU" / L"Lightroom_Catalog_2.otaru");
}

// photos with a record, keywords, a collection and a copy: every stage has something to write
void full_source(Rig& rig) {
    for (int i = 1; i <= 3; ++i) {
        SourcePhoto& p = rig.add(i, std::to_wstring(i) + L".jpg");
        p.meta.rating = i;
        p.metadata.keywords = {L"k"};
    }
    rig.add(10, L"1.jpg", true, 1).meta.rating = 5;
    rig.src.collections = {{{}, L"c", {1, 10}, {}}};
}

void write_failure_cleans() {
    Rig rig;
    full_source(rig);
    make_file(rig.out / L"neighbor" / L"keep.txt", "keep");
    const convert_test::Stamp before = FolderStamp(rig.out);
    const fs::path to = rig.out / L"made" / L"too" / L"new.otaru";
    try {
        rig.run(to, [&](Str stage, size_t done, size_t) {
            if (stage == Str::ConvertStageRecords && done == 0) make_file(to / L"edits", "in the way");
        });
        CHECK(!"written");
    } catch (const ConvertError& e) {
        CHECK(e.text == Str::ConvertWriteFailed);
    }
    CHECK(!fs::exists(rig.out / L"made"));
    CHECK(FolderStamp(rig.out) == before);
}

void cancel_cleans() {
    const std::vector<Str> stages{Str::ConvertStageRecords, Str::ConvertStageMetadata, Str::ConvertStageCollections, Str::ConvertStagePhotos};
    for (const bool there : {false, true})
        for (const Str at : stages)
            for (const bool last : {false, true}) {   // as the stage starts, and as it ends
                Rig rig;
                full_source(rig);
                if (there) fs::create_directories(rig.dir);
                const convert_test::Stamp before = FolderStamp(rig.out);
                bool reached = false;
                try {
                    rig.run(rig.dir, [&](Str stage, size_t done, size_t total) {
                        if (stage == at && (last ? done == total : done == 0)) reached = rig.stop = true;
                    });
                    CHECK(!"written");
                } catch (const Cancelled&) {
                }
                CHECK(reached);
                CHECK(fs::exists(rig.dir) == there);
                CHECK(!there || fs::is_empty(rig.dir));
                if (!there) CHECK(FolderStamp(rig.out) == before);
            }
    Rig rig;
    full_source(rig);
    rig.stop = true;
    bool cancelled = false;
    try {
        resolve(rig.src, rig.stop, {});
    } catch (const Cancelled&) {
        cancelled = true;
    }
    CHECK(cancelled);
}

// A junction that turns up in the new folder is never followed: what is behind it stays, and the error says what is left.
void cleanup_stays_inside() {
    for (const std::wstring& name : {std::wstring(L"stray"), std::wstring(L"library"), std::wstring(L"edits")}) {
        Rig rig;
        full_source(rig);
        const fs::path outside = rig.base / L"outside";
        make_file(outside / L"photos.json", "theirs");
        make_file(outside / L"keep.txt", "keep");
        try {
            rig.run(rig.dir, [&](Str stage, size_t done, size_t) {
                if (stage == Str::ConvertStageRecords && done == 0) junction(rig.dir / name, outside);
                if (stage == Str::ConvertStageCollections && done == 0) rig.stop = true;
            });
            CHECK(!"written");
        } catch (const ConvertError& e) {
            CHECK(e.text == Str::ConvertNotRemoved);
            CHECK(e.detail.find(name) != std::wstring::npos);
        } catch (const Cancelled&) {
            CHECK(!"nothing was said about the link");
        }
        CHECK(fs::exists(outside / L"photos.json") && fs::exists(outside / L"keep.txt"));
        CHECK(fs::exists(rig.dir / name));
        fs::remove(rig.dir / name);   // the link, before QTemporaryDir clears up
    }
}

// Catalog::open itself fails because a file turns up in the new folder before it looks: the file stays and the error names it.
void open_failure_names_the_rest() {
    bool hit = false;
    for (int i = 0; i < 200 && !hit; ++i) {   // the file may come too late: again
        Rig rig;
        rig.add(1, L"a.jpg");
        std::atomic<bool> done{false};
        std::thread other([&] {
            while (!done && !fs::exists(rig.dir)) {}
            std::ofstream(rig.dir / L"stray") << "theirs";
        });
        std::wstring detail;
        try {
            rig.run();
        } catch (const ConvertError& e) {
            detail = e.detail;
        }
        done = true;
        other.join();
        hit = detail.find(L"neither empty nor a catalog") != std::wstring::npos;
        if (!hit) continue;
        CHECK(fs::exists(rig.dir / L"stray"));
        CHECK(detail.find(tr(Str::ConvertNotRemoved)) != std::wstring::npos);
        CHECK(detail.find(std::wstring(L"new.otaru") + wchar_t(fs::path::preferred_separator) + L"stray") != std::wstring::npos);
    }
    CHECK(hit);
}

// Another program finishes a catalog at the same place after the check: it is not ours, so nothing in it is written or deleted, cancelled or not.
void another_catalog_untouched() {
    for (const bool cancel : {false, true}) {
        Rig rig, other;
        full_source(rig);
        full_source(other);
        convert_test::Stamp theirs;
        try {
            rig.run(rig.dir, [&](Str stage, size_t done, size_t) {
                if (stage == Str::ConvertStageFind) {
                    other.run(rig.dir);
                    theirs = FolderStamp(rig.dir);
                }
                if (cancel && stage == Str::ConvertStageCollections && done == 0) rig.stop = true;
            });
            CHECK(!"written");
        } catch (const ConvertError& e) {
            CHECK(e.text == Str::ConvertTargetExists);
        } catch (const Cancelled&) {
            CHECK(!"got as far as the collections");
        }
        CHECK(theirs.contains(L"catalog.json") && theirs.contains(L"conversion-report.txt"));
        CHECK(FolderStamp(rig.dir) == theirs);
    }
}

// A file with one of the catalog's names that turns up in the new folder is somebody's: it is not written over, not deleted, and named.
void fixed_names_untouched() {
    for (const fs::path& name : {fs::path(L"conversion-report.txt"), fs::path(L"collections.json"), fs::path(L"library") / L"metadata.json",
                                fs::path(L"library") / L"photos.json"})
        for (const bool cancel : {false, true}) {
            Rig rig;
            full_source(rig);
            try {
                rig.run(rig.dir, [&](Str stage, size_t done, size_t) {
                    if (stage != Str::ConvertStageRecords || done) return;
                    make_file(rig.dir / name, "theirs");
                    rig.stop = cancel;
                });
                CHECK(!"written");
            } catch (const ConvertError& e) {
                CHECK(e.text == (cancel ? Str::ConvertNotRemoved : Str::ConvertWriteFailed));
                CHECK(e.detail.find(name.begin()->wstring()) != std::wstring::npos);
            } catch (const Cancelled&) {
                CHECK(!"nothing was said about the file");
            }
            const convert_test::Stamp left = FolderStamp(rig.dir);
            CHECK_EQ(left.size(), size_t(name.has_parent_path() ? 2 : 1));
            CHECK(left.contains(name.wstring()) && std::get<0>(left.at(name.wstring())) == 6);
        }
}

// Below the first folder the disk does not have nothing is looked for: a path of thousands of levels costs nothing.
void deep_missing_folder() {
    Rig rig;
    make_file(rig.photos / L"Sub" / L"b.jpg", "b");
    std::wstring deep = L"sub/";
    for (int i = 0; i < 5000; ++i) deep += L"level" + std::to_wstring(i % 10) + L"/";
    rig.add(1, deep + L"a.jpg", false);
    QElapsedTimer t;
    t.start();
    const Resolved r = resolve(rig.src, rig.stop, {});
    CHECK(t.elapsed() < 700);
    CHECK_EQ(r.found, size_t(0));
    CHECK(r.refs[0] && r.refs[0]->path.generic_wstring().find(L"/Sub/level0/level1/") != std::wstring::npos && r.refs[0]->path.generic_wstring().ends_with(L"/a.jpg"));
}

// A folder that was made and will not go, though it is empty (it is a program's current folder), is named too.
void empty_folder_named() {
    if (otaru::kMac) return;   // a Mac removes a folder though it is a program's current one
    Rig rig;
    full_source(rig);
    const fs::path was = fs::current_path();
    try {
        rig.run(rig.dir, [&](Str stage, size_t done, size_t) {
            if (stage != Str::ConvertStageRecords || done) return;
            fs::current_path(rig.dir);
            rig.stop = true;
        });
        CHECK(!"written");
    } catch (const ConvertError& e) {
        CHECK(e.text == Str::ConvertNotRemoved);
        CHECK(e.detail.ends_with(L"new.otaru"));
    } catch (const Cancelled&) {
        CHECK(!"nothing was said about the folder");
    }
    fs::current_path(was);
}

void photos_written_last() {
    Rig rig;
    full_source(rig);
    std::set<Str> seen;
    rig.run(rig.dir, [&](Str stage, size_t done, size_t) {
        seen.insert(stage);
        if (stage != Str::ConvertStagePhotos || done == 0) CHECK(!fs::exists(rig.dir / L"library" / L"photos.json"));
    });
    CHECK_EQ(seen.size(), size_t(5));   // the look at the target, and the four that write
    CHECK(fs::exists(rig.dir / L"library" / L"photos.json"));
    CHECK(fs::exists(rig.dir / L"conversion-report.txt"));
    CHECK(!fs::exists(rig.dir / L"catalog.lock"));
}

void source_untouched_write() {
    Rig rig;
    full_source(rig);
    rig.add(20, L"gone.jpg", false);
    const convert_test::Stamp source = FolderStamp(rig.source), photos = FolderStamp(rig.photos);
    rig.run();
    CHECK(FolderStamp(rig.source) == source);
    CHECK(FolderStamp(rig.photos) == photos);
}

std::wstring file_text(const fs::path& p) {
    QFile f(QString::fromStdWString(p.wstring()));
    CHECK(f.open(QIODevice::ReadOnly | QIODevice::Text));
    return QString::fromUtf8(f.readAll()).toStdWString();
}

void report_en_ko() {
    static_assert(int(Str::LossTextGone) - int(Str::LossRootNotChosen) + 1 == int(Loss::Count), "one title per Loss, in its order");
    Report all, none;
    for (size_t k = 0; k < size_t(Loss::Count); ++k) all.add(Loss(k), L"item" + std::to_wstring(k));
    for (const Lang lang : {Lang::En, Lang::Ko}) {
        const std::wstring text = report_text(all, lang), empty = report_text(none, lang);
        CHECK(empty.find(tr(Str::ConvertNoDevelop, lang)) != std::wstring::npos);
        CHECK(text.find(tr(Str::ConvertNoDevelop, lang)) != std::wstring::npos);
        for (size_t k = 0; k < size_t(Loss::Count); ++k) {
            const Str title = Str(int(Str::LossRootNotChosen) + int(k));
            CHECK(tr(title, Lang::En) != tr(title, Lang::Ko));
            CHECK(text.find(tr(title, lang)) != std::wstring::npos);
            CHECK(empty.find(tr(title, lang)) == std::wstring::npos);
            CHECK(text.find(L"item" + std::to_wstring(k)) != std::wstring::npos);
        }
    }
    Report r;
    r.add(Loss::Stack, L"", L"", 7);
    for (const wchar_t* n : {L"one", L"two", L"three"}) r.add(Loss::MissingFile, n);
    CHECK_EQ(r.count(Loss::Stack), size_t(7));
    CHECK_EQ(r.count(Loss::MissingFile), size_t(3));
    const std::wstring cut = report_text(r, Lang::En, 2);
    CHECK(cut.find(L"two") != std::wstring::npos && cut.find(L"three") == std::wstring::npos);
    CHECK(cut.find(L"and 1 more") != std::wstring::npos);
    CHECK(cut.find(L"(7)") != std::wstring::npos);

    set_language(Lang::Ko);
    Rig rig;
    rig.add(1, L"a.jpg");
    rig.add(2, L"없는 사진.jpg", false);
    rig.run();
    set_language(Lang::En);
    CHECK(file_text(rig.dir / L"conversion-report.txt") == report_text(rig.report, Lang::Ko));
}

}  // namespace

int main() {
    for (auto* test : {round_trip, opens_like_untouched, case_from_disk, missing_kept, root_moved, mac_root_needs_folder, two_rows_one_file,
                       copies_in_collections, long_names_survive_reopen, every_change_reported, target_refused, write_failure_cleans,
                       cancel_cleans, cleanup_stays_inside, open_failure_names_the_rest, empty_folder_named, photos_written_last, source_untouched_write,
                       report_en_ko, another_catalog_untouched, fixed_names_untouched, deep_missing_folder}) {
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
