// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-16 (NOTICE).
#pragma once
// The info line's sentence (P8-R8, spec 12.2; P8-R27): [shutter · aperture · ISO] [● state · film · paper · change],
// the text of each piece and which ones fit; the I overlay's lines (P8-R29). Pure (otaru_app_core): the widget
// (InfoLine) and style::overlay_image measure and draw.
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/folder_index.hpp"
#include "app/library.hpp"
#include "app/photo_meta.hpp"
#include "engine/settings.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

enum class Str : int;   // strings.hpp (which must come after windows.h: not included here)

struct ExifSummary {   // 0 or empty: not in the file
    double exposure_s = 0, f_number = 0;
    int iso = 0;
    double focal_mm = 0;   // 0x920A FocalLength (RATIONAL): the scopes card's camera row (P8-R15)
    std::wstring taken{};    // capture_text (P8-R29)
    std::wstring subsec{};   // 0x9291 SubSecTimeOriginal: its digits, the second's fraction ("382": .382)
    std::wstring lens{};     // 0xA434 LensModel ("FE 24-70mm F2.8 GM II")
    friend bool operator==(const ExifSummary&, const ExifSummary&) = default;
};
// EXIF IFD 0x829A ExposureTime, 0x829D FNumber, 0x920A FocalLength (RATIONAL), 0x8827 ISO (SHORT or LONG); either byte
// order. taken: capture_text. subsec: 0x9291's leading digits; lens: 0xA434's text up to its first NUL, trailing
// spaces cut (both ASCII; empty when missing).
ExifSummary exif_summary(const raw::ExifTags& tags);
// "YYYY-MM-DD HH:MM:SS" from EXIF IFD 0x9003 DateTimeOriginal (ASCII "YYYY:MM:DD HH:MM:SS"); empty when missing or not
// in that form.
std::wstring capture_text(const raw::ExifTags& tags);

// P8-R29 (owner 2026-11-17, Figma "Info Overlay"; Martian Mono has no Hangul, so English in every UI language):
// Info 1's date line from e.taken: "MONDAY, JANUARY 12, 2026 PM 4:34:34" (upper case, the day and the 12-hour hour
// without a leading zero, AM / PM before the time; 0:xx is 12 AM, 12:xx 12 PM), then ".mmm" when e.subsec has digits
// (its first three, padded with zeros); empty without e.taken.
std::wstring date_line(const ExifSummary& e);
// Info 2's exposure line: "1/80 sec at f / 4.5, ISO 3200": the shutter (t < 1: "1/" round(1/t), else t at 0.1 as %g,
// then " sec") " at " the aperture ("f / %g", 0.1), then ", " "ISO n"; a missing piece and its joint drop out.
std::wstring exposure_line(const ExifSummary& e);
// Info 2's lens line: "24mm (FE 24-70mm F2.8 GM II)": the focal length ("%gmm", 0.1) and e.lens in brackets; either
// alone without brackets; empty with neither. A lens of "-" only ("----": an adapted or manual lens) counts as none.
std::wstring lens_line(const ExifSummary& e);

enum class InfoOverlay { Off, Info1, Info2 };   // P8-R29, Lightroom's I
InfoOverlay next(InfoOverlay o);                // Off -> Info1 -> Info2 -> Off
// The lines, top to bottom; none for Off. Info1: name, date_line(e), "W × H" (U+00D7, the oriented size; left out
// while 0 x 0, before the size is known); Info2: name, exposure_line(e), lens_line(e). Empty lines left out.
std::vector<std::wstring> overlay_lines(InfoOverlay o, const std::wstring& name, int w, int h, const ExifSummary& e);
// "1/250 s" (t < 1: 1/round(1/t)), else t rounded to 0.1 as %g + " s"; "f/%g" (0.1); "ISO n". Missing ones left out.
std::vector<std::wstring> exposure_pieces(const ExifSummary& e);
// The scopes card's camera row (P8-R15, HistogramPanel.swift:134-140, Capture One's order): "ISO n", the shutter, the
// aperture as exposure_pieces says them, then "%g mm" (0.1). Missing ones left out.
std::vector<std::wstring> camera_pieces(const ExifSummary& e);
// A film's or paper's short name as SpektraLab's stock line says it ("Portra 400", "Portra Endura": StockCatalog.json
// shortName, Stock.swift pairText), for every profile OTARU ships; empty for a stock it does not know.
std::wstring_view short_stock_name(std::string_view stock);

// Plan 15 task 6 (P15-R7): the text a render takes from the photo and not from the settings. stamp_text: the date stamp's
// digits for `taken` (ExifSummary::taken, "YYYY-MM-DD HH:MM:SS") in s.marks.stamp.format ("'26 11 29"); empty while the stamp is
// off, and with no capture time (or one that is not a date). Every job of a photo, the export included, takes it from here.
struct MarksInputs {
    std::string stamp_text;
    int photo_turn = 0;   // Pipeline::set_stamp_text's: clockwise quarter turns from the camera's frame to the picture; resolve_marks sets it
    friend bool operator==(const MarksInputs&, const MarksInputs&) = default;
};
MarksInputs marks_inputs(const std::wstring& taken, const RenderSettings& s);
// The texts a render job uses: the UI's when it has a stamp text, else derived from the photo's own capture time (the UI's exif_ can still be
// empty for a job built before on_photo arrived, so the stamp would be missing from a final frame or an export).
// photo_turn: photo_turn_of the photo; the settings' own turn (the crop tool's) is added.
MarksInputs resolve_marks(const MarksInputs& ui, const std::wstring& taken, const RenderSettings& s, int photo_turn = 0);
// The clockwise quarter turns from the camera's frame to the upright width x height photo with that LibRaw flip. A portrait photo that
// does not say how it was turned (flip 0) counts as shot with the shutter button up: 3.
int photo_turn_of(int width, int height, int flip);
// The full pipeline's output (held settings and texts) already is the render of `want` with `want_marks`: an Export may reuse it.
bool render_reusable(const std::optional<RenderSettings>& held, const MarksInputs& held_marks, const RenderSettings& want,
                     const MarksInputs& want_marks);

// P14-R7 (owner 2026-11-27): the title of a catalog window, "Otaru - <catalog name>" (no file name: the I overlay shows
// it); "Otaru" for an empty name.
std::wstring catalog_title(const std::wstring& catalog_name);
// P14-R6: the info line after Save Catalog, "Saved · 14:32" / "저장됨 · 14:32" (24 hours, two digits each).
std::wstring saved_text(int hour, int minute);

// P14b-R10: n filled stars, "\u2605" n times (the info line's right end, and the status line's "Rated")
std::wstring stars_text(int n);
// "1 photo", "3 photos", "1,204 photos" (the strip head's words; Korean "사진 3장"): n counted with count_text
std::wstring photos_phrase(size_t n);
// The status line after a rating, flag or label change on `changed` photos (`unchanged` already had it, `skipped` could not be
// read): "Rated \u2605\u2605\u2605\u2605 \u00B7 3 photos", "Cleared label \u00B7 1 photo", "Flag: Picked \u00B7 2 photos \u00B7 1 photo unchanged"; with
// nothing changed just "2 photos unchanged". `cleared`: the press took a label the photos had off (apply() clears a label asked
// for that is there), so the line says Cleared.
std::wstring meta_status_text(const MetaChange& c, bool cleared, size_t changed, size_t unchanged, size_t skipped);

// P14c-R14: the Library right panel's Info rows. The index entry's pieces, said as the info line and the I overlay say them.
struct InfoRow {
    Str label;
    std::wstring value;   // whole: the widget elides, the model never truncates
};
// The photo's name on screen (P16-R9): the file name, a copy: + " · " + "Copy n" ("사본 n"); en: the English text whatever the UI language
// (the info overlay's font has no Hangul).
std::wstring photo_label(const PhotoRef& p, bool english = false);
// File name, Format (the extension, upper case), Captured ("2025-03-02 14:31:07"), Camera (make and model, the make once),
// Lens, Exposure (exposure_pieces and the focal length: "1/250 s · f/5.6 · ISO 800 · 35 mm"), Size ("6,000 × 4,000 · 24.1 MB":
// the index's width and height, which raw::read_header has already turned for the EXIF rotation, then photo.size in MiB). A row with
// no value is left out; `entry` nullopt (not indexed yet): only File name and Format, the other five rows "…". Size with no
// width or height shows the file size only.
std::vector<InfoRow> library_info_rows(const PhotoRef& photo, const std::optional<IndexEntry>& entry);
// The Camera row's text: make and model, the make once (plan 26: the smart rules' Camera field says the same text)
std::wstring camera_text(const IndexEntry& e);
// The summary an index entry holds (what exif_summary made it from)
ExifSummary exif_summary_of(const IndexEntry& e);

struct InfoSentence {
    std::vector<std::wstring> exposure;   // exposure_pieces
    std::wstring state;                   // InfoDeveloped / InfoDeveloping; empty before the photo's first frame
    bool busy = false;                    // the accent dot
    std::wstring change;                  // P8-R22: while busy, the change being rendered (step_label); empty otherwise
    std::wstring film, paper;             // paper: InfoScanned when scan_film
    friend bool operator==(const InfoSentence&, const InfoSentence&) = default;
};
enum class InfoGroup { Exposure, Develop };   // P8-R27: no Name; the window title names the file
struct InfoPiece {
    InfoGroup group;
    std::wstring text;
};
// The non-empty pieces in drawing order: [exposure...] [state, film, paper, change].
std::vector<InfoPiece> info_pieces(const InfoSentence& s);
// keep[i] per piece: widths[i] px; pieces of a group `sep` apart, groups `gap` apart. Given the resting pieces only
// (never the change, P8-R27): dropped whole until the rest fits `room`, the Exposure pieces from the last, then the
// Develop pieces from the last (paper, film, state).
std::vector<bool> fit_pieces(const std::vector<InfoPiece>& pieces, const std::vector<double>& widths, double sep,
                             double gap, double room);

}  // namespace otaru::app
