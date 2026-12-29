#pragma once
// Sorting the photo list (plan 14c task 5, P14c-R11, R12; Lightroom's Library > Sort): by file name (the source's own order)
// or by capture time, ascending or descending, and what is remembered per source (library\view.json, SortBook). Pure: no
// window, no file (Catalog reads and writes the text). The source key is the one FilterBook uses.
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "app/library.hpp"

namespace otaru::app {

enum class SortKey : uint8_t { Name, Time };
struct SortSpec {
    SortKey key = SortKey::Name;
    bool desc = false;
    friend bool operator==(const SortSpec&, const SortSpec&) = default;
};

// `base` in the order the source gave (sort_by_folder_then_name). Name: base, or reversed when desc. Time: by taken_ms_of
// (-1: no time), the photos with a time first; equal times keep base order in both directions (desc reverses only the time
// order); the photos without a time last, in base order.
std::vector<PhotoRef> sorted_photos(const std::vector<PhotoRef>& base, SortSpec spec,
                                    const std::function<int64_t(const PhotoRef&)>& taken_ms_of);

// What is remembered (library\view.json): {"version":1,"by_source":{"<source key>":{"sort":"name"|"time","desc":bool}}}.
inline constexpr int kViewVersion = 1;
struct SortBook {
    std::map<std::string, SortSpec> by_source;   // only a sort that is not the default

    SortSpec for_source(const std::string& key) const;
    void remember(const std::string& key, SortSpec s);   // the default forgets the key

    enum class Read { Ok, Broken, Newer };
    // out := what text holds; an entry with a sort word this OTARU does not know is skipped. Broken (not JSON, not the shape):
    // out empty. Newer (version > kViewVersion): out holds what could be read, and the file must not be written.
    static Read parse(std::string_view text, SortBook& out);
    std::string dump() const;   // version kViewVersion, compact
};

}  // namespace otaru::app
