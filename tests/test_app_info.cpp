// app_info: the info line's sentence (plan 8 task 5, P8-R8). Pure: EXIF tags made by hand, widths as numbers.
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "app/controls.hpp"
#include "app/folder_index.hpp"
#include "app/info.hpp"
#include "engine/paths.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru;
using namespace otaru::app;

namespace {

// value as `bytes` bytes in the given byte order
void put(std::vector<uint8_t>& raw, uint32_t value, int bytes, bool little) {
    for (int i = 0; i < bytes; ++i) raw.push_back(uint8_t(value >> (8 * (little ? i : bytes - 1 - i))));
}

raw::ExifTag rational(uint16_t id, uint32_t num, uint32_t den, bool little) {
    raw::ExifTag t;
    t.id = id;
    t.type = 5;
    t.count = 1;
    t.little_endian = little;
    put(t.raw, num, 4, little);
    put(t.raw, den, 4, little);
    return t;
}

raw::ExifTag integer(uint16_t id, uint16_t type, uint32_t value, bool little) {   // SHORT (3) or LONG (4)
    raw::ExifTag t;
    t.id = id;
    t.type = type;
    t.count = 1;
    t.little_endian = little;
    put(t.raw, value, type == 3 ? 2 : 4, little);
    return t;
}

raw::ExifTag ascii(uint16_t id, const std::string& text) {   // TIFF ASCII (2): the bytes as written, NUL included
    raw::ExifTag t;
    t.id = id;
    t.type = 2;
    t.count = uint32_t(text.size());
    t.raw.assign(text.begin(), text.end());
    return t;
}

void test_exif_summary() {
    for (const bool little : {true, false}) {
        const raw::ExifTags tags = {rational(0x829A, 1, 250, little), rational(0x829D, 28, 10, little),
                                    integer(0x8827, 3, 800, little)};
        const ExifSummary e = exif_summary(tags);
        CHECK_NEAR(e.exposure_s, 1.0 / 250, 1e-12);
        CHECK_NEAR(e.f_number, 2.8, 1e-12);
        CHECK_EQ(e.iso, 800);
        CHECK_EQ(exif_summary({integer(0x8827, 4, 12800, little)}).iso, 12800);   // LONG
    }
    CHECK(exif_summary({}) == ExifSummary{});   // nothing in the file
    // A zero denominator is no value (no piece); an IFD0 tag with an EXIF id and an ISO of another type are not read.
    CHECK(exif_summary({rational(0x829A, 1, 0, true)}).exposure_s == 0);
    CHECK(exposure_pieces(exif_summary({rational(0x829A, 1, 0, true)})).empty());
    raw::ExifTag ifd0 = integer(0x8827, 3, 100, true);
    ifd0.ifd0 = true;
    CHECK(exif_summary({ifd0}).iso == 0);
    CHECK(exif_summary({rational(0x8827, 800, 1, true)}).iso == 0);   // a RATIONAL ISO
}

void test_exposure_pieces() {
    CHECK((exposure_pieces({1.0 / 250, 2.8, 800}) == std::vector<std::wstring>{L"1/250 s", L"f/2.8", L"ISO 800"}));
    const auto shutter = [](double t) { return exposure_pieces({t, 0, 0}); };
    CHECK(shutter(0.3) == std::vector<std::wstring>{L"1/3 s"});
    CHECK(shutter(1.0 / 4000) == std::vector<std::wstring>{L"1/4000 s"});
    CHECK(shutter(2.5) == std::vector<std::wstring>{L"2.5 s"});
    CHECK(shutter(1) == std::vector<std::wstring>{L"1 s"});
    CHECK(shutter(30) == std::vector<std::wstring>{L"30 s"});
    CHECK(exposure_pieces({0, 11, 0}) == std::vector<std::wstring>{L"f/11"});
    CHECK(exposure_pieces({0, 0, 100}) == std::vector<std::wstring>{L"ISO 100"});
    CHECK(exposure_pieces({}).empty());   // a missing value has no piece
}

std::vector<std::wstring> texts(const std::vector<InfoPiece>& pieces) {
    std::vector<std::wstring> t;
    for (const InfoPiece& p : pieces) t.push_back(p.text);
    return t;
}

void test_info_pieces() {
    InfoSentence s;
    s.exposure = {L"1/250 s", L"f/2.8", L"ISO 800"};
    s.state = L"Developed";
    s.film = L"Kodak Portra 400";
    s.paper = L"Kodak Professional Portra Endura";
    const std::vector<InfoPiece> all = info_pieces(s);
    // P8-R27: no file name piece (the window title names the file).
    CHECK((texts(all) == std::vector<std::wstring>{L"1/250 s", L"f/2.8", L"ISO 800", L"Developed", L"Kodak Portra 400",
                                                   L"Kodak Professional Portra Endura"}));
    const InfoGroup groups[] = {InfoGroup::Exposure, InfoGroup::Exposure, InfoGroup::Exposure,
                                InfoGroup::Develop,  InfoGroup::Develop,  InfoGroup::Develop};
    bool same = all.size() == std::size(groups);
    for (size_t i = 0; same && i < all.size(); ++i) same = all[i].group == groups[i];
    CHECK(same);
    // Before the first frame: no state; before on_photo: no exposure. Empty pieces are left out.
    s.exposure.clear();
    s.state.clear();
    const std::vector<InfoPiece> early = info_pieces(s);
    CHECK((texts(early) == std::vector<std::wstring>{L"Kodak Portra 400", L"Kodak Professional Portra Endura"}));
    CHECK(early.size() == 2 && early[0].group == InfoGroup::Develop && early[1].group == InfoGroup::Develop);
    CHECK(info_pieces(InfoSentence{}).empty());
}

// fit_pieces is given the resting pieces only (P8-R27, pre-flight F42: never the change).
void test_fit_pieces() {
    // Exposure 10 + 2 + 10 + 2 + 10 = 34, gap 5, develop 20 + 2 + 20 + 2 + 20 = 64: 103 in all.
    const std::vector<InfoPiece> p = {{InfoGroup::Exposure, L"1/250 s"}, {InfoGroup::Exposure, L"f/2.8"},
                                      {InfoGroup::Exposure, L"ISO 800"}, {InfoGroup::Develop, L"Developed"},
                                      {InfoGroup::Develop, L"Film"},     {InfoGroup::Develop, L"Paper"}};
    const std::vector<double> w = {10, 10, 10, 20, 20, 20};
    const auto fit = [&](double room) { return fit_pieces(p, w, 2, 5, room); };
    using K = std::vector<bool>;
    CHECK(fit(103) == K({1, 1, 1, 1, 1, 1}));   // all fit
    CHECK(fit(102) == K({1, 1, 0, 1, 1, 1}));   // ISO first
    CHECK(fit(91) == K({1, 1, 0, 1, 1, 1}));    // 22 + 5 + 64
    CHECK(fit(90) == K({1, 0, 0, 1, 1, 1}));    // then the aperture
    CHECK(fit(79) == K({1, 0, 0, 1, 1, 1}));
    CHECK(fit(78) == K({0, 0, 0, 1, 1, 1}));    // then the shutter: the develop line is kept before the exposure
    CHECK(fit(64) == K({0, 0, 0, 1, 1, 1}));
    CHECK(fit(63) == K({0, 0, 0, 1, 1, 0}));    // then the paper
    CHECK(fit(42) == K({0, 0, 0, 1, 1, 0}));
    CHECK(fit(41) == K({0, 0, 0, 1, 0, 0}));    // the film
    CHECK(fit(20) == K({0, 0, 0, 1, 0, 0}));
    CHECK(fit(19) == K({0, 0, 0, 0, 0, 0}));    // then the state
    // Without the exposure the develop pieces still go from the last; one group alone has no gap.
    const std::vector<InfoPiece> q(p.begin() + 3, p.end());
    const std::vector<double> v(w.begin() + 3, w.end());
    CHECK(fit_pieces(q, v, 2, 5, 64) == K({1, 1, 1}));
    CHECK(fit_pieces(q, v, 2, 5, 63) == K({1, 1, 0}));
}

// P8-R22 (Task 13), P8-R27: while busy, the change being rendered is the last piece, in the develop group; an empty one
// is left out. Without it the pieces before it are the same (the resting pieces InfoLine fits and centres).
void test_change_piece() {
    InfoSentence s;
    s.exposure = {L"1/250 s"};
    s.state = L"Developing";
    s.busy = true;
    s.change = L"Exposure +0.30 EV";
    s.film = L"Portra 400";
    s.paper = L"Portra Endura";
    const std::vector<InfoPiece> p = info_pieces(s);
    const std::vector<std::wstring> want = {L"1/250 s", L"Developing", L"Portra 400", L"Portra Endura",
                                            L"Exposure +0.30 EV"};
    CHECK(texts(p) == want);
    CHECK(p.size() == 5 && p[1].group == InfoGroup::Develop && p[3].group == InfoGroup::Develop &&
          p[4].group == InfoGroup::Develop);
    s.change.clear();
    CHECK((texts(info_pieces(s)) ==
           std::vector<std::wstring>{L"1/250 s", L"Developing", L"Portra 400", L"Portra Endura"}));
}

// D3 (fix round 1), short_names_all (P15d-R9): every film and paper OTARU ships (the five data folders, 95) has a short name,
// ASCII, 19 characters or fewer (the film strip's 5x7 font and the History row), all different; an unknown stock has none.
void test_short_names() {
    const ProfileChoices all = read_profile_choices(list_all_profiles(data_dir()), data_dir());
    CHECK(all.failed.empty() && all.films.size() + all.prints.size() == 95);
    std::set<std::wstring> seen;
    for (const auto* list : {&all.films, &all.prints})
        for (const ProfileChoice& c : *list) {
            const std::wstring_view name = short_stock_name(c.stock);
            if (name.empty()) std::cerr << "no short name: " << c.stock << "\n";
            CHECK(!name.empty() && name.size() <= 19);
            for (const wchar_t ch : name) CHECK(ch >= 0x20 && ch <= 0x7E);
            CHECK(seen.insert(std::wstring(name)).second);
        }
    CHECK(short_stock_name("cinestill_800t") == L"CineStill 800T" && short_stock_name("fujifilm_eterna_cp_3513di") == L"Eterna-CP 3513DI" &&
          short_stock_name("kodak_trix400_d76_8min") == L"Tri-X 400 D-76");   // P15d-R9
    CHECK(short_stock_name("kodak_trix") == L"Tri-X 7266" && short_stock_name("kodak_doublex") == L"Double-X 5222" &&
          short_stock_name("kodak_2302") == L"2302");   // P13-R6
    CHECK(short_stock_name("kodak_portra_400") == L"Portra 400");
    CHECK(short_stock_name("kodak_portra_endura") == L"Portra Endura");
    CHECK(short_stock_name("fujifilm_crystal_archive_typeii") == L"Crystal Archive II");
    CHECK(short_stock_name("ilford_delta_3200") == L"Delta 3200" && short_stock_name("ilford_fp4_plus") == L"FP4 Plus" &&
          short_stock_name("ilford_hp5_plus") == L"HP5 Plus 400" && short_stock_name("kodak_tmax_100") == L"T-Max 100" &&
          short_stock_name("fujifilm_acros_100_ii") == L"Acros 100 II" && short_stock_name("kodak_tri_x_400") == L"Tri-X 400" &&
          short_stock_name("ilford_multigrade_iv_rc") == L"Multigrade IV RC");   // P13b: the new films (the History row's room)
    CHECK(short_stock_name("not_a_stock").empty());
}

// FocalLength (0x920A, RATIONAL), either byte order; Capture One's order ISO, shutter, aperture, then the focal length.
void test_camera_pieces() {
    for (const bool little : {true, false}) {
        CHECK_EQ(exif_summary({rational(0x920A, 35, 1, little)}).focal_mm, 35.0);
        CHECK_EQ(exif_summary({rational(0x920A, 245, 10, little)}).focal_mm, 24.5);
    }
    CHECK((camera_pieces({1.0 / 250, 2.8, 800, 35}) ==
           std::vector<std::wstring>{L"ISO 800", L"1/250 s", L"f/2.8", L"35 mm"}));
    CHECK((camera_pieces({1.0 / 250, 2.8, 800, 24.5}) ==
           std::vector<std::wstring>{L"ISO 800", L"1/250 s", L"f/2.8", L"24.5 mm"}));
    CHECK((camera_pieces({1.0 / 250, 2.8, 0, 35}) == std::vector<std::wstring>{L"1/250 s", L"f/2.8", L"35 mm"}));
    CHECK(camera_pieces({}).empty());
}

// P8-R29: I cycles Off -> Info 1 -> Info 2 -> Off.
void test_overlay_next() {
    CHECK(next(InfoOverlay::Off) == InfoOverlay::Info1);
    CHECK(next(InfoOverlay::Info1) == InfoOverlay::Info2);
    CHECK(next(InfoOverlay::Info2) == InfoOverlay::Off);
}

// P8-R29: DateTimeOriginal (EXIF IFD 0x9003, ASCII "YYYY:MM:DD HH:MM:SS", NUL-terminated in a file) as
// "YYYY-MM-DD HH:MM:SS"; another length or shape, or no tag, gives an empty text. exif_summary fills `taken` with it
// and leaves the other fields as they were.
void test_capture_text() {
    const std::string date("2026:01:12 14:23:05");
    const std::string nul(1, '\0');
    CHECK(capture_text({ascii(0x9003, date + nul)}) == L"2026-01-12 14:23:05");
    CHECK(capture_text({ascii(0x9003, date)}) == L"2026-01-12 14:23:05");
    for (const std::string bad : {"2026:01:12 14:23", "2026:01:12 14:23:05:00", "2026-01-12 14:23:05",
                                  "2026:01:12T14:23:05", "2026:0a:12 14:23:05", "    :  :     :  :  ", ""})
        CHECK(capture_text({ascii(0x9003, bad + nul)}).empty());
    CHECK(capture_text({ascii(0x9003, date + nul + nul)}).empty());   // one NUL at most
    CHECK(capture_text({}).empty());
    CHECK(capture_text({ascii(0x9004, date + nul)}).empty());   // DateTimeDigitized is not the capture date
    raw::ExifTag ifd0 = ascii(0x9003, date + nul);
    ifd0.ifd0 = true;
    CHECK(capture_text({ifd0}).empty());
    const raw::ExifTags tags = {rational(0x829A, 1, 250, true), ascii(0x9003, date + nul),
                                rational(0x829D, 28, 10, true), integer(0x8827, 3, 800, true),
                                rational(0x920A, 94, 10, true)};
    const ExifSummary e = exif_summary(tags);
    CHECK(e.taken == L"2026-01-12 14:23:05");
    CHECK_NEAR(e.exposure_s, 1.0 / 250, 1e-12);
    CHECK_NEAR(e.f_number, 2.8, 1e-12);
    CHECK_EQ(e.iso, 800);
    CHECK_NEAR(e.focal_mm, 9.4, 1e-12);
    CHECK(exif_summary({}).taken.empty());
}

// P8-R29 (owner 2026-11-17, Figma "Info Overlay"): the three lines' formats.
void test_overlay_formats() {
    // SubSecTimeOriginal (0x9291) and LensModel (0xA434) are read as ASCII; the sub-seconds keep their leading digits.
    const std::string nul(1, '\0');
    const ExifSummary read = exif_summary({ascii(0x9291, "382" + nul), ascii(0xA434, "FE 24-70mm F2.8 GM II  " + nul)});
    CHECK(read.subsec == L"382");
    CHECK(read.lens == L"FE 24-70mm F2.8 GM II");
    CHECK(exif_summary({ascii(0x9291, "38  " + nul)}).subsec == L"38");
    CHECK(exif_summary({ascii(0x9291, "   " + nul)}).subsec.empty());
    CHECK(exif_summary({}).lens.empty() && exif_summary({}).subsec.empty());

    // date_line: English upper case, the weekday computed, 12-hour with AM / PM before the time, ".mmm" when the
    // sub-seconds exist (three digits: cut or padded).
    ExifSummary d;
    d.taken = L"2026-01-12 16:34:34";
    CHECK(date_line(d) == L"MONDAY, JANUARY 12, 2026 PM 4:34:34");
    d.subsec = L"382";
    CHECK(date_line(d) == L"MONDAY, JANUARY 12, 2026 PM 4:34:34.382");
    d.subsec = L"38";
    CHECK(date_line(d) == L"MONDAY, JANUARY 12, 2026 PM 4:34:34.380");
    d.subsec = L"38215";
    CHECK(date_line(d) == L"MONDAY, JANUARY 12, 2026 PM 4:34:34.382");
    d.subsec.clear();
    d.taken = L"2023-10-19 00:05:09";
    CHECK(date_line(d) == L"THURSDAY, OCTOBER 19, 2023 AM 12:05:09");
    d.taken = L"2024-02-29 12:00:00";
    CHECK(date_line(d) == L"THURSDAY, FEBRUARY 29, 2024 PM 12:00:00");
    d.taken = L"2026-12-06 11:59:59";
    CHECK(date_line(d) == L"SUNDAY, DECEMBER 6, 2026 AM 11:59:59");
    for (const wchar_t* bad : {L"", L"0000-00-00 00:00:00", L"2025-02-29 10:00:00", L"2026-01-12 24:00:00"}) {
        d.taken = bad;
        CHECK(date_line(d).empty());
    }

    // exposure_line: "1/80 sec at f / 4.5, ISO 3200"; each missing piece drops out with its joint.
    CHECK(exposure_line({1.0 / 80, 4.5, 3200}) == L"1/80 sec at f / 4.5, ISO 3200");
    CHECK(exposure_line({2.5, 11, 100}) == L"2.5 sec at f / 11, ISO 100");
    CHECK(exposure_line({1.0 / 80, 0, 3200}) == L"1/80 sec, ISO 3200");
    CHECK(exposure_line({0, 4.5, 3200}) == L"f / 4.5, ISO 3200");
    CHECK(exposure_line({1.0 / 80, 4.5, 0}) == L"1/80 sec at f / 4.5");
    CHECK(exposure_line({0, 0, 3200}) == L"ISO 3200");
    CHECK(exposure_line({1.0 / 80, 0, 0}) == L"1/80 sec");
    CHECK(exposure_line({}).empty());

    // lens_line: "24mm (FE 24-70mm F2.8 GM II)"; either alone without brackets; empty with neither.
    ExifSummary l{0, 0, 0, 24};
    CHECK(lens_line(l) == L"24mm");
    l.lens = L"FE 24-70mm F2.8 GM II";
    CHECK(lens_line(l) == L"24mm (FE 24-70mm F2.8 GM II)");
    l.focal_mm = 9.4;
    CHECK(lens_line(l) == L"9.4mm (FE 24-70mm F2.8 GM II)");
    l.focal_mm = 0;
    CHECK(lens_line(l) == L"FE 24-70mm F2.8 GM II");
    CHECK(lens_line({}).empty());
    // A lens model of "-" only (Sony writes "----" for an adapted or manual lens) is no name: as if missing.
    l.focal_mm = 24;
    for (const wchar_t* none : {L"----", L"-", L""}) {
        l.lens = none;
        CHECK(lens_line(l) == L"24mm");
    }
    l.focal_mm = 0;
    l.lens = L"----";
    CHECK(lens_line(l).empty());
    l.lens = L"-24mm-";   // a name with other characters stays
    CHECK(lens_line(l) == L"-24mm-");
}

// P8-R29: the overlay's lines, top to bottom; empty lines left out.
void test_overlay_lines() {
    using L = std::vector<std::wstring>;
    ExifSummary e{1.0 / 80, 4.5, 3200, 24};
    e.taken = L"2026-01-12 16:34:34";
    e.subsec = L"382";
    e.lens = L"FE 24-70mm F2.8 GM II";
    CHECK((overlay_lines(InfoOverlay::Info1, L"_DSC3630.ARW", 4240, 2832, e) ==
           L{L"_DSC3630.ARW", L"MONDAY, JANUARY 12, 2026 PM 4:34:34.382", L"4240 × 2832"}));
    CHECK((overlay_lines(InfoOverlay::Info2, L"_DSC3630.ARW", 4240, 2832, e) ==
           L{L"_DSC3630.ARW", L"1/80 sec at f / 4.5, ISO 3200", L"24mm (FE 24-70mm F2.8 GM II)"}));
    CHECK(overlay_lines(InfoOverlay::Off, L"_DSC3630.ARW", 4240, 2832, e).empty());
    ExifSummary bare{1.0 / 80, 4.5, 3200};   // no date, no focal length, no lens
    CHECK((overlay_lines(InfoOverlay::Info1, L"a.ARW", 2832, 4240, bare) == L{L"a.ARW", L"2832 × 4240"}));
    CHECK((overlay_lines(InfoOverlay::Info2, L"a.ARW", 2832, 4240, bare) ==
           L{L"a.ARW", L"1/80 sec at f / 4.5, ISO 3200"}));
    // The size before it is known (0 x 0), no exposure, no name: those lines are left out.
    CHECK((overlay_lines(InfoOverlay::Info1, L"a.ARW", 0, 0, bare) == L{L"a.ARW"}));
    CHECK(overlay_lines(InfoOverlay::Info2, L"", 10, 10, ExifSummary{}).empty());
    CHECK((overlay_lines(InfoOverlay::Info2, L"a.ARW", 10, 10, ExifSummary{0, 0, 0, 35}) == L{L"a.ARW", L"35mm"}));
}

// P14-R3: the History row of a paste (plan 14 task 5)
void test_paste_label() {
    const ProfileChoices none;
    CHECK(step_label("paste_settings", RenderSettings{}, Vec2{}, none) == L"Paste Settings");
    set_language(Lang::Ko);
    CHECK(step_label("paste_settings", RenderSettings{}, Vec2{}, none) == L"설정 붙여넣기");
    set_language(Lang::En);
}

// P14b-R9: the History rows of a photo info change
void test_meta_labels() {
    const ProfileChoices none;
    CHECK(step_label("rating", RenderSettings{}, Vec2{}, none) == L"Rating");
    CHECK(step_label("flag", RenderSettings{}, Vec2{}, none) == L"Flag");
    CHECK(step_label("label", RenderSettings{}, Vec2{}, none) == L"Color Label");
    set_language(Lang::Ko);
    CHECK(step_label("rating", RenderSettings{}, Vec2{}, none) == L"별점");
    CHECK(step_label("flag", RenderSettings{}, Vec2{}, none) == L"플래그");
    CHECK(step_label("label", RenderSettings{}, Vec2{}, none) == L"색 라벨");
    set_language(Lang::En);
}

// P14b-R10: the info line after a rating, flag or label change; the singular where it belongs ("1 photo": plan 14's "1 photos" wart)
void test_meta_status() {
    CHECK(stars_text(0).empty() && stars_text(3) == L"★★★" && stars_text(5).size() == 5);
    MetaChange r4;
    r4.rating = 4;
    CHECK(meta_status_text(r4, false, 3, 0, 0) == L"Rated ★★★★ · 3 photos");
    CHECK(meta_status_text(r4, false, 1, 0, 0) == L"Rated ★★★★ · 1 photo");
    CHECK(meta_status_text(r4, false, 1204, 0, 0) == L"Rated ★★★★ · 1,204 photos");
    CHECK(meta_status_text(r4, false, 3, 1, 0) == L"Rated ★★★★ · 3 photos · 1 photo unchanged");
    CHECK(meta_status_text(r4, false, 0, 2, 0) == L"2 photos unchanged");
    CHECK(meta_status_text(r4, false, 2, 0, 1) == L"Rated ★★★★ · 2 photos · 1 skipped");
    MetaChange r0;
    r0.rating = 0;
    CHECK(meta_status_text(r0, false, 3, 0, 0) == L"Cleared rating · 3 photos");
    MetaChange pick, reject, none, red, none_label;
    pick.flag = Flag::Pick;
    reject.flag = Flag::Reject;
    none.flag = Flag::None;
    red.label = Label::Red;
    none_label.label = Label::None;
    CHECK(meta_status_text(pick, false, 1, 0, 0) == L"Flag: Picked · 1 photo");
    CHECK(meta_status_text(reject, false, 2, 0, 0) == L"Flag: Rejected · 2 photos");
    CHECK(meta_status_text(none, false, 2, 0, 0) == L"Cleared flag · 2 photos");
    CHECK(meta_status_text(red, false, 2, 0, 0) == L"Label: Red · 2 photos");
    CHECK(meta_status_text(red, true, 1, 0, 0) == L"Cleared label · 1 photo");   // the photo had it: the press cleared it
    CHECK(meta_status_text(none_label, false, 5, 0, 0) == L"Cleared label · 5 photos");
    set_language(Lang::Ko);
    CHECK(meta_status_text(r4, false, 3, 0, 0) == L"별점 ★★★★ · 사진 3장");
    CHECK(meta_status_text(red, false, 1, 2, 0) == L"라벨: 빨강 · 사진 1장 · 사진 2장은 그대로");
    CHECK(meta_status_text(none, false, 4, 0, 0) == L"플래그 지움 · 사진 4장");
    set_language(Lang::En);
}

// P14-R7: the window title of a catalog window; P14-R6: the info line's last-save time
void test_catalog_title_and_saved_text() {
    CHECK(catalog_title(L"Trip") == L"Otaru - Trip");
    CHECK(catalog_title(L"") == L"Otaru");   // the I overlay shows the file name, the title does not
    CHECK(catalog_title(L"한국 여행") == L"Otaru - 한국 여행");
    CHECK(saved_text(14, 32) == L"Saved · 14:32");
    CHECK(saved_text(0, 5) == L"Saved · 00:05");
    set_language(Lang::Ko);
    CHECK(saved_text(14, 32) == L"저장됨 · 14:32");
    CHECK(saved_text(9, 7) == L"저장됨 · 09:07");
    set_language(Lang::En);
}

// P14c-R14: the Library info panel's rows
IndexEntry full_entry() {
    IndexEntry e;
    e.taken = "2025-03-02 14:31:07";
    e.make = "Sony";
    e.model = "ILCE-7M4";
    e.lens = "FE 24-70mm F2.8 GM II";
    e.exposure_s = 1.0 / 250;
    e.f_number = 5.6;
    e.iso = 800;
    e.focal_mm = 35;
    e.width = 6000;
    e.height = 4000;
    return e;
}

PhotoRef photo_of(const std::wstring& name, uint64_t size) { return PhotoRef{here(L"C:\\Trip\\" + name), size, 0}; }

void test_rows_full() {
    const std::vector<InfoRow> r = library_info_rows(photo_of(L"DSC00001.ARW", 25270000), full_entry());   // 24.1 MiB
    const std::pair<Str, std::wstring_view> want[] = {
        {Str::InfoFileName, L"DSC00001.ARW"}, {Str::InfoFormat, L"ARW"},
        {Str::InfoCaptured, L"2025-03-02 14:31:07"}, {Str::InfoCamera, L"Sony ILCE-7M4"},
        {Str::InfoLens, L"FE 24-70mm F2.8 GM II"}, {Str::InfoExposure, L"1/250 s · f/5.6 · ISO 800 · 35 mm"},
        {Str::InfoSize, L"6,000 × 4,000 · 24.1 MB"}};
    CHECK(r.size() == 7);
    for (size_t i = 0; i < r.size() && i < 7; ++i) CHECK(r[i].label == want[i].first && r[i].value == want[i].second);
    IndexEntry same = full_entry();   // a model that says its make already: said once
    same.make = "Canon";
    same.model = "Canon EOS R5";
    CHECK(library_info_rows(photo_of(L"a.cr3", 1), same)[3].value == L"Canon EOS R5");
    // plan 26 task 1: camera_text is that row's value
    CHECK(camera_text(full_entry()) == r[3].value && camera_text(same) == L"Canon EOS R5");
    same.make.clear();
    CHECK(camera_text(same) == L"Canon EOS R5");
}

void test_rows_missing() {
    IndexEntry e = full_entry();
    e.lens.clear();
    e.taken.clear();
    e.exposure_s = e.f_number = e.focal_mm = 0;
    e.iso = 0;
    const std::vector<InfoRow> r = library_info_rows(photo_of(L"a.arw", 25270000), e);
    CHECK(r.size() == 4);   // name, format, camera, size
    CHECK(r[2].label == Str::InfoCamera && r[3].label == Str::InfoSize);
    e.taken = "0000-00-00 00:00:00";   // a clock never set: no time
    CHECK(library_info_rows(photo_of(L"a.arw", 25270000), e).size() == 4);
    e.width = e.height = 0;
    CHECK(library_info_rows(photo_of(L"a.arw", 5 * 1024 * 1024), e)[3].value == L"5.0 MB");   // the file size only
    e.make.clear();
    e.model.clear();
    CHECK(library_info_rows(photo_of(L"a.arw", 5 * 1024 * 1024), e).size() == 3);
    // nothing indexed yet: name and format, then an ellipsis for each of the rest, in both languages
    for (const Lang l : {Lang::En, Lang::Ko}) {
        set_language(l);
        const std::vector<InfoRow> n = library_info_rows(photo_of(L"a.arw", 5), std::nullopt);
        CHECK(n.size() == 7 && n[0].value == L"a.arw" && n[1].value == L"ARW");
        for (size_t i = 2; i < n.size(); ++i) CHECK(n[i].value == L"…");
        CHECK(tr(n[2].label) == (l == Lang::En ? L"Captured" : L"촬영 시각"));
    }
    set_language(Lang::En);
    CHECK(library_info_rows(photo_of(L"noext", 5), std::nullopt).size() == 6);   // no extension: no Format row
}

void test_rows_long() {
    const std::wstring name(116, L'x'), lens(90, L'L');
    IndexEntry e = full_entry();
    e.lens = narrow(lens);
    const std::vector<InfoRow> r = library_info_rows(photo_of(name + L".ARW", 1), e);
    CHECK(r[0].value == name + L".ARW" && r[0].value.size() == 120);   // whole: the widget elides
    CHECK(r[4].value == lens);
}

void test_rows_flip() {
    // raw::read_header's width and height are already turned for the EXIF rotation (info_of swaps when flip & 4), so the model
    // shows them as the index holds them whatever the flip: a second swap would turn a portrait photo back
    IndexEntry e = full_entry();
    e.width = 4000;
    e.height = 6000;
    e.flip = 6;
    CHECK(library_info_rows(photo_of(L"a.arw", 1), e).back().value.starts_with(L"4,000 × 6,000"));
}

void test_photo_label_copy() {   // plan 16 task 4 (P16-R9)
    PhotoRef p = photo_of(L"a.ARW", 1);
    CHECK(photo_label(p) == L"a.ARW");
    p.copy = 3;
    set_language(Lang::En);
    CHECK(photo_label(p) == L"a.ARW \u00B7 Copy 3");
    set_language(Lang::Ko);
    CHECK(photo_label(p) == L"a.ARW \u00B7 \uC0AC\uBCF8 3");
    set_language(Lang::En);
    CHECK(library_info_rows(p, std::nullopt)[0].value == L"a.ARW \u00B7 Copy 3");
}

}  // namespace

int main() {
    test_catalog_title_and_saved_text();
    test_paste_label();
    test_meta_labels();
    test_meta_status();
    test_exif_summary();
    test_exposure_pieces();
    test_info_pieces();
    test_fit_pieces();
    test_change_piece();
    test_short_names();
    test_camera_pieces();
    test_overlay_next();
    test_capture_text();
    test_overlay_formats();
    test_overlay_lines();
    test_rows_full();
    test_rows_missing();
    test_rows_long();
    test_rows_flip();
    test_photo_label_copy();
    return check_result();
}
