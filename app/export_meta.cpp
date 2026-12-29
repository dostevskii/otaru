#include "app/export_meta.hpp"

#include <algorithm>
#include <cstring>

#include "app/strings.hpp"
#include "export/xmp.hpp"
#include "raw/image_meta.hpp"

namespace otaru::app {
namespace {

raw::ExifTag ascii_tag(uint16_t id, const std::wstring& w) {
    raw::ExifTag t;
    t.ifd0 = true, t.id = id, t.type = 2, t.little_endian = true;
    for (wchar_t c : w) t.raw.push_back(uint8_t(c));   // exif_ascii(w) held
    t.raw.push_back(0);
    t.count = uint32_t(t.raw.size());
    return t;
}

std::wstring ascii_of(const raw::ExifTags& tags, uint16_t id) {   // IFD0's ASCII value up to its NUL
    for (const raw::ExifTag& t : tags)
        if (!t.gps && t.ifd0 && t.id == id && t.type == 2) {
            const char* p = reinterpret_cast<const char*>(t.raw.data());
            return widen(std::string_view(p, strnlen(p, t.raw.size())));
        }
    return {};
}

// "a > b" -> a, b; one of each spelling (case folded), in the order met
std::vector<std::wstring> flatten(const std::vector<std::wstring>& keywords) {
    std::vector<std::wstring> out;
    for (const std::wstring& k : keywords) {
        size_t from = 0;
        while (from <= k.size()) {
            size_t to = k.find(L'>', from);
            if (to == std::wstring::npos) to = k.size();
            size_t a = from, b = to;
            while (a < b && k[a] == L' ') ++a;
            while (b > a && k[b - 1] == L' ') --b;
            const std::wstring part = k.substr(a, b - a);
            if (!part.empty() && std::none_of(out.begin(), out.end(), [&](const std::wstring& o) { return same_keyword(o, part); })) out.push_back(part);
            from = to + 1;
        }
    }
    return out;
}

std::wstring stock(const std::string& id) {
    const std::wstring_view n = short_stock_name(id);
    return n.empty() ? widen(id) : std::wstring(n);
}

XmpFields film_info(XmpFields f, const RenderSettings& s) {
    if (!s.has_film()) return f;   // film None: nothing about a film or a print
    f.film = stock(s.film);
    f.print = s.scan_film ? (s.invert ? L"Inverted" : L"Scanned") : stock(s.print);   // English whatever the UI language (R9)
    f.film_minutes = s.film_development_time;
    if (!s.scan_film) f.print_minutes = s.print_development_time;
    return f;
}

}  // namespace

bool exif_ascii(std::wstring_view w) {
    return !w.empty() && std::all_of(w.begin(), w.end(), [](wchar_t c) { return c >= 0x20 && c <= 0x7E; });
}

ExportMetaOut export_metadata(const ExportSettings& es, const raw::ExifTags& allowed, const raw::ExifTags& held, const PhotoMetadata& meta,
                              const RenderSettings& s, const ExifSummary& e) {
    ExportMetaOut out;
    if (es.include == MetaInclude::None) return out;
    const bool png = es.format == ImageFormat::Png;   // no EXIF block: WIC's PNG encoder has none
    const auto field = [&](MetaField f) -> const std::wstring& { return meta.fields[size_t(f)]; };
    const std::wstring& copyright = field(MetaField::Copyright);

    if (es.include == MetaInclude::CopyrightOnly) {
        if (!png) {
            out.exif = raw::ExifTags{};
            if (exif_ascii(copyright)) out.exif->push_back(ascii_tag(0x8298, copyright));
        }
        XmpFields f;
        f.copyright = copyright;
        out.xmp = xmp_packet(f);
        return out;
    }

    // All
    if (!png) {
        raw::ExifTags tags;
        for (const raw::ExifTag& t : allowed)   // the allow-list only: a copy of the file's own Artist, Copyright, owner name, MakerNote never passes
            if (!t.gps && raw::exif_allowed(t.ifd0, t.id)) tags.push_back(t);
        for (const raw::ExifTag& t : held) {
            if (t.gps ? !es.leave_gps : (raw::held_tag(t.ifd0, t.id) && !es.leave_serials)) tags.push_back(t);
        }
        const auto text = [&](uint16_t id, const std::wstring& w) {
            if (exif_ascii(w)) tags.push_back(ascii_tag(id, w));
        };
        text(0x013B, field(MetaField::Creator));   // Artist
        text(0x8298, copyright);                   // Copyright
        text(0x010E, field(MetaField::Caption));   // ImageDescription
        out.exif = std::move(tags);
    }

    XmpFields f;
    f.title = field(MetaField::Title);
    f.caption = field(MetaField::Caption);
    f.creator = field(MetaField::Creator);
    f.copyright = copyright;
    f.subject = flatten(meta.keywords);
    f.location = field(MetaField::Sublocation);
    f.city = field(MetaField::City);
    f.state = field(MetaField::State);
    f.country = field(MetaField::Country);
    if (!date_line(e).empty()) {   // a real capture time (not a clock never set)
        f.date_created = e.taken.substr(0, 10) + L"T" + e.taken.substr(11, 8);
        if (!e.subsec.empty()) f.date_created += L"." + (e.subsec + L"00").substr(0, 3);
    }
    f.make = ascii_of(allowed, 0x010F);
    f.model = ascii_of(allowed, 0x0110);
    f = film_info(std::move(f), s);

    out.xmp = xmp_packet(f);
    if (out.xmp.size() > kXmpMax && !f.subject.empty()) {   // keywords from the end until it fits (the packet only grows with each keyword)
        size_t lo = 0, hi = f.subject.size();               // lo keywords fit (or none is left to drop), hi do not
        while (hi - lo > 1) {
            const size_t mid = (lo + hi) / 2;
            XmpFields g = f;
            g.subject.resize(mid);
            (xmp_packet(g).size() <= kXmpMax ? lo : hi) = mid;
        }
        f.subject.resize(lo);
        out.xmp = xmp_packet(f);
    }
    return out;
}

}  // namespace otaru::app
