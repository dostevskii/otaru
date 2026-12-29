#pragma once
// Plan 32 (R10, R12): the five values of an XMP sidecar (rating, label, title, caption, keywords), read only; `crs:` is never looked at. The same reader
// reads the title out of a catalog's own XMP.
#include <QByteArray>
#include <QString>

#include <atomic>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/relink.hpp"   // kRelinkScanMax
#include "convert/model.hpp"
#include "convert/report.hpp"
#include "convert/resolve.hpp"

namespace otaru::convert {

inline constexpr qint64 kMaxXmp = 16 * 1024 * 1024;

struct XmpValues {                         // nullopt: the file does not say
    std::optional<int> rating;             // -1..5; -1: rejected
    std::optional<std::wstring> label, title, caption;
    std::optional<std::vector<std::wstring>> keywords;   // "a > b"
    // for the report: what was changed or not taken
    std::wstring odd_rating;                                          // a rating that is none of -1..5
    std::vector<std::pair<std::wstring, std::wstring>> changed_keywords;   // as written -> as taken
    std::vector<std::wstring> left_keywords;                          // dc:subject words the hierarchy (which is used) does not have
    std::vector<app::MetaField> more_languages;                       // title / caption with other texts than the one taken
    std::vector<std::wstring> others;                                 // values there are that this tool does not read
    friend bool operator==(const XmpValues&, const XmpValues&) = default;
};
// nullopt: not XML, or no RDF; one with a DTD (so no entity is ever expanded) or over kMaxXmp too. Attribute and element forms; the x-default text of an Alt.
std::optional<XmpValues> read_xmp(const QByteArray&);

std::optional<app::Label> label_of(const QString&);   // R10: Red, Yellow, Green, Blue, Purple in any case; nullopt: another text ("" is None)

// Catalog mode (R12, Q6): looks beside each found file, changes nothing in the photos; counts XmpDiffers, XmpOnly, XmpUnreadable.
void apply_sidecars(SourceCatalog&, const Resolved&, Report&, const std::atomic<bool>& stop, const Progress&);
// XMP mode: every photo below `folder` (the values of its sidecar when it has one); one root, no collections. ConvertError (the folder cannot be listed,
// or holds more than max_entries files and folders: never a part of them) or Cancelled; the report is added to only when it returns.
SourceCatalog read_xmp_folder(const std::filesystem::path& folder, bool subfolders, Report&, const std::atomic<bool>& stop, const Progress&,
                              size_t max_entries = app::kRelinkScanMax);

}  // namespace otaru::convert
