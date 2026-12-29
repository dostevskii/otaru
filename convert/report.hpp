#pragma once
// Plan 32 (R14): what could not be carried over, by name and number. The window's last page and conversion-report.txt.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "app/strings.hpp"

namespace otaru::convert {

// In the order of app::Str's ConvertLoss... titles.
enum class Loss : uint8_t { RootNotChosen, MissingFile, NotPhoto, PairedJpeg, SameFileTwice, LabelName, KeywordDropped, KeywordChanged, FieldCut, CopyMetadata,
                            CopyName, Synonym, UnusedKeyword, CaptureTimeEdited, CollectionName, SmartSkipped, SmartApproximate, Published, Stack, Crop,
                            Orientation, XmpDiffers, XmpOnly, XmpUnreadable, XmpInside, TableMissing, Unplaced, OddValue, TempLeft, XmpOther,
                            FolderNotEntered, EmptySet, KeywordGone, TextGone, Count };
struct LossItem { std::wstring what, why; size_t count = 1; };
struct Report {
    size_t photos = 0, copies = 0, found = 0, collections = 0, smart = 0;
    std::array<std::vector<LossItem>, size_t(Loss::Count)> losses;
    void add(Loss, std::wstring what, std::wstring why = {}, size_t count = 1);
    size_t count(Loss) const;              // the sum of the items' counts
};
// The whole report as text; max_lines_each > 0: at most that many names under a title (the window), 0: all (the file).
std::wstring report_text(const Report&, app::Lang, size_t max_lines_each = 0);
// Its two parts, for the window: the counts, and the titled lists of what was not brought over.
std::wstring summary_text(const Report&, app::Lang);
std::wstring loss_text(const Report&, app::Lang, size_t max_lines_each = 0);

}  // namespace otaru::convert
