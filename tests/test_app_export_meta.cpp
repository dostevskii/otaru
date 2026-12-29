// app_export_meta (plan 30 task 3, R9, R10; Review Focus 1): export_metadata, the one place that decides which EXIF and XMP an export writes. Pure, no window.
// After plan 30 the writer (export/image_writer.cpp) trusts what it is given for Artist, Copyright, the serial numbers and GPS, so these rows are
// the privacy tests: the leave-out boxes, Copyright only, None, PNG, non-ASCII text, and what never leaves (MakerNote, owner, unique id).
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "app/export_meta.hpp"
#include "app/info.hpp"
#include "app/metadata_store.hpp"
#include "app/strings.hpp"
#include "export/xmp.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using raw::ExifTag;
using raw::ExifTags;

namespace {

ExifTag ascii_tag(bool ifd0, uint16_t id, const std::string& s, bool gps = false) {
    ExifTag t;
    t.ifd0 = ifd0, t.id = id, t.type = 2, t.count = uint32_t(s.size() + 1), t.gps = gps;
    t.raw.assign(s.begin(), s.end());
    t.raw.push_back(0);
    return t;
}
ExifTag gps_tag(uint16_t id, uint16_t type, std::vector<uint8_t> raw, uint32_t count) {
    ExifTag t;
    t.ifd0 = false, t.gps = true, t.id = id, t.type = type, t.count = count, t.raw = std::move(raw);
    return t;
}

ExifTags allowed_tags() {   // what the allow-list gives: Make, Model, DateTimeOriginal
    return {ascii_tag(true, 0x010F, "TESTMAKE"), ascii_tag(true, 0x0110, "TESTMODEL"), ascii_tag(false, 0x9003, "2026:03:14 10:20:30")};
}
ExifTags held_tags() {   // two GPS entries and one serial number
    return {ascii_tag(false, 0xA431, "SN12345"), gps_tag(0x0001, 2, {'N', 0}, 2), gps_tag(0x0002, 5, std::vector<uint8_t>(24, 1), 3)};
}

ExifSummary summary_of(const ExifTags& t) { return exif_summary(t); }

PhotoMetadata full_meta() {
    PhotoMetadata m;
    m.fields[size_t(MetaField::Title)] = L"Gion";
    m.fields[size_t(MetaField::Caption)] = L"Evening";
    m.fields[size_t(MetaField::Creator)] = L"Jung";
    m.fields[size_t(MetaField::Copyright)] = L"(c) 2026 HB";
    m.fields[size_t(MetaField::Sublocation)] = L"Hanamikoji";
    m.fields[size_t(MetaField::City)] = L"Kyoto";
    m.fields[size_t(MetaField::State)] = L"Kyoto Prefecture";
    m.fields[size_t(MetaField::Country)] = L"Japan";
    m.keywords = {L"Japan > Kyoto", L"Night"};
    return m;
}

bool has(const ExifTags& t, bool ifd0, uint16_t id, bool gps = false) {
    return std::any_of(t.begin(), t.end(), [&](const ExifTag& x) { return x.ifd0 == ifd0 && x.id == id && x.gps == gps; });
}
std::string text_of(const ExifTags& t, bool ifd0, uint16_t id) {
    for (const ExifTag& x : t)
        if (!x.gps && x.ifd0 == ifd0 && x.id == id) return std::string(reinterpret_cast<const char*>(x.raw.data()));
    return "<none>";
}
bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

ExportSettings settings(MetaInclude inc = MetaInclude::All, bool leave_gps = true, bool leave_serials = true,
                        ImageFormat f = ImageFormat::Jpeg) {
    ExportSettings es;
    es.include = inc, es.leave_gps = leave_gps, es.leave_serials = leave_serials, es.format = f;
    return es;
}

ExportMetaOut run(const ExportSettings& es, const PhotoMetadata& m = full_meta(), const RenderSettings& s = {}, const ExifTags& held = held_tags()) {
    const ExifTags a = allowed_tags();
    return export_metadata(es, a, held, m, s, summary_of(a));
}

void ascii_rule() {
    CHECK(exif_ascii(L"(c) 2026 HB"));
    CHECK(exif_ascii(L" "));
    CHECK(!exif_ascii(L""));
    CHECK(!exif_ascii(L"\x7F"));
    CHECK(!exif_ascii(L"a\x1F"));
    CHECK(!exif_ascii(L"\xE9"));
    CHECK(!exif_ascii(L"\xD669\xBCF4\xC815"));
}

void include_all() {
    const ExportMetaOut o = run(settings());
    CHECK(o.exif.has_value());
    if (!o.exif) return;
    const ExifTags& e = *o.exif;
    // the three allow-listed, then Artist, Copyright, ImageDescription (the boxes are on: no serial, no GPS)
    CHECK_EQ(e.size(), size_t(6));
    CHECK(has(e, true, 0x010F) && has(e, true, 0x0110) && has(e, false, 0x9003));
    CHECK(has(e, true, 0x013B) && has(e, true, 0x8298) && has(e, true, 0x010E));
    CHECK_EQ(text_of(e, true, 0x013B), std::string("Jung"));
    CHECK_EQ(text_of(e, true, 0x8298), std::string("(c) 2026 HB"));
    CHECK_EQ(text_of(e, true, 0x010E), std::string("Evening"));
    CHECK(!has(e, false, 0xA431) && !has(e, false, 0xA435));
    for (const ExifTag& t : e) CHECK(!t.gps);
    // the XMP: every field of the table
    const std::string& x = o.xmp;
    CHECK(!x.empty() && x.size() <= kXmpMax);
    for (const char* part : {"<dc:title>", ">Gion<", "<dc:description>", ">Evening<", "<dc:creator>", ">Jung<", "<dc:rights>", ">(c) 2026 HB<", "<dc:subject>",
                             "<rdf:li>Japan</rdf:li>", "<rdf:li>Kyoto</rdf:li>", "<rdf:li>Night</rdf:li>", "<Iptc4xmpCore:Location>Hanamikoji<",
                             "<photoshop:City>Kyoto<", "<photoshop:State>Kyoto Prefecture<", "<photoshop:Country>Japan<",
                             "<photoshop:DateCreated>2026-03-14T10:20:30<", "<tiff:Make>TESTMAKE<", "<tiff:Model>TESTMODEL<",
                             "<otaru:Film>Portra 400<", "<otaru:Print>"})
        CHECK(contains(x, part));
    CHECK(contains(x, std::string("<otaru:Print>") + narrow(short_stock_name("kodak_portra_endura")) + "</otaru:Print>"));
}

void leave_gps_default() {   // Review Focus 1: the first values leave GPS out
    const ExportSettings es;   // the real first values
    CHECK(es.include == MetaInclude::All && es.leave_gps && es.leave_serials);
    const ExportMetaOut o = run(es);
    CHECK(o.exif.has_value());
    if (!o.exif) return;
    for (const ExifTag& t : *o.exif) CHECK(!t.gps);
    CHECK(!has(*o.exif, false, 0x0001, true) && !has(*o.exif, false, 0x0002, true));
    CHECK(!contains(o.xmp, "GPS") && !contains(o.xmp, "gps"));
}

void leave_serials_default() {
    const ExportMetaOut o = run(ExportSettings{});
    CHECK(o.exif && !has(*o.exif, false, 0xA431) && !has(*o.exif, false, 0xA435));
    CHECK(!contains(o.xmp, "SN12345"));
    // leaving GPS in does not bring the serial number in, and the other way round
    const ExportMetaOut g = run(settings(MetaInclude::All, false, true));
    CHECK(g.exif && !has(*g.exif, false, 0xA431) && has(*g.exif, false, 0x0001, true));
    const ExportMetaOut s = run(settings(MetaInclude::All, true, false));
    CHECK(s.exif && has(*s.exif, false, 0xA431) && !has(*s.exif, false, 0x0001, true) && !has(*s.exif, false, 0x0002, true));
}

void gps_when_allowed() {
    const ExportMetaOut o = run(settings(MetaInclude::All, false, false));
    CHECK(o.exif.has_value());
    if (!o.exif) return;
    CHECK(has(*o.exif, false, 0x0001, true) && has(*o.exif, false, 0x0002, true));
    CHECK(has(*o.exif, false, 0xA431));
    // the values are the original's, byte for byte
    for (const ExifTag& t : *o.exif)
        if (t.gps && t.id == 0x0002) CHECK(t.raw == std::vector<uint8_t>(24, 1) && t.count == 3 && t.type == 5);
    // GPS and serial text is never in the XMP
    CHECK(!contains(o.xmp, "SN12345"));
}

void never_written() {   // the tags that must not come out whatever is in `allowed` and `held`: owner, MakerNote, unique id, the GPS pointer
    ExifTags allowed = allowed_tags();
    ExifTags held = held_tags();
    for (const ExifTag& t : {ascii_tag(false, 0xA430, "Owner"), ascii_tag(false, 0x927C, "Maker"), ascii_tag(false, 0xA420, "UID"),
                             ascii_tag(true, 0x013B, "ArtistFromFile"), ascii_tag(true, 0x8298, "CopyrightFromFile"), ascii_tag(true, 0x8825, "ptr")}) {
        allowed.push_back(t);
        held.push_back(t);
    }
    const ExportSettings es = settings(MetaInclude::All, false, false);
    const ExportMetaOut o = export_metadata(es, allowed, held, PhotoMetadata{}, RenderSettings{}, summary_of(allowed));
    CHECK(o.exif.has_value());
    if (!o.exif) return;
    for (const ExifTag& t : *o.exif) {
        if (t.gps) continue;
        CHECK(!(t.ifd0 && (t.id == 0x013B || t.id == 0x8298 || t.id == 0x8825)));   // nothing of the RAW's own Artist / Copyright, no pointer
        CHECK(!(!t.ifd0 && (t.id == 0xA430 || t.id == 0x927C || t.id == 0xA420)));
    }
    CHECK(o.exif->size() == 3 + 1 + 2);   // the three allowed, the serial number, the two GPS entries
}

void copyright_only() {   // Review Focus 1
    const ExportMetaOut o = run(settings(MetaInclude::CopyrightOnly, false, false));
    CHECK(o.exif.has_value());
    if (o.exif) {
        CHECK_EQ(o.exif->size(), size_t(1));
        CHECK(has(*o.exif, true, 0x8298));
        CHECK_EQ(text_of(*o.exif, true, 0x8298), std::string("(c) 2026 HB"));
    }
    CHECK(contains(o.xmp, "<dc:rights>") && contains(o.xmp, "(c) 2026 HB"));
    CHECK(!contains(o.xmp, "<dc:title>") && !contains(o.xmp, "<tiff:Make>") && !contains(o.xmp, "<otaru:") && !contains(o.xmp, "<dc:creator>") &&
          !contains(o.xmp, "<dc:subject>") && !contains(o.xmp, "<photoshop:"));
    // no copyright written: an EXIF block without it and no XMP at all
    PhotoMetadata none = full_meta();
    none.fields[size_t(MetaField::Copyright)].clear();
    const ExportMetaOut e = run(settings(MetaInclude::CopyrightOnly), none);
    CHECK(e.exif.has_value() && e.exif->empty());
    CHECK(e.xmp.empty());
    // a Korean copyright: the XMP only
    PhotoMetadata ko = full_meta();
    ko.fields[size_t(MetaField::Copyright)] = L"\xD669\xBCF4\xC815";
    const ExportMetaOut k = run(settings(MetaInclude::CopyrightOnly), ko);
    CHECK(k.exif.has_value() && k.exif->empty());
    CHECK(contains(k.xmp, "<dc:rights>"));
}

void none_writes_nothing() {   // Review Focus 1
    for (ImageFormat f : {ImageFormat::Jpeg, ImageFormat::Tiff, ImageFormat::Png}) {
        const ExportMetaOut o = run(settings(MetaInclude::None, false, false, f));
        CHECK(!o.exif.has_value());
        CHECK(o.xmp.empty());
    }
}

void non_ascii_xmp_only() {   // Review Focus 1
    PhotoMetadata m = full_meta();
    m.fields[size_t(MetaField::Creator)] = L"\xD669\xBCF4\xC815";
    m.fields[size_t(MetaField::Title)] = L"Gi\xF3n";   // Latin-1 letter: not ASCII either
    const ExportMetaOut o = run(settings(), m);
    CHECK(o.exif.has_value());
    if (!o.exif) return;
    CHECK(!has(*o.exif, true, 0x013B));
    CHECK(has(*o.exif, true, 0x8298) && has(*o.exif, true, 0x010E));   // the ASCII ones stay
    CHECK(contains(o.xmp, "<dc:creator><rdf:Seq><rdf:li>\xED\x99\xA9\xEB\xB3\xB4\xEC\xA0\x95</rdf:li></rdf:Seq></dc:creator>"));
    // a control character or DEL is not ASCII text either
    PhotoMetadata c = full_meta();
    c.fields[size_t(MetaField::Copyright)] = L"x\x7F";
    CHECK(!has(*run(settings(), c).exif, true, 0x8298));
}

void keywords_flattened() {
    PhotoMetadata m;
    m.keywords = {L"Japan > Kyoto", L"kyoto", L"Temple"};
    const ExportMetaOut o = run(settings(), m);
    const size_t a = o.xmp.find("<rdf:li>Japan</rdf:li>"), b = o.xmp.find("<rdf:li>Kyoto</rdf:li>"), c = o.xmp.find("<rdf:li>Temple</rdf:li>");
    CHECK(a != std::string::npos && b != std::string::npos && c != std::string::npos && a < b && b < c);
    CHECK(!contains(o.xmp, "<rdf:li>kyoto</rdf:li>"));   // the second spelling is a repeat
}

void film_info() {
    RenderSettings s;
    s.film = "kodak_trix400_d76_8min";
    s.film_development_time = 6.5;
    const ExportMetaOut o = run(settings(), full_meta(), s);
    CHECK(contains(o.xmp, "<otaru:Film>Tri-X 400 D-76</otaru:Film>"));
    CHECK(contains(o.xmp, "<otaru:FilmDevelopmentMinutes>6.5</otaru:FilmDevelopmentMinutes>"));
    RenderSettings sc;   // a scanned film, inverted
    sc.scan_film = true, sc.invert = true;
    CHECK(contains(run(settings(), full_meta(), sc).xmp, "<otaru:Print>Inverted</otaru:Print>"));
    sc.invert = false;
    CHECK(contains(run(settings(), full_meta(), sc).xmp, "<otaru:Print>Scanned</otaru:Print>"));
    RenderSettings pr;   // a print with its development time
    pr.print_development_time = 4.0;
    CHECK(contains(run(settings(), full_meta(), pr).xmp, "<otaru:PrintDevelopmentMinutes>4</otaru:PrintDevelopmentMinutes>"));
    RenderSettings unknown;   // a stock with no short name: the profile id
    unknown.film = "some_made_up_film";
    CHECK(contains(run(settings(), full_meta(), unknown).xmp, "<otaru:Film>some_made_up_film</otaru:Film>"));
}

void film_none_no_info() {
    RenderSettings s;
    s.film.clear();
    s.film_development_time = 6.5;
    const ExportMetaOut o = run(settings(), full_meta(), s);
    CHECK(!contains(o.xmp, "<otaru:"));   // (the namespace declaration xmlns:otaru stays)
    CHECK(contains(o.xmp, "<dc:title>"));   // the rest is there
}

void png_no_gps() {   // Review Focus 1: PNG: no EXIF block at all; the XMP carries the text, the date and the camera, never GPS or a serial number
    const ExportMetaOut o = run(settings(MetaInclude::All, false, false, ImageFormat::Png));
    CHECK(!o.exif.has_value());
    CHECK(!o.xmp.empty());
    CHECK(!contains(o.xmp, "GPS") && !contains(o.xmp, "gps") && !contains(o.xmp, "SN12345") && !contains(o.xmp, "Serial"));
    CHECK(contains(o.xmp, "<dc:title>") && contains(o.xmp, "<photoshop:DateCreated>2026-03-14T10:20:30<") && contains(o.xmp, "<tiff:Make>"));
    // Copyright only on a PNG: the XMP's rights, no EXIF
    const ExportMetaOut c = run(settings(MetaInclude::CopyrightOnly, true, true, ImageFormat::Png));
    CHECK(!c.exif.has_value());
    CHECK(contains(c.xmp, "<dc:rights>") && !contains(c.xmp, "<dc:title>"));
}

void subsec_date() {
    ExifTags a = allowed_tags();
    ExifSummary e = exif_summary(a);
    e.subsec = L"38";
    const ExportMetaOut o = export_metadata(settings(), a, held_tags(), full_meta(), RenderSettings{}, e);
    CHECK(contains(o.xmp, "<photoshop:DateCreated>2026-03-14T10:20:30.380<"));
    ExifSummary never;   // a clock never set: no date
    never.taken = L"0000-00-00 00:00:00";
    CHECK(!contains(export_metadata(settings(), a, held_tags(), full_meta(), RenderSettings{}, never).xmp, "DateCreated"));
}

void xmp_cap_keywords() {
    PhotoMetadata m = full_meta();
    m.keywords.clear();
    std::vector<std::wstring> all;
    for (int i = 0; i < 500; ++i) {
        std::wstring k = L"k" + std::to_wstring(1000 + i);
        k.resize(100, L'\xD669');   // 3 bytes each in UTF-8: the worst case, about 160 KB
        all.push_back(k);
    }
    m.keywords = all;
    const ExportMetaOut o = run(settings(), m);
    CHECK(!o.xmp.empty() && o.xmp.size() <= kXmpMax);
    CHECK(contains(o.xmp, "k1000"));    // the first keywords stay
    CHECK(!contains(o.xmp, "k1499"));   // the last ones went
    CHECK(contains(o.xmp, "<dc:title>"));  // everything else stays
    // the kept ones are a prefix: the first that is missing is followed by none
    size_t kept = 0;
    for (const std::wstring& k : all)
        if (contains(o.xmp, narrow(k))) ++kept;
    CHECK(kept > 100 && kept < 500);
    for (size_t i = 0; i < kept; ++i) CHECK(contains(o.xmp, narrow(all[i])));
}

}  // namespace

int main() {
    ascii_rule();
    include_all();
    leave_gps_default();
    leave_serials_default();
    gps_when_allowed();
    never_written();
    copyright_only();
    none_writes_nothing();
    non_ascii_xmp_only();
    keywords_flattened();
    film_info();
    film_none_no_info();
    png_no_gps();
    subsec_date();
    xmp_cap_keywords();
    return check_result();
}
