#include "convert/report.hpp"

#include <algorithm>

#include "app/library.hpp"   // count_text

namespace otaru::convert {

using app::Str;

void Report::add(Loss kind, std::wstring what, std::wstring why, size_t count) {
    losses[size_t(kind)].push_back({std::move(what), std::move(why), count});
}

size_t Report::count(Loss kind) const {
    size_t n = 0;
    for (const LossItem& i : losses[size_t(kind)]) n += i.count;
    return n;
}

namespace {

std::wstring line(Str id, app::Lang lang, size_t a = 0, size_t b = 0) {
    std::wstring s(app::tr(id, lang));
    if (const size_t at = s.find(L"%1"); at != std::wstring::npos) s.replace(at, 2, app::count_text(a));
    if (const size_t at = s.find(L"%2"); at != std::wstring::npos) s.replace(at, 2, app::count_text(b));
    return s;
}

}  // namespace

std::wstring report_text(const Report& r, app::Lang lang, size_t max_lines_each) {
    return line(Str::ConvertReportTitle, lang) + L"\n" + line(Str::ConvertNoDevelop, lang) + L"\n\n" + summary_text(r, lang) +
           loss_text(r, lang, max_lines_each);
}

std::wstring summary_text(const Report& r, app::Lang lang) {
    return line(Str::ConvertPhotos, lang, r.photos) + L"\n" + line(Str::ConvertCopies, lang, r.copies) + L"\n" +
           line(Str::ConvertFound, lang, r.found, r.photos) + L"\n" + line(Str::ConvertCollections, lang, r.collections) + L"\n" +
           line(Str::ConvertSmart, lang, r.smart) + L"\n";
}

std::wstring loss_text(const Report& r, app::Lang lang, size_t max_lines_each) {
    std::wstring out;
    for (size_t k = 0; k < size_t(Loss::Count); ++k) {
        const size_t n = r.count(Loss(k));
        if (!n) continue;
        const std::vector<LossItem>& items = r.losses[k];
        out += L"\n" + line(Str(int(Str::LossRootNotChosen) + int(k)), lang) + L" (" + app::count_text(n) + L")\n";
        const size_t shown = max_lines_each ? std::min(items.size(), max_lines_each) : items.size();
        for (size_t i = 0; i < shown; ++i) {
            const LossItem& item = items[i];
            if (item.what.empty() && item.why.empty()) continue;   // a number alone: the title says it
            out += L"  " + item.what;
            if (!item.why.empty()) out += L" \u2192 " + item.why;
            if (item.count > 1) out += L" \u00d7" + app::count_text(item.count);
            out += L"\n";
        }
        if (shown < items.size()) out += L"  " + line(Str::ConvertMoreLines, lang, items.size() - shown) + L"\n";
    }
    return out;
}

}  // namespace otaru::convert
