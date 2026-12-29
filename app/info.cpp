// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-16 (NOTICE).
#include "app/info.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cctype>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <string>
#include <utility>

#include <QString>

#include "app/library.hpp"
#include "app/strings.hpp"
#include "engine/film_light.hpp"

namespace otaru::app {

namespace {

uint32_t read(const raw::ExifTag& t, size_t at, int bytes) {   // the file's byte order
    uint32_t v = 0;
    for (int i = 0; i < bytes; ++i) v |= uint32_t(t.raw[at + size_t(i)]) << (8 * (t.little_endian ? i : bytes - 1 - i));
    return v;
}

double rational(const raw::ExifTag& t) {   // 0 unless a RATIONAL with a denominator
    if (t.type != 5 || t.raw.size() < 8) return 0;
    const uint32_t den = read(t, 4, 4);
    return den ? double(read(t, 0, 4)) / den : 0;
}

std::wstring g(double x) {   // %g, as SpektraLab's String(format:)
    wchar_t s[32];
    std::swprintf(s, std::size(s), L"%g", x);
    return s;
}

std::wstring ascii_text(const raw::ExifTag& t) {   // an ASCII tag's text up to its first NUL, trailing spaces cut
    std::wstring s;
    for (const uint8_t c : t.raw) {
        if (c == 0) break;
        s += wchar_t(c);
    }
    while (!s.empty() && s.back() == L' ') s.pop_back();
    return s;
}

// SpektraLab app/SpektraLab/Resources/StockCatalog.json: id -> shortName, the 28 colour stocks of data/spektrafilm/profiles, and the three B&W ones named as P13-R6 says, and (plan 13b task 5: a longer long name overflowed the History row) the five Fotufilm films, SpektraLab's Tri-X 400 and Multigrade (SpektraLab's shortNames where it has one).
constexpr std::pair<std::string_view, std::wstring_view> kShortNames[] = {
    {"fujifilm_c200", L"C200"},
    {"fujifilm_acros_100_ii", L"Acros 100 II"},
    {"fujifilm_crystal_archive_typeii", L"Crystal Archive II"},
    {"fujifilm_pro_400h", L"Pro 400H"},
    {"fujifilm_provia_100f", L"Provia 100F"},
    {"fujifilm_velvia_100", L"Velvia 100"},
    {"fujifilm_xtra_400", L"X-Tra 400"},
    {"ilford_delta_3200", L"Delta 3200"},
    {"ilford_fp4_plus", L"FP4 Plus"},
    {"ilford_hp5_plus", L"HP5 Plus 400"},
    {"ilford_multigrade_iv_rc", L"Multigrade IV RC"},
    {"kodak_2302", L"2302"},
    {"kodak_2383", L"Vision 2383"},
    {"kodak_2393", L"Vision Premier 2393"},
    {"kodak_ektachrome_100", L"Ektachrome 100"},
    {"kodak_ektacolor_edge", L"Ektacolor Edge"},
    {"kodak_doublex", L"Double-X 5222"},
    {"kodak_ektar_100", L"Ektar 100"},
    {"kodak_endura_premier", L"Endura Premier"},
    {"kodak_gold_200", L"Gold 200"},
    {"kodak_kodachrome_64", L"Kodachrome 64"},
    {"kodak_portra_160", L"Portra 160"},
    {"kodak_portra_400", L"Portra 400"},
    {"kodak_portra_800", L"Portra 800"},
    {"kodak_portra_800_push1", L"Portra 800 +1"},
    {"kodak_portra_800_push2", L"Portra 800 +2"},
    {"kodak_portra_endura", L"Portra Endura"},
    {"kodak_supra_endura", L"Supra Endura"},
    {"kodak_tmax_100", L"T-Max 100"},
    {"kodak_tri_x_400", L"Tri-X 400"},
    {"kodak_trix", L"Tri-X 7266"},
    {"kodak_ultra_endura", L"Ultra Endura"},
    {"kodak_ultramax_400", L"Ultramax 400"},
    {"kodak_verita_200d", L"Verita 200D"},
    {"kodak_vision3_200t", L"Vision3 200T"},
    {"kodak_vision3_250d", L"Vision3 250D"},
    {"kodak_vision3_500t", L"Vision3 500T"},
    {"kodak_vision3_50d", L"Vision3 50D"},
    // plan 15d (P15d-R9): the 54 negs stocks, 19 characters at most
    {"agfa_portrait_xps_160", L"Portrait XPS 160"},
    {"cinestill_400d", L"CineStill 400D"},
    {"cinestill_800t", L"CineStill 800T"},
    {"fujifilm_pro_160c", L"Pro 160C"},
    {"fujifilm_pro_160ns", L"Pro 160NS"},
    {"fujifilm_pro_160s", L"Pro 160S"},
    {"fujifilm_pro_800z", L"Pro 800Z"},
    {"fujifilm_reala_100", L"Reala 100"},
    {"fujifilm_reala_ace", L"Reala Ace"},
    {"fujifilm_superia_1600", L"Superia 1600"},
    {"fujifilm_superia_200", L"Superia 200"},
    {"fujifilm_true_definition_400", L"True Definition 400"},
    {"harman_phoenix_200", L"Phoenix 200"},
    {"kodak_aerocolor_2460", L"Aerocolor 2460"},
    {"kodak_kodacolor_100", L"Kodacolor 100"},
    {"kodak_portra_400nc", L"Portra 400NC"},
    {"kodak_portra_400vc", L"Portra 400VC"},
    {"konica_professional_160", L"Konica Pro 160"},
    {"lomography_color_100", L"Lomo Color 100"},
    {"lomography_lomochrome_metropolis", L"Lomo Metropolis"},
    {"lomography_lomochrome_turquoise", L"Lomo Turquoise"},
    {"fujifilm_eterna_250", L"Eterna 250"},
    {"fujifilm_eterna_250d", L"Eterna 250D"},
    {"fujifilm_eterna_400", L"Eterna 400"},
    {"fujifilm_eterna_500", L"Eterna 500"},
    {"fujifilm_eterna_vivid_160", L"Eterna Vivid 160"},
    {"fujifilm_eterna_vivid_250d", L"Eterna Vivid 250D"},
    {"fujifilm_eterna_vivid_500", L"Eterna Vivid 500"},
    {"fujifilm_f64d", L"F-64D"},
    {"fujifilm_reala_500d", L"Reala 500D"},
    {"kodak_exr_100t", L"EXR 100T"},
    {"agfa_agfachrome_50", L"Agfachrome 50"},
    {"agfa_agfachrome_100", L"Agfachrome 100"},
    {"agfa_agfachrome_200", L"Agfachrome 200"},
    {"fotufilm_infrared_color", L"Infrared Color"},
    {"fujifilm_64t_type_ii", L"64T Type II"},
    {"fujifilm_astia_100f", L"Astia 100F"},
    {"fujifilm_provia_400f", L"Provia 400F"},
    {"fujifilm_provia_400x", L"Provia 400X"},
    {"fujifilm_sensia_100", L"Sensia 100"},
    {"fujifilm_sensia_200", L"Sensia 200"},
    {"fujifilm_sensia_400", L"Sensia 400"},
    {"fujifilm_velvia_100f", L"Velvia 100F"},
    {"fujifilm_velvia_50", L"Velvia 50"},
    {"kodak_aerochrome_1443", L"Aerochrome 1443"},
    {"kodak_kodachrome_200", L"Kodachrome 200"},
    {"kodak_kodachrome_25", L"Kodachrome 25"},
    {"kodak_trix400_d76_8min", L"Tri-X 400 D-76"},
    {"agfa_print_cp30", L"Print CP30"},
    {"fujifilm_eterna_cp_3513di", L"Eterna-CP 3513DI"},
    {"fujifilm_eterna_cp_3514di", L"Eterna-CP 3514DI"},
    {"fujifilm_eterna_cp_3521xd", L"Eterna-CP 3521XD"},
    {"fujifilm_eterna_cp_3523xd", L"Eterna-CP 3523XD"},
    {"ilford_mgrc_deluxe_grade2", L"MG RC Deluxe 2"},
    // the films made with tools/films
    {"fujifilm_superia_100", L"Superia 100"},
    {"kodak_ektachrome_e100vs", L"Ektachrome E100VS"},
    {"kodak_vision2_500t", L"Vision2 500T"},
};

}  // namespace

std::wstring_view short_stock_name(std::string_view stock) {
    for (const auto& [id, name] : kShortNames)
        if (id == stock) return name;
    return {};
}

MarksInputs marks_inputs(const std::wstring& taken, const RenderSettings& s) {
    MarksInputs m;
    if (s.marks.stamp.active && taken.size() >= 10) {   // "YYYY-MM-DD ..."
        const auto number = [&](size_t at, size_t n) {
            int v = 0;
            for (size_t i = at; i < at + n; ++i) {
                if (taken[i] < L'0' || taken[i] > L'9') return -1;
                v = v * 10 + (taken[i] - L'0');
            }
            return v;
        };
        m.stamp_text = stamp_text(s.marks.stamp.format, number(0, 4), number(5, 2), number(8, 2));   // "" for a date that is none
    }
    return m;
}

MarksInputs resolve_marks(const MarksInputs& ui, const std::wstring& taken, const RenderSettings& s, int photo_turn) {
    MarksInputs m = ui.stamp_text.empty() ? marks_inputs(taken, s) : ui;
    if (!m.stamp_text.empty() || s.marks.leak.active) m.photo_turn = (photo_turn + s.geometry.turn) % 4;
    return m;
}

int photo_turn_of(int width, int height, int flip) {
    if (flip == 6) return 1;
    if (flip == 3) return 2;
    return flip & 4 || height > width ? 3 : 0;
}

bool render_reusable(const std::optional<RenderSettings>& held, const MarksInputs& held_marks, const RenderSettings& want,
                     const MarksInputs& want_marks) {
    return held == want && held_marks == want_marks;
}

ExifSummary exif_summary(const raw::ExifTags& tags) {
    ExifSummary e;
    for (const raw::ExifTag& t : tags) {
        if (t.ifd0) continue;
        if (t.id == 0x829A) e.exposure_s = rational(t);
        if (t.id == 0x829D) e.f_number = rational(t);
        if (t.id == 0x920A) e.focal_mm = rational(t);
        if (t.id == 0x8827 && t.type == 3 && t.raw.size() >= 2) e.iso = int(read(t, 0, 2));
        if (t.id == 0x8827 && t.type == 4 && t.raw.size() >= 4) e.iso = int(read(t, 0, 4));
        if (t.id == 0x9291 && t.type == 2) {
            const std::wstring s = ascii_text(t);
            e.subsec = s.substr(0, size_t(std::find_if(s.begin(), s.end(), [](wchar_t c) {
                                                return c < L'0' || c > L'9';
                                            }) - s.begin()));
        }
        if (t.id == 0xA434 && t.type == 2) e.lens = ascii_text(t);
    }
    e.taken = capture_text(tags);
    return e;
}

std::wstring capture_text(const raw::ExifTags& tags) {
    for (const raw::ExifTag& t : tags) {
        if (t.ifd0 || t.id != 0x9003 || t.type != 2) continue;
        std::string s(t.raw.begin(), t.raw.end());
        if (s.size() == 20 && s.back() == '\0') s.pop_back();
        constexpr std::string_view kShape = "dddd:dd:dd dd:dd:dd";   // d: a digit
        if (s.size() != kShape.size()) return {};
        std::wstring out;
        for (size_t i = 0; i < s.size(); ++i) {
            if (kShape[i] == 'd' ? s[i] < '0' || s[i] > '9' : s[i] != kShape[i]) return {};
            out += kShape[i] == ':' && i < 10 ? L'-' : wchar_t(s[i]);   // the date's colons become dashes
        }
        return out;
    }
    return {};
}

std::wstring date_line(const ExifSummary& e) {
    if (e.taken.size() != 19) return {};   // capture_text's "YYYY-MM-DD HH:MM:SS", its digits checked there
    const auto num = [&](size_t at, size_t n) { return std::stoi(e.taken.substr(at, n)); };
    const int year = num(0, 4), month = num(5, 2), day = num(8, 2), hour = num(11, 2), minute = num(14, 2),
              second = num(17, 2);
    using namespace std::chrono;
    const year_month_day ymd{std::chrono::year(year), std::chrono::month(unsigned(month)),
                             std::chrono::day(unsigned(day))};
    if (!ymd.ok() || hour > 23 || minute > 59 || second > 60) return {};   // "0000:00:00 00:00:00": a clock never set
    static constexpr const wchar_t* kDays[] = {L"SUNDAY",   L"MONDAY", L"TUESDAY", L"WEDNESDAY",
                                               L"THURSDAY", L"FRIDAY", L"SATURDAY"};   // weekday::c_encoding order
    static constexpr const wchar_t* kMonths[] = {L"JANUARY", L"FEBRUARY", L"MARCH",     L"APRIL",
                                                 L"MAY",     L"JUNE",     L"JULY",      L"AUGUST",
                                                 L"SEPTEMBER", L"OCTOBER", L"NOVEMBER", L"DECEMBER"};
    wchar_t time[32];
    std::swprintf(time, std::size(time), L"%ls %d:%02d:%02d", hour < 12 ? L"AM" : L"PM", (hour + 11) % 12 + 1, minute,
                  second);
    std::wstring s = std::wstring(kDays[weekday(sys_days(ymd)).c_encoding()]) + L", " + kMonths[month - 1] + L" " +
                     std::to_wstring(day) + L", " + std::to_wstring(year) + L" " + time;
    if (!e.subsec.empty()) s += L"." + (e.subsec + L"00").substr(0, 3);
    return s;
}

std::wstring exposure_line(const ExifSummary& e) {
    std::wstring shutter, aperture;
    if (const double t = e.exposure_s; t > 0)
        shutter = (t < 1 ? L"1/" + std::to_wstring(std::lround(1 / t)) : g(std::round(t * 10) / 10)) + L" sec";
    if (e.f_number > 0) aperture = L"f / " + g(std::round(e.f_number * 10) / 10);
    std::wstring s = shutter.empty() || aperture.empty() ? shutter + aperture : shutter + L" at " + aperture;
    if (e.iso > 0) s += (s.empty() ? L"ISO " : L", ISO ") + std::to_wstring(e.iso);
    return s;
}

std::wstring lens_line(const ExifSummary& e) {
    const std::wstring focal = e.focal_mm > 0 ? g(std::round(e.focal_mm * 10) / 10) + L"mm" : L"";
    // Sony writes "----" for an adapted or manual lens (general knowledge): only "-" is no name.
    const std::wstring lens = e.lens.find_first_not_of(L'-') == std::wstring::npos ? L"" : e.lens;
    return focal.empty() || lens.empty() ? focal + lens : focal + L" (" + lens + L")";
}

InfoOverlay next(InfoOverlay o) { return InfoOverlay((int(o) + 1) % 3); }

std::vector<std::wstring> overlay_lines(InfoOverlay o, const std::wstring& name, int w, int h, const ExifSummary& e) {
    if (o == InfoOverlay::Off) return {};
    std::vector<std::wstring> lines{name};
    if (o == InfoOverlay::Info1) {
        lines.push_back(date_line(e));
        if (w > 0 && h > 0) lines.push_back(std::to_wstring(w) + L" × " + std::to_wstring(h));
    } else {
        lines.push_back(exposure_line(e));
        lines.push_back(lens_line(e));
    }
    std::erase(lines, std::wstring());
    return lines;
}

// SpektraLab exposureText (Sources/Mac/Library/CatalogSourcesStore.swift:1505-1511).
std::vector<std::wstring> exposure_pieces(const ExifSummary& e) {
    std::vector<std::wstring> p;
    const double t = e.exposure_s;
    if (t > 0)
        p.push_back(t < 1 ? L"1/" + std::to_wstring(std::lround(1 / t)) + L" s" : g(std::round(t * 10) / 10) + L" s");
    if (e.f_number > 0) p.push_back(L"f/" + g(std::round(e.f_number * 10) / 10));
    if (e.iso > 0) p.push_back(L"ISO " + std::to_wstring(e.iso));
    return p;
}

std::vector<std::wstring> camera_pieces(const ExifSummary& e) {
    std::vector<std::wstring> p = exposure_pieces(e);
    if (e.iso > 0) std::rotate(p.begin(), p.end() - 1, p.end());   // ISO first
    if (e.focal_mm > 0) p.push_back(g(std::round(e.focal_mm * 10) / 10) + L" mm");
    return p;
}

ExifSummary exif_summary_of(const IndexEntry& e) {
    ExifSummary x;
    x.exposure_s = e.exposure_s;
    x.f_number = e.f_number;
    x.iso = e.iso;
    x.focal_mm = e.focal_mm;
    x.taken = widen(e.taken);
    x.subsec = widen(e.subsec);
    x.lens = widen(e.lens);
    return x;
}

namespace {
std::wstring joined(const std::vector<std::wstring>& v, const wchar_t* sep) {
    std::wstring s;
    for (const std::wstring& p : v) s += (s.empty() ? L"" : sep) + p;
    return s;
}
bool starts_with_nocase(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), s.begin(), [](char a, char b) { return std::tolower(uint8_t(a)) == std::tolower(uint8_t(b)); });
}
}  // namespace

std::wstring photo_label(const PhotoRef& p, bool english) {
    std::wstring s = p.path.filename().wstring();
    if (p.copy == 0) return s;
    std::wstring n(tr(Str::CopyName, english ? Lang::En : language()));
    n.replace(n.find(L"%1"), 2, std::to_wstring(p.copy));
    return s + L" · " + n;
}

std::wstring camera_text(const IndexEntry& e) {
    std::string camera = e.model;
    if (!e.make.empty() && !starts_with_nocase(e.model, e.make)) camera = e.make + (e.model.empty() ? "" : " ") + e.model;
    return widen(camera);
}

std::vector<InfoRow> library_info_rows(const PhotoRef& photo, const std::optional<IndexEntry>& entry) {
    std::vector<InfoRow> rows;
    rows.push_back({Str::InfoFileName, photo_label(photo)});
    std::wstring ext = photo.path.extension().wstring();
    if (!ext.empty()) {
        ext.erase(0, 1);
        for (wchar_t& c : ext) c = wchar_t(std::towupper(c));
        rows.push_back({Str::InfoFormat, ext});
    }
    if (!entry) {   // not read yet: the rest is on its way
        for (const Str s : {Str::InfoCaptured, Str::InfoCamera, Str::InfoLens, Str::InfoExposure, Str::InfoSize}) rows.push_back({s, L"…"});
        return rows;
    }
    const IndexEntry& e = *entry;
    const ExifSummary x = exif_summary_of(e);
    const auto add = [&rows](Str label, std::wstring value) {
        if (!value.empty()) rows.push_back({label, std::move(value)});
    };
    if (e.taken_ms() >= 0) add(Str::InfoCaptured, x.taken);
    add(Str::InfoCamera, camera_text(e));
    add(Str::InfoLens, x.lens);
    std::vector<std::wstring> shot = exposure_pieces(x);
    if (x.focal_mm > 0) shot.push_back(camera_pieces(x).back());   // camera_pieces ends with the focal length
    add(Str::InfoExposure, joined(shot, L" · "));
    std::vector<std::wstring> size;
    if (e.width > 0 && e.height > 0) size.push_back(count_text(size_t(e.width)) + L" × " + count_text(size_t(e.height)));
    if (photo.size > 0) {
        wchar_t mb[32];
        std::swprintf(mb, std::size(mb), L"%.1f MB", double(photo.size) / (1024.0 * 1024.0));
        size.push_back(mb);
    }
    add(Str::InfoSize, joined(size, L" · "));
    return rows;
}

std::vector<InfoPiece> info_pieces(const InfoSentence& s) {
    std::vector<InfoPiece> p;
    for (const std::wstring& e : s.exposure)
        if (!e.empty()) p.push_back({InfoGroup::Exposure, e});
    for (const std::wstring* d : {&s.state, &s.film, &s.paper, &s.change})
        if (!d->empty()) p.push_back({InfoGroup::Develop, *d});
    return p;
}

std::wstring catalog_title(const std::wstring& catalog_name) {
    return catalog_name.empty() ? L"Otaru" : L"Otaru - " + catalog_name;
}

std::wstring saved_text(int hour, int minute) {
    wchar_t t[16];
    std::swprintf(t, std::size(t), L"%02d:%02d", hour, minute);
    return std::wstring(tr(Str::StatusCatalogSaved)) + t;
}

std::wstring stars_text(int n) { return std::wstring(size_t(std::max(n, 0)), L'\u2605'); }

namespace {
// tr(id) with %1, %2 ... filled
std::wstring say(Str id, std::initializer_list<std::wstring> args) {
    const std::wstring_view t = tr(id);
    QString q = QString::fromWCharArray(t.data(), qsizetype(t.size()));
    for (const std::wstring& a : args) q = q.arg(QString::fromStdWString(a));
    return q.toStdWString();
}
}  // namespace

std::wstring photos_phrase(size_t n) { return say(n == 1 ? Str::StripPhoto : Str::StripPhotos, {count_text(n)}); }

std::wstring meta_status_text(const MetaChange& c, bool cleared, size_t changed, size_t unchanged, size_t skipped) {
    std::wstring text;
    if (changed > 0) {
        const std::wstring photos = photos_phrase(changed);
        if (c.rating) {
            text = *c.rating > 0 ? say(Str::StatusRated, {stars_text(*c.rating), photos}) : say(Str::StatusRatingCleared, {photos});
        } else if (c.flag) {
            text = *c.flag == Flag::None ? say(Str::StatusFlagCleared, {photos})
                                         : say(Str::StatusFlagged, {std::wstring(tr(*c.flag == Flag::Pick ? Str::ActFlagPick : Str::ActFlagReject)), photos});
        } else if (c.label) {
            text = cleared || *c.label == Label::None
                       ? say(Str::StatusLabelCleared, {photos})
                       : say(Str::StatusLabelled, {std::wstring(tr(Str(int(Str::ActLabelRed) + int(*c.label) - 1))), photos});
        }
    }
    const auto add = [&](const std::wstring& more) { text += (text.empty() ? L"" : L" \u00B7 ") + more; };
    if (unchanged > 0) add(say(Str::StatusMetaUnchanged, {photos_phrase(unchanged)}));
    if (skipped > 0) add(say(Str::StatusPasteSkipped, {count_text(skipped)}).substr(3));   // its own " \u00B7 " lead is not needed here
    return text;
}

// SpektraLab MacInfoStrip.Fit (Sources/Mac/LibraryUI/MacInfoStrip.swift:160-177): the develop line is kept before the
// exposure, each from its end.
std::vector<bool> fit_pieces(const std::vector<InfoPiece>& pieces, const std::vector<double>& widths, double sep,
                             double gap, double room) {
    std::vector<bool> keep(pieces.size(), true);
    const auto width = [&] {
        double w = 0;
        const InfoPiece* before = nullptr;
        for (size_t i = 0; i < pieces.size(); ++i) {
            if (!keep[i]) continue;
            if (before) w += before->group == pieces[i].group ? sep : gap;
            w += widths[i];
            before = &pieces[i];
        }
        return w;
    };
    for (const InfoGroup group : {InfoGroup::Exposure, InfoGroup::Develop})
        for (size_t i = pieces.size(); i-- > 0;)
            if (pieces[i].group == group && width() > room) keep[i] = false;
    return keep;
}

}  // namespace otaru::app
