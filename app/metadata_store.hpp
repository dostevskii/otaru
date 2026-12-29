#pragma once
// Catalog metadata (plan 25 task 1, P25-R1, R2): <catalog>\library\metadata.json = {"version":1,"photos":{"<normal_path, UTF-8>":{"k":["..."],"title":"...",
// "caption":"...","creator":"...","copyright":"...","sublocation":"...","city":"...","state":"...","country":"..."}}}. A photo holds its keywords and
// eight text fields by path (normal_path: one spelling per photo; a virtual copy shares its original's values). Empty fields and empty photos are not
// written. A missing file = an empty store; opening never writes. A broken file (not JSON, not an object, "photos" not an object, a wrong type inside)
// is READ ONLY (read_error() true, writable() false) and its bytes are never overwritten (unlike CollectionStore: this is text a person wrote); a newer
// "version" is read only too. Every change is written at once (QSaveFile) and rolled back in memory when the write throws.
// The value rules (normalize) apply before every write and after every read, so nothing here throws on a value. Qt Core only; no nlohmann in this header.
#include <array>
#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace otaru::app {

enum class MetaField { Title, Caption, Creator, Copyright, Sublocation, City, State, Country };
inline constexpr size_t kMetaFieldCount = 8;
const char* meta_field_key(MetaField);   // "title" ... "country": the JSON key (R1) and the journal's "what" (R3)

struct PhotoMetadata {
    std::vector<std::wstring> keywords;
    std::array<std::wstring, kMetaFieldCount> fields;   // MetaField order
    bool empty() const;
    friend bool operator==(const PhotoMetadata&, const PhotoMetadata&) = default;
};

// R2. Fields: control characters (U+0000..U+001F, U+007F) become spaces, the ends are trimmed, cut at 2000 (caption) or 256 characters.
// Keywords: the same, then no comma (it is the separator: it becomes a space), no trailing "*" (the many-photos mark), the parts of "a > b" trimmed
// and joined with " > ", a keyword with an empty part or over 100 characters is dropped. One keyword per case-folded spelling (the first spelling
// stays), in the order given, 500 at most.
PhotoMetadata normalize(PhotoMetadata);
std::wstring normalize_keyword(std::wstring_view);   // L"" = to be dropped
std::vector<std::wstring> parse_keywords(std::wstring_view text);   // split at commas, each through normalize_keyword, empty ones dropped, none twice
std::vector<std::wstring> add_keywords(const std::vector<std::wstring>& have, const std::vector<std::wstring>& add);   // have, then the new ones; 500 at most
std::vector<std::wstring> remove_keywords(const std::vector<std::wstring>& have, const std::vector<std::wstring>& gone);
bool same_keyword(std::wstring_view a, std::wstring_view b);   // case-folded equal

std::string metadata_json(const PhotoMetadata&);   // R1's photo object, compact; "{}" when empty
std::optional<PhotoMetadata> metadata_from_json(std::string_view);   // nullopt: not JSON or a wrong type; else the normalized value

class MetadataStore {
public:
    static constexpr size_t kMaxKeyword = 100, kMaxKeywords = 500, kMaxField = 256, kMaxCaption = 2000;
    explicit MetadataStore(std::filesystem::path file);   // an empty path keeps the values in memory only
    const PhotoMetadata& get(const std::filesystem::path& photo) const;   // any spelling; an empty value when there is none
    const std::map<std::wstring, PhotoMetadata>& all() const { return photos_; }   // keyed by normal_path(...).native()
    bool writable() const { return writable_; }   // false: a newer file or a read error
    bool read_error() const { return read_error_; }   // the file is there but cannot be used: read as empty, never overwritten
    // Replaces each photo's value (normalized; an empty value takes the photo out of the file). One write; nothing is written when nothing changed.
    // std::runtime_error when not writable or when the write fails; either way the store is as it was.
    void set(const std::vector<std::pair<std::filesystem::path, PhotoMetadata>>& changes);
    // Plan 28 (R10): each pair's value moved from its first path to its second (any spelling). One write, nothing written when nothing changed.
    // Again-safe (first empty and second set = done; both holding the same value = the first dropped). std::logic_error when a second already holds a
    // different value (nothing changed). std::runtime_error: not writable (only when there is something to move) / the write; the store as it was.
    void rekey(const std::vector<std::pair<std::filesystem::path, std::filesystem::path>>& paths);

private:
    void write();   // std::runtime_error

    std::filesystem::path file_;
    std::map<std::wstring, PhotoMetadata> photos_;
    bool writable_ = true;
    bool read_error_ = false;
};

// R6: one row of the Keyword List. The keywords of the catalog's files (the paths in `catalog_files`, each file once whatever the spelling), by full text
// case blind, as a tree of " > " parts; a parent that is no keyword itself is a row with keyword L"", count 0 and no check. `count` = the files that have
// the keyword; `check` = how many of the `targets` have it (case blind): none / some / all of them (no targets: None).
struct KeywordRow {
    std::wstring keyword;   // the whole text; L"" for a parent that is not a keyword
    std::wstring label;     // the last part
    int depth = 0;
    size_t count = 0;       // files
    enum class Check { None, Some, All } check = Check::None;
};
std::vector<KeywordRow> keyword_rows(const MetadataStore&, const std::vector<std::filesystem::path>& catalog_files,
                                     const std::vector<PhotoMetadata>& targets);
// keyword_rows in two parts (final review M1): the tree with the counts (what a window can keep while the store and the files stay), then the checks for
// the targets. keyword_rows(s, f, t) == keyword_tree(s, f) with keyword_checks(rows, t) applied.
std::vector<KeywordRow> keyword_tree(const MetadataStore&, const std::vector<std::filesystem::path>& catalog_files);
void keyword_checks(std::vector<KeywordRow>& rows, const std::vector<PhotoMetadata>& targets);

// R5: what the panel shows for the targets (the photos the edit would reach).
struct MetadataView {
    size_t targets = 0;
    std::vector<std::wstring> keywords;   // the union, in the order first seen (the first spelling stays)
    std::vector<bool> on_all;             // as large as keywords: every target has it
    std::array<std::optional<std::wstring>, kMetaFieldCount> fields;   // nullopt = the targets differ (Mixed)
    std::wstring keyword_text() const;    // keywords joined with ", ", a "*" after those not on all targets
};
MetadataView metadata_view(const std::vector<PhotoMetadata>& targets);

// R5: what to do to every target when the Keyword Tags box is committed with `text`. A keyword shown and missing from the text is removed; one in the text
// that is not shown, or is shown with a "*" (not on all targets) and has lost the "*", is added; one kept with its "*" is left. Case and spaces do not matter.
struct KeywordDiff {
    std::vector<std::wstring> add, remove;
};
KeywordDiff keyword_diff(const MetadataView& shown, std::wstring_view text);

}  // namespace otaru::app
