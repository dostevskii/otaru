#pragma once
// Plan 32: what the converter's tests share. Everything they make is inside a QTemporaryDir.
#include <QByteArray>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QVariant>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <tuple>

namespace convert_test {

inline void make_file(const std::filesystem::path& p, const std::string& bytes) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << bytes;
}

// Every file and folder below `root` (rule 23): relative name -> size, time, SHA-256. Equal before and after = nothing was written there.
using Stamp = std::map<std::wstring, std::tuple<uint64_t, qint64, QByteArray>>;
inline Stamp FolderStamp(const std::filesystem::path& root) {
    Stamp out;
    for (const auto& e : std::filesystem::recursive_directory_iterator(root)) {
        const QString q = QString::fromStdWString(e.path().wstring());
        const QFileInfo fi(q);
        QByteArray hash;
        if (fi.isFile()) {
            QFile f(q);
            if (f.open(QIODevice::ReadOnly)) hash = QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256);
        }
        out[e.path().lexically_relative(root).wstring()] = {fi.isFile() ? uint64_t(fi.size()) : 0, fi.lastModified().toMSecsSinceEpoch(), hash};
    }
    return out;
}

// A small Lightroom Classic catalog made with Qt SQL (plan 32 task 3): the tables and columns the converter reads, named and typed as the research saw
// them in a real one (most columns have no type, so a value keeps the type it is given). One id counter for all tables, as Lightroom's. A failed
// statement throws. The file is held open until close().
class LrcatBuilder {
public:
    explicit LrcatBuilder(const std::filesystem::path& file) : name_(QStringLiteral("LrcatBuilder %1").arg(++count())) {
        std::filesystem::create_directories(file.parent_path());
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name_);
        db.setDatabaseName(QString::fromStdWString(file.wstring()));
        if (!db.open()) throw std::runtime_error("LrcatBuilder: " + db.lastError().text().toStdString());
        exec("BEGIN");
        for (const char* sql :
             {"AgLibraryRootFolder (id_local INTEGER PRIMARY KEY, absolutePath UNIQUE NOT NULL DEFAULT '', name NOT NULL DEFAULT '', relativePathFromCatalog)",
              "AgLibraryFolder (id_local INTEGER PRIMARY KEY, parentId INTEGER, pathFromRoot NOT NULL DEFAULT '', rootFolder INTEGER NOT NULL DEFAULT 0)",
              "AgLibraryFile (id_local INTEGER PRIMARY KEY, baseName NOT NULL DEFAULT '', extension NOT NULL DEFAULT '', folder INTEGER NOT NULL DEFAULT 0, "
              "originalFilename NOT NULL DEFAULT '', sidecarExtensions)",
              "Adobe_images (id_local INTEGER PRIMARY KEY, captureTime, colorLabels NOT NULL DEFAULT '', copyName, fileFormat NOT NULL DEFAULT 'unset', "
              "masterImage INTEGER, orientation, originalCaptureTime, pick NOT NULL DEFAULT 0, rating, rootFile INTEGER NOT NULL DEFAULT 0)",
              "AgLibraryKeyword (id_local INTEGER PRIMARY KEY, genealogy NOT NULL DEFAULT '', lc_name, name, parent INTEGER)",
              "AgLibraryKeywordImage (id_local INTEGER PRIMARY KEY, image INTEGER NOT NULL DEFAULT 0, tag INTEGER NOT NULL DEFAULT 0)",
              "AgLibraryKeywordSynonym (id_local INTEGER PRIMARY KEY, keyword INTEGER NOT NULL DEFAULT 0, lc_name, name)",
              "AgLibraryIPTC (id_local INTEGER PRIMARY KEY, caption, copyright, image INTEGER NOT NULL DEFAULT 0)",
              "AgHarvestedIptcMetadata (id_local INTEGER PRIMARY KEY, image INTEGER, cityRef INTEGER, countryRef INTEGER, creatorRef INTEGER, "
              "locationRef INTEGER, stateRef INTEGER)",
              "AgInternedIptcCreator (id_local INTEGER PRIMARY KEY, searchIndex, value)", "AgInternedIptcLocation (id_local INTEGER PRIMARY KEY, searchIndex, value)",
              "AgInternedIptcCity (id_local INTEGER PRIMARY KEY, searchIndex, value)", "AgInternedIptcState (id_local INTEGER PRIMARY KEY, searchIndex, value)",
              "AgInternedIptcCountry (id_local INTEGER PRIMARY KEY, searchIndex, value)",
              "AgLibraryCollection (id_local INTEGER PRIMARY KEY, creationId NOT NULL DEFAULT '', genealogy NOT NULL DEFAULT '', name NOT NULL DEFAULT '', "
              "parent INTEGER, systemOnly NOT NULL DEFAULT '')",
              "AgLibraryCollectionImage (id_local INTEGER PRIMARY KEY, collection INTEGER NOT NULL DEFAULT 0, image INTEGER NOT NULL DEFAULT 0, "
              "positionInCollection)",
              "AgLibraryPublishedCollection (id_local INTEGER PRIMARY KEY, creationId NOT NULL DEFAULT '', name NOT NULL DEFAULT '', parent INTEGER)",
              "AgLibraryFolderStack (id_local INTEGER PRIMARY KEY, collapsed INTEGER NOT NULL DEFAULT 0)",
              "AgLibraryCollectionStack (id_local INTEGER PRIMARY KEY, collapsed INTEGER NOT NULL DEFAULT 0, collection INTEGER NOT NULL DEFAULT 0)",
              "Adobe_imageDevelopSettings (id_local INTEGER PRIMARY KEY, croppedHeight, croppedWidth, image INTEGER, text)",
              "AgLibraryCollectionContent (id_local INTEGER PRIMARY KEY, collection INTEGER NOT NULL DEFAULT 0, content, owningModule)",
              "Adobe_AdditionalMetadata (id_local INTEGER PRIMARY KEY, image INTEGER, xmp NOT NULL DEFAULT '')"})
            exec(QStringLiteral("CREATE TABLE ") + QLatin1String(sql));
        exec("COMMIT");
    }
    ~LrcatBuilder() { close(); }
    LrcatBuilder(const LrcatBuilder&) = delete;
    LrcatBuilder& operator=(const LrcatBuilder&) = delete;

    void close() {
        if (!QSqlDatabase::contains(name_)) return;
        QSqlDatabase::database(name_, false).close();
        QSqlDatabase::removeDatabase(name_);
    }
    // The first value of the first row, invalid when there is none.
    QVariant exec(const QString& sql, const QVariantList& values = {}) {
        QSqlQuery q(QSqlDatabase::database(name_, false));
        bool ok = q.prepare(sql);
        for (const QVariant& v : values) q.addBindValue(v);
        ok = ok && q.exec();
        const QVariant first = ok && q.next() ? q.value(0) : QVariant();
        if (!ok || q.lastError().isValid()) throw std::runtime_error((sql + ": " + q.lastError().text()).toStdString());
        return first;
    }
    qint64 insert(const QString& table, const QString& columns, QVariantList values) {
        values.prepend(++id_);
        exec(QStringLiteral("INSERT INTO %1 (id_local, %2) VALUES (?%3)").arg(table, columns, QStringLiteral(", ?").repeated(values.size() - 1)), values);
        return id_;
    }

    qint64 root(const QString& absolute, const QVariant& relative = {}) {
        return insert("AgLibraryRootFolder", "absolutePath, relativePathFromCatalog", {absolute, relative});
    }
    qint64 folder(qint64 root, const QString& path) { return insert("AgLibraryFolder", "rootFolder, pathFromRoot", {root, path}); }
    qint64 file(qint64 folder, const QString& base, const QString& extension) {
        return insert("AgLibraryFile", "folder, baseName, extension", {folder, base, extension});
    }
    qint64 image(qint64 file, const QVariant& rating = {}, const QVariant& pick = 0.0, const QString& label = QStringLiteral(""), const QVariant& master = {}) {
        return insert("Adobe_images", "rootFile, rating, pick, colorLabels, masterImage, orientation", {file, rating, pick, label, master, "AB"});
    }
    qint64 keyword(const QVariant& name, const QVariant& parent = {}) { return insert("AgLibraryKeyword", "name, parent", {name, parent}); }
    void tag(qint64 image, qint64 keyword) { insert("AgLibraryKeywordImage", "image, tag", {image, keyword}); }
    qint64 collection(const QString& name, const QVariant& parent = {}, const QString& kind = QStringLiteral("collection"), const QVariant& system = 0.0) {
        return insert("AgLibraryCollection", "name, parent, creationId, systemOnly", {name, parent, "com.adobe.ag.library." + kind, system});
    }
    void member(qint64 collection, qint64 image, const QVariant& position = {}) {
        insert("AgLibraryCollectionImage", "collection, image, positionInCollection", {collection, image, position});
    }

private:
    static int& count() {
        static int n = 0;
        return n;
    }
    QString name_;
    qint64 id_ = 40;
};

}  // namespace convert_test
