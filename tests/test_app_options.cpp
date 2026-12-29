// app_options: the command line and the string table of the app shell (no window).
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

#include "app/options.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"

using namespace otaru::app;

namespace {

Options parse(std::vector<std::wstring> args) {
    args.insert(args.begin(), L"otaru.exe");
    std::vector<wchar_t*> argv;
    for (auto& a : args) argv.push_back(a.data());
    return parse_options(static_cast<int>(argv.size()), argv.data());
}

bool throws(std::vector<std::wstring> args) {
    try {
        parse(std::move(args));
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

void test_options() {
    CHECK(parse({}).selftest.empty());
    Options o = parse({L"D:/a b/x.ARW", L"--validate"});
    CHECK(o.photo.wstring() == std::wstring(L"D:/a b/x.ARW"));
    CHECK(o.validate);
    o = parse({L"--selftest-shell"});
    CHECK_EQ(o.selftest, std::string("shell"));
    o = parse({L"--selftest-open", L"a.ARW"});
    CHECK_EQ(o.selftest, std::string("open"));
    CHECK(o.photo.wstring() == std::wstring(L"a.ARW"));
    CHECK(o.photo2.empty());
    o = parse({L"--selftest-open", L"a.ARW", L"b.ARW"});
    CHECK(o.photo2.wstring() == std::wstring(L"b.ARW"));
    o = parse({L"--selftest-drag", L"grain", L"a.ARW", L"--report", L"r.txt"});
    CHECK_EQ(o.selftest, std::string("drag"));
    CHECK_EQ(o.field, std::string("grain"));
    CHECK(o.photo.wstring() == std::wstring(L"a.ARW"));
    CHECK(o.report.wstring() == std::wstring(L"r.txt"));
    CHECK(o.settings.empty());
    o = parse({L"--selftest-drag", L"halation_amount", L"a.ARW", L"--settings", L"D:/m 6/two.json"});
    CHECK(o.settings.wstring() == std::wstring(L"D:/m 6/two.json"));
    CHECK_EQ(o.field, std::string("halation_amount"));
    o = parse({L"--selftest-export", L"a.ARW", L"--out", L"o.jpg"});
    CHECK_EQ(o.selftest, std::string("export"));
    CHECK(o.out.wstring() == std::wstring(L"o.jpg"));
    CHECK(!o.tiff);
    o = parse({L"--selftest-export", L"a.ARW", L"--out", L"o.tif", L"--tiff"});
    CHECK(o.tiff);
    CHECK(o.out.wstring() == std::wstring(L"o.tif"));
    o = parse({L"--selftest-undo", L"D:/a b/x.ARW", L"--report", L"r.txt"});
    CHECK_EQ(o.selftest, std::string("undo"));
    CHECK(o.photo.wstring() == std::wstring(L"D:/a b/x.ARW"));
    CHECK(o.report.wstring() == std::wstring(L"r.txt"));
    o = parse({L"--selftest-zoom", L"a.ARW", L"--out", L"a.png"});
    CHECK_EQ(o.selftest, std::string("zoom"));
    CHECK(o.photo.wstring() == std::wstring(L"a.ARW"));
    CHECK(o.out.wstring() == std::wstring(L"a.png"));
    o = parse({L"--selftest-mist", L"D:/a b/m.ARW", L"--report", L"m.txt"});   // P8-R31
    CHECK_EQ(o.selftest, std::string("mist"));
    CHECK(o.photo.wstring() == std::wstring(L"D:/a b/m.ARW"));
    CHECK(o.report.wstring() == std::wstring(L"m.txt"));
    // A flag after --selftest-open's photo is not photo2.
    o = parse({L"--selftest-open", L"a.ARW", L"--validate"});
    CHECK(o.photo2.empty() && o.validate);
    CHECK(o.photos.empty() && o.data_dir.empty());
    // --selftest-browse (P9-R6, P9-R7): every positional argument after the mode; --data-dir (P9-R16).
    o = parse({L"--selftest-browse", L"a", L"b", L"c", L"--data-dir", L"d"});
    CHECK_EQ(o.selftest, std::string("browse"));
    CHECK(o.photos == std::vector<std::filesystem::path>({L"a", L"b", L"c"}));
    CHECK(o.data_dir.wstring() == std::wstring(L"d") && o.photo.empty());
    o = parse({L"--selftest-browse", L"a", L"--data-dir", L"D:/x y", L"b", L"--report", L"r.txt"});
    CHECK(o.photos == std::vector<std::filesystem::path>({L"a", L"b"}));
    CHECK(o.data_dir.wstring() == std::wstring(L"D:/x y") && o.report.wstring() == std::wstring(L"r.txt"));
    CHECK(throws({L"--selftest-browse"}));
    CHECK(throws({L"--selftest-browse", L"--data-dir", L"d"}));
    CHECK(throws({L"--selftest-browse", L"a", L"--data-dir"}));
    // --selftest-folder (P9-R14): the folder, --out, --current <file name> (the picture's current photo, F20).
    o = parse({L"--selftest-folder", L"d", L"--out", L"p", L"--current", L"n"});
    CHECK_EQ(o.selftest, std::string("folder"));
    CHECK(o.photo.wstring() == std::wstring(L"d") && o.out.wstring() == std::wstring(L"p") &&
          o.current.wstring() == std::wstring(L"n") && o.photos.empty());
    o = parse({L"--selftest-folder", L"C:/a b", L"--data-dir", L"x"});
    CHECK(o.photo.wstring() == std::wstring(L"C:/a b") && o.data_dir.wstring() == std::wstring(L"x") &&
          o.current.empty() && o.out.empty());
    CHECK(parse({L"--selftest-open", L"p"}).current.empty());
    // --selftest-catalog (P9-R26): the photo, --data-dir (the test catalog)
    o = parse({L"--selftest-catalog", L"p", L"--data-dir", L"d"});
    CHECK_EQ(o.selftest, std::string("catalog"));
    CHECK(o.photo.wstring() == std::wstring(L"p") && o.data_dir.wstring() == std::wstring(L"d") && o.photos.empty());
    CHECK(throws({L"--selftest-catalog"}));
    CHECK(throws({L"--selftest-catalog", L"p", L"--data-dir"}));
    CHECK(throws({L"--selftest-folder"}));
    CHECK(throws({L"--selftest-folder", L"d", L"--current"}));
    // --selftest-edits (plan 9 task 8, P9-R10, P9-R11): three photos as browse's, --data-dir (the test catalog)
    o = parse({L"--selftest-edits", L"a", L"b", L"c", L"--data-dir", L"d"});
    CHECK_EQ(o.selftest, std::string("edits"));
    CHECK(o.photos == std::vector<std::filesystem::path>({L"a", L"b", L"c"}));
    CHECK(o.data_dir.wstring() == std::wstring(L"d") && o.photo.empty());
    CHECK(throws({L"--selftest-edits"}));
    CHECK(throws({L"--selftest-edits", L"--data-dir", L"d"}));
    CHECK(throws({L"--selftest-edits", L"a", L"--data-dir"}));
    // --gates (plan 9 task 10, P9-R19): browse and folder judge the speed targets; off without it, never a photo
    CHECK(!parse({L"--selftest-browse", L"a"}).gates && !parse({}).gates);
    o = parse({L"--selftest-browse", L"a", L"b", L"--data-dir", L"d", L"--gates"});
    CHECK(o.gates && o.photos == std::vector<std::filesystem::path>({L"a", L"b"}));
    o = parse({L"--selftest-folder", L"d", L"--gates", L"--data-dir", L"x"});
    CHECK(o.gates && o.photo.wstring() == std::wstring(L"d") && o.data_dir.wstring() == std::wstring(L"x"));
    // --record-frames (plan 9 task 10): the mist drags record the 33 ms frame check; off without it
    CHECK(!parse({L"--selftest-drag", L"halation_amount", L"a"}).record_frames);
    o = parse({L"--selftest-drag", L"halation_amount", L"a", L"--settings", L"t.json", L"--record-frames", L"--gates"});
    CHECK(o.record_frames && o.gates && o.settings.wstring() == std::wstring(L"t.json") &&
          o.photo.wstring() == std::wstring(L"a") && o.field == "halation_amount");
    // --output-gamut (P10-R2, P10-R18): a self-test's gamut for this run, over the catalog's; none without it
    CHECK(!parse({L"--selftest-drag", L"halation_amount", L"a"}).output_gamut);
    o = parse({L"--selftest-drag", L"halation_amount", L"a", L"--output-gamut", L"cam16_classic", L"--record-frames"});
    CHECK(o.output_gamut == otaru::OutputGamut::Cam16Classic && o.record_frames && o.photo.wstring() == L"a");
    CHECK(parse({L"--selftest-shell", L"--output-gamut", L"oklch"}).output_gamut == otaru::OutputGamut::Oklch);
    for (const wchar_t* bad : {L"x", L"OKLCH", L"cam16", L""})
        CHECK(throws({L"--selftest-drag", L"halation_amount", L"a", L"--output-gamut", bad}));
    CHECK(throws({L"--selftest-drag", L"halation_amount", L"a", L"--output-gamut"}));

    CHECK(!parse({}).lang);
    CHECK(*parse({L"--lang", L"ko"}).lang == Lang::Ko);
    CHECK(*parse({L"--selftest-shell", L"--lang", L"en"}).lang == Lang::En);
    CHECK(throws({L"--lang"}));
    CHECK(throws({L"--lang", L"fr"}));
    CHECK(throws({L"--lang", L"KO"}));

    // --scope (P8-R15, self-tests): the scopes card's first scope; histogram without it.
    CHECK_EQ(parse({L"--selftest-open", L"p"}).scope, std::string("histogram"));
    CHECK_EQ(parse({L"--selftest-open", L"p", L"--scope", L"waveform"}).scope, std::string("waveform"));
    CHECK_EQ(parse({L"--selftest-drag", L"exposure_ev", L"p", L"--scope", L"histogram"}).scope,
             std::string("histogram"));
    CHECK(throws({L"--selftest-open", L"p", L"--scope", L"bogus"}));
    CHECK(throws({L"--selftest-open", L"p", L"--scope"}));

    // --theme (P8-R17, self-tests): the theme to start in; Dark Gray without it.
    CHECK_EQ(parse({L"--selftest-shell"}).theme, std::string("dark_gray"));
    CHECK_EQ(parse({L"--selftest-open", L"p", L"--theme", L"light_gray"}).theme, std::string("light_gray"));
    CHECK_EQ(parse({L"--selftest-shell", L"--theme", L"dark_gray"}).theme, std::string("dark_gray"));
    CHECK(throws({L"--selftest-shell", L"--theme", L"sepia"}));
    CHECK(throws({L"--selftest-shell", L"--theme"}));

    // --wave-scale (P8-R23, self-tests): the waveform's first scale; 10-bit without it.
    CHECK_EQ(parse({L"--selftest-open", L"p"}).wave_scale, std::string("10bit"));
    CHECK_EQ(parse({L"--selftest-open", L"p", L"--scope", L"waveform", L"--wave-scale", L"percent"}).wave_scale,
             std::string("percent"));
    CHECK_EQ(parse({L"--selftest-open", L"p", L"--wave-scale", L"10bit"}).wave_scale, std::string("10bit"));
    CHECK(throws({L"--selftest-open", L"p", L"--wave-scale", L"ire"}));
    CHECK(throws({L"--selftest-open", L"p", L"--wave-scale"}));

    // --info-overlay (P8-R29, self-tests): the I overlay to start with; off without it.
    CHECK_EQ(parse({L"--selftest-open", L"p"}).info_overlay, std::string("off"));
    CHECK_EQ(parse({L"--selftest-drag", L"exposure_ev", L"p", L"--info-overlay", L"info2"}).info_overlay,
             std::string("info2"));
    CHECK_EQ(parse({L"--selftest-open", L"p", L"--info-overlay", L"info1"}).info_overlay, std::string("info1"));
    CHECK_EQ(parse({L"--selftest-open", L"p", L"--info-overlay", L"off"}).info_overlay, std::string("off"));
    CHECK(throws({L"--selftest-open", L"p", L"--info-overlay", L"x"}));
    CHECK(throws({L"--selftest-open", L"p", L"--info-overlay"}));
    // --guide, --guide-turn, --aspect, --clipping, --split (plan 11 task 9, self-tests): off / 0 / 0 / off / off without
    {
        const Options none = parse({L"--selftest-open", L"p"});
        CHECK_EQ(none.guide, std::string("off"));
        CHECK_EQ(none.guide_turn, 0);
        CHECK_EQ(none.aspect, 0.0);
        CHECK(!none.clipping && !none.split);
        const Options all = parse({L"--selftest-drag", L"exposure_ev", L"p", L"--guide", L"golden_spiral", L"--guide-turn", L"5",
                                   L"--aspect", L"2.39", L"--clipping", L"--split"});
        CHECK_EQ(all.guide, std::string("golden_spiral"));
        CHECK_EQ(all.guide_turn, 5);
        CHECK_EQ(all.aspect, 2.39);
        CHECK(all.clipping && all.split);
        CHECK(throws({L"--selftest-open", L"p", L"--guide", L"spiral"}));
        CHECK(throws({L"--selftest-open", L"p", L"--guide-turn", L"8"}));
        CHECK(throws({L"--selftest-open", L"p", L"--aspect", L"0.5"}));
        CHECK(throws({L"--selftest-open", L"p", L"--aspect", L"wide"}));
        CHECK(throws({L"--selftest-open", L"p", L"--aspect"}));
    }

    // --right-width, --scope-plot (P8-R30, the window pictures): the right card's width 318..720 (P9-R25) and the
    // scopes card's plot 81..324; 12.1's 318 and 81 without them; anything else is a usage error.
    CHECK_EQ(parse({L"--selftest-open", L"p"}).right_width, 318);
    CHECK_EQ(parse({L"--selftest-open", L"p"}).scope_plot, 81);
    o = parse({L"--selftest-open", L"p", L"--right-width", L"520", L"--scope-plot", L"200"});
    CHECK(o.right_width == 520 && o.scope_plot == 200);
    o = parse({L"--selftest-open", L"p", L"--right-width", L"720", L"--scope-plot", L"324"});
    CHECK(o.right_width == 720 && o.scope_plot == 324);
    o = parse({L"--selftest-open", L"p", L"--right-width", L"318", L"--scope-plot", L"81"});
    CHECK(o.right_width == 318 && o.scope_plot == 81);
    for (const wchar_t* bad : {L"317", L"721", L"-520", L"520.0", L"520px", L"", L"x"})
        CHECK(throws({L"--selftest-open", L"p", L"--right-width", bad}));
    for (const wchar_t* bad : {L"80", L"325", L"200.5", L"2e2", L"99999999999"})
        CHECK(throws({L"--selftest-open", L"p", L"--scope-plot", bad}));
    CHECK(throws({L"--selftest-open", L"p", L"--right-width"}));
    CHECK(throws({L"--selftest-open", L"p", L"--scope-plot"}));

    CHECK(throws({L"--bogus"}));
    CHECK(throws({L"--selftest-open"}));
    CHECK(throws({L"--selftest-drag", L"grain"}));
    CHECK(throws({L"--selftest-undo"}));
    CHECK(throws({L"--selftest-zoom"}));
    CHECK(throws({L"--selftest-mist"}));
    CHECK(throws({L"--selftest-export", L"a.ARW", L"--out"}));
    CHECK(throws({L"--report"}));
    CHECK(throws({L"--selftest-drag", L"exposure_ev", L"a.ARW", L"--settings"}));
}

void test_strings() {
    // Hangul syllables are U+AC00..U+D7A3: the Korean literals must hold them, not mojibake.
    const std::wstring_view s = tr(Str::StatusReady, Lang::Ko);
    CHECK(s[0] >= 0xAC00 && s[0] <= 0xD7A3);
    CHECK(tr(Str::TitleSeparator)[1] == 0x2014);
}

}  // namespace

int main() {
    test_options();
    test_strings();
    return check_result();
}
