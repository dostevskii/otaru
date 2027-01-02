// convert_lrcat (plan 32 task 3): small Lightroom Classic catalogs, made here with Qt SQL, read by read_lrcat. Every read checks that the catalog's folder
// is as it was (names, sizes, times, SHA-256) and that the temp folder is gone. No window; everything is inside a QTemporaryDir, the temp folder too.
#include <QCoreApplication>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/edits.hpp"
#include "app/metadata_store.hpp"
#include "convert/lrcat.hpp"
#include "convert/resolve.hpp"
#include "convert/write_catalog.hpp"
#include "engine/paths.hpp"
#include "tests/check.hpp"
#include "tests/convert_fixture.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace otaru::convert;
using convert_test::FolderStamp;
using convert_test::LrcatBuilder;
using convert_test::make_file;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kSharing = 32, kDiskFull = 112, kCrc = 23;   // Win32 errors

QString q(const fs::path& p) { return QString::fromStdWString(p.generic_wstring()); }
fs::path beside(fs::path p, const wchar_t* suffix) { return p += suffix; }

bool mentions(const Report& r, Loss k, const std::wstring& text) {
    return std::ranges::any_of(r.losses[size_t(k)],
                               [&](const LossItem& i) { return i.what.find(text) != std::wstring::npos || i.why.find(text) != std::wstring::npos; });
}
size_t all_losses(const Report& r) {
    size_t n = 0;
    for (size_t k = 0; k < size_t(Loss::Count); ++k) n += r.losses[k].size();
    return n;
}

// <tmp>\lr\Catalog.lrcat (open in `b` until a read), <tmp>\photos (its one root), <tmp>\temp (the process's temp folder while the rig lives)
struct Rig {
    QTemporaryDir tmp;
    fs::path base = fs::path(tmp.path().toStdWString()).make_preferred(), lr = base / L"lr", photos = base / L"photos", temp = base / L"temp",
             lrcat = lr / L"Catalog.lrcat";
    QByteArray was = qgetenv("TMP");
    std::atomic<bool> stop{false};
    Report report;
    std::optional<LrcatBuilder> b;
    qint64 root = 0, top = 0;
    Rig() {
        for (const fs::path& p : {lr, photos, temp}) fs::create_directories(p);
        qputenv("TMP", QString::fromStdWString(temp.wstring()).toUtf8());
        b.emplace(lrcat);
        root = b->root(q(photos) + "/", "../photos/");
        top = b->folder(root, "");
    }
    ~Rig() { qputenv("TMP", was); }
    qint64 photo(const QString& base_name, const QVariant& rating = {}, const QVariant& pick = 0.0, const QString& label = QStringLiteral("")) {
        return b->image(b->file(top, base_name, "ARW"), rating, pick, label);
    }
    // the read, with what must hold after every one
    SourceCatalog read(const Progress& progress = {}) {
        b.reset();
        const convert_test::Stamp before = FolderStamp(lr);
        const size_t losses = all_losses(report);
        const auto after = [&] {
            CHECK(FolderStamp(lr) == before);
            CHECK(fs::is_empty(temp));
        };
        try {
            SourceCatalog c = read_lrcat(lrcat, report, stop, progress);
            after();
            check_valid(c);
            return c;
        } catch (...) {
            after();
            CHECK_EQ(all_losses(report), losses);
            throw;
        }
    }
    std::optional<Str> refused(const Progress& progress = {}) {
        try {
            read(progress);
        } catch (const ConvertError& e) {
            CHECK(!e.detail.empty());
            return e.text;
        }
        return std::nullopt;
    }
    // The files as a killed program leaves them: a snapshot taken while `b` has them open.
    void crash() {
        const fs::path snap = base / L"snap";
        fs::create_directories(snap);
        for (const wchar_t* s : {L"", L"-wal", L"-journal"})
            if (fs::exists(beside(lrcat, s))) fs::copy_file(beside(lrcat, s), beside(snap / L"Catalog.lrcat", s));
        b.reset();
        fs::remove_all(lr);
        fs::rename(snap, lr);
    }
    // What resolve and write_catalog do not check themselves
    static void check_valid(const SourceCatalog& c) {
        std::set<int64_t> ids;
        for (const SourcePhoto& p : c.photos) {
            CHECK(!p.master || ids.contains(p.master));
            CHECK(ids.insert(p.id).second);
            CHECK(p.root < c.roots.size());
            CHECK(valid(p.meta));
            CHECK(is_photo_file(p.relative));
        }
        for (const SourceCollection& k : c.collections)
            for (const int64_t id : k.photos) CHECK(ids.contains(id));
    }
};

const SourcePhoto* named(const SourceCatalog& c, const std::wstring& stem) {
    for (const SourcePhoto& p : c.photos)
        if (!p.master && fs::path(p.relative).stem().wstring() == stem) return &p;
    return nullptr;
}
const SourceCollection* collection(const SourceCatalog& c, const std::wstring& name) {
    for (const SourceCollection& k : c.collections)
        if (k.name == name) return &k;
    return nullptr;
}
int rating_of(const SourceCatalog& c, const std::wstring& stem) {
    const SourcePhoto* p = named(c, stem);
    return p ? p->meta.rating : -1;
}

// M7l: the numbers of the new catalog, opened again, are the numbers SQL gives for the source.
void counts_match() {
    Rig rig;
    const char* labels[] = {"", "Red", "Yellow", "Green", "Blue", "Purple"};
    std::vector<qint64> photos, keywords;
    std::vector<QString> texts;
    for (int i = 0; i < 40; ++i) {
        const QString name = QStringLiteral("P%1").arg(i, 3, 10, QLatin1Char('0'));
        make_file(rig.photos / (name.toStdWString() + L".ARW"), name.toStdString());
        photos.push_back(rig.photo(name, i % 7 == 6 ? QVariant() : QVariant(i % 7 % 6), i % 5 == 1 ? 1.0 : i % 5 == 2 ? -1.0 : 0.0, labels[i % 6]));
    }
    const qint64 none = rig.b->keyword({});
    for (int i = 0; i < 12; ++i) {   // three trees of four levels
        const QString name = QStringLiteral("k%1").arg(i);
        keywords.push_back(rig.b->keyword(name, i % 4 ? QVariant(keywords.back()) : QVariant(none)));
        texts.push_back(i % 4 ? texts.back() + " > " + name : name);
        for (int p = i; p < 40; p += i + 2) rig.b->tag(photos[size_t(p)], keywords.back());
    }
    const qint64 outer = rig.b->collection("Trips", {}, "group"), inner = rig.b->collection("Japan", outer, "group");
    const std::vector<std::pair<QString, qint64>> collections{{"Loose", rig.b->collection("Loose")},
                                                              {"Trips > All", rig.b->collection("All", outer)},
                                                              {"Trips > Japan > Kyoto", rig.b->collection("Kyoto", inner)},
                                                              {"Trips > Japan > Otaru", rig.b->collection("Otaru", inner)},
                                                              {"Empty", rig.b->collection("Empty")}};
    for (int i = 0; i < 4; ++i)
        for (int p = i; p < 40; p += 2 * i + 1) rig.b->member(collections[size_t(i)].second, photos[size_t(p)]);

    const auto sql = [&](const QString& where) { return rig.b->exec("SELECT count(*) FROM " + where).toInt(); };
    std::map<int, int> rating, flag, label;
    for (int i = 0; i <= 5; ++i) rating[i] = sql(QStringLiteral("Adobe_images WHERE ifnull(rating, 0) = %1").arg(i));
    for (int i = 0; i < 3; ++i) flag[i] = sql(QStringLiteral("Adobe_images WHERE pick = %1").arg(i == 2 ? -1 : i));
    for (int i = 0; i < 6; ++i) label[i] = sql(QStringLiteral("Adobe_images WHERE colorLabels = '%1'").arg(labels[i]));
    std::map<std::wstring, int> tagged, members;
    for (size_t i = 0; i < keywords.size(); ++i) tagged[texts[i].toStdWString()] = sql(QStringLiteral("AgLibraryKeywordImage WHERE tag = %1").arg(keywords[i]));
    for (const auto& [name, id] : collections) members[name.toStdWString()] = sql(QStringLiteral("AgLibraryCollectionImage WHERE collection = %1").arg(id));

    const SourceCatalog c = rig.read();
    CHECK_EQ(all_losses(rig.report), size_t(0));
    const Resolved r = resolve(c, rig.stop, {});
    CHECK_EQ(r.found, size_t(40));
    const fs::path dir = rig.base / L"out" / L"new.otaru";
    write_catalog(c, r, dir, rig.report, rig.stop, {});
    CHECK_EQ(all_losses(rig.report), size_t(0));

    const auto cat = Catalog::open(dir, false);
    EditStore edits(cat->edits_dir());
    const MetadataStore metadata(cat->metadata_file());
    const CollectionStore store(cat->collections_file());
    std::map<int, int> rating2, flag2, label2;
    std::map<std::wstring, int> tagged2, members2;
    CHECK_EQ(cat->photos().size(), size_t(40));
    for (const PhotoRef& p : cat->photos()) {
        const auto record = edits.load(p);
        const PhotoMeta m = record ? record->start_meta : PhotoMeta{};
        ++rating2[m.rating];
        ++flag2[int(m.flag)];
        ++label2[int(m.label)];
        for (const std::wstring& k : metadata.get(p.path).keywords) ++tagged2[k];
    }
    for (const Collection& k : store.list()) members2[k.name] = int(store.photos_of(k.id, cat->photos()).size());
    CHECK(rating2 == rating);
    CHECK(flag2 == flag);
    CHECK(label2 == label);
    CHECK(tagged2 == tagged);
    CHECK(members2 == members);
}

void wal_rows_read() {
    Rig rig;
    rig.b->exec("PRAGMA journal_mode = WAL");
    rig.b->exec("PRAGMA wal_autocheckpoint = 0");
    const qint64 id = rig.photo("a");
    rig.b->exec("PRAGMA wal_checkpoint(TRUNCATE)");
    rig.b->exec("UPDATE Adobe_images SET rating = 4 WHERE id_local = ?", {id});
    rig.crash();
    CHECK(fs::file_size(beside(rig.lrcat, L"-wal")) > 0);
    CHECK_EQ(rating_of(rig.read(), L"a"), 4);
    CHECK(!fs::exists(beside(rig.lrcat, L"-shm")));
    fs::remove(beside(rig.lrcat, L"-wal"));   // the rating was in the -wal only
    CHECK_EQ(rating_of(rig.read(), L"a"), 0);
}

void hot_journal_copied() {
    Rig rig;
    rig.b->exec("BEGIN");
    for (int i = 0; i < 3000; ++i) rig.photo(QStringLiteral("p%1").arg(i), 1, 0.0, "Red");
    rig.b->exec("COMMIT");
    rig.b->exec("PRAGMA cache_size = 5");   // the pages are written before the commit
    rig.b->exec("BEGIN");
    rig.b->exec("UPDATE Adobe_images SET rating = 5, colorLabels = 'Blue'");
    rig.crash();
    const auto changed = [](const SourceCatalog& c) { return std::ranges::count_if(c.photos, [](const SourcePhoto& p) { return p.meta.rating != 1; }); };
    const SourceCatalog c = rig.read();
    CHECK_EQ(c.photos.size(), size_t(3000));
    CHECK_EQ(changed(c), 0);
    fs::remove(beside(rig.lrcat, L"-journal"));   // without it the half written state is read
    CHECK(changed(rig.read()) > 0);
}

// A journal that names a super-journal: SQLite looks for that file wherever it is said to be and, when it is gone, takes the half written state for the
// whole one. Refused before SQLite opens anything.
void super_journal_refused() {
    Rig rig;
    rig.b->exec("BEGIN");
    for (int i = 0; i < 3000; ++i) rig.photo(QStringLiteral("p%1").arg(i), 1, 0.0, "Red");
    rig.b->exec("COMMIT");
    rig.b->exec("PRAGMA cache_size = 5");
    rig.b->exec("BEGIN");
    rig.b->exec("UPDATE Adobe_images SET rating = 5, colorLabels = 'Blue'");
    rig.crash();
    const std::string name = narrow((rig.base / L"gone" / L"C.lrcat-mj0123AB9CD").wstring());   // on this disk, and not there
    const auto be = [](uint32_t v) {
        std::string s;
        for (int k = 24; k >= 0; k -= 8) s += char(v >> k);
        return s;
    };
    uint32_t sum = 0;
    for (const char ch : name) sum += uint32_t(ch);
    std::ofstream(beside(rig.lrcat, L"-journal"), std::ios::binary | std::ios::app)
        << be(0x40000000 / 4096 + 1) << name << be(uint32_t(name.size())) << be(sum) << "\xd9\xd5\x05\xf9\x20\xa1\x63\xd7";
    CHECK(rig.refused() == Str::ConvertInUse);
}

// Only a real table is read: a view may be a query that never ends, a virtual table is a module's code.
void only_real_tables() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    rig.photo("a");
    b.exec("DROP TABLE AgLibraryFolderStack");
    b.exec("CREATE VIEW AgLibraryFolderStack AS SELECT 1 AS id_local");
    b.exec("DROP TABLE AgLibraryCollectionStack");
    b.exec("CREATE VIRTUAL TABLE AgLibraryCollectionStack USING rtree(id_local, low, high)");
    b.exec("INSERT INTO AgLibraryCollectionStack VALUES (1, 0, 1)");
    CHECK_EQ(rig.read().photos.size(), size_t(1));
    CHECK_EQ(rig.report.count(Loss::Stack), size_t(0));
    CHECK(mentions(rig.report, Loss::TableMissing, L"AgLibraryFolderStack"));
    CHECK(mentions(rig.report, Loss::TableMissing, L"AgLibraryCollectionStack"));
    Rig needed;
    needed.photo("a");
    needed.b->exec("ALTER TABLE Adobe_images RENAME TO other");
    needed.b->exec("CREATE VIEW Adobe_images AS SELECT * FROM other");
    CHECK(needed.refused() == Str::ConvertNotLightroom);
}

// The order of a collection's photos needs no id_local in its table of members
void members_without_id() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    const qint64 a = rig.photo("a"), z = rig.photo("z"), k = b.collection("K");
    b.exec("DROP TABLE AgLibraryCollectionImage");
    b.exec("CREATE TABLE AgLibraryCollectionImage (collection, image, positionInCollection)");
    for (const qint64 image : {z, a}) b.exec("INSERT INTO AgLibraryCollectionImage (collection, image) VALUES (?, ?)", {k, image});
    const SourceCatalog c = rig.read();
    CHECK(collection(c, L"K") && collection(c, L"K")->photos == std::vector<int64_t>({z, a}));
}

// A long name that is its own parent does not multiply: neither in the photos' keywords nor in the report.
void long_names_bounded() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    const qint64 photo = rig.photo("a"), top = b.keyword(QString(20000, u'k')), set = b.collection(QString(20000, u's'), {}, "group");
    b.exec("UPDATE AgLibraryKeyword SET parent = id_local");
    b.exec("UPDATE AgLibraryCollection SET parent = id_local");
    for (int i = 0; i < 40; ++i) {
        const qint64 child = b.keyword("child", top);
        if (i % 2) b.tag(photo, child);
        b.collection("inner", set);
    }
    const SourceCatalog c = rig.read();
    size_t characters = 0;
    for (const auto& kind : rig.report.losses)
        for (const LossItem& i : kind) characters += i.what.size() + i.why.size();
    for (const std::wstring& k : named(c, L"a")->metadata.keywords) characters += k.size();
    for (const SourceCollection& k : c.collections)
        for (const std::wstring& s : k.sets) characters += s.size();
    CHECK_EQ(named(c, L"a")->metadata.keywords.size(), size_t(20));
    CHECK_EQ(c.collections.size(), size_t(40));
    CHECK(characters < 100 * 2000);
}

// What points at a row that is not there, and the sets with nothing in them: a number each.
void lost_links_counted() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    const qint64 a = rig.photo("a"), z = rig.photo("z"), city = b.insert("AgInternedIptcCity", "value", {"Otaru"});
    b.tag(a, 999999);
    b.tag(z, 999999);
    b.tag(888888, 999999);   // of no photo: nothing is lost
    b.insert("AgHarvestedIptcMetadata", "image, cityRef, creatorRef", {a, city, 777777});
    b.insert("AgHarvestedIptcMetadata", "image, cityRef, countryRef", {z, 777777, 777777});
    const qint64 full = b.collection("Full", {}, "group"), empty = b.collection("Empty", {}, "group");
    b.collection("In", full);
    b.collection("Empty too", empty, "group");
    const SourceCatalog c = rig.read();
    CHECK(named(c, L"a") && named(c, L"a")->metadata.fields[size_t(MetaField::City)] == L"Otaru");
    CHECK_EQ(rig.report.count(Loss::KeywordGone), size_t(2));
    CHECK_EQ(rig.report.count(Loss::TextGone), size_t(3));
    CHECK_EQ(rig.report.count(Loss::EmptySet), size_t(2));
    CHECK_EQ(all_losses(rig.report), size_t(3));   // a line each
    Rig none;   // without the tables they point into, those are what is named
    none.b->tag(none.photo("a"), 999999);
    none.b->insert("AgHarvestedIptcMetadata", "image, cityRef", {none.photo("b"), 777777});
    none.b->exec("DROP TABLE AgLibraryKeyword");
    none.b->exec("DROP TABLE AgInternedIptcCity");
    none.read();
    CHECK_EQ(none.report.count(Loss::KeywordGone) + none.report.count(Loss::TextGone), size_t(0));
    CHECK_EQ(none.report.count(Loss::TableMissing), size_t(2));
}

void lock_refused() {
    Rig rig;
    rig.photo("a");
    make_file(beside(rig.lrcat, L".lock"), "lightroom");
    CHECK(lightroom_lock(rig.lrcat));
    CHECK(rig.refused() == Str::ConvertInUse);
    CHECK(fs::exists(beside(rig.lrcat, L".lock")));
    fs::remove(beside(rig.lrcat, L".lock"));
    CHECK(!lightroom_lock(rig.lrcat));
    CHECK(!rig.refused());
    CHECK(tr(Str::ConvertInUse, Lang::Ko).find(L"Lightroom을 닫고 다시 하세요") != std::wstring_view::npos);
    // Lightroom starts while the catalog is being copied
    try {
        read_lrcat(rig.lrcat, rig.report, rig.stop, [&](Str stage, size_t done, size_t) {
            if (stage == Str::ConvertStageCopy && done) make_file(beside(rig.lrcat, L".lock"), "lightroom");
        });
        CHECK(!"read");
    } catch (const ConvertError& e) {
        CHECK(e.text == Str::ConvertInUse);
    }
    CHECK(fs::is_empty(rig.temp));
}

void open_elsewhere_refused() {
    if (otaru::kMac) return;   // a sharing violation is Windows'; Lightroom's own .lock is lock_refused's
    Rig rig;
    rig.photo("a");
    const convert_test::Stamp before = FolderStamp(rig.lr);   // `b` still has it open
    try {
        read_lrcat(rig.lrcat, rig.report, rig.stop, {});
        CHECK(!"read");
    } catch (const ConvertError& e) {
        CHECK(e.text == Str::ConvertInUse);
    }
    CHECK(FolderStamp(rig.lr) == before);
    CHECK(fs::is_empty(rig.temp));
    CHECK(!rig.refused());   // closed
}

void changed_while_copying() {
    const auto copy = [](Rig& rig, const CopyHooks& hooks) -> std::optional<Str> {
        rig.b.reset();
        try {
            copy_source(rig.lrcat, rig.temp, rig.stop, {}, hooks);
        } catch (const ConvertError& e) {
            return e.text;
        }
        return std::nullopt;
    };
    {
        Rig rig;
        CHECK(!copy(rig, {}));
        CHECK(fs::exists(rig.temp / L"catalog.lrcat"));
    }
    {   // a -wal that was not there
        Rig rig;
        CopyHooks h;
        h.on_chunk = [&](uint64_t) {
            make_file(beside(rig.lrcat, L"-wal"), "new");
            return true;
        };
        CHECK(copy(rig, h) == Str::ConvertChanged);
    }
    {   // the catalog, already copied, written to while its -wal is
        Rig rig;
        make_file(beside(rig.lrcat, L"-wal"), "wal");
        CopyHooks h;
        h.on_chunk = [&](uint64_t bytes) {
            if (bytes == 3) fs::last_write_time(rig.lrcat, fs::last_write_time(rig.lrcat) + std::chrono::seconds(5));
            return true;
        };
        CHECK(copy(rig, h) == Str::ConvertChanged);
    }
    {   // the -wal gone (Lightroom started and closed) before its turn
        Rig rig;
        make_file(beside(rig.lrcat, L"-wal"), "wal");
        CopyHooks h;
        h.on_chunk = [&](uint64_t bytes) {
            if (bytes > 3) fs::remove(beside(rig.lrcat, L"-wal"));
            return true;
        };
        CHECK(copy(rig, h) == Str::ConvertChanged);
    }
    const auto fault = [&](bool write, uint32_t error) {
        Rig rig;
        CopyHooks h;
        h.fault = [=](bool w, uint64_t) { return w == write ? error : 0; };
        return copy(rig, h);
    };
    CHECK(fault(true, kDiskFull) == Str::ConvertNoSpace);
    CHECK(fault(true, kCrc) == Str::ConvertCopyFailed);
    CHECK(fault(false, kCrc) == Str::ConvertUnreadable);
    CHECK(fault(false, kSharing) == Str::ConvertInUse);
}

void fill(Rig& rig) {   // something in every table
    LrcatBuilder& b = *rig.b;
    const qint64 a = rig.photo("a", 3), c = b.image(b.file(rig.top, "a", "ARW"), 4, 0.0, "Red", a), set = b.collection("Set", {}, "group"),
                 one = b.collection("One", set), k = b.keyword("sea", b.keyword({}));
    b.member(one, a);
    b.member(one, c);
    b.tag(a, k);
    b.insert("AgLibraryKeywordSynonym", "keyword, name", {k, "ocean"});
    b.insert("AgLibraryIPTC", "image, caption, copyright", {a, "Caption", "Copyright"});
    b.insert("AgHarvestedIptcMetadata", "image, creatorRef, locationRef, cityRef, stateRef, countryRef",
             {a, b.insert("AgInternedIptcCreator", "value", {"Creator"}), b.insert("AgInternedIptcLocation", "value", {"Pier"}),
              b.insert("AgInternedIptcCity", "value", {"Otaru"}), b.insert("AgInternedIptcState", "value", {"Hokkaido"}),
              b.insert("AgInternedIptcCountry", "value", {"Japan"})});
    b.insert("AgLibraryPublishedCollection", "name", {"Flickr"});
    b.insert("AgLibraryFolderStack", "collapsed", {1});
    b.insert("AgLibraryFolderStack", "collapsed", {0});
    b.insert("AgLibraryCollectionStack", "collection", {one});
    b.insert("Adobe_imageDevelopSettings", "image, croppedWidth, croppedHeight", {a, "uncropped", "uncropped"});
}

void source_untouched_ok() {
    Rig rig;
    fill(rig);
    rig.b.reset();
    fs::permissions(rig.lrcat, fs::perms::owner_read, fs::perm_options::replace);   // the read-only attribute
    size_t last = 0, end = 0;
    bool read_seen = false;
    SourceCatalog c;
    std::thread([&] {   // as the window: not the main thread
        c = rig.read([&](Str stage, size_t done, size_t total) {
            if (stage == Str::ConvertStageRead && !read_seen) {
                read_seen = true;
                last = 0;
            }
            CHECK(done >= last && done <= total);
            last = done;
            end = total;
        });
    }).join();
    fs::permissions(rig.lrcat, fs::perms::owner_write, fs::perm_options::add);
    CHECK(read_seen && last == end);
    CHECK(c.source_folder == rig.lr);
    CHECK_EQ(c.photos.size(), size_t(2));
    CHECK(c.roots.size() == 1 && c.roots[0].original == rig.photos.generic_wstring() + L"/" && fs::equivalent(c.roots[0].folder, rig.photos));
    const SourcePhoto* a = named(c, L"a");
    CHECK(a && a->metadata.fields == std::array<std::wstring, kMetaFieldCount>{L"", L"Caption", L"Creator", L"Copyright", L"Pier", L"Otaru", L"Hokkaido", L"Japan"});
    CHECK(a && a->metadata.keywords == std::vector<std::wstring>{L"sea"});
    const SourceCollection* one = collection(c, L"One");
    CHECK(one && one->sets == std::vector<std::wstring>{L"Set"} && one->photos.size() == 2);
    CHECK_EQ(rig.report.count(Loss::Stack), size_t(3));
    CHECK(mentions(rig.report, Loss::Published, L"Flickr"));
    CHECK(mentions(rig.report, Loss::Synonym, L"ocean"));
    CHECK_EQ(all_losses(rig.report), size_t(3));
}

void source_untouched_fail() {   // the checks are Rig::read's
    Rig rig;
    fill(rig);
    rig.b->exec("DROP TABLE AgLibraryFile");
    CHECK(rig.refused() == Str::ConvertNotLightroom);
    fs::remove(rig.lrcat);
    CHECK(rig.refused() == Str::ConvertUnreadable);
}

void source_untouched_cancel() {
    size_t calls = 0;
    for (size_t at = 1; at < 200; ++at) {   // at every progress call there is
        Rig rig;
        fill(rig);
        calls = 0;
        bool cancelled = false;
        try {
            rig.read([&](Str, size_t, size_t) { rig.stop = ++calls >= at; });
        } catch (const Cancelled&) {
            cancelled = true;
        }
        if (!cancelled) {
            CHECK(at > 15 && calls < at);
            return;
        }
    }
    CHECK(!"never read to the end");
}

// Something keeps a file of the temp folder open: whatever the outcome, the folder is named.
void temp_left_named() {
    if (otaru::kMac) return;   // a Mac removes a file that is open
    enum class End { Ok, Fail, Cancel };
    for (const End end : {End::Ok, End::Fail, End::Cancel}) {
        Rig rig;
        fill(rig);
        if (end == End::Fail) {   // two rows with one id: found once the reading has begun
            rig.b->exec("DROP TABLE AgLibraryRootFolder");
            rig.b->exec("CREATE TABLE AgLibraryRootFolder (id_local, absolutePath, relativePathFromCatalog)");
            rig.b->exec("INSERT INTO AgLibraryRootFolder VALUES (1, 'C:/a/', NULL), (1, 'C:/b/', NULL)");
        }
        rig.b.reset();
        std::ifstream hold;
        std::wstring said;
        Str text = Str::Count;
        try {
            read_lrcat(rig.lrcat, rig.report, rig.stop, [&](Str stage, size_t, size_t) {
                if (stage != Str::ConvertStageRead || hold.is_open()) return;
                for (const auto& e : fs::recursive_directory_iterator(rig.temp))
                    if (e.path().extension() == L".lrcat") hold.open(e.path(), std::ios::binary);
                rig.stop = end == End::Cancel;
            });
            CHECK(end == End::Ok);
            CHECK_EQ(rig.report.count(Loss::TempLeft), size_t(1));
            if (rig.report.count(Loss::TempLeft)) said = rig.report.losses[size_t(Loss::TempLeft)][0].what;
        } catch (const ConvertError& e) {
            text = e.text;
            said = e.detail;
        } catch (const Cancelled&) {
            CHECK(!"nothing was said about the folder");
        }
        CHECK(hold.is_open());
        CHECK(text == (end == End::Ok ? Str::Count : end == End::Fail ? Str::ConvertUnreadable : Str::ConvertNotRemoved));
        CHECK(!fs::is_empty(rig.temp));
        if (!fs::is_empty(rig.temp)) CHECK(said.find(fs::directory_iterator(rig.temp)->path().wstring()) != std::wstring::npos);
    }
}

void missing_optional_table() {
    for (const char* table : {"AgLibraryKeyword", "AgLibraryKeywordImage", "AgLibraryKeywordSynonym", "AgLibraryIPTC", "AgHarvestedIptcMetadata",
                              "AgInternedIptcCreator", "AgInternedIptcLocation", "AgInternedIptcCity", "AgInternedIptcState", "AgInternedIptcCountry",
                              "AgLibraryCollection", "AgLibraryCollectionImage", "AgLibraryPublishedCollection", "AgLibraryFolderStack",
                              "AgLibraryCollectionStack", "Adobe_imageDevelopSettings", "AgLibraryCollectionContent", "Adobe_AdditionalMetadata"}) {
        Rig rig;
        fill(rig);
        rig.b->exec(QStringLiteral("DROP TABLE ") + table);
        const SourceCatalog c = rig.read();
        const std::wstring name = QString(table).toStdWString();
        CHECK_EQ(c.photos.size(), size_t(2));
        CHECK_EQ(rating_of(c, L"a"), 3);
        CHECK_EQ(rig.report.count(Loss::TableMissing), size_t(1));
        CHECK(mentions(rig.report, Loss::TableMissing, name));
        CHECK(c.collections.empty() == (name == L"AgLibraryCollection" || name == L"AgLibraryCollectionImage"));
        const SourcePhoto* a = named(c, L"a");
        CHECK(a && a->metadata.keywords.empty() == (name == L"AgLibraryKeyword" || name == L"AgLibraryKeywordImage"));
        CHECK(a && a->metadata.fields[size_t(MetaField::Caption)].empty() == (name == L"AgLibraryIPTC"));
        CHECK(a && a->metadata.fields[size_t(MetaField::City)].empty() == (name == L"AgHarvestedIptcMetadata" || name == L"AgInternedIptcCity"));
        CHECK_EQ(rig.report.count(Loss::UnusedKeyword), size_t(0));
    }
    Rig rig;   // a column: the others of its table stay
    fill(rig);
    const std::vector<std::pair<QString, QString>> gone{{"AgLibraryIPTC", "caption"},
                                                        {"Adobe_images", "copyName"},
                                                        {"Adobe_images", "orientation"},
                                                        {"AgLibraryRootFolder", "relativePathFromCatalog"},
                                                        {"AgLibraryFile", "sidecarExtensions"},
                                                        {"AgLibraryCollection", "systemOnly"},
                                                        {"AgLibraryCollectionImage", "positionInCollection"}};
    for (const auto& [table, column] : gone) rig.b->exec("ALTER TABLE " + table + " DROP COLUMN " + column);
    const SourceCatalog c = rig.read();
    CHECK(named(c, L"a") && named(c, L"a")->metadata.fields[size_t(MetaField::Copyright)] == L"Copyright");
    CHECK(collection(c, L"One") && collection(c, L"One")->photos.size() == 2);
    CHECK_EQ(rig.report.count(Loss::TableMissing), gone.size());
    for (const auto& [table, column] : gone) CHECK(mentions(rig.report, Loss::TableMissing, (table + "." + column).toStdWString()));
}

void missing_required_column() {
    for (const auto& [table, column] : std::vector<std::pair<QString, QString>>{{"Adobe_images", "rating"},
                                                                                {"Adobe_images", "pick"},
                                                                                {"Adobe_images", "colorLabels"},
                                                                                {"Adobe_images", "masterImage"},
                                                                                {"Adobe_images", "rootFile"},
                                                                                {"AgLibraryFile", "baseName"},
                                                                                {"AgLibraryFile", "extension"},
                                                                                {"AgLibraryFile", "folder"},
                                                                                {"AgLibraryFolder", "pathFromRoot"},
                                                                                {"AgLibraryFolder", "rootFolder"}}) {
        Rig rig;
        rig.photo("a");
        rig.b->exec("ALTER TABLE " + table + " DROP COLUMN " + column);
        CHECK(rig.refused() == Str::ConvertNotLightroom);
    }
    const auto as_file = [](const std::string& bytes) {
        Rig rig;
        rig.b.reset();
        make_file(rig.lrcat, bytes);
        return rig.refused();
    };
    CHECK(as_file(std::string(100000, 'x')) == Str::ConvertNotLightroom);
    CHECK(as_file("") == Str::ConvertNotLightroom);
    Rig rig;   // another program's database
    for (const char* t : {"AgLibraryRootFolder", "AgLibraryFolder", "AgLibraryFile", "Adobe_images"}) rig.b->exec(QStringLiteral("DROP TABLE ") + t);
    rig.b->exec("CREATE TABLE bookmarks (url)");
    CHECK(rig.refused() == Str::ConvertNotLightroom);
}

void read_error_fails() {
    std::string bytes;
    {
        Rig rig;
        rig.b->exec("BEGIN");
        for (int i = 0; i < 3000; ++i) {
            const QString n = QStringLiteral("%1").arg(i, 4, 10, QLatin1Char('0'));
            const qint64 id = rig.photo("NAME" + n, 1, 0.0, "LABEL" + n);
            rig.b->tag(id, rig.b->keyword("WORD" + n));
            rig.b->insert("AgLibraryIPTC", "image, caption", {id, "CAPTION" + n});
            rig.b->member(rig.b->collection("SET" + n), id);
        }
        rig.b->exec("COMMIT");
        rig.b.reset();
        std::ifstream in(rig.lrcat, std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(in), {});
        CHECK(!rig.refused());
    }
    const auto with = [&](const std::string& b) {
        Rig rig;
        rig.b.reset();
        make_file(rig.lrcat, b);
        return rig.refused();
    };
    const size_t page = size_t(uint8_t(bytes[16])) << 8 | uint8_t(bytes[17]);
    for (const char* marker : {"NAME1500", "LABEL1500", "WORD1500", "CAPTION1500", "SET1500"}) {   // a page in the middle of each table
        const size_t at = bytes.find(marker);
        CHECK(at != std::string::npos);
        std::string b = bytes;
        std::fill_n(b.begin() + ptrdiff_t(at / page * page), page, '\0');
        CHECK(with(b) == Str::ConvertUnreadable);
    }
    CHECK(with(bytes.substr(0, bytes.size() / page / 2 * page)) == Str::ConvertUnreadable);   // cut off
}

void unknown_label_named() {
    Rig rig;
    rig.photo("a", {}, 0.0, "빨강");
    rig.photo("b", {}, 0.0, "To Print");
    rig.photo("c", {}, 0.0, "To Print");
    rig.photo("d", {}, 0.0, "red");
    rig.photo("e", {}, 0.0, "PURPLE");
    const SourceCatalog c = rig.read();
    for (const wchar_t* n : {L"a", L"b", L"c"}) CHECK(named(c, n) && named(c, n)->meta.label == Label::None);
    CHECK(named(c, L"d") && named(c, L"d")->meta.label == Label::Red);
    CHECK(named(c, L"e") && named(c, L"e")->meta.label == Label::Purple);
    const auto& items = rig.report.losses[size_t(Loss::LabelName)];
    CHECK_EQ(items.size(), size_t(2));
    for (const LossItem& i : items) CHECK((i.what == L"빨강" && i.count == 1) || (i.what == L"To Print" && i.count == 2));
}

void odd_values() {
    Rig rig;
    const std::vector<std::pair<QVariant, int>> ratings{{{}, 0}, {0, 0}, {5, 5}, {6, 0}, {3.0, 3}, {-1, 0}, {2.5, 0}, {"4", 4}, {"", 0}, {"x", 0}};
    const std::vector<std::pair<QVariant, Flag>> picks{{1, Flag::Pick}, {0.0, Flag::None}, {-1, Flag::Reject}, {-1.0, Flag::Reject}, {7, Flag::None}};
    for (size_t i = 0; i < ratings.size(); ++i) rig.photo(QStringLiteral("r%1").arg(i), ratings[i].first);
    for (size_t i = 0; i < picks.size(); ++i) rig.photo(QStringLiteral("f%1").arg(i), {}, picks[i].first);
    const SourceCatalog c = rig.read();
    for (size_t i = 0; i < ratings.size(); ++i) CHECK_EQ(rating_of(c, L"r" + std::to_wstring(i)), ratings[i].second);
    for (size_t i = 0; i < picks.size(); ++i) {
        const SourcePhoto* p = named(c, L"f" + std::to_wstring(i));
        CHECK(p && p->meta.flag == picks[i].second);
    }
    CHECK_EQ(rig.report.count(Loss::OddValue), size_t(5));   // 6, -1, 2.5, x; the flag 7
    for (const wchar_t* n : {L"r3.ARW", L"r5.ARW", L"r6.ARW", L"r9.ARW", L"f4.ARW"}) CHECK(mentions(rig.report, Loss::OddValue, n));

    Rig null;   // a flag that is NULL (the real column may hold one)
    null.photo("a");
    null.b->exec("ALTER TABLE Adobe_images DROP COLUMN pick");
    null.b->exec("ALTER TABLE Adobe_images ADD COLUMN pick");
    const SourceCatalog n = null.read();
    CHECK(named(n, L"a") && named(n, L"a")->meta.flag == Flag::None);
    CHECK_EQ(all_losses(null.report), size_t(0));
}

void keyword_tree() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    const qint64 a = rig.photo("a"), z = rig.photo("z"), none = b.keyword({}), trip = b.keyword("여행", none), japan = b.keyword("일본", trip),
                 kyoto = b.keyword("교토", japan), odd = b.keyword("a>b", none), below = b.keyword("x,y", odd), loop = b.keyword("loop", none),
                 left = b.keyword("left", none), right = b.keyword("right", left), number = b.keyword(2024, none);
    b.keyword("unused child", trip);
    b.exec("UPDATE AgLibraryKeyword SET parent = id_local WHERE id_local = ?", {loop});
    b.exec("UPDATE AgLibraryKeyword SET parent = ? WHERE id_local = ?", {right, left});
    for (const qint64 k : {kyoto, below, loop, right, number, none}) b.tag(a, k);
    b.tag(z, below);
    b.tag(z, 999999);   // no such keyword
    b.insert("AgLibraryKeywordSynonym", "keyword, name", {kyoto, "Kyoto"});
    const SourceCatalog c = rig.read();
    const SourcePhoto* p = named(c, L"a");
    CHECK(p != nullptr);
    if (!p) return;
    const auto has = [&](const std::wstring& k) { return std::ranges::count(p->metadata.keywords, k) == 1; };
    CHECK(has(L"여행 > 일본 > 교토"));
    CHECK(has(L"a b > x,y"));   // the ',' is the store's to change, and write_catalog's to report
    CHECK(has(L"2024"));
    CHECK_EQ(p->metadata.keywords.size(), size_t(5));   // the two rings stop: too long to be kept, which write_catalog reports
    for (const std::wstring& k : p->metadata.keywords) CHECK(k.size() < 1000);
    CHECK(named(c, L"z") && named(c, L"z")->metadata.keywords == std::vector<std::wstring>{L"a b > x,y"});
    const auto& changed = rig.report.losses[size_t(Loss::KeywordChanged)];
    CHECK(changed.size() == 1 && changed[0].what == L"a>b > x,y" && changed[0].why == L"a b > x,y" && changed[0].count == 2);
    const auto& unused = rig.report.losses[size_t(Loss::UnusedKeyword)];
    CHECK(unused.size() == 1 && unused[0].what == L"여행 > unused child");
    const auto& synonyms = rig.report.losses[size_t(Loss::Synonym)];
    CHECK(synonyms.size() == 1 && synonyms[0].what == L"여행 > 일본 > 교토" && synonyms[0].why == L"Kyoto");

    write_catalog(c, resolve(c, rig.stop, {}), rig.base / L"out" / L"new.otaru", rig.report, rig.stop, {});
    CHECK_EQ(rig.report.count(Loss::KeywordDropped), size_t(2));
}

void copies() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    make_file(rig.photos / L"a.ARW", "a");
    const qint64 file = b.file(rig.top, "a", "ARW");
    // the third copy's row comes before its original's, the fourth copy is one of a copy
    const qint64 third = b.image(file, 3, 0.0, "", 1000), a = 1000;
    b.exec("INSERT INTO Adobe_images (id_local, rootFile, rating, orientation) VALUES (1000, ?, 5, 'AB')", {file});
    const qint64 one = b.image(file, 1, 0.0, "", a), two = b.image(file, 2, 0.0, "", a), four = b.image(file, 4, 0.0, "", two);
    const qint64 lost = b.image(b.file(rig.top, "lost", "ARW"), 2, 0.0, "", 999999), self = b.image(b.file(rig.top, "self", "ARW"), 2);
    b.exec("UPDATE Adobe_images SET masterImage = id_local WHERE id_local = ?", {self});
    b.exec("UPDATE Adobe_images SET copyName = 'Black and white' WHERE id_local = ?", {two});
    const SourceCatalog c = rig.read();
    CHECK_EQ(c.photos.size(), size_t(5));
    for (const SourcePhoto& p : c.photos) CHECK(p.id == a ? p.master == 0 : p.master == a);
    CHECK_EQ(rig.report.count(Loss::Unplaced), size_t(2));
    CHECK(mentions(rig.report, Loss::Unplaced, L"lost.ARW"));
    CHECK(mentions(rig.report, Loss::Unplaced, L"self.ARW"));
    const auto& names = rig.report.losses[size_t(Loss::CopyName)];
    CHECK(names.size() == 1 && names[0].what.ends_with(L"a.ARW") && names[0].why == L"Black and white");
    const Resolved r = resolve(c, rig.stop, {});
    std::map<qint64, uint32_t> number;
    for (size_t i = 0; i < c.photos.size(); ++i) number[c.photos[i].id] = r.refs[i] ? r.refs[i]->copy : 99;
    CHECK(number == (std::map<qint64, uint32_t>{{a, 0}, {third, 1}, {one, 2}, {two, 3}, {four, 4}}));
    CHECK(!number.contains(lost));
}

void copy_keywords_differ() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    const qint64 sea = b.keyword("sea"), sky = b.keyword("sky"), file = b.file(rig.top, "a", "ARW"), a = b.image(file);
    const qint64 same = b.image(file, {}, 0.0, "", a), own = b.image(file, {}, 0.0, "", a);
    b.tag(a, sea);
    b.tag(a, sky);
    b.tag(same, sky);   // the same two, linked the other way round
    b.tag(same, sea);
    b.tag(own, sea);
    const SourceCatalog c = rig.read();
    write_catalog(c, resolve(c, rig.stop, {}), rig.base / L"out" / L"new.otaru", rig.report, rig.stop, {});
    CHECK_EQ(rig.report.count(Loss::CopyMetadata), size_t(1));
    CHECK(mentions(rig.report, Loss::CopyMetadata, L"a.ARW (2)"));
    CHECK_EQ(rig.report.count(Loss::UnusedKeyword), size_t(0));
}

void not_photos() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    const qint64 mov = b.image(b.file(rig.top, "clip", "MOV")), word = b.keyword("only on the clip"), all = b.collection("All");
    b.image(b.file(rig.top, "layers", "psd"));
    b.image(b.file(rig.top, "bare", ""));
    const qint64 pair = b.file(rig.top, "pair", "ARW"), xmp = b.file(rig.top, "side", "ARW"), a = b.image(pair);
    b.image(xmp);
    b.exec("UPDATE AgLibraryFile SET sidecarExtensions = 'JPG' WHERE id_local = ?", {pair});
    b.exec("UPDATE AgLibraryFile SET sidecarExtensions = 'xmp' WHERE id_local = ?", {xmp});
    b.tag(mov, word);
    b.member(all, mov);
    b.member(all, a);
    const SourceCatalog c = rig.read();
    CHECK_EQ(c.photos.size(), size_t(2));
    CHECK_EQ(rig.report.count(Loss::NotPhoto), size_t(3));
    for (const wchar_t* n : {L"clip.MOV", L"layers.psd", L"bare"}) CHECK(mentions(rig.report, Loss::NotPhoto, n));
    CHECK_EQ(rig.report.count(Loss::PairedJpeg), size_t(1));
    CHECK(mentions(rig.report, Loss::PairedJpeg, L"pair.JPG"));
    CHECK(mentions(rig.report, Loss::UnusedKeyword, L"only on the clip"));   // no photo that is carried over has it
    CHECK(collection(c, L"All") && collection(c, L"All")->photos == std::vector<int64_t>{a});
}

void relative_root() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    b.exec("UPDATE AgLibraryRootFolder SET absolutePath = 'Q:/was/here/' WHERE id_local = ?", {rig.root});
    const qint64 mac = b.root("/Volumes/Photos/"), gone = b.root("Q:/gone/", "../no such/"), share = b.root("//?/Q:/photos/"), sub = b.folder(rig.root, "2024/trip/");
    b.image(b.file(b.folder(mac, "x/"), "m", "ARW"));
    b.image(b.file(b.folder(gone, ""), "g", "ARW"));
    b.image(b.file(b.folder(share, ""), "s", "ARW"));
    b.image(b.file(sub, "deep", "ARW"));
    b.image(b.file(b.folder(rig.root, "2024/../../secret/"), "up", "ARW"));
    b.image(b.file(b.folder(rig.root, "2024\\.. \\"), "back", "ARW"));
    b.image(b.file(rig.top, "../name", "ARW"));
    b.image(b.file(rig.top, "D:/other", "ARW"));
    b.image(b.file(b.folder(999999, ""), "noroot", "ARW"));
    b.image(b.file(999999, "nofolder", "ARW"));
    b.image(999999);
    const SourceCatalog c = rig.read();
    CHECK_EQ(c.photos.size(), size_t(4));
    CHECK_EQ(c.roots.size(), size_t(4));
    CHECK_EQ(rig.report.count(Loss::Unplaced), size_t(7));
    for (const wchar_t* n : {L"up.ARW", L"back.ARW", L"name.ARW", L"other.ARW", L"noroot.ARW", L"nofolder.ARW"}) CHECK(mentions(rig.report, Loss::Unplaced, n));
    const auto root_of = [&](const wchar_t* n) { return named(c, n) ? c.roots[named(c, n)->root] : SourceRoot{}; };
    CHECK(root_of(L"deep").original == L"Q:/was/here/" && root_of(L"deep").folder.lexically_normal() == (rig.photos / L"").lexically_normal());
    CHECK(named(c, L"deep") && fs::path(named(c, L"deep")->relative) == fs::path(L"2024/trip/deep.ARW"));
    // a root written as this system writes one is kept though it is not there; the other system's is left for the user
    CHECK(root_of(L"m").original == L"/Volumes/Photos/" && root_of(L"m").folder == (otaru::kMac ? fs::path(L"/Volumes/Photos/") : fs::path()));
    CHECK(root_of(L"g").folder == (otaru::kMac ? fs::path() : fs::path(L"Q:/gone/")));
    CHECK(root_of(L"s").original == L"//?/Q:/photos/" && root_of(L"s").folder.empty());
}

// A root that is a network or a device path is not looked at, whatever its slashes: Windows would sign in to the server the catalog names. The rows are
// device forms of a folder that is there, on this disk, so a look would find it.
void network_roots_not_looked_at() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    make_file(rig.photos / L"a.ARW", "a");
    const QString here = q(rig.photos) + "/";
    const std::vector<QString> network{"//?/" + here, "\\\\?\\" + QString(here).replace('/', '\\'), "\\/./" + here, "/\\?/" + here,
                                       "//nas/photos/", "\\\\nas\\photos\\"};
    for (const QString& root : network) b.image(b.file(b.folder(b.root(root, "../photos/"), ""), "a", "ARW"));
    const SourceCatalog c = rig.read();
    CHECK_EQ(c.photos.size(), network.size());
    for (size_t i = 0; i < network.size(); ++i) {
        CHECK(c.roots[i + 1].original == network[i].toStdWString());
        CHECK(c.roots[i + 1].folder.empty());
    }
    const Resolved r = resolve(c, rig.stop, {});
    CHECK_EQ(r.found, size_t(0));
    CHECK_EQ(r.total, network.size());
    for (const auto& ref : r.refs) CHECK(!ref);
}

// relativePathFromCatalog is relative by definition: one with a root is not joined, so a hostile catalog cannot make Windows look on a server it names.
// The forms here are all this disk's own; the UNC form (a root name, as the device form is) takes the same early return.
void rooted_relative_refused() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    const QString here = q(rig.photos) + "/";   // there, on this disk
    const std::vector<QString> rooted{here, here.mid(2), "//?/" + here, "//nas/photos/"};   // C:/..., /..., //?/C:/..., a server
    for (size_t i = 0; i < rooted.size(); ++i) {
        const qint64 root = b.root(QStringLiteral("Q:/gone%1/").arg(i), rooted[i]);
        b.image(b.file(b.folder(root, ""), "p" + QString::number(i), "ARW"));
    }
    const SourceCatalog c = rig.read();
    CHECK_EQ(c.roots.size(), rooted.size() + 1);
    for (const SourceRoot& r : c.roots)
        if (r.original.starts_with(L"Q:/gone")) CHECK(r.folder == (otaru::kMac ? fs::path() : fs::path(r.original)));
}

// Without the table of members the plain collections go (the table is named), the smart ones are made from their rules all the same.
void smart_without_members_table() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    rig.photo("a", 5);
    b.member(b.collection("Plain"), rig.photo("b"));
    const qint64 id = b.collection("Five", {}, "smart_collection");
    b.insert("AgLibraryCollectionContent", "collection, owningModule, content",
             {id, "ag.library.smart_collection", "s = { { criteria = \"rating\", operation = \">=\", value = 5, }, combine = \"intersect\", }"});
    b.exec("DROP TABLE AgLibraryCollectionImage");
    const SourceCatalog c = rig.read();
    CHECK_EQ(c.collections.size(), size_t(1));
    CHECK(collection(c, L"Five") && collection(c, L"Five")->smart);
    CHECK(mentions(rig.report, Loss::TableMissing, L"AgLibraryCollectionImage"));
}

void collections_kinds() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    const qint64 a = rig.photo("a"), z = rig.photo("z"), set = b.collection("Set", {}, "group"), quick = b.collection("quick collection", {}, "collection", 1.0),
                 sorted = b.collection("Sorted", set), ring = b.collection("Ring", {}, "group");
    b.exec("UPDATE AgLibraryCollection SET parent = id_local WHERE id_local = ?", {ring});
    b.collection("In the ring", ring);
    b.collection("Red ones", set, "smart_collection");
    b.collection("To the web", {}, "publish.something");
    const qint64 other = b.collection("some system list", {}, "collection", 1.0);
    b.collection("empty system list", {}, "collection", 1.0);
    b.member(quick, z);
    b.member(other, z);
    b.member(sorted, a, "b");
    b.member(sorted, z, "a");
    b.member(sorted, 999999, "c");
    const SourceCatalog c = rig.read();
    CHECK_EQ(c.collections.size(), size_t(3));
    CHECK(collection(c, L"Quick Collection") && collection(c, L"Quick Collection")->photos == std::vector<int64_t>{z});
    CHECK(collection(c, L"Sorted") && collection(c, L"Sorted")->photos == std::vector<int64_t>({z, a}));
    CHECK(collection(c, L"In the ring") && collection(c, L"In the ring")->sets.size() < 100);
    CHECK(mentions(rig.report, Loss::SmartSkipped, L"Set > Red ones"));   // no rules' text for it
    CHECK_EQ(rig.report.count(Loss::Published), size_t(2));
    CHECK(mentions(rig.report, Loss::Published, L"To the web"));
    CHECK(mentions(rig.report, Loss::Published, L"some system list"));

    Rig empty;
    empty.b->collection("quick collection", {}, "collection", 1.0);
    CHECK(empty.read().collections.empty());
    CHECK_EQ(all_losses(empty.report), size_t(0));
}

void crop_and_orientation_counted() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    for (int i = 0; i < 6; ++i) {
        const qint64 id = rig.photo(QStringLiteral("p%1").arg(i));
        if (i < 5) b.insert("Adobe_imageDevelopSettings", "image, croppedWidth, croppedHeight", {id, i < 2 ? QVariant(3000.0) : i < 4 ? QVariant("uncropped") : QVariant(), 1});
        if (i == 0) b.insert("Adobe_imageDevelopSettings", "image, croppedWidth", {id, 2000.0});   // a second row of one photo
        if (i >= 3) b.exec("UPDATE Adobe_images SET orientation = 'BC' WHERE id_local = ?", {id});
        if (i == 2) b.exec("UPDATE Adobe_images SET orientation = NULL WHERE id_local = ?", {id});
        b.exec("UPDATE Adobe_images SET captureTime = '2026-12-08T11:38:16.557', originalCaptureTime = ? WHERE id_local = ?",
               {i == 0 ? QVariant("2026-12-08T10:38:16.557") : i == 1 ? QVariant("2026-12-08T11:38:16.557") : QVariant(), id});
    }
    const SourceCatalog c = rig.read();
    CHECK_EQ(rig.report.count(Loss::Crop), size_t(2));
    CHECK(mentions(rig.report, Loss::Crop, L"p0.ARW") && mentions(rig.report, Loss::Crop, L"p1.ARW"));
    CHECK_EQ(rig.report.count(Loss::Orientation), size_t(3));
    CHECK_EQ(rig.report.count(Loss::CaptureTimeEdited), size_t(1));
    CHECK(mentions(rig.report, Loss::CaptureTimeEdited, L"p0.ARW"));
    const fs::path dir = rig.base / L"out" / L"new.otaru";
    write_catalog(c, resolve(c, rig.stop, {}), dir, rig.report, rig.stop, {});
    CHECK(!fs::exists(dir / L"edits") || fs::is_empty(dir / L"edits"));   // no record, so no crop
}

// The catalog's own XMP as Lightroom keeps it: 4 bytes of the length (big endian), then zlib - what qCompress writes
QByteArray packed_title(const std::string& title) {
    return qCompress(QByteArray::fromStdString(
        R"(<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description xmlns:dc="http://purl.org/dc/elements/1.1/">)"
        R"(<dc:title><rdf:Alt><rdf:li xml:lang="x-default">)" +
        title + R"(</rdf:li></rdf:Alt></dc:title></rdf:Description></rdf:RDF></x:xmpmeta>)"));
}
void set_xmp(LrcatBuilder& b, qint64 image, const QVariant& blob) { b.insert("Adobe_AdditionalMetadata", "image, xmp", {image, blob}); }

void title_from_blob() {
    Rig rig;
    const qint64 a = rig.photo("a"), z = rig.photo("z");
    rig.photo("none");
    set_xmp(*rig.b, a, packed_title("부두"));
    set_xmp(*rig.b, z, qCompress(QByteArray(R"(<r:RDF xmlns:r="http://www.w3.org/1999/02/22-rdf-syntax-ns#"/>)")));   // no title
    const SourceCatalog c = rig.read();
    CHECK(named(c, L"a") && named(c, L"a")->metadata.fields[size_t(MetaField::Title)] == L"부두");
    CHECK(named(c, L"z") && named(c, L"z")->metadata.empty());
    CHECK_EQ(all_losses(rig.report), size_t(0));
}

void bad_title_blob() {
    Rig rig;
    const QByteArray good = packed_title("title " + std::string(5000, 'x'));
    QByteArray huge = good, short_head = good, over = good;
    huge.replace(0, 4, QByteArray("\xff\xff\xff\xff", 4));
    short_head.replace(0, 4, QByteArray("\x00\x00\x00\x10", 4));   // says less than there is
    over.replace(0, 4, QByteArray("\x04\x00\x00\x01", 4));         // 64 MiB and one byte
    const std::vector<std::pair<QString, QByteArray>> bad{{"huge", huge},       {"cut", good.left(good.size() / 2)},
                                                          {"empty", QByteArray("")}, {"short", short_head},
                                                          {"over", over},       {"head", good.left(3)},
                                                          {"notxml", qCompress(QByteArray("not xml"))}};
    for (const auto& [name, blob] : bad) {
        const qint64 id = rig.photo(name, 2);
        set_xmp(*rig.b, id, blob);
    }
    const SourceCatalog c = rig.read();
    CHECK_EQ(c.photos.size(), bad.size());
    for (const SourcePhoto& p : c.photos) CHECK(p.meta.rating == 2 && p.metadata.empty());
    CHECK_EQ(rig.report.count(Loss::XmpUnreadable), bad.size());
    for (const auto& [name, blob] : bad) CHECK(mentions(rig.report, Loss::XmpUnreadable, name.toStdWString() + L".ARW"));
}

void smart_collections_read() {
    Rig rig;
    LrcatBuilder& b = *rig.b;
    rig.photo("a", 5);
    const qint64 set = b.collection("Set", {}, "group");
    const auto smart = [&](const QString& name, const QVariant& content, const QVariant& system = 0.0) {
        const qint64 id = b.collection(name, set, "smart_collection", system);
        b.insert("AgLibraryCollectionContent", "collection, owningModule, content", {id, "another.module", "s = { x = 1 }"});
        if (!content.isNull()) b.insert("AgLibraryCollectionContent", "collection, owningModule, content", {id, "ag.library.smart_collection", content});
    };
    smart("Five", "s = {\n\t{ criteria = \"rating\", operation = \">=\", value = 5, },\n\tcombine = \"intersect\",\n}\n");
    smart("Month", "s = { { criteria = \"captureTime\", operation = \"inLast\", value = 1, value_units = \"months\", }, combine = \"intersect\", }", 1.0);
    smart("Video", "s = { { criteria = \"fileFormat\", operation = \"==\", value = \"VIDEO\", }, combine = \"intersect\", }");
    smart("No content", {});
    const SourceCatalog c = rig.read();
    CHECK_EQ(c.collections.size(), size_t(2));
    CHECK_EQ(rig.report.count(Loss::SmartSkipped), size_t(2));
    CHECK(mentions(rig.report, Loss::SmartSkipped, L"Set > Video") && mentions(rig.report, Loss::SmartSkipped, L"fileFormat"));
    CHECK(mentions(rig.report, Loss::SmartSkipped, L"Set > No content"));
    CHECK_EQ(rig.report.count(Loss::SmartApproximate), size_t(1));
    CHECK(mentions(rig.report, Loss::SmartApproximate, L"Set > Month"));
    const fs::path dir = rig.base / L"out" / L"new.otaru";
    make_file(rig.photos / L"a.ARW", "a");
    write_catalog(c, resolve(c, rig.stop, {}), dir, rig.report, rig.stop, {});
    CHECK_EQ(rig.report.smart, size_t(2));
    CHECK_EQ(rig.report.count(Loss::SmartSkipped), size_t(2));
    const auto cat = Catalog::open(dir, false);
    const CollectionStore store(cat->collections_file());
    std::set<std::wstring> names;
    for (const Collection& k : store.list()) {
        CHECK(k.smart.has_value());
        names.insert(k.name);
    }
    CHECK(names == (std::set<std::wstring>{L"Set > Five", L"Set > Month"}));
}

}  // namespace

int main(int argc, char** argv) {
    const QCoreApplication app(argc, argv);
    for (auto* test : {counts_match, wal_rows_read, hot_journal_copied, lock_refused, open_elsewhere_refused, changed_while_copying, source_untouched_ok,
                       source_untouched_fail, source_untouched_cancel, temp_left_named, missing_optional_table, missing_required_column, read_error_fails,
                       unknown_label_named, odd_values, keyword_tree, copies, copy_keywords_differ, not_photos, relative_root, collections_kinds,
                       crop_and_orientation_counted, title_from_blob, bad_title_blob, smart_collections_read, rooted_relative_refused,
                       smart_without_members_table, network_roots_not_looked_at, super_journal_refused, only_real_tables, members_without_id,
                       long_names_bounded, lost_links_counted}) {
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
