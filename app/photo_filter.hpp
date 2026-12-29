#pragma once
// Filtering (plan 14b task 7, P14b-R11, R12; the owner's word is "필터링", Lightroom's Library Filter > Attribute bar): the
// conditions a photo list is filtered by - flags, a rating with an operator, color labels, edited state, and (plan 26) a search
// text and chosen keywords - the list that comes out (filter_indices) and what is remembered per source in the catalog
// (library\filters.json, FilterBook). Plan 26 also holds the smart collection's rules here (SmartRules, P26-R6): filter_indices
// takes them as the "base" stage before the user's filter. Pure: no window, no file (Catalog reads and writes the text).
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "app/folder_index.hpp"
#include "app/library.hpp"
#include "app/metadata_store.hpp"
#include "app/photo_meta.hpp"

namespace otaru::app {

enum class RatingOp : uint8_t { AtLeast, AtMost, Equal };   // >=, <=, =

// P26-R2: what a photo is searched by, everything case-folded (QString::toCaseFolded)
std::wstring fold(std::wstring_view);
// The typed text as the filter holds it (P26-R3): control characters (U+0000..U+001F, U+007F) become spaces, cut at 256 characters
std::wstring filter_text(std::wstring_view);
// The words of a text: control characters to spaces, split at spaces, each folded, empty ones dropped
std::vector<std::wstring> search_words(std::wstring_view text);

struct SearchFacts {
    std::wstring name;                       // file name with extension
    std::wstring type;                       // extension without the dot
    std::vector<std::wstring> keywords;
    std::array<std::wstring, kMetaFieldCount> fields;
    std::wstring all;                        // name, keywords, fields joined with '\n' (the empty fields left out)
};
SearchFacts search_facts(const std::filesystem::path& file, const PhotoMetadata&);

// What the filter is asked about one photo. known false: its record is not read yet (the index is partial): meta and edited
// are then the defaults (rating 0, none, none, not edited) and the filter uses them (P14b-R12).
struct PhotoState {
    PhotoMeta meta;
    bool edited = false;
    bool known = true;
    // plan 26: the window fills them when the filter or the base asks (P26-R13); the defaults mean "nothing known"
    const SearchFacts* search = nullptr;    // nullptr: no text at all (every text is empty)
    std::string film{};                     // P26-R7: the stock id; "" = Film None
    std::optional<IndexEntry> index{};      // nullopt: not indexed
};

// The conditions are AND; the values of one condition are OR; an empty condition is no condition. `enabled` false (Ctrl+L)
// shows every photo and keeps the conditions. matches() says nothing of `enabled`.
struct PhotoFilter {
    bool enabled = true;
    std::set<Flag> flags;      // Flag::None is "Unflagged"
    RatingOp op = RatingOp::AtLeast;
    int rating = 0;            // 0..5; AtLeast 0 is no rating condition
    std::set<Label> labels;    // Label::None is "No Label"
    std::optional<bool> edited;   // true: Edited, false: Unedited (the plan 14 badge)
    std::wstring text;                       // P26-R3, as typed (filter_text)
    std::vector<std::wstring> keywords;      // P26-R3, normalize_keyword'ed, none twice

    bool rating_set() const { return !(op == RatingOp::AtLeast && rating == 0); }
    bool any() const;
    bool active() const { return enabled && any(); }   // the list is filtered
    bool matches(const PhotoMeta& m, bool edited_now) const;   // the attribute part only
    bool matches(const PhotoState&) const;                     // the attribute part, then the text and the keywords
    // The head line's pieces in order, e.g. "★≥3, Picked, Red, Edited, Text: "kyoto", Keyword: Kyoto" (the current language); empty without conditions
    std::wstring describe() const;
    friend bool operator==(const PhotoFilter&, const PhotoFilter&) = default;
};

// P26-R6: smart collection rules
enum class RuleField : uint8_t { FileName, Keyword, AnyText, Title, Caption, Creator, Copyright, Sublocation, City, State, Country,
                                 CaptureDate, Camera, Lens, Rating, Flag, Label, Edited, FileType, Film };
enum class RuleOp : uint8_t { Contains, NotContains, Is, IsNot, IsEmpty, AtLeast, AtMost, InLastDays, Before, After, Between };
struct SmartRule {
    RuleField field = RuleField::Keyword;
    RuleOp op = RuleOp::Contains;
    std::wstring text;           // text kinds, file type, film stock id (UTF-16 of the id)
    int number = 0;              // rating 0..5, days 1..36500, Flag / Label as their enum value, edited 1 / 0
    int32_t day = 0, day2 = 0;   // CaptureDate: days since 1970-01-01
    friend bool operator==(const SmartRule&, const SmartRule&) = default;
};
inline constexpr size_t kMaxRules = 20;
struct SmartRules {
    bool any = false;
    std::vector<SmartRule> rules;   // 1..20
    bool matches(const PhotoState&, int32_t today) const;   // no rules: false
    bool needs_index() const;       // a CaptureDate, Camera or Lens rule
    friend bool operator==(const SmartRules&, const SmartRules&) = default;
};
std::vector<RuleOp> rule_ops(RuleField);    // R6's table, in its order (the first is the default)
SmartRule default_rule(RuleField);          // the first op, an empty / zero value (dates: day = day2 = 0)
bool rule_valid(const SmartRule&);          // the pair is in the table, the value in range, no empty text where R6 forbids it
std::string smart_rules_json(const SmartRules&);                       // R6, compact; std::invalid_argument for a rule that is not rule_valid
std::optional<SmartRules> smart_rules_from_json(std::string_view);     // R6: nullopt on anything unknown or invalid
std::optional<int32_t> parse_day(std::string_view);   // "YYYY-MM-DD" (QDate), else nullopt
std::string day_text(int32_t);
int32_t day_of(int64_t taken_ms);                     // floor(ms / 86'400'000); only for taken_ms >= 0

struct FilterResult {
    std::vector<size_t> indices;   // numbers in `all` of the photos shown, in its order
    size_t matched = 0;            // how many of `all` match (the kept photo not counted when it does not)
    size_t members = 0;            // how many of `all` the base takes in (all.size() without a base); the count texts say this, not total
    size_t known = 0;              // how many of `all` state_of knew
    size_t total = 0;              // all.size()
    bool active = false;
    bool reading() const { return known < total; }   // the index is partial: "Reading n / N"
    bool none() const { return active && matched == 0 && !reading(); }   // "No photos match the filter" with Clear
};

// The photos of `all` the filter shows. Not active: every number. Active: those that match, in order; `keep` (the open photo,
// found by its path) too although it does not match, once. state_of is called once per photo.
// base: the shown smart collection's rules, applied before `filter`. A photo outside the base is never in indices (the kept one aside)
// and not counted in matched or members. Not active: every base member. today: for the base's date rules.
FilterResult filter_indices(const std::vector<PhotoRef>& all, const PhotoFilter& filter,
                            const std::function<PhotoState(const PhotoRef&)>& state_of,
                            const std::optional<PhotoRef>& keep,
                            const SmartRules* base = nullptr, int32_t today = 0);

// The strip head's count piece: "12 of 3,708 photos" (Korean "사진 3,708장 중 12장") when filtered, else "3,708 photos"; the
// filtered one then " · Filter: ★≥3, Picked" and, while the index is partial, " · Reading 1,204 / 3,708".
// The same as its pieces (plan 14c task 6: the grid's header puts the selection after the first): the count, then (filtered) the
// conditions and (the index partial) "Reading n / N". filtered_count_text joins them with " · ". The counts say `members`.
std::vector<std::wstring> filtered_count_pieces(const FilterResult& r, const PhotoFilter& filter);
std::wstring filtered_count_text(const FilterResult& r, const PhotoFilter& filter);

// The selection over a list that changed (the filtered list grew or shrank): the photos of `old_list` at `selected` that `new_list`
// still holds (found by path), at their new numbers, ascending; the anchor likewise (none when its photo is gone).
struct CarriedSelection {
    std::vector<size_t> indices;
    std::optional<size_t> anchor;
};
CarriedSelection carry_selection(const std::vector<PhotoRef>& old_list, const std::vector<PhotoRef>& new_list,
                                 const std::vector<size_t>& selected, std::optional<size_t> anchor);

// What is remembered (library\filters.json): {"version":1,"lock":false,"by_source":{"<source key>":{...}}}. The source key is
// the lower-cased normal path of a folder, or kCatalogSourceKey for the catalog's photo list: stable across runs.
// Version 2 (plan 26, R4): a filter object may hold "text" and "keywords"; dump() writes 2 only when a remembered filter has one.
inline constexpr int kFiltersVersion = 2;
inline constexpr std::string_view kCatalogSourceKey = "<catalog>";   // never a path
inline constexpr std::string_view kImportSourceKey = "<import>";     // plan 27 (R11): Previous Import's list; never a path
inline constexpr std::string_view kMissingSourceKey = "<missing>";   // plan 28 (R3): the Missing Photos row's list; never a path
// plan 14c task 3: a collection's source key, "c:<id>" (a folder's key is a drive path, so none clashes)
std::string collection_source_key(uint64_t id);
// "c:<digits>" only: a folder on drive C: is keyed by its lower-cased path ("c:\photos"), which also begins with "c:"
bool is_collection_source_key(const std::string& key);

struct FilterBook {
    bool lock = false;                              // Lock Filter: a source change keeps the filter that is on
    std::map<std::string, PhotoFilter> by_source;   // only filters with a condition

    // The filter to show for `key` when `live` is the one on now: live while locked, else the remembered one (none: no filter)
    PhotoFilter for_source(const std::string& key, const PhotoFilter& live) const;
    void remember(const std::string& key, const PhotoFilter& f);   // a filter without conditions forgets the key
    // Lock Filter on or off. Turned off, the source `key` shown now keeps the filter it shows (`shown`): it is remembered for it.
    void set_lock(bool on, const std::string& key, const PhotoFilter& shown);

    enum class Read { Ok, Broken, Newer };
    // out := what text holds; values this OTARU does not know are skipped. Broken (not JSON, not the shape): out empty. Newer
    // (version > kFiltersVersion): out holds what could be read, and the file must not be written.
    static Read parse(std::string_view text, FilterBook& out);
    std::string dump() const;   // version 1 byte for byte as before unless a filter holds text or keywords (then 2), compact
};

}  // namespace otaru::app
