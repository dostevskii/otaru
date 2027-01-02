#include "convert/lrcat.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QTimeZone>
#include <QVariant>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>

#include <zlib.h>

#include "app/library.hpp"   // is_photo_file, normal_path
#include "app/qt_text.hpp"
#include "convert/smart.hpp"
#include "convert/xmp_read.hpp"   // label_of, read_xmp

namespace otaru::convert {

namespace fs = std::filesystem;
using app::qpath;
using app::Str;

namespace {

fs::path beside(fs::path p, const wchar_t* suffix) { return p += suffix; }

// The catalog's state on the disk: the file, and what SQLite keeps beside it that belongs to it (not the -shm: it is made anew).
constexpr std::array<const wchar_t*, 3> kParts{L"", L"-wal", L"-journal"};
struct PartState {
    bool there = false;
    qint64 size = 0, time = 0;
    friend bool operator==(const PartState&, const PartState&) = default;
};
using State = std::array<PartState, kParts.size()>;
State state_of(const fs::path& lrcat) {
    State s;
    for (size_t i = 0; i < kParts.size(); ++i)
        if (const QFileInfo fi(qpath(beside(lrcat, kParts[i]))); fi.isFile()) s[i] = {true, fi.size(), fi.lastModified(QTimeZone::UTC).toMSecsSinceEpoch()};
    return s;
}

std::wstring text(const QVariant& v) { return v.toString().toStdWString(); }
// A number of any type SQLite gives; none and an empty text are 0. nullopt: not a whole number from low to high.
std::optional<int> whole(const QVariant& v, int low, int high) {
    if (v.isNull() || v.toString().isEmpty()) return 0;
    bool ok = false;
    const double d = v.toDouble(&ok);
    if (!ok || d != std::floor(d) || d < low || d > high) return std::nullopt;
    return int(d);
}

// The copy, open on this thread under a name of its own. Queries never outlive a rows() call, so the connection can always be removed.
class Tables {
public:
    Tables(const fs::path& copy, const fs::path& source, Report& report, const std::atomic<bool>& stop, const Progress& progress)
        : source_(source), report_(report), stop_(stop), progress_(progress) {
        static std::atomic<int> n{0};
        name_ = QStringLiteral("otaru_convert_lrcat_%1").arg(++n);
        db_ = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name_);
        db_.setDatabaseName(qpath(copy));
    }
    ~Tables() {
        db_.close();
        db_ = QSqlDatabase();
        QSqlDatabase::removeDatabase(name_);
    }
    Tables(const Tables&) = delete;
    Tables& operator=(const Tables&) = delete;

    // Not read-only: SQLite can roll a hot journal back only in a database it may write (else SQLITE_READONLY_ROLLBACK). It is our copy.
    void open() {
        if (!db_.open()) fail(db_.lastError());
        run(QStringLiteral("PRAGMA temp_store = MEMORY"), [](const QSqlQuery&) {});   // a sort never needs more room on the temp drive
    }
    // R4: without these the file is not a catalog this tool knows.
    void need(const QString& table, const QStringList& columns) {
        if (const QString gone = missing(table, columns); !gone.isEmpty())
            throw ConvertError(Str::ConvertNotLightroom, source_.wstring() + L"\n" + gone.toStdWString());
    }
    // f(row) for every row: the columns, then the `optional` ones (NULL when the table does not have one). A table or a column that is not there is
    // reported, once: false and no row for one of `columns`. One step of the progress.
    template <class F>
    bool rows(const QString& table, const QStringList& columns, const QStringList& optional, F&& f, const QString& order = {}) {
        step(progress_, stop_, Str::ConvertStageRead, done_++, kSteps);
        if (const QString gone = missing(table, columns); !gone.isEmpty()) {
            report_.add(Loss::TableMissing, gone.toStdWString());
            return false;
        }
        QStringList select = columns;
        for (const QString& c : optional) {
            const QString gone = missing(table, {c});
            if (!gone.isEmpty()) report_.add(Loss::TableMissing, gone.toStdWString());
            select << (gone.isEmpty() ? c : QStringLiteral("NULL"));
        }
        // NOT INDEXED: the table's own rows, never an index that may not agree with them
        run("SELECT " + select.join(", ") + " FROM " + table + " NOT INDEXED" + order, f);
        return true;
    }
    void end() { step(progress_, stop_, Str::ConvertStageRead, done_, kSteps); }
    [[noreturn]] void damaged(const std::wstring& why) const { throw ConvertError(Str::ConvertUnreadable, source_.wstring() + L"\n" + why); }

private:
    static constexpr size_t kSteps = 22;   // the rows() calls of read_tables

    [[noreturn]] void fail(const QSqlError& e) const {
        const int code = e.nativeErrorCode().toInt() & 0xff;   // the primary code: 13 SQLITE_FULL, 26 SQLITE_NOTADB
        throw ConvertError(code == 26 ? Str::ConvertNotLightroom : code == 13 ? Str::ConvertNoSpace : Str::ConvertUnreadable,
                           source_.wstring() + L"\n" + e.text().toStdWString());
    }
    template <class F>
    void run(const QString& sql, F&& f) {
        QSqlQuery q(db_);
        q.setForwardOnly(true);
        if (!q.exec(sql)) fail(q.lastError());
        while (q.next()) {
            if (stop_) throw Cancelled{};
            f(q);
        }
        if (q.lastError().isValid()) fail(q.lastError());   // R3: next() is false at the end and at an error alike
    }
    QString missing(const QString& table, const QStringList& columns) {   // "table", "table.column" or ""
        QStringList have;
        // A real table only: a view can be a query that gives no row and never ends, and nothing stops SQLite inside one step (Qt's driver has no way to).
        bool real = false;
        run("SELECT 1 FROM sqlite_master WHERE type = 'table' AND rootpage > 0 AND sql LIKE 'CREATE TABLE%' AND name = '" + table + "' COLLATE NOCASE",
            [&](const QSqlQuery&) { real = true; });
        if (real) run("PRAGMA table_info(" + table + ")", [&](const QSqlQuery& q) { have << q.value(1).toString(); });
        if (have.isEmpty()) return table;
        for (const QString& c : columns)
            if (!have.contains(c, Qt::CaseInsensitive)) return table + "." + c;
        return {};
    }

    fs::path source_;
    Report& report_;
    const std::atomic<bool>& stop_;
    const Progress& progress_;
    QString name_;
    QSqlDatabase db_;
    size_t done_ = 0;
};

// R6: absolutePath, else relativePathFromCatalog when that is there. Empty: a path of the other system (a Mac's on Windows, Windows' on a Mac) or a network path, the user must pick.
fs::path root_folder(const std::wstring& absolute, const std::wstring& relative, const fs::path& catalog_folder) {
    if (network_path(absolute)) return {};
    const bool ours = kSlash == L'/' ? absolute.starts_with(L'/') : absolute.size() > 2 && absolute[1] == L':' && (absolute[2] == L'/' || absolute[2] == L'\\');
    std::error_code ec;
    if (ours && fs::is_directory(absolute, ec)) return absolute;
    // Relative by definition: one with a root (\\server\share, C:\, \x) is not joined, so a catalog cannot send Windows to a server this way.
    if (!relative.empty() && !fs::path(relative).has_root_path())
        if (const fs::path p = app::normal_path(catalog_folder / relative); fs::is_directory(p, ec)) return p;
    return ours ? fs::path(absolute) : fs::path();
}

// Whether a path below a root may lead out of it, or is none for Windows.
bool outside(const std::wstring& relative) {
    if (std::ranges::any_of(relative, [](wchar_t c) { return c < 0x20 || c == L':'; })) return true;
    const QStringList parts = QString::fromStdWString(relative).replace(u'\\', u'/').split(u'/');
    return std::ranges::any_of(parts, [](const QString& s) { return s.trimmed() == ".."; });
}

// A row of AgLibraryKeyword or AgLibraryCollection, and the names from the top down to it.
struct Node {
    std::wstring name, kind;
    int64_t parent = 0;
    bool top = false, system = false;   // top: the keywords' nameless root
};
using Tree = std::map<int64_t, Node>;
// Where a row that is its own ancestor stops, and how much text the names may be together: a keyword (100 characters) and a collection's name (64) are
// over their stores' limits long before, so what is cut here could not be kept anyway.
constexpr size_t kMaxDepth = 64, kMaxNames = 1000;
std::vector<std::wstring> names_to(const Tree& tree, int64_t id) {
    std::vector<std::wstring> names;
    size_t room = kMaxNames;
    for (auto at = tree.find(id); at != tree.end() && names.size() < kMaxDepth && room; at = tree.find(at->second.parent)) {
        if (at->second.top) break;
        names.push_back(at->second.name.substr(0, room));
        room -= names.back().size();
    }
    std::ranges::reverse(names);
    return names;
}
std::wstring joined(const std::vector<std::wstring>& names) {
    std::wstring s;
    for (const std::wstring& n : names) s += (s.empty() ? L"" : L" > ") + n;
    return s;
}

struct File {
    size_t root = 0;
    std::wstring relative, full, sidecars;   // full: as the catalog spells it, for the report
    bool placed = false;
};
struct Image {
    int64_t id = 0, file = 0, master = 0;
    app::PhotoMeta meta;
    std::wstring copy_name;
    std::vector<std::wstring> odd;   // values out of range
    std::wstring label;              // a label that is none of the five
    bool turned = false, retimed = false;
};

void read_keywords(Tables& t, SourceCatalog& out, const std::unordered_map<int64_t, size_t>& taken, Report& report) {
    Tree tree;
    const bool names = t.rows("AgLibraryKeyword", {"id_local", "name", "parent"}, {}, [&](const QSqlQuery& q) {
        tree[q.value(0).toLongLong()] = {text(q.value(1)), {}, q.value(2).toLongLong(), q.value(1).isNull(), false};
    });
    struct Text { std::wstring raw, kept; size_t photos = 0; };
    std::map<int64_t, Text> used;
    size_t gone = 0;
    const bool links = t.rows("AgLibraryKeywordImage", {"image", "tag"}, {}, [&](const QSqlQuery& q) {
        const auto photo = taken.find(q.value(0).toLongLong());
        const int64_t id = q.value(1).toLongLong();
        const auto node = tree.find(id);
        gone += names && photo != taken.end() && node == tree.end();
        if (photo == taken.end() || node == tree.end() || node->second.top) return;
        const auto [at, fresh] = used.try_emplace(id);
        if (fresh) {
            std::vector<std::wstring> path = names_to(tree, id);
            at->second.raw = joined(path);
            for (std::wstring& n : path) std::ranges::replace(n, L'>', L' ');   // R9: a '>' in a name would become a level
            at->second.kept = joined(path);
        }
        SourcePhoto& p = out.photos[photo->second];
        p.metadata.keywords.push_back(at->second.kept);
        if (!p.master) ++at->second.photos;
    });
    if (gone) report.add(Loss::KeywordGone, {}, {}, gone);
    for (SourcePhoto& p : out.photos) std::ranges::sort(p.metadata.keywords);   // the rows' order is not the photo's: a copy's list must equal its original's
    for (const auto& [id, k] : used)
        if (k.raw != k.kept && k.photos) report.add(Loss::KeywordChanged, k.raw, k.kept, k.photos);
    if (names && links) {
        std::set<int64_t> on_a_photo;   // and the levels above
        for (const auto& [id, k] : used)
            for (auto at = tree.find(id); at != tree.end() && on_a_photo.insert(at->first).second;) at = tree.find(at->second.parent);
        for (const auto& [id, node] : tree)
            if (!node.top && !on_a_photo.contains(id)) report.add(Loss::UnusedKeyword, joined(names_to(tree, id)));
    }
    t.rows("AgLibraryKeywordSynonym", {"keyword", "name"}, {}, [&](const QSqlQuery& q) {
        if (const std::wstring name = text(q.value(1)); !name.empty()) report.add(Loss::Synonym, joined(names_to(tree, q.value(0).toLongLong())), name);
    });
}

void read_text_fields(Tables& t, SourceCatalog& out, const std::unordered_map<int64_t, size_t>& taken, Report& report) {
    using app::MetaField;
    const auto set = [&](const QVariant& image, MetaField field, std::wstring value) {
        if (const auto at = taken.find(image.toLongLong()); at != taken.end() && !value.empty())
            out.photos[at->second].metadata.fields[size_t(field)] = std::move(value);
    };
    t.rows("AgLibraryIPTC", {"image"}, {"caption", "copyright"}, [&](const QSqlQuery& q) {
        set(q.value(0), MetaField::Caption, text(q.value(1)));
        set(q.value(0), MetaField::Copyright, text(q.value(2)));
    });
    constexpr std::array fields{MetaField::Creator, MetaField::Sublocation, MetaField::City, MetaField::State, MetaField::Country};
    const std::array<QString, fields.size()> tables{"AgInternedIptcCreator", "AgInternedIptcLocation", "AgInternedIptcCity", "AgInternedIptcState",
                                                    "AgInternedIptcCountry"};
    std::array<std::unordered_map<int64_t, std::wstring>, fields.size()> values;
    std::array<bool, fields.size()> there{};
    for (size_t i = 0; i < fields.size(); ++i)
        there[i] = t.rows(tables[i], {"id_local", "value"}, {}, [&](const QSqlQuery& q) { values[i][q.value(0).toLongLong()] = text(q.value(1)); });
    size_t gone = 0;
    t.rows("AgHarvestedIptcMetadata", {"image"}, {"creatorRef", "locationRef", "cityRef", "stateRef", "countryRef"}, [&](const QSqlQuery& q) {
        for (size_t i = 0; i < fields.size(); ++i) {
            const int64_t ref = q.value(int(i) + 1).toLongLong();   // 0: none
            if (const auto at = values[i].find(ref); at != values[i].end()) set(q.value(0), fields[i], at->second);
            else gone += ref && there[i] && taken.contains(q.value(0).toLongLong());
        }
    });
    if (gone) report.add(Loss::TextGone, {}, {}, gone);
}

// Adobe_AdditionalMetadata.xmp: 4 bytes of the length (big endian), then zlib. Inflated into a buffer of that length and no more, so a length that
// lies allocates nothing big and yields nothing. Empty: it cannot be unpacked.
QByteArray unpacked(const QByteArray& blob) {
    constexpr uint32_t kMax = 64u << 20;
    if (blob.size() < 4) return {};
    uint32_t length = 0;
    for (int i = 0; i < 4; ++i) length = length << 8 | uint8_t(blob[i]);
    if (!length || length > kMax) return {};
    QByteArray out(qsizetype(length), Qt::Uninitialized);
    uLongf size = length;
    const int r = uncompress(reinterpret_cast<Bytef*>(out.data()), &size, reinterpret_cast<const Bytef*>(blob.constData() + 4), uLong(blob.size() - 4));
    return r == Z_OK && size == length ? out : QByteArray();
}

// The title is in no column: it is in the XMP the catalog keeps of each photo.
void read_titles(Tables& t, SourceCatalog& out, const std::unordered_map<int64_t, size_t>& taken, Report& report) {
    t.rows("Adobe_AdditionalMetadata", {"image", "xmp"}, {}, [&](const QSqlQuery& q) {
        const auto at = taken.find(q.value(0).toLongLong());
        if (at == taken.end() || q.value(1).isNull()) return;
        SourcePhoto& p = out.photos[at->second];
        const std::wstring photo = out.roots[p.root].original + p.relative;
        const std::optional<XmpValues> v = read_xmp(unpacked(q.value(1).toByteArray()));
        if (!v) {
            report.add(Loss::XmpUnreadable, photo, std::wstring(app::tr(Str::MetaTitle)));
            return;
        }
        if (v->title) p.metadata.fields[size_t(app::MetaField::Title)] = *v->title;
        if (std::ranges::find(v->more_languages, app::MetaField::Title) != v->more_languages.end())
            report.add(Loss::FieldCut, photo, std::wstring(app::tr(Str::MetaTitle)));
    });
}

// The smart collection's rules, from the content rows of its module
void add_smart(SourceCatalog& out, std::vector<std::wstring> sets, const std::wstring& name, const std::wstring& full, const std::string* content,
               Report& report) {
    SmartOutcome o = content ? smart_from_lua(*content) : SmartOutcome{{}, std::wstring(app::tr(Str::SmartWhyUnreadable))};
    if (!o.rules) {
        report.add(Loss::SmartSkipped, full, o.why);
        return;
    }
    if (o.approximate) report.add(Loss::SmartApproximate, full, o.why);
    out.collections.push_back({std::move(sets), name, {}, std::move(o.rules)});
}

void read_collections(Tables& t, SourceCatalog& out, const std::unordered_map<int64_t, size_t>& taken, Report& report) {
    constexpr std::wstring_view kPrefix = L"com.adobe.ag.library.";
    Tree tree;
    t.rows("AgLibraryCollection", {"id_local", "name", "parent", "creationId"}, {"systemOnly"}, [&](const QSqlQuery& q) {
        tree[q.value(0).toLongLong()] = {text(q.value(1)), text(q.value(3)), q.value(2).toLongLong(), false, q.value(4).toDouble() != 0};
    });
    std::map<int64_t, std::vector<int64_t>> members;
    const bool filled = t.rows("AgLibraryCollectionImage", {"collection", "image"}, {"positionInCollection"}, [&](const QSqlQuery& q) {
        if (const int64_t image = q.value(1).toLongLong(); taken.contains(image)) members[q.value(0).toLongLong()].push_back(image);
    }, " ORDER BY 3, rowid");
    std::map<int64_t, std::string> contents;   // the smart collections' texts
    t.rows("AgLibraryCollectionContent", {"collection", "owningModule", "content"}, {}, [&](const QSqlQuery& q) {
        if (q.value(1).toString() == QLatin1StringView("ag.library.smart_collection"))
            contents[q.value(0).toLongLong()] = q.value(2).toByteArray().toStdString();
    });
    const std::wstring group = std::wstring(kPrefix) + L"group";
    std::set<int64_t> with_something;   // the sets that hold a collection, at any depth
    for (const auto& [id, node] : tree)
        if (node.kind != group)
            for (auto at = tree.find(node.parent); at != tree.end() && with_something.insert(at->first).second;) at = tree.find(at->second.parent);
    if (const auto empty = std::ranges::count_if(tree, [&](const auto& n) { return n.second.kind == group && !n.second.system && !with_something.contains(n.first); }))
        report.add(Loss::EmptySet, {}, {}, size_t(empty));
    for (const auto& [id, node] : tree) {
        std::vector<std::wstring> sets = names_to(tree, id);
        const std::wstring full = joined(sets);
        sets.pop_back();
        std::vector<int64_t> photos = std::move(members[id]);
        if (node.kind == std::wstring(kPrefix) + L"smart_collection") {   // one of Lightroom's own too: its photos are its rules'
            const auto content = contents.find(id);
            add_smart(out, std::move(sets), node.name, full, content == contents.end() ? nullptr : &content->second, report);
        } else if (node.system) {   // Lightroom's own lists: only the Quick Collection is the user's
            if (photos.empty()) continue;
            if (QString::fromStdWString(node.name).compare("quick collection", Qt::CaseInsensitive) == 0)
                out.collections.push_back({{}, L"Quick Collection", std::move(photos), {}});
            else report.add(Loss::Published, full);
        } else if (node.kind == std::wstring(kPrefix) + L"collection") {
            if (filled) out.collections.push_back({std::move(sets), node.name, std::move(photos), {}});   // no member table: not as empty ones
        } else if (node.kind != group) {
            report.add(Loss::Published, full);
        }
    }
    t.rows("AgLibraryPublishedCollection", {"name"}, {}, [&](const QSqlQuery& q) { report.add(Loss::Published, text(q.value(0))); });
}

SourceCatalog read_tables(Tables& t, const fs::path& source, Report& report) {
    t.open();
    t.need("AgLibraryRootFolder", {"id_local", "absolutePath"});
    t.need("AgLibraryFolder", {"id_local", "rootFolder", "pathFromRoot"});
    t.need("AgLibraryFile", {"id_local", "folder", "baseName", "extension"});
    t.need("Adobe_images", {"id_local", "rootFile", "rating", "pick", "colorLabels", "masterImage"});

    SourceCatalog out;
    out.source_folder = source.parent_path();
    const auto once = [&](bool fresh) {
        if (!fresh) t.damaged(L"id_local");   // two rows with one id
    };
    std::unordered_map<int64_t, size_t> roots;
    t.rows("AgLibraryRootFolder", {"id_local", "absolutePath"}, {"relativePathFromCatalog"}, [&](const QSqlQuery& q) {
        once(roots.emplace(q.value(0).toLongLong(), out.roots.size()).second);
        const std::wstring absolute = text(q.value(1));
        out.roots.push_back({absolute, root_folder(absolute, text(q.value(2)), out.source_folder)});
    });
    std::unordered_map<int64_t, std::pair<size_t, std::wstring>> folders;   // the root, the path below it
    t.rows("AgLibraryFolder", {"id_local", "rootFolder", "pathFromRoot"}, {}, [&](const QSqlQuery& q) {
        std::wstring path = text(q.value(2));
        if (!path.empty() && path.back() != L'/' && path.back() != L'\\') path += L'/';
        const auto root = roots.find(q.value(1).toLongLong());
        once(folders.emplace(q.value(0).toLongLong(), std::pair(root == roots.end() ? out.roots.size() : root->second, std::move(path))).second);
    });
    std::unordered_map<int64_t, File> files;
    t.rows("AgLibraryFile", {"id_local", "folder", "baseName", "extension"}, {"sidecarExtensions"}, [&](const QSqlQuery& q) {
        const std::wstring extension = text(q.value(3)), name = text(q.value(2)) + (extension.empty() ? L"" : L".") + extension;
        File f{out.roots.size(), name, name, text(q.value(4)), false};
        if (const auto at = folders.find(q.value(1).toLongLong()); at != folders.end()) {
            f.root = at->second.first;
            f.relative = f.full = at->second.second + name;
        }
        if (f.root < out.roots.size()) f.full = out.roots[f.root].original + f.relative;
        f.placed = f.root < out.roots.size() && !outside(f.relative);
        once(files.emplace(q.value(0).toLongLong(), std::move(f)).second);
    });

    std::vector<Image> images;
    t.rows("Adobe_images", {"id_local", "rootFile", "rating", "pick", "colorLabels", "masterImage"},
           {"copyName", "orientation", "captureTime", "originalCaptureTime"}, [&](const QSqlQuery& q) {
        Image i;
        i.id = q.value(0).toLongLong();
        i.file = q.value(1).toLongLong();
        i.master = q.value(5).toLongLong();
        const auto rating = whole(q.value(2), 0, 5), pick = whole(q.value(3), -1, 1);
        if (!rating) i.odd.push_back(L"rating " + text(q.value(2)));
        if (!pick) i.odd.push_back(L"pick " + text(q.value(3)));
        i.meta.rating = rating.value_or(0);
        i.meta.flag = pick == 1 ? app::Flag::Pick : pick == -1 ? app::Flag::Reject : app::Flag::None;
        if (const auto label = label_of(q.value(4).toString())) i.meta.label = *label;   // R10
        else i.label = q.value(4).toString().trimmed().toStdWString();
        i.copy_name = text(q.value(6));
        const std::wstring orientation = text(q.value(7)), original = text(q.value(9));
        i.turned = !orientation.empty() && orientation != L"AB";
        i.retimed = !original.empty() && original != text(q.value(8));
        images.push_back(std::move(i));
    });
    std::ranges::sort(images, {}, &Image::id);
    std::unordered_map<int64_t, size_t> row;   // id -> index in images
    for (size_t i = 0; i < images.size(); ++i) once(row.emplace(images[i].id, i).second);

    std::unordered_map<int64_t, size_t> taken;   // id -> index in out.photos
    std::map<std::wstring, size_t> labels;       // R10
    size_t turned = 0;
    for (const bool copies : {false, true})      // a master before its copies
        for (const Image& i : images) {
            if ((i.master != 0) != copies) continue;
            const Image* original = &i;   // a copy of a copy is a copy of the file
            for (size_t hop = 0; original && original->master && hop <= kMaxDepth; ++hop) {
                const auto at = row.find(original->master);
                original = at == row.end() ? nullptr : &images[at->second];
            }
            const auto at = files.find(original ? original->file : i.file);
            const std::wstring full = at == files.end() ? L"Adobe_images " + std::to_wstring(i.id) : at->second.full;
            if (!original || original->master || at == files.end() || !at->second.placed) {
                report.add(Loss::Unplaced, full);
                continue;
            }
            const File& f = at->second;
            if (!app::is_photo_file(f.relative)) {
                report.add(Loss::NotPhoto, full);
                continue;
            }
            for (const std::wstring& odd : i.odd) report.add(Loss::OddValue, full, odd);
            if (!i.label.empty()) ++labels[i.label];
            if (i.master && !i.copy_name.empty()) report.add(Loss::CopyName, full, i.copy_name);
            if (i.retimed) report.add(Loss::CaptureTimeEdited, full);
            turned += i.turned;
            if (!i.master)
                for (const QString& e : QString::fromStdWString(f.sidecars).split(u',')) {
                    const QString jpeg = e.trimmed();
                    if (jpeg.compare("jpg", Qt::CaseInsensitive) == 0 || jpeg.compare("jpeg", Qt::CaseInsensitive) == 0)
                        report.add(Loss::PairedJpeg, full.substr(0, full.rfind(L'.') + 1) + jpeg.toStdWString());
                }
            taken.emplace(i.id, out.photos.size());
            out.photos.push_back({i.id, i.master ? original->id : 0, f.root, f.relative, i.meta, {}});
        }
    for (const auto& [name, count] : labels) report.add(Loss::LabelName, name, {}, count);
    if (turned) report.add(Loss::Orientation, {}, {}, turned);   // R15: a number, not names

    read_keywords(t, out, taken, report);
    read_text_fields(t, out, taken, report);
    read_titles(t, out, taken, report);
    read_collections(t, out, taken, report);
    size_t stacks = 0;
    for (const char* table : {"AgLibraryFolderStack", "AgLibraryCollectionStack"}) t.rows(table, {"id_local"}, {}, [&](const QSqlQuery&) { ++stacks; });
    if (stacks) report.add(Loss::Stack, {}, {}, stacks);
    std::set<size_t> cropped;   // R15
    t.rows("Adobe_imageDevelopSettings", {"image", "croppedWidth"}, {}, [&](const QSqlQuery& q) {
        const QString width = q.value(1).toString();
        if (const auto at = taken.find(q.value(0).toLongLong()); at != taken.end() && !width.isEmpty() && width != "uncropped") cropped.insert(at->second);
    });
    for (const size_t i : cropped) report.add(Loss::Crop, out.roots[out.photos[i].root].original + out.photos[i].relative);
    t.end();
    return out;
}

// The journal ends as one that names a super-journal does (readSuperJournal in sqlite3.c: the last 8 bytes are the journal magic; its other checks only
// make SQLite take fewer). SQLite would look for that file wherever the journal says and, without it, read the half written state as the whole one.
bool names_super_journal(const fs::path& journal) {
    static const QByteArray magic = QByteArray::fromHex("d9d505f920a163d7");
    QFile f(qpath(journal));
    return f.size() >= magic.size() && !(f.open(QIODevice::ReadOnly) && f.seek(f.size() - magic.size()) && f.read(magic.size()) != magic);
}

}  // namespace

bool lightroom_lock(const fs::path& lrcat) {
    std::error_code ec;   // one that cannot be looked at (being deleted) is there
    return fs::symlink_status(beside(lrcat, L".lock"), ec).type() != fs::file_type::not_found;
}

// Lightroom may start at any moment. copy_verified opens each file so that nobody can have it open for writing meanwhile, so each copy is whole; a write
// between two copies closed its file again, and that shows in the size or the time. The state is taken before the lock is looked for, and looked at again
// after everything is copied: no moment is left out.
fs::path copy_source(const fs::path& lrcat, const fs::path& dir, const std::atomic<bool>& stop, const Progress& progress, const app::CopyHooks& hooks) {
    const State before = state_of(lrcat);
    if (!before[0].there) throw ConvertError(Str::ConvertUnreadable, lrcat.wstring());
    const auto locked = [&] {
        if (lightroom_lock(lrcat)) throw ConvertError(Str::ConvertInUse, beside(lrcat, L".lock").wstring());
    };
    locked();
    uint64_t total = 0, done = 0;
    for (const PartState& p : before) total += uint64_t(p.size);
    std::error_code ec;
    if (const fs::space_info space = fs::space(dir, ec); !ec && space.available < total)   // said now, not once the drive is full
        throw ConvertError(Str::ConvertNoSpace, dir.wstring());
    step(progress, stop, Str::ConvertStageCopy, 0, total);
    const fs::path copy = dir / L"catalog.lrcat";
    for (size_t i = 0; i < kParts.size(); ++i) {
        if (!before[i].there) continue;
        const fs::path from = beside(lrcat, kParts[i]);
        app::CopyHooks h = hooks;
        h.on_chunk = [&](uint64_t bytes) {
            if (progress) progress(Str::ConvertStageCopy, std::min(done + bytes, total), total);
            return !stop && (!hooks.on_chunk || hooks.on_chunk(bytes));
        };
        const app::CopyResult r = app::copy_verified(from, beside(copy, kParts[i]), h);
        const std::wstring why = from.wstring() + L"\n" + r.text;
        switch (r.outcome) {
        case app::CopyOutcome::Copied: break;
        case app::CopyOutcome::Cancelled: throw Cancelled{};
        case app::CopyOutcome::SourceFailed:
            if (r.error == 32 || r.error == 33) throw ConvertError(Str::ConvertInUse, why);   // ERROR_SHARING_VIOLATION, ERROR_LOCK_VIOLATION
            throw ConvertError(state_of(lrcat) != before ? Str::ConvertChanged : Str::ConvertUnreadable, why);
        default:   // the temp folder's side: ERROR_HANDLE_DISK_FULL, ERROR_DISK_FULL
            throw ConvertError(r.error == 39 || r.error == 112 ? Str::ConvertNoSpace : Str::ConvertCopyFailed, dir.wstring() + L"\n" + r.text);
        }
        done += r.bytes;
    }
    locked();
    if (state_of(lrcat) != before) throw ConvertError(Str::ConvertChanged, lrcat.wstring());
    return copy;
}

SourceCatalog read_lrcat(const fs::path& lrcat, Report& report, const std::atomic<bool>& stop, const Progress& progress) {
    QTemporaryDir temp(QDir::tempPath() + "/OTARU_convert_XXXXXX");
    if (!temp.isValid()) throw ConvertError(Str::ConvertCopyFailed, temp.errorString().toStdWString());
    const fs::path dir = fs::path(temp.path().toStdWString()).make_preferred();
    const auto removed = [&] {
        for (int i = 0; i < 10; ++i) {   // a virus scanner may hold a new file for a moment
            if (temp.remove()) return true;
            QThread::msleep(100);
        }
        return false;
    };
    const auto and_left = [&](const std::wstring& why) {
        return removed() ? why : why + L"\n" + std::wstring(app::tr(Str::ConvertNotRemoved)) + L":\n" + dir.wstring();
    };
    try {
        const fs::path source = app::normal_path(lrcat);
        Report r = report;   // a failed read adds nothing to the caller's
        SourceCatalog out = [&] {
            const fs::path copy = copy_source(source, dir, stop, progress);
            if (const fs::path journal = beside(copy, L"-journal"); names_super_journal(journal))
                throw ConvertError(Str::ConvertInUse, beside(source, L"-journal").wstring());
            Tables t(copy, source, r, stop, progress);   // closed and removed here: Windows deletes no open file
            return read_tables(t, source, r);
        }();
        if (!removed()) r.add(Loss::TempLeft, dir.wstring());
        report = std::move(r);
        return out;
    } catch (const Cancelled&) {
        if (!removed()) throw ConvertError(Str::ConvertNotRemoved, dir.wstring());
        throw;
    } catch (const ConvertError& e) {
        throw ConvertError(e.text, and_left(e.detail));
    } catch (const std::exception& e) {
        throw ConvertError(Str::ConvertUnreadable, and_left(app::widen(e.what())));
    }
}

}  // namespace otaru::convert
