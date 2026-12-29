#pragma once
// Collections (plan 14c task 3, P14c-R5, R6, R7, P14c-R0): <catalog>\collections.json = {"version":1|2,"next_id":n,"collections":[{"id":n,"name":"<UTF-8>",
// "photos":["<normal_path, UTF-8>",...]}]}. Version 2 (plan 26, R8) is written only while a smart entry exists: that entry also has "smart":{<rules>} and its
// "photos" is [] (a reader clears whatever is there); with no smart entry the file is version 1, byte for byte as before. A smart entry whose rules cannot
// be read is a broken entry and is skipped. A collection holds photos by path (normal_path: one spelling per photo); a photo may be in several. The file
// lives in the catalog folder, is not named by catalog.json and is copied by Catalog::save_as. A missing file = no collections; a broken one (not JSON, not
// an object, no "collections" array) = none, read_error() true, the file untouched until the first write; a newer "version" is read only (writable()
// false). Opening never writes. Every change is written at once (QSaveFile) and rolled back in memory when the write throws (strong guarantee: a change
// without its journal step must never persist). Qt Core only; no window, no nlohmann in this header.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/library.hpp"
#include "app/photo_filter.hpp"   // SmartRules

namespace otaru::app {

// Plan 26 (R8): an entry may carry "smart":{<SmartRules json>} (its "photos" is []); the file is "version":2 only while one does, else "version":1 (today's
// bytes). A smart entry whose rules cannot be read is a broken entry and is skipped.
struct Collection {
    uint64_t id = 0;                            // >= 1, never reused
    std::wstring name;                          // trimmed, 1..64 characters
    std::vector<std::filesystem::path> photos;  // normal_path, insertion order, no path twice
    std::optional<SmartRules> smart;            // set: a smart collection (photos stay empty)
    friend bool operator==(const Collection&, const Collection&) = default;
};

class CollectionStore {
public:
    static constexpr size_t kMaxName = 64;
    static std::wstring cut_name(std::wstring name, size_t max = kMaxName);   // its first `max` characters, one less where that would leave half a surrogate pair
    // An empty path keeps the list in memory only.
    explicit CollectionStore(std::filesystem::path file);
    const std::vector<Collection>& list() const { return list_; }
    const Collection* find(uint64_t id) const;   // nullptr: unknown
    bool writable() const { return writable_; }  // false: a newer file, read only
    bool read_error() const { return read_error_; }   // the file is there but is no collections file: read as none
    uint64_t next_id() const { return next_id_; }
    // Every mutator: std::runtime_error when not writable or when the file cannot be written; either way the store is as it was (ids too).
    // name trimmed, 1..64 characters (std::invalid_argument otherwise); a name that is taken (case ignored) gets " (2)", " (3)", ...
    // (its end cut when the whole would pass the 64).
    // `photos` (any spelling) are the first members. Returns the new id.
    uint64_t create(std::wstring name, const std::vector<std::filesystem::path>& photos = {});
    // Plan 26: create's naming rules (shared with plain collections); `rules` hold 1..kMaxRules valid rules (std::invalid_argument otherwise). Returns the id.
    uint64_t create_smart(std::wstring name, SmartRules rules);
    // Name and rules of a smart collection at once (a rename is the same call with the rules as they are). std::out_of_range: unknown id;
    // std::invalid_argument: a plain collection, a bad name or bad rules.
    void set_smart(uint64_t id, std::wstring name, SmartRules rules);
    bool is_smart(uint64_t id) const;
    void rename(uint64_t id, std::wstring name);   // the same naming rules; std::out_of_range for an unknown id
    void remove(uint64_t id);                      // std::out_of_range for an unknown id
    // P14c-R0 (undo of a delete, redo of a new): puts `c` back as it was at `index` (the end when past the list); next_id stays above its id.
    // std::invalid_argument when its id is in the list. Names are not made unique: the collection comes back exactly.
    void restore(const Collection& c, size_t index);
    // The paths of `now` (any spelling) that were not members / were members, in `now` order (a path twice once); written at once, nothing is
    // written when nothing changed. std::out_of_range for an unknown id; std::invalid_argument for a smart collection (plan 26; nothing changes).
    std::vector<std::filesystem::path> add(uint64_t id, const std::vector<std::filesystem::path>& now);
    std::vector<std::filesystem::path> take(uint64_t id, const std::vector<std::filesystem::path>& now);
    // The collection's photos as `catalog` holds them, in the catalog's order; a member path the catalog does not hold is skipped (and stays a member).
    // A smart collection: the whole catalog (the candidates; the window's base step applies the rules, P26-R8).
    std::vector<PhotoRef> photos_of(uint64_t id, const std::vector<PhotoRef>& catalog) const;
    // Plan 28 (R10): in every plain collection each pair's first member_path text (any spelling) becomes its second, at the same place; smart
    // collections are not touched. One write, nothing written when nothing changed. Again-safe (first gone = done). std::logic_error when a
    // collection holds both texts of a pair (nothing changed). std::runtime_error: not writable (only when there is something to change) / the
    // write; the store as it was.
    void rekey(const std::vector<std::pair<std::filesystem::path, std::filesystem::path>>& members);

private:
    struct State {
        std::vector<Collection> list;
        uint64_t next_id = 1;
    };
    void write();   // std::runtime_error
    void commit(const State& before);   // write(), the state back to `before` when it throws
    void require_writable() const;
    Collection* mut(uint64_t id);
    std::wstring unique_name(std::wstring name, uint64_t except_id) const;

    std::filesystem::path file_;
    std::vector<Collection> list_;
    uint64_t next_id_ = 1;
    bool writable_ = true;
    bool read_error_ = false;
};

// P14c-R0: the lists' own steps (journal kind "collection_list", no photos); the group's "x" says what undo and redo need:
//   {"op":"new"|"rename"|"delete","index":n,"old_name":"<UTF-8>","collection":{"id","name","photos":[paths]}}
// "collection" is the entry as it stands after the step for "new" and "rename" (its name is the new one), as it was before for "delete"; a new one
// carries its first members, a rename no photos; "index" its place in the list; "old_name" only for "rename".
std::string collection_step_x(const char* op, const Collection& c, size_t index, const std::wstring& old_name = {});
// "new", "rename" or "delete": the op of a list step's "x" ("" when it is none of ours); the status line names it.
std::string collection_step_op(const std::string& x);
// The step taken back (undo) or done again (redo) on the store. false = skipped, nothing changed: the collection is not in the state the step expects
// (already gone, its id already there, renamed since, the new name taken), the store is not writable, or `x` is not a step of ours. A write error
// (the store rolled back) makes it a skipped step, and its text is in *write_error when given.
bool apply_collection_list_step(CollectionStore&, const std::string& x, bool undo, std::string* write_error = nullptr);

// Plan 26 (R9): the smart list's steps (journal kind "smart_list", no photos); the group's "x" =
//   {"op":"new"|"edit"|"delete","index":n,"collection":<entry>,"before":<entry>}
// "collection" is the entry after the step for "new" and "edit", before it for "delete"; "before" (the old entry) only for "edit" (`before` here).
std::string smart_step_x(const char* op, const Collection& c, size_t index, const Collection* before = nullptr);
std::string smart_step_op(const std::string& x);   // "new", "edit", "delete" or ""
// The step taken back (undo) or done again (redo) on the store; false = skipped, nothing changed (the collection is not as the step expects, the edit's
// other name is taken, the store is read only, `x` is not ours). A write error (the store rolled back) is a skipped step with its text in *write_error.
bool apply_smart_list_step(CollectionStore&, const std::string& x, bool undo, std::string* write_error = nullptr);

}  // namespace otaru::app
