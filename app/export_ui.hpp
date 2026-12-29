#pragma once
// Export (P6-R9, P7-R13): the default path and the dialog's choice; the dialog itself is export_dialog.hpp. The file
// name template (P8-R34) and the dialog's replace loop (P8-R33). The colour space a format allows (P10-R23). The
// before-film view's matrix (P6-R12).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "app/film_border.hpp"
#include "app/info.hpp"
#include "engine/baked.hpp"
#include "engine/geometry.hpp"
#include "engine/lut_bake.hpp"
#include "engine/settings.hpp"
#include "export/icc.hpp"
#include "export/image_writer.hpp"   // ImageFormat

namespace otaru::app {

// folder / "<photo stem>.jpg" (folder: default_export_dir's).
std::filesystem::path default_export_path(const std::filesystem::path& folder, const std::filesystem::path& photo);

// Plan 29 task 3 (owner decision 3): the export dialog's default folder for `photo`. The photo's folder's PARENT (\Project\RAW\a.ARW ->
// \Project), never the photo's own folder (OTARU writes nothing into a photo folder); a photo straight under a drive's root has no
// parent, so that root folder itself. With use_default: format_folder(f) below that. A photo with no folder: empty. (Plan 30 task 1, R4: PNG too.)
std::filesystem::path default_export_dir(const std::filesystem::path& photo, ImageFormat f, bool use_default);
// L"Export_JPG" | L"Export_TIFF" | L"Export_PNG"
std::wstring_view format_folder(ImageFormat f);

// ACES2065-1 -> linear sRGB (D65): outputs["sRGB"].xyz_to_rgb . von_kries(CAT02, ACES white, sRGB white) .
// aces.rgb_to_xyz . wb . gain. gain: the scene gain 2^(ae_ev*auto + exposure_ev); wb: wb_matrix, identity when not
// wb_custom (P6-R12).
Mat3 bypass_matrix(const Baked& baked, double gain, const Mat3& wb);

struct NameTokens {   // P8-R34: what the template's tokens stand for
    std::wstring name, film, paper, date;
    std::wstring copy{};   // copy: L"Copy_" + n for a virtual copy (plan 16 P16-R4), else empty
    std::wstring seq{};    // plan 30 R5: the caller's seq_text(start, index, digits); empty: the token is an empty one
};
// R5: start + index as text, zero-padded to `digits` (a wider number stays as it is).
std::wstring seq_text(int start, size_t index, int digits);
inline constexpr int kSeqStartMax = 999'999, kSeqDigitsMax = 6;
inline constexpr wchar_t kDefaultTemplate[] = L"{name}";
// tmpl with {name} {film} {paper} {date} replaced (another {...} stays as typed); \ / : * ? " < > | and control
// characters become '_'. A run of typed separators (_ - space) touching an empty token is left out at the start or the
// end, else keeps the separators typed before the empty token (or, with none, those after it): "{date}-{name}" without
// a date is the name. Other runs and a token's own text stay as they are. Trailing dots and spaces are cut; empty ->
// t.name; a reserved device name before the first dot (CON PRN AUX NUL COM1-9 LPT1-9, any case) gets a leading '_'.
// No extension (with_format adds it). Plan 30: {seq} too.
std::wstring export_name(std::wstring_view tmpl, const NameTokens& t);
// From the open photo: its stem; short_stock_name of the film and the paper (else the profile id; the paper
// InfoScanned when scan_film, PaperInvert when it also inverts, plan 29 task 4); e.taken's date part (YYYY-MM-DD) when date_line shows a date, else empty. (The info line
// falls back to the profile's name instead, stock_name; moot today, every shipped stock has a short name — pre-flight 3
// F62.)
// {copy} replaced as the other tokens; a non-empty t.copy with no {copy} in tmpl ends the name in L"_" + t.copy.
NameTokens name_tokens(const std::filesystem::path& photo, const RenderSettings& s, const ExifSummary& e, uint32_t copy = 0);

// Plan 15b task 2 (P15b-R1): Resize to Fit as Lightroom has it. Plan 16b (P16b-R20): it enlarges too (Lanczos-3 on the finished picture,
// app/reduce.hpp enlarge_rgb); there is no enlarging before the film.
// Plan 30 (R8): Dimensions, Megapixels and Percent are appended (app.json's kResizeModes keeps the order).
// Canvas (owner 2026-12-28, for Instagram): the file is exactly canvas_w x canvas_h; the whole photo with its film border stands in the middle, as
// large as fits inside the margin (enlarged too), on white or black. Nothing is cropped.
enum class ResizeMode { Original, WidthHeight, LongEdge, ShortEdge, Dimensions, Megapixels, Percent, Canvas };
enum class SizeUnit { Px, Inch, Cm, Mm };
struct ExportResize {
    ResizeMode mode = ResizeMode::Original;
    SizeUnit unit = SizeUnit::Px;
    double width = 0, height = 0;   // WidthHeight; Dimensions: width is the long side's limit, height the short side's
    double edge = 0;                // LongEdge, ShortEdge
    int ppi = 300;                  // 1..2400; the file's DPI too
    double megapixels = 0;          // Megapixels: 0.01..250 (0: not chosen)
    double percent = 100;           // Percent: 1..1000
    bool no_enlarge = false;        // plan 33 (R10): a render smaller than the limit stays as it is, in every mode. otaru-mcp's alone: never in app.json or a preset
    int canvas_w = 1080, canvas_h = 1440;   // Canvas: kCanvasMin..kCanvasMax px
    double canvas_margin = 3;               // Canvas: 0..kCanvasMarginMax % of its short side, on every side at least
    bool canvas_black = false;              // Canvas: the ground, else white
    friend bool operator==(const ExportResize&, const ExportResize&) = default;
};
inline constexpr int kPpiMin = 1, kPpiMax = 2400;
inline constexpr int kCanvasMin = 320, kCanvasMax = 4096;
inline constexpr double kCanvasMarginMax = 20;
inline constexpr double kSizeMax = 100000;   // width / height / edge: the dialog's boxes and app.json agree (1e5 * 2400 ppi stays in a 32-bit long)
// The output size for a w x h render: each side >= 1, the aspect kept, larger than w x h when the limit asks for it (R20) (the side that is not the
// limit std::lround). A value <= 0 (or a 0 box side) means no limit on that side. Unit to px: v * ppi (inch),
// v * ppi / 2.54 (cm), v * ppi / 25.4 (mm), then std::lround; ppi is held to kPpiMin..kPpiMax.
// Plan 30 (R8): Dimensions is WidthHeight with the limits given for the long side (width) and the short side (height) (a portrait photo swaps them);
// Megapixels: scale sqrt(megapixels * 1e6 / (w * h)); Percent: scale percent / 100; each side std::llround, at least 1; a value <= 0 is the original size.
std::pair<int, int> export_size(int w, int h, const ExportResize& r);
// Plan 35: the same with a film border: the finished file (border included: the asked sizes are the file's) and the photo inside it
// (both export_size's without a border; the photo is w x h itself when the file is not resized). The finished long side is the asked
// one, the other side within 1 px (ShortEdge: the short side is the asked one where a long side within 2 px gives it). One case cannot
// be exact: film35 round a photo squarer than about 11:8 (film120: only round a square) can end 1 or 2 px below the asked long side, never above it (the film's
// width grows 1 or 3 px at a time). A scan may be decoded: not for the UI thread.
struct FramedSize {
    std::pair<int, int> file, photo;
};
FramedSize framed_export_size(int w, int h, const ExportResize& r, const BorderSettings& b, std::string_view film);
int canvas_margin_px(const ExportResize& r);
// The canvas's ground, sRGB: white or black; inside a white or black film border that border's own colour, so that the two are one.
std::array<uint8_t, 3> canvas_ground(const ExportResize& r, const BorderSettings& b);
// The finished file for a photo that is w x h in it already: the canvas, else the photo with its border.
std::pair<int, int> finished_size(int w, int h, const ExportResize& r, const BorderSettings& b, std::string_view film);
// A w x h photo with its border around it (w x h itself with style none). The same note about threads.
std::pair<int, int> bordered_size(int w, int h, const BorderSettings& b, std::string_view film);
// R20: the largest file an ENLARGING Resize to Fit makes (the render's floats and the filter's rows are held in memory): each side <= kExportMaxSide
// (the JPEG limit), at most kExportMaxPixels px. Whether `out` may be made from a w x h render: always when it is not larger than the render in
// either side (Original and reducing are as they were before plan 16b, whatever the source size); else within those limits. A refused one gets
// ErrorExportTooLarge before anything is rendered.
inline constexpr int kExportMaxSide = 65535;
inline constexpr long long kExportMaxPixels = 250'000'000;
bool export_size_allowed(int w, int h, std::pair<int, int> out);

// Plan 30 task 1 (R2): everything the export dialog decides that does not depend on the photo (a preset holds one, app.json's "export" is one; the
// watermark is not in it). The first values are the defaults.
enum class Collision { Ask, NewName, Overwrite, Skip };   // R6: the file is there already
enum class MetaInclude { All, CopyrightOnly, None };      // R9
struct ExportSettings {
    bool default_path = true;
    std::filesystem::path folder;          // default_path off; empty: the photo folder's parent
    bool subfolder_on = false;
    std::wstring subfolder;
    Collision collision = Collision::NewName;
    std::wstring tmpl = kDefaultTemplate;
    int seq_start = 1, seq_digits = 1;     // 0..kSeqStartMax, 1..kSeqDigitsMax
    bool ext_upper = false;
    ImageFormat format = ImageFormat::Jpeg;
    int bits = 8;                          // Tiff, Png: 8 | 16; Jpeg: 8 (file_bits)
    int quality = 95;                      // one of kJpegQualities
    ExportSpace space = ExportSpace::sRGB; // the requested one (file_space is the file's)
    ExportResize resize;
    bool keep_grain = true;
    MetaInclude include = MetaInclude::All;
    bool leave_gps = true, leave_serials = true;
    bool open_after = false;
    bool choose_later = false;             // plan 31 R3: the folder is asked when Export is pressed; folder and default_path are not used then
    bool background = false;               // plan 31 task 7: the app stays usable while the file or the run is made. app.json's alone, never a preset's
    friend bool operator==(const ExportSettings&, const ExportSettings&) = default;
};
// R4: default_export_dir(photo, es.format, true) when es.default_path, else es.folder (empty: default_export_dir(photo, es.format, false)); then
// / export_name(es.subfolder, {}) when es.subfolder_on and that is not empty (a name that cleans to nothing, ".." too, is no subfolder).
std::filesystem::path export_folder(const ExportSettings& es, const std::filesystem::path& photo);
// R5: export_folder / with_format(export_name(es.tmpl, t), es.format, es.ext_upper); t.seq is the caller's (seq_text).
std::filesystem::path export_path(const ExportSettings& es, const std::filesystem::path& photo, const NameTokens& t);
// A folder the export may write into, by its text alone: absolute, or a share path \\server\share[\...] (libstdc++ calls that relative). \\ and
// \\server name no share. Ask it for a file's parent_path(), not for the file: in \\server\a.jpg the file name would pass as the share.
bool full_path(const std::filesystem::path& folder);
struct CollisionTarget {
    std::filesystem::path path;
    bool replace = false;   // Overwrite of a file that is there
    bool skip = false;      // Skip of a file that is there: nothing to write
};
// R6: `wanted` as it is when no file is there (on disk, or `taken`: the names the same job has chosen already); else NewName -> free_name(wanted, taken)
// (app/free_name.cpp, the importer's rule; std::runtime_error past -9999). The disk compare ignores case (NTFS), `taken` is called as given: the caller folds the case of
// the names in its own `taken`.
// Overwrite -> wanted with replace, Skip -> wanted with skip. decided == Ask: std::invalid_argument (the window answers Ask before anything is posted).
CollisionTarget collision_target(const std::filesystem::path& wanted, Collision decided,
                                 const std::function<bool(const std::filesystem::path&)>& taken = {});
// R7: ProPhoto RGB only in a 16-bit TIFF or PNG (replaces the bool-tiff form of plan 10).
bool space_allowed(ExportSpace s, ImageFormat f, int bits);
ExportSpace file_space(const ExportSettings& es);   // es.space when allowed (file_bits), else sRGB
int file_bits(const ExportSettings& es);            // Jpeg: 8; else es.bits held to 8 | 16 (anything else: 8)

// Plan 16b (P16b-R14..R19): the watermark is a PNG laid over the finished picture, at the file's own size: an export tool, not a
// photo setting (no History step, not in the record). All the numbers are the export dialog's and live in app.json.
enum class WmPos { TopLeft, TopRight, BottomLeft, BottomRight, BottomCentre };
struct ExportWatermark {
    std::filesystem::path image;   // a PNG; empty: no watermark
    WmPos pos = WmPos::BottomRight;
    // R16: the distance from the anchored edges as a fraction of the file's width (x) and height (y); BottomCentre has no x
    // (centred); the top ones measure y from the top, the bottom ones from the bottom.
    double x = 0.02, y = 0.02;
    double size = 0;   // R17: the PNG's width over the file's short side; 0: not chosen (the PNG's own px)
    int opacity = 100;   // R18: 0..100 %
    bool on = true;      // plan 16b task 4: the dialog's check box; off keeps the file and the numbers but lays nothing (the image alone stays the "is there one" test)
    friend bool operator==(const ExportWatermark&, const ExportWatermark&) = default;
};
inline constexpr int kWatermarkMinPx = 16;      // R17
inline constexpr double kWatermarkSizeMax = 10;   // app.json: size ratio 0..10
struct PxRect {
    int x = 0, y = 0, w = 0, h = 0;
    friend bool operator==(const PxRect&, const PxRect&) = default;
};
// R17: the mark's size in px for a PNG of png px in a frame: width lround(size * short side) (size <= 0: the PNG's own width), at
// least kWatermarkMinPx and at most what keeps the mark inside the frame, the PNG's aspect kept (height >= 1).
PxSize watermark_px(double size, PxSize png, PxSize frame);
double watermark_size_ratio(int mark_w, PxSize frame);   // mark_w / short side: what the dialog stores after a resize drag
int ratio_to_px(double ratio, int extent);               // R16: lround(ratio * extent)
double px_to_ratio(int px, int extent);                  // px / extent (0 for extent <= 0)
// R15, R16: where a mark of `mark` px goes in the frame: the corner's distances from the stored ratios, BottomCentre centred
// (floor) with y from the bottom. May lie partly outside (the frame clips).
PxRect watermark_rect(const ExportWatermark& wm, PxSize mark, PxSize frame);
// R15: the nearest of the five places for a dropped rect: BottomCentre when its centre is within 5 % of the width of the
// middle and in the lower half, else the corner of the quadrant its centre is in.
WmPos nearest_position(const PxRect& dropped, PxSize frame);
// The centre snap while dragging (owner 2026-12-04): the guide line is the file's horizontal centre. nullopt: the dragged rect's centre is further
// from it than snap_px; else the x that centres the rect (floor, as BottomCentre's). Task 4 draws the guide and snaps the drag to this x.
inline int watermark_snap_px(PxSize frame) { return std::max(4, int(std::lround(0.01 * frame.w))); }   // 1 % of the width, at least 4 px
std::optional<int> centre_snap(const PxRect& dragged, PxSize frame, int snap_px);
// wm with the place and ratios a drop at `dropped` means (nearest_position; the distances from that place's edges).
ExportWatermark dropped_at(ExportWatermark wm, const PxRect& dropped, PxSize frame);

// Plan 30 task 4: what the export dialog hands back (replaces the plan 29 form: the rows are ExportSettings now).
struct ExportChoice {
    ExportSettings settings;                  // the rows (the requested colour space); app.json "export"
    ExportWatermark watermark;                // plan 16b task 3: the PNG over the finished picture; app.json "export_watermark"
    std::optional<bool> saved_on;             // fix round 1 (M2): the `on` to remember when this export's watermark.on differs (an unreadable PNG)
    std::optional<bool> default_path_kept;    // plan 29 task 3 M2: what app.json keeps for the check: the person's click or a preset, not the off after Choose...
    std::filesystem::path path;               // export_path of the photo, before the same-name rule
    Collision decided = Collision::NewName;   // settings.collision, or Ask's answer; never Ask
    std::filesystem::path later_folder;       // plan 31 R3: choose_later's folder, for this export alone (`settings` keeps the rows); else empty
};
// plan 17 task 6 fix (T6-R1): the export dialog's refusal: the path is the open photo itself or a photo the library knows (is_original). ask_export's predicate.
bool export_refused(const std::filesystem::path& p, const std::filesystem::path& photo,
                    const std::function<bool(const std::filesystem::path&)>& is_original);

inline constexpr int kJpegQualities[] = {100, 95, 90, 85, 80};   // the dialog's choices; 95 by default
// p with the format's extension (.jpg, .tif, .png; upper: .JPG .TIF .PNG): .jpg, .jpeg, .tif, .tiff or .png (any case) is replaced; none or any other
// (a dotted stem such as "a.v2"): appended.
std::filesystem::path with_format(const std::filesystem::path& p, ImageFormat f, bool upper);

// File > Export LUT... (plan 15 task 3, P15-R3): what the LUT window chooses. replace: the person chose to replace the file.
struct LutChoice {
    std::filesystem::path path;
    LutSpec spec;
    bool replace = false;
    friend bool operator==(const LutChoice&, const LutChoice&) = default;
};
// pictures / "OTARU" / "<film short>_<paper short>.cube": export_name(L"{film}_{paper}") of the settings' short stock names
// (name_tokens' own, so film None leaves one of them or "LUT" out).
std::filesystem::path default_lut_path(const std::filesystem::path& pictures, const RenderSettings& s);
// The .cube file's text: cube_text(lut, lut_comment(s, spec, gamut, the app's version)). s: the photo's settings.
std::string lut_file_text(const Lut& lut, const RenderSettings& s, const LutSpec& spec, OutputGamut gamut);

}  // namespace otaru::app
