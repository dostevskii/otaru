// export_ui: the default export path (P6-R9), the export dialog's format extension and File field (P7-R13, I3), the
// file name template and the dialog's replace loop (P8-R33, P8-R34) and the before-film matrix (P6-R12). Pure;
// bypass_matrix needs the data.
#include <QTemporaryDir>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/export_ui.hpp"
#include "app/import_copy.hpp"   // free_name
#include "app/info.hpp"
#include "app/reduce.hpp"
#include "app/strings.hpp"
#include "engine/baked.hpp"
#include "engine/settings.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru;
namespace otaru {
inline bool operator==(const PxSize& a, const PxSize& b) { return a.w == b.w && a.h == b.h; }   // the test's own (engine/geometry.hpp has none)
}
using namespace otaru::app;

int main() {
    using std::filesystem::path;
    CHECK(default_export_path("C:/P/Export_JPG", "D:/x/_DSC3615.ARW") == path("C:/P/Export_JPG/_DSC3615.jpg"));
    // plan 29 task 3 (decision 3): the default folder is below the PARENT of the photo's folder, never the photo's own folder.
    const ImageFormat J = ImageFormat::Jpeg, T = ImageFormat::Tiff, G = ImageFormat::Png;
#ifdef _WIN32   // backslashes, drive roots and \\server\share are Windows'
    CHECK(default_export_dir(L"\\P\\RAW\\a.ARW", J, true) == path(L"\\P\\Export_JPG"));      // export_dir_default
    CHECK(default_export_dir(L"\\P\\RAW\\a.ARW", T, true) == path(L"\\P\\Export_TIFF"));      // export_dir_tiff
    CHECK(default_export_dir(L"\\P\\RAW\\a.ARW", J, false) == path(L"\\P"));                 // export_dir_off
    CHECK(default_export_dir(L"\\P\\RAW\\a.ARW", T, false) == path(L"\\P"));
    CHECK(default_export_dir(L"D:\\a.ARW", J, true) == path(L"D:\\Export_JPG"));             // export_dir_root: no parent, the folder itself
    CHECK(default_export_dir(L"D:\\a.ARW", T, true) == path(L"D:\\Export_TIFF"));
    CHECK(default_export_dir(L"D:\\a.ARW", J, false) == path(L"D:\\"));
    CHECK(default_export_dir(L"D:\\P\\a.ARW", J, true) == path(L"D:\\Export_JPG"));          // one below the root: the parent is the root
    CHECK(default_export_dir(L"C:/사진/_DSC0001.ARW", J, true) == path(L"C:/Export_JPG"));
    CHECK(default_export_dir(L"\\\\srv\\share\\a.ARW", J, true) == path(L"\\\\srv\\share\\Export_JPG"));   // export_dir_unc_root: a share root is a root, not \\srv
    CHECK(default_export_dir(L"\\\\srv\\share\\a.ARW", T, false) == path(L"\\\\srv\\share"));
    CHECK(default_export_dir(L"\\\\srv\\share\\P\\a.ARW", J, true) == path(L"\\\\srv\\share\\Export_JPG"));   // one below the share root
    // full_path: what the export accepts as a folder (path text only, no disk or network access)
    for (const wchar_t* yes : {L"C:\\P", L"C:\\", L"D:/x", L"\\\\srv\\share", L"\\\\srv\\share\\", L"\\\\srv\\share\\P\\Export_JPG", L"//srv/share/P",
                               L"\\\\nas\\사진"})
        CHECK(full_path(yes));
    for (const wchar_t* no : {L"", L"rel", L"rel\\x", L"C:", L"C:x", L"\\P", L"\\\\", L"\\\\srv", L"\\\\srv\\", L"\\\\\\srv\\share", L"//srv"})
        CHECK(!full_path(no));
    CHECK(full_path(export_path(ExportSettings{}, L"\\\\srv\\share\\RAW\\a.ARW", {.name = L"a"}).parent_path()));   // the default folder of a photo on a share
    CHECK(default_export_dir(L"a.ARW", J, true).empty());                                    // no folder at all
    CHECK(default_export_dir(L"\\P\\RAW\\a.ARW", J, true) != path(L"\\P\\RAW\\Export_JPG"));   // never inside the photo's folder
    CHECK(default_export_dir("E:\\P\\RAW\\a.ARW", G, true) == path("E:\\P\\Export_PNG"));   // export_png_folder (plan 30 task 1)
#else
    CHECK(default_export_dir("/P/RAW/a.ARW", J, true) == path("/P/Export_JPG"));
    CHECK(default_export_dir("/P/RAW/a.ARW", T, true) == path("/P/Export_TIFF"));
    CHECK(default_export_dir("/P/RAW/a.ARW", J, false) == path("/P"));
    CHECK(default_export_dir("/a.ARW", J, true) == path("/Export_JPG"));      // at the root: the folder itself
    CHECK(default_export_dir("/P/a.ARW", J, true) == path("/Export_JPG"));
    CHECK(default_export_dir("/사진/_DSC0001.ARW", G, true) == path("/Export_PNG"));
    CHECK(full_path(L"/") && full_path(L"/P/Export_JPG") && !full_path(L"") && !full_path(L"rel") && !full_path(L"rel/x"));
    CHECK(default_export_dir("a.ARW", J, true).empty());
    CHECK(default_export_dir("/P/RAW/a.ARW", J, true) != path("/P/RAW/Export_JPG"));
#endif
    CHECK(format_folder(J) == L"Export_JPG" && format_folder(T) == L"Export_TIFF" && format_folder(G) == L"Export_PNG");
    CHECK(with_format("C:/P/OTARU/_DSC3615.jpg", T, false) == path("C:/P/OTARU/_DSC3615.tif"));
    CHECK(with_format("C:/P/OTARU/_DSC3615.tif", J, false) == path("C:/P/OTARU/_DSC3615.jpg"));
    CHECK(with_format("C:/P/OTARU/a.TIF", J, false) == path("C:/P/OTARU/a.jpg"));   // any case replaced
    CHECK(with_format("C:/P/OTARU/a.JPEG", T, false) == path("C:/P/OTARU/a.tif"));
    CHECK(with_format("C:/P/OTARU/a", J, false) == path("C:/P/OTARU/a.jpg"));       // none: appended
    CHECK(with_format("C:/P/OTARU/a", T, false) == path("C:/P/OTARU/a.tif"));
    CHECK(with_format("C:/P/OTARU/a.v2", T, false) == path("C:/P/OTARU/a.v2.tif"));  // another: kept, appended
    // ext_case (plan 30 task 1, R5): PNG, and the upper-case extension
    CHECK(with_format("a.JPG", G, false) == path("a.png"));
    CHECK(with_format("a.v2", J, true) == path("a.v2.JPG"));
    CHECK(with_format("a.tiff", T, true) == path("a.TIF"));
    CHECK(with_format("a.PNG", J, true) == path("a.JPG"));

    CHECK(std::size(kJpegQualities) == 5 && kJpegQualities[0] == 100 && kJpegQualities[1] == 95 &&
          kJpegQualities[4] == 80);
    CHECK(ExportChoice{}.settings.quality == 95 && ExportChoice{}.settings.format == ImageFormat::Jpeg && ExportChoice{}.decided == Collision::NewName);
    CHECK(ExportChoice{}.settings.tmpl == L"{name}" && std::wstring(kDefaultTemplate) == L"{name}");
    // P10-R23: the export colour space, sRGB by default; ProPhoto RGB only for TIFF 16-bit; colour's names both ways.
    CHECK(ExportChoice{}.settings.space == ExportSpace::sRGB);
    CHECK(space_allowed(ExportSpace::ProPhotoRGB, T, 16) && !space_allowed(ExportSpace::ProPhotoRGB, J, 8));
    CHECK(space_allowed(ExportSpace::DisplayP3, J, 8) && space_allowed(ExportSpace::AdobeRGB, J, 8));
    CHECK(space_allowed(ExportSpace::sRGB, J, 8) && space_allowed(ExportSpace::sRGB, T, 16));
    for (auto s : {ExportSpace::sRGB, ExportSpace::DisplayP3, ExportSpace::AdobeRGB, ExportSpace::ProPhotoRGB, ExportSpace::Rec709G24})
        CHECK(export_space_from(colour_name(s)) == s);
    CHECK(colour_name(ExportSpace::sRGB) == "sRGB" && colour_name(ExportSpace::DisplayP3) == "Display P3" &&
          colour_name(ExportSpace::AdobeRGB) == "Adobe RGB (1998)" && colour_name(ExportSpace::ProPhotoRGB) == "ProPhoto RGB");
    CHECK(!export_space_from("Adobe RGB") && !export_space_from("srgb") && !export_space_from(""));

    // P8-R34: the file name from the template.
    const NameTokens t{L"_DSC3615", L"Portra 400", L"Portra Endura", L""};
    NameTokens dated = t;
    dated.date = L"2026-01-12";
    CHECK(export_name(L"{name}", t) == L"_DSC3615");
    CHECK(export_name(L"{name}_{film}_{paper}", t) == L"_DSC3615_Portra 400_Portra Endura");
    CHECK(export_name(L"{date}-{name}", dated) == L"2026-01-12-_DSC3615");
    CHECK(export_name(L"{date}", t) == L"_DSC3615");                      // no date: empty, then {name}
    CHECK(export_name(L"a:b?c", t) == L"a_b_c");
    CHECK(export_name(L"a\\b/c\"d<e>f|g*h\x01i\x1Fj", t) == L"a_b_c_d_e_f_g_h_i_j");   // every forbidden character
    CHECK(export_name(L"x. ", t) == L"x");                                // trailing dots and spaces cut
    CHECK(export_name(L". .", t) == L"_DSC3615");                         // nothing left: {name}
    CHECK(export_name(L"{lens}", t) == L"{lens}");                        // an unknown token stays as typed
    CHECK(export_name(L"{name", t) == L"{name");
    CHECK(export_name(L"여행_{name}", t) == L"여행__DSC3615");
    CHECK(export_name(L"", t) == L"_DSC3615");
    CHECK(export_name(L"{film}/{film}", NameTokens{L"n", L"a:b", L"", L""}) == L"a_b_a_b");   // a token's text too
    // Fix round 1 (T5): the separators an empty token leaves. At the start or the end: gone; in between: those typed
    // before it, else those after it. The name's own leading "_" is a token's text and stays; runs with no empty token
    // stay as typed (여행__DSC3615 above).
    CHECK(export_name(L"{date}-{name}", t) == L"_DSC3615");
    CHECK(export_name(L"{name}_{date}", t) == L"_DSC3615");
    CHECK(export_name(L"{name} - {date} - {film}", t) == L"_DSC3615 - Portra 400");
    CHECK(export_name(L"{name}_{date}-{film}", t) == L"_DSC3615_Portra 400");
    CHECK(export_name(L"{name}{date}-{film}", t) == L"_DSC3615-Portra 400");
    CHECK(export_name(L"{name}{date}{film}", t) == L"_DSC3615Portra 400");
    CHECK(export_name(L" - {date}_{date} {film} {date}. ", t) == L"Portra 400");
    CHECK(export_name(L"{name}_{date}_{film}", dated) == L"_DSC3615_2026-01-12_Portra 400");   // nothing empty
    CHECK(export_name(L"a__b-_{name}", t) == L"a__b-__DSC3615");
    // Fix round 1 (M5): device names Windows reserves, before the first dot and in any case, get a leading "_".
    const std::pair<const wchar_t*, const wchar_t*> reserved[] = {
        {L"CON", L"_CON"},   {L"prn", L"_prn"},   {L"Aux", L"_Aux"},       {L"nul", L"_nul"},
        {L"COM1", L"_COM1"}, {L"com9", L"_com9"}, {L"LPT1", L"_LPT1"},     {L"lpt9", L"_lpt9"},
        {L"NUL.v2", L"_NUL.v2"}, {L"con .x", L"_con .x"}, {L"nul ", L"_nul"}};
    for (const auto& [typed, want] : reserved) CHECK(export_name(typed, t) == want);
    for (const wchar_t* fine : {L"CONSOLE", L"COM0", L"COM10", L"LPT", L"xCON", L"CON_1", L"NULL.v2"})
        CHECK(export_name(fine, t) == fine);
    CHECK(export_name(L"{name}", NameTokens{L"AUX", L"", L"", L""}) == L"_AUX");

    // plan 16 task 4 (P16-R4): the {copy} token, and "_Copy_n" at the end when the template has none.
    {
        NameTokens c = t;
        c.name = L"DSC01234";
        c.copy = L"Copy_1";
        NameTokens m = c;
        m.copy = L"";
        CHECK(export_name(L"{name}", c) == L"DSC01234_Copy_1");
        CHECK(export_name(L"{copy}-{name}", c) == L"Copy_1-DSC01234");
        CHECK(export_name(L"{name}_{copy}", m) == L"DSC01234");
        CHECK(export_name(L"{name}", m) == L"DSC01234");
        c.copy = L"Copy_2";
        CHECK(export_name(L"{date}-{name}", c) == L"DSC01234_Copy_2");   // no date, a copy
        CHECK(export_name(L"{date}", c) == L"DSC01234_Copy_2");          // nothing left: the name, then the copy
        CHECK(name_tokens("D:/x/DSC01234.ARW", RenderSettings{}, ExifSummary{}, 3).copy == L"Copy_3");
        CHECK(name_tokens("D:/x/DSC01234.ARW", RenderSettings{}, ExifSummary{}).copy.empty());
    }

    // name_tokens: the photo's stem, the short names (else the id), the paper "scanned" when scan_film, the date part.
    RenderSettings rs;   // Portra 400 -> Portra Endura
    ExifSummary exif;
    exif.taken = L"2026-01-12 16:30:29";
    const NameTokens tok = name_tokens("D:/x/_DSC3615.ARW", rs, exif);
    CHECK(tok.name == L"_DSC3615" && tok.film == L"Portra 400" && tok.paper == L"Portra Endura" &&
          tok.date == L"2026-01-12");
    rs.film = "no_such_film";
    rs.print = "no_such_paper";
    const NameTokens unknown = name_tokens("D:/x/_DSC3615.ARW", rs, ExifSummary{});
    CHECK(unknown.film == L"no_such_film" && unknown.paper == L"no_such_paper" && unknown.date.empty());
    // Fix round 1 (M3): a date the info line does not show (a clock never set, a day that does not exist) is none.
    for (const wchar_t* bad : {L"0000-00-00 00:00:00", L"2026-02-30 10:00:00", L"2026-13-01 10:00:00",
                               L"2026-01-12 25:00:00"}) {
        ExifSummary e;
        e.taken = bad;
        CHECK(name_tokens("D:/x/_DSC3615.ARW", rs, e).date.empty());
    }
    rs.scan_film = true;
    for (const Lang l : {Lang::En, Lang::Ko}) {
        set_language(l);
        CHECK(name_tokens("D:/x/_DSC3615.ARW", rs, exif).paper == tr(Str::InfoScanned, l));
    }
    set_language(Lang::En);

    // (the dialog's loop is ask_export now: tests/test_app_export_dialog.cpp)

    // Plan 15b task 2 (P15b-R1): Resize to Fit, never enlarging.
    {
        const auto sz = [](int w, int h, ResizeMode m, SizeUnit u, double a, double b = 0, int ppi = 300) {
            ExportResize r;
            r.mode = m, r.unit = u, r.ppi = ppi;
            if (m == ResizeMode::WidthHeight) r.width = a, r.height = b;
            else r.edge = a;
            return export_size(w, h, r);
        };
        using P = std::pair<int, int>;
        CHECK(export_size(6000, 4000, ExportResize{}) == P(6000, 4000));
        CHECK(sz(6000, 4000, ResizeMode::LongEdge, SizeUnit::Px, 2000) == P(2000, 1333));
        CHECK(sz(4000, 6000, ResizeMode::LongEdge, SizeUnit::Px, 2000) == P(1333, 2000));
        CHECK(sz(6000, 4000, ResizeMode::ShortEdge, SizeUnit::Px, 1080) == P(1620, 1080));
        CHECK(sz(6000, 4000, ResizeMode::WidthHeight, SizeUnit::Px, 1920, 1080) == P(1620, 1080));
        CHECK(sz(6000, 4000, ResizeMode::WidthHeight, SizeUnit::Px, 1920, 0) == P(1920, 1280));
        CHECK(sz(6000, 4000, ResizeMode::WidthHeight, SizeUnit::Px, 0, 1000) == P(1500, 1000));
        CHECK(sz(6000, 4000, ResizeMode::WidthHeight, SizeUnit::Px, 0, 0) == P(6000, 4000));
        CHECK(sz(6000, 4000, ResizeMode::LongEdge, SizeUnit::Px, 9000) == P(9000, 6000));   // plan 16b (R20): enlarged
        CHECK(sz(6000, 4000, ResizeMode::WidthHeight, SizeUnit::Px, 9000, 500) == P(750, 500));   // the smaller scale limits
        CHECK(sz(6000, 4000, ResizeMode::LongEdge, SizeUnit::Inch, 10) == P(3000, 2000));
        CHECK(sz(6000, 4000, ResizeMode::LongEdge, SizeUnit::Cm, 25.4) == P(3000, 2000));
        CHECK(sz(6000, 4000, ResizeMode::LongEdge, SizeUnit::Mm, 254) == P(3000, 2000));
        CHECK(sz(6000, 4000, ResizeMode::LongEdge, SizeUnit::Inch, 10, 0, 150) == P(1500, 1000));
        CHECK(sz(6000, 4000, ResizeMode::LongEdge, SizeUnit::Px, 0) == P(6000, 4000));      // edge 0: original
        CHECK(sz(1, 1, ResizeMode::LongEdge, SizeUnit::Px, 500) == P(500, 500));   // plan 16b (R20): enlarged
        CHECK(sz(6000, 1, ResizeMode::LongEdge, SizeUnit::Px, 10) == P(10, 1));              // each side >= 1
        CHECK(ExportChoice{}.settings.resize == ExportResize{} && ExportResize{}.ppi == 300);
    }

    // plan 16b (P16b-R20): Resize to Fit enlarges too; Original stays; an absurd size is refused; the filter is clamped and finite.
    {
        using P = std::pair<int, int>;
        ExportResize r;
        r.mode = ResizeMode::LongEdge, r.edge = 9000;
        CHECK(export_size(6000, 4000, r) == P(9000, 6000));                       // enlarged, the aspect kept
        r.mode = ResizeMode::ShortEdge, r.edge = 8000;
        CHECK(export_size(6000, 4000, r) == P(12000, 8000));
        {   // plan 33 (R10): no_enlarge, in every mode; reducing is as before
            ExportResize n = r;
            n.no_enlarge = true;
            CHECK(export_size(6000, 4000, n) == P(6000, 4000) && export_size(12000, 9000, n) == P(10667, 8000));
            n.mode = ResizeMode::LongEdge, n.edge = 6000;
            CHECK(export_size(6000, 4000, n) == P(6000, 4000) && export_size(300, 400, n) == P(300, 400) && export_size(9000, 3000, n) == P(6000, 2000));
            n.mode = ResizeMode::Percent, n.percent = 200;
            CHECK(export_size(6000, 4000, n) == P(6000, 4000));
            n.percent = 50;
            CHECK(export_size(6000, 4000, n) == P(3000, 2000));
        }
        r.mode = ResizeMode::WidthHeight, r.width = 9000, r.height = 500;
        CHECK(export_size(6000, 4000, r) == P(750, 500));                         // the smaller scale limits: reduced
        r.width = 9000, r.height = 9000;
        CHECK(export_size(6000, 4000, r) == P(9000, 6000));                       // both above 1: the smaller scale (1.5)
        r.width = 9000, r.height = 0;                                             // one side unlimited, the other above 1
        CHECK(export_size(6000, 4000, r) == P(9000, 6000));
        r.width = 0, r.height = 8000;
        CHECK(export_size(6000, 4000, r) == P(12000, 8000));
        r.mode = ResizeMode::Original;
        CHECK(export_size(6000, 4000, r) == P(6000, 4000));                       // Original stays
        CHECK(export_size_allowed(6000, 4000, {12000, 8000}) && export_size_allowed(100, 100, {65535, 1}) && export_size_allowed(6000, 4000, {10000, 12000}));
        CHECK(!export_size_allowed(6000, 4000, {100000, 66667}) && !export_size_allowed(6000, 4000, {65536, 1}) && !export_size_allowed(6000, 4000, {16000, 15626}) &&
              !export_size_allowed(6000, 4000, {0, 5}));
        r.mode = ResizeMode::LongEdge, r.edge = 100000;                           // the absurd request the dialog can type
        CHECK(!export_size_allowed(6000, 4000, export_size(6000, 4000, r)));
        // I1 (fix round 1): the cap is for ENLARGING only; a source above it exports at Original or reduced, as before plan 16b
        {
            const int bw = 20000, bh = 15000;   // 300 MP, over kExportMaxPixels; 65535 is not exceeded
            ExportResize orig;
            CHECK(export_size(bw, bh, orig) == P(bw, bh) && export_size_allowed(bw, bh, export_size(bw, bh, orig)));
            ExportResize red;
            red.mode = ResizeMode::LongEdge, red.edge = 15000;
            CHECK(export_size(bw, bh, red) == P(15000, 11250) && export_size_allowed(bw, bh, export_size(bw, bh, red)));
            const int tw = 70000, th = 3000;    // a side over 65535 in the source: Original still allowed
            CHECK(export_size_allowed(tw, th, P(tw, th)) && export_size_allowed(tw, th, P(35000, 1500)));
            ExportResize up;
            up.mode = ResizeMode::LongEdge, up.edge = 21000;                       // enlarging a 300 MP source: refused
            CHECK(!export_size_allowed(bw, bh, export_size(bw, bh, up)));
            up.edge = 9000;                                                        // 6000 x 4000 -> 9000 x 6000 = 54 MP: allowed
            CHECK(export_size_allowed(6000, 4000, export_size(6000, 4000, up)));
        }
        // the filter: Lanczos-3. An independent reference (not the code's own taps): L(x) = sinc(x) sinc(x / 3), out coordinate (o + 0.5) n / m - 0.5.
        const auto L = [](double x) {
            x = std::abs(x);
            if (x < 1e-12) return 1.0;
            if (x >= 3) return 0.0;
            const double pi = 3.14159265358979323846;
            return std::sin(pi * x) / (pi * x) * std::sin(pi * x / 3) / (pi * x / 3);
        };
        {   // a linear ramp along x, 8 -> 16 wide: the interior samples are the ramp at the sample's source coordinate (a half-pixel shift is 0.05)
            std::vector<float> ramp(8 * 1 * 3);
            for (int x = 0; x < 8; ++x)
                for (int c = 0; c < 3; ++c) ramp[size_t(x) * 3 + c] = 0.1f * float(x);
            const std::vector<float> o = enlarge_rgb(ramp, 8, 1, 16, 1);
            for (int u = 7; u <= 9; ++u) {   // source 3.25, 3.75, 4.25: every tap inside the picture
                const double c = (u + 0.5) * 0.5 - 0.5;
                for (int ch = 0; ch < 3; ++ch) CHECK_NEAR(o[size_t(u) * 3 + ch], 0.1 * c, 3e-3);
            }
        }
        {   // a unit impulse at x = 3 of 8, enlarged to 16: out 7 (source 3.25) is L(0.25) over the taps' sum (j = 1..6), exactly; out 10 (source 4.75) is
            // in the negative lobe, so the clamp holds it at 0
            std::vector<float> imp(8 * 3, 0.0f);
            for (int c = 0; c < 3; ++c) imp[3 * 3 + c] = 1.0f;
            const std::vector<float> o = enlarge_rgb(imp, 8, 1, 16, 1);
            double sum = 0;
            for (int j = 1; j <= 6; ++j) sum += L(j - 3.25);
            CHECK_NEAR(o[7 * 3], L(0.25) / sum, 1e-6);
            double s8 = 0;   // out 8 (source 3.75): taps j = 1..6 too
            for (int j = 1; j <= 6; ++j) s8 += L(j - 3.75);
            CHECK_NEAR(o[8 * 3], L(3 - 3.75) / s8, 1e-6);
            CHECK(L(3 - 4.75) < 0 && o[10 * 3] == 0.0f);
        }
        {   // one side enlarged, the other reduced (4 x 16 -> 8 x 8): constant along x, a ramp 0.04 y along y; the row r reads the ramp at 2 r + 0.5
            std::vector<float> img(4 * 16 * 3);
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 4; ++x)
                    for (int c = 0; c < 3; ++c) img[(size_t(y) * 4 + x) * 3 + c] = 0.04f * float(y);
            const std::vector<float> o = enlarge_rgb(img, 4, 16, 8, 8);
            CHECK(o.size() == 8 * 8 * 3);
            for (int r = 3; r <= 4; ++r)
                for (int x = 0; x < 8; ++x) CHECK_NEAR(o[(size_t(r) * 8 + x) * 3 + 1], 0.04 * (2 * r + 0.5), 3e-3);
            for (int x = 0; x < 8; ++x) CHECK_NEAR(o[(size_t(4) * 8 + x) * 3], o[size_t(4) * 8 * 3], 1e-6);   // constant along x
        }
        // finite, clamped to the input's own range, flat stays flat, the same size is the picture
        std::vector<float> step(8 * 8 * 3, 0.0f);   // a hard edge rings under Lanczos
        for (int y = 0; y < 8; ++y)
            for (int x = 4; x < 8; ++x)
                for (int c = 0; c < 3; ++c) step[(size_t(y) * 8 + x) * 3 + c] = 0.8f;
        const std::vector<float> up = enlarge_rgb(step, 8, 8, 20, 13);
        CHECK(up.size() == 20 * 13 * 3);
        bool finite = true, inside = true;
        for (const float v : up) finite = finite && std::isfinite(v), inside = inside && v >= 0.0f && v <= 0.8f;
        CHECK(finite && inside);
        const std::vector<float> flat = enlarge_rgb(std::vector<float>(6 * 5 * 3, 0.37f), 6, 5, 11, 9);
        for (const float v : flat) CHECK_NEAR(v, 0.37, 1e-6);
        std::vector<float> with_nan(4 * 4 * 3, 0.5f);
        with_nan[10] = std::numeric_limits<float>::quiet_NaN();
        for (const float v : enlarge_rgb(with_nan, 4, 4, 9, 9)) CHECK(std::isfinite(v));
        // the same size is the picture itself (the filter's weights are 1 at the sample)
        const std::vector<float> same = enlarge_rgb(step, 8, 8, 8, 8);
        for (size_t i = 0; i < step.size(); ++i) CHECK_NEAR(same[i], step[i], 1e-6);
        bool threw = false;
        try { enlarge_rgb(step, 8, 8, 0, 4); } catch (const std::invalid_argument&) { threw = true; }
        CHECK(threw);
        // reducing is the area average as before: 2x2 -> 1x1 is the mean of the four, bit for bit
        const std::vector<float> four{1, 2, 3, 3, 4, 5, 5, 6, 7, 7, 8, 9};
        const std::vector<float> one = reduce_rgb(four, 2, 2, 1, 1);
        CHECK(one.size() == 3 && one[0] == 4.0f && one[1] == 5.0f && one[2] == 6.0f);
    }
    // plan 16b task 3 (P16b-R15..R18): the watermark's pure parts. Frame 1000 x 600 (short side 600).
    {
        const PxSize f{1000, 600};
        CHECK(ExportChoice{}.watermark == ExportWatermark{} && ExportWatermark{}.image.empty() && ExportWatermark{}.opacity == 100);
        // size: PNG width / short side; 0 = the PNG's own width; at least 16; at most inside the frame; the aspect kept
        CHECK(watermark_px(0.2, {400, 100}, f) == PxSize(120, 30));
        CHECK(watermark_px(0, {400, 100}, f) == PxSize(400, 100));
        CHECK(watermark_px(0.001, {400, 100}, f) == PxSize(16, 4));              // minimum 16 px
        CHECK(watermark_px(5, {400, 100}, f) == PxSize(1000, 250));              // the frame's width
        CHECK(watermark_px(5, {100, 400}, f) == PxSize(150, 600));               // a tall mark: the frame's height
        CHECK(watermark_px(0.2, {1, 1}, f) == PxSize(120, 120));
        CHECK(watermark_px(0.2, {0, 5}, f) == PxSize(0, 0));
        CHECK_NEAR(watermark_size_ratio(120, f), 0.2, 1e-12);
        CHECK(watermark_px(watermark_size_ratio(237, f), {400, 100}, f).w == 237);   // size <-> ratio round trip
        // ratio <-> px (the file's own width and height)
        CHECK(ratio_to_px(0.05, 1000) == 50 && ratio_to_px(0.05, 600) == 30);
        CHECK_NEAR(px_to_ratio(50, 1000), 0.05, 1e-12);
        CHECK(px_to_ratio(5, 0) == 0);
        // the five places, with x = 0.05 (50 px of 1000) and y = 0.1 (60 px of 600), mark 100 x 20
        ExportWatermark w;
        w.x = 0.05, w.y = 0.1;
        const PxSize m{100, 20};
        w.pos = WmPos::TopLeft;      CHECK(watermark_rect(w, m, f) == PxRect(50, 60, 100, 20));
        w.pos = WmPos::TopRight;     CHECK(watermark_rect(w, m, f) == PxRect(850, 60, 100, 20));
        w.pos = WmPos::BottomLeft;   CHECK(watermark_rect(w, m, f) == PxRect(50, 520, 100, 20));
        w.pos = WmPos::BottomRight;  CHECK(watermark_rect(w, m, f) == PxRect(850, 520, 100, 20));
        w.pos = WmPos::BottomCentre; CHECK(watermark_rect(w, m, f) == PxRect(450, 520, 100, 20));   // x ignored, centred
        w.pos = WmPos::BottomCentre; CHECK(watermark_rect(w, {101, 20}, f).x == 449);
        // R16: the same ratios on a portrait file of the same photo land at the same relative place
        w.pos = WmPos::BottomRight;
        CHECK(watermark_rect(w, {60, 12}, {600, 1000}) == PxRect(510, 888, 60, 12));
        // R15: the nearest place for a dropped rect
        CHECK(nearest_position({10, 10, 100, 20}, f) == WmPos::TopLeft);
        CHECK(nearest_position({890, 10, 100, 20}, f) == WmPos::TopRight);
        CHECK(nearest_position({10, 560, 100, 20}, f) == WmPos::BottomLeft);
        CHECK(nearest_position({890, 560, 100, 20}, f) == WmPos::BottomRight);
        CHECK(nearest_position({450, 560, 100, 20}, f) == WmPos::BottomCentre);   // centre 500
        CHECK(nearest_position({410, 560, 100, 20}, f) == WmPos::BottomCentre);   // centre 460: within 5 % (50 px) of 500
        CHECK(nearest_position({390, 560, 100, 20}, f) == WmPos::BottomLeft);     // centre 440: outside
        CHECK(nearest_position({440, 10, 100, 20}, f) == WmPos::TopLeft);         // the top has no middle place
        // dropped_at fills the ratios, and watermark_rect puts the mark back where it was dropped
        const PxRect drop{820, 500, 100, 20};
        const ExportWatermark d = dropped_at(ExportWatermark{}, drop, f);
        CHECK(d.pos == WmPos::BottomRight);
        CHECK_NEAR(d.x, 80.0 / 1000, 1e-12);
        CHECK_NEAR(d.y, 80.0 / 600, 1e-12);
        CHECK(watermark_rect(d, {100, 20}, f) == drop);
        const ExportWatermark tl = dropped_at(ExportWatermark{}, {30, 12, 50, 10}, f);
        CHECK(tl.pos == WmPos::TopLeft && watermark_rect(tl, {50, 10}, f) == PxRect(30, 12, 50, 10));
        const ExportWatermark bc = dropped_at(ExportWatermark{}, {450, 500, 100, 20}, f);
        CHECK(bc.pos == WmPos::BottomCentre && watermark_rect(bc, {100, 20}, f) == PxRect(450, 500, 100, 20));
        // the centre snap: frame 1000 wide, mark 100 wide; snap distance 1 % = 10 px
        CHECK(watermark_snap_px(f) == 10 && watermark_snap_px({100, 50}) == 4);
        CHECK(centre_snap({450, 500, 100, 20}, f, 10) == 450);   // centred already
        CHECK(centre_snap({441, 500, 100, 20}, f, 10) == 450);   // centre 491: 9 px off: snaps
        CHECK(centre_snap({440, 500, 100, 20}, f, 10) == 450);   // centre 490: 10 px: still
        CHECK(!centre_snap({439, 500, 100, 20}, f, 10));          // 11 px: no
        CHECK(centre_snap({459, 500, 100, 20}, f, 10) == 450 && !centre_snap({462, 500, 100, 20}, f, 10));
        CHECK(centre_snap({0, 0, 101, 20}, f, 600) == 449);       // an odd mark: floor, as BottomCentre
        CHECK(!centre_snap({0, 0, 0, 20}, f, 10));
        CHECK(dropped_at(ExportWatermark{}, {-30, -5, 50, 10}, f).x == 0);        // dropped past an edge: 0, never negative
    }
    // Copies from plan 16 keep their name: ..._Copy_1 (the name tokens, with the new fields on ExportChoice)
    {
        NameTokens t;
        t.name = L"_DSC3615";
        t.copy = L"Copy_1";
        CHECK(export_name(L"{name}", t) == L"_DSC3615_Copy_1");
    }

    // plan 30 task 1 (R2, R4..R8): the settings model's pure parts.
    {
        // seq_token (R5)
        CHECK(export_name(L"Trip-{seq}", {.name = L"a", .seq = L"007"}) == L"Trip-007");
        CHECK(export_name(L"Trip-{seq}", {.name = L"a"}) == L"Trip");   // an empty token: its separator is tidied away
        CHECK(seq_text(1, 0, 1) == L"1" && seq_text(9, 1, 3) == L"010" && seq_text(1000, 0, 2) == L"1000" && seq_text(0, 5, 3) == L"005");
        CHECK(kSeqStartMax == 999'999 && kSeqDigitsMax == 6);

        // export_path_default, export_path_folder_sub
        const NameTokens a_tokens{.name = L"a"};
        ExportSettings es;
        CHECK(es.default_path && !es.subfolder_on && es.collision == Collision::NewName && es.tmpl == L"{name}" && es.seq_start == 1 &&
              es.seq_digits == 1 && !es.ext_upper && es.format == ImageFormat::Jpeg && es.bits == 8 && es.quality == 95 &&
              es.space == ExportSpace::sRGB && es.resize == ExportResize{} && es.keep_grain && es.include == MetaInclude::All &&
              es.leave_gps && es.leave_serials && !es.open_after && es.folder.empty() && es.subfolder.empty());
        CHECK(export_path(es, here("E:\\P\\RAW\\a.ARW"), a_tokens) == path(here("E:\\P\\Export_JPG\\a.jpg")));
        es.format = ImageFormat::Png, es.ext_upper = true;
        CHECK(export_path(es, here("E:\\P\\RAW\\a.ARW"), a_tokens) == path(here("E:\\P\\Export_PNG\\a.PNG")));
        es.format = ImageFormat::Jpeg, es.ext_upper = false;
        es.tmpl = L"Photo-{seq}", es.seq_digits = 3;
        CHECK(export_path(es, here("E:\\P\\RAW\\a.ARW"), {.name = L"a", .seq = seq_text(es.seq_start, 4, es.seq_digits)}) == path(here("E:\\P\\Export_JPG\\Photo-005.jpg")));
        es.tmpl = L"{name}";
        es.default_path = false, es.folder = here("D:\\Out"), es.subfolder_on = true, es.subfolder = L"Kyoto";
        CHECK(export_path(es, here("E:\\P\\RAW\\a.ARW"), a_tokens) == path(here("D:\\Out\\Kyoto\\a.jpg")));
        es.folder.clear();   // empty: the photo folder's parent
        CHECK(export_path(es, here("E:\\P\\RAW\\a.ARW"), a_tokens) == path(here("E:\\P\\Kyoto\\a.jpg")));
        es.subfolder_on = false;
        CHECK(export_folder(es, here("E:\\P\\RAW\\a.ARW")) == path(here("E:\\P")));
        // subfolder_clean (Review Focus 2)
        es.default_path = false, es.folder = here("D:\\Out"), es.subfolder_on = true;
        es.subfolder = L"a/b:c";
        CHECK(export_folder(es, here("E:\\P\\RAW\\a.ARW")) == path(here("D:\\Out\\a_b_c")));
        for (const wchar_t* none : {L"..", L".", L"", L" . ", L"..."}) {
            es.subfolder = none;
            CHECK(export_folder(es, here("E:\\P\\RAW\\a.ARW")) == path(here("D:\\Out")));
        }
        es.subfolder = L"CON";
        CHECK(export_folder(es, here("E:\\P\\RAW\\a.ARW")) == path(here("D:\\Out\\_CON")));
        es.subfolder = L"..\\..\\x";
        CHECK(export_folder(es, here("E:\\P\\RAW\\a.ARW")) == path(here("D:\\Out\\.._.._x")));   // never up out of the folder

        // collision_* (Review Focus 2): the folder is a real one.
        QTemporaryDir tmp;
        CHECK(tmp.isValid());
        const path dir = tmp.path().toStdWString();
        const auto touch = [&](const char* name) { std::ofstream(dir / name, std::ios::binary) << "x"; };
        const auto throws_rt = [](auto f) {
            try {
                f();
            } catch (const std::runtime_error&) {
                return true;
            }
            return false;
        };
        touch("a.jpg");
        CollisionTarget c = collision_target(dir / "a.jpg", Collision::NewName);
        CHECK(c.path == dir / "a-2.jpg" && !c.replace && !c.skip);
        touch("a-2.jpg");
        CHECK(collision_target(dir / "a.jpg", Collision::NewName).path == dir / "a-3.jpg");
        const auto has_a3 = [&](const path& p) { return p == dir / "a-3.jpg"; };
        CHECK(collision_target(dir / "a.jpg", Collision::NewName, has_a3).path == dir / "a-4.jpg");
        c = collision_target(dir / "free.jpg", Collision::NewName);   // nothing there: as it is
        CHECK(c.path == dir / "free.jpg" && !c.replace && !c.skip);
        c = collision_target(dir / "free.jpg", Collision::Overwrite);
        CHECK(c.path == dir / "free.jpg" && !c.replace && !c.skip);
        c = collision_target(dir / "free.jpg", Collision::Skip);
        CHECK(c.path == dir / "free.jpg" && !c.replace && !c.skip);
        touch("B.JPG");   // collision_case: NTFS ignores the case
        CHECK(collision_target(dir / "b.jpg", Collision::NewName).path == dir / "b-2.jpg");
        c = collision_target(dir / "a.jpg", Collision::Overwrite);   // collision_overwrite
        CHECK(c.path == dir / "a.jpg" && c.replace && !c.skip);
        c = collision_target(dir / "a.jpg", Collision::Skip);        // collision_skip
        CHECK(c.path == dir / "a.jpg" && c.skip && !c.replace);
        bool asked = false;
        try {
            collision_target(dir / "a.jpg", Collision::Ask);
        } catch (const std::invalid_argument&) {
            asked = true;
        }
        CHECK(asked);
        // a name another photo of the same job already took counts as there
        c = collision_target(dir / "free.jpg", Collision::Skip, [&](const path& p) { return p == dir / "free.jpg"; });
        CHECK(c.skip);
        // fix round 1 (minor 2): `taken` is compared as the caller's function says, no case folding here: the caller folds (an entry of another case is not a clash)
        CHECK(collision_target(dir / "free.jpg", Collision::NewName, [&](const path& p) { return p == dir / "FREE.JPG"; }).path == dir / "free.jpg");
        CHECK(collision_target(dir / "free.jpg", Collision::NewName, [&](const path& p) { return p.filename() == "free.jpg"; }).path == dir / "free-2.jpg");
        // fix round 1 (minor 7): NewName is free_name, the importer's rule, for the same taken
        {
            touch("p.jpg");
            touch("p-2.jpg");
            const auto tk = [&](const path& p) { return p == dir / "p-3.jpg"; };
            CHECK(collision_target(dir / "p.jpg", Collision::NewName, tk).path == free_name(dir / "p.jpg", tk));
            CHECK(free_name(dir / "p.jpg", tk) == dir / "p-4.jpg");
        }
        // fix round 1 (minor 1): the search ends: -9999 is the last name tried, then std::runtime_error
        {
            const auto only = [&](const wchar_t* stem) { return [=](const path& p) { return p.stem() != stem; }; };
            CHECK(free_name(dir / "A.ARW", only(L"A-9999")) == dir / "A-9999.ARW");
            CHECK(throws_rt([&] { free_name(dir / "A.ARW", only(L"A-10000")); }));
            CHECK(throws_rt([&] { collision_target(dir / "A.ARW", Collision::NewName, [](const path&) { return true; }); }));
        }
        // fix round 1 (minor 7): a drive letter or an absolute path as the sub-folder never leaves the folder
        es.subfolder = L"C:\\Windows";
        CHECK(export_folder(es, here("E:\\P\\RAW\\a.ARW")) == path(here("D:\\Out\\C__Windows")));
        es.subfolder = L"/etc/x";
        CHECK(export_folder(es, here("E:\\P\\RAW\\a.ARW")) == path(here("D:\\Out\\_etc_x")));

        // megapixels_*, percent_*, dimensions_*, mp_cap_refused (Review Focus 5)
        using Sz = std::pair<int, int>;
        ExportResize r;
        r.mode = ResizeMode::Megapixels, r.megapixels = 6;
        CHECK(export_size(6000, 4000, r) == Sz(3000, 2000));
        r.megapixels = 0.01;
        {
            const Sz s = export_size(6000, 4000, r);
            CHECK(s.first >= 1 && s.second >= 1 && std::abs(double(s.first) * s.second - 1e4) <= 100);
        }
        r.megapixels = 48;
        CHECK(export_size(6000, 4000, r) == Sz(8485, 5657) && export_size_allowed(6000, 4000, export_size(6000, 4000, r)));
        r.megapixels = 0.01;   // a panorama: each side stays at least 1
        CHECK(export_size(20000, 1, r).second >= 1 && export_size(20000, 1, r).first >= 1);
        r.megapixels = 300;
        CHECK(!export_size_allowed(6000, 4000, export_size(6000, 4000, r)));
        r.megapixels = 0;   // not chosen: the size as it is
        CHECK(export_size(6000, 4000, r) == Sz(6000, 4000));
        r.mode = ResizeMode::Percent, r.percent = 50;
        CHECK(export_size(6000, 4000, r) == Sz(3000, 2000));
        r.percent = 1;
        CHECK(export_size(6000, 4000, r) == Sz(60, 40));
        r.percent = 200;
        CHECK(export_size(6000, 4000, r) == Sz(12000, 8000));
        r.percent = 100;
        CHECK(export_size(6000, 4000, r) == Sz(6000, 4000));
        r.percent = 1000;
        CHECK(export_size(6000, 4000, r) == Sz(60000, 40000) && !export_size_allowed(6000, 4000, export_size(6000, 4000, r)));
        r.percent = 1e12;   // never an overflow
        CHECK(export_size(6000, 4000, r).first >= 1 && !export_size_allowed(6000, 4000, export_size(6000, 4000, r)));
        r = {};
        r.mode = ResizeMode::Dimensions, r.width = 3000, r.height = 3000;   // width: the long side's limit, height: the short side's
        CHECK(export_size(6000, 4000, r) == Sz(3000, 2000));     // dimensions_landscape
        CHECK(export_size(4000, 6000, r) == Sz(2000, 3000));     // dimensions_portrait
        r.width = 0, r.height = 1000;
        CHECK(export_size(6000, 4000, r) == Sz(1500, 1000));
        CHECK(export_size(4000, 6000, r) == Sz(1000, 1500));
        r.width = 0, r.height = 0;
        CHECK(export_size(6000, 4000, r) == Sz(6000, 4000));

        // file_space_rules (Review Focus 4)
        ExportSettings f;
        f.space = ExportSpace::ProPhotoRGB;
        f.format = ImageFormat::Jpeg, f.bits = 16;
        CHECK(file_space(f) == ExportSpace::sRGB && file_bits(f) == 8);
        f.format = ImageFormat::Tiff, f.bits = 8;
        CHECK(file_space(f) == ExportSpace::sRGB && file_bits(f) == 8);
        f.bits = 16;
        CHECK(file_space(f) == ExportSpace::ProPhotoRGB && file_bits(f) == 16);
        f.format = ImageFormat::Png;
        CHECK(file_space(f) == ExportSpace::ProPhotoRGB);
        f.bits = 8;
        CHECK(file_space(f) == ExportSpace::sRGB);
        f.bits = 12;
        CHECK(file_bits(f) == 8);
        f.space = ExportSpace::DisplayP3, f.format = ImageFormat::Jpeg;
        CHECK(file_space(f) == ExportSpace::DisplayP3);
        CHECK(!space_allowed(ExportSpace::ProPhotoRGB, ImageFormat::Png, 8) && space_allowed(ExportSpace::ProPhotoRGB, ImageFormat::Png, 16) &&
              !space_allowed(ExportSpace::ProPhotoRGB, ImageFormat::Jpeg, 16));
    }

    const Baked baked = load_baked(data_root());
    const Mat3 identity{{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}};
    // ACES white (1,1,1) lands on D65 white in linear sRGB. 2e-4: the baked sRGB matrices are IEC 61966-2-1's
    // 4-decimal ones (their white is XYZ 0.9505/1/1.089, not exactly xy D65), measured 1.6e-4 (controller ruling).
    const Vec3 white = bypass_matrix(baked, 1, identity) * Vec3{1, 1, 1};
    std::printf("bypass_matrix * (1,1,1) = %.7f %.7f %.7f\n", white[0], white[1], white[2]);
    for (double c : white) CHECK_NEAR(c, 1.0, 2e-4);
    // The gain scales; W acts on ACES before the conversion.
    const Vec3 twice = bypass_matrix(baked, 2, identity) * Vec3{1, 1, 1};
    for (int c = 0; c < 3; ++c) CHECK_NEAR(twice[c], 2 * white[c], 1e-12);
    const Mat3 w{{{{1.1, 0.02, 0}, {0, 0.95, 0.01}, {0.03, 0, 0.9}}}};
    const Mat3 got = bypass_matrix(baked, 1, w), want = bypass_matrix(baked, 1, identity) * w;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) CHECK_NEAR(got.m[r][c], want.m[r][c], 1e-12);
    return check_result();
}
