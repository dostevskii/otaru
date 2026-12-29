#pragma once
// Plan 32 (R6): the source's photos looked for on the disk, in the disk's spelling. Reads folder listings only.
#include <atomic>
#include <cstddef>
#include <optional>
#include <vector>

#include "app/library.hpp"   // PhotoRef
#include "convert/model.hpp"

namespace otaru::convert {

struct RootCount { size_t found = 0, total = 0; };
struct Resolved {
    std::vector<std::optional<app::PhotoRef>> refs;   // as SourceCatalog::photos; the disk's spelling; missing: size 0, time 0; nullopt: not taken
    std::vector<size_t> kept_as;                      // as photos: its own index, or (a second row of one file, not taken) the index of the row taken
    std::vector<RootCount> roots;
    size_t found = 0, total = 0;                      // files, not copies
};
Resolved resolve(const SourceCatalog&, const std::atomic<bool>& stop, const Progress&);

}  // namespace otaru::convert
