#pragma once
// Plan 20 task 2 (P20-R3, P20-R5): a RAW's own lens profile, read during LibRaw's open. The file is untrusted input: a bad entry
// leaves that component out; the profile functions never throw and never stop the open (read_lens throws RawError only when the
// file cannot be opened, as read_info).
// Sony's reading and the DNG opcodes' model are ported from SpektraLab's LensProfileReader.swift (GPL-3.0).
#include "engine/lens.hpp"
#include "raw/raw_decode.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace otaru::raw {

struct LensTags {                         // the raw entries one LibRaw open captured (P20-R3)
    std::vector<int16_t> sony_dist, sony_vig, sony_ca;   // 0x7037, 0x7032, 0x7035 as written (count first)
    std::optional<int> sony_vig_set, sony_ca_set, sony_dist_set;   // 0x7031, 0x7034, 0x7036
    // plan 20b (P20b-R4..R6): the first of each, its type and count checked (a wrong one is not captured); a SRATIONAL with
    // denominator 0 is NaN
    std::vector<double> olympus_dist, olympus_ca;         // 0x2040150A (4 floats), 0x2040150C (6 floats): makernotes_cb
    std::vector<int> pana_dist;                           // 0x30119: 16 int16 in file order
    std::vector<double> fuji_dist, fuji_ca, fuji_vig;     // FujiIFD 0xF00B, 0xF00F, 0xF010 (SRATIONAL)
};
// nullptr: none, or not readable (never throws)
std::shared_ptr<const LensProfile> sony_profile(const LensTags& t);
std::shared_ptr<const LensProfile> dng_profile(std::span<const uint8_t> opcode_list3, int flip);
// plan 20b (P20b-R7): OpcodeList3's profile, and OpcodeList2's FixVignetteRadial when List 3 has none (gain at the source radius; used
// only when List 3 has no warp or the same centre). ignored gets "list N id M (Name)" for what the lists hold and OTARU does not apply:
// every GainMap, List 1's and 2's warps, and List 1's and 2's FixVignetteRadial not used.
std::shared_ptr<const LensProfile> dng_profile(std::span<const uint8_t> list1, std::span<const uint8_t> list2,
                                               std::span<const uint8_t> list3, int flip, bool& tangential,
                                               std::vector<std::string>& ignored);
struct CropRect { int left = 0, top = 0, width = 0, height = 0; };   // in the LibRaw frame's pixels; width 0: none
// plan 20b (P20b-R4): D = drs (1 + rs2 (dk2 + rs2 (dk4 + rs2 dk6))), rs2 = (r drs)^2; centre and radius from the camera crop (in a
// frame_w x frame_h stored frame, turned upright by flip), the frame's centre and radius 0 when there is none or it leaves the frame
std::optional<LensProfile> olympus_profile(const LensTags& t, CropRect crop, int frame_w, int frame_h, int flip);
// plan 20b (P20b-R5): only when v[7] & 0xF == 1; Ru = Rd + a Rd^3 + b Rd^5 + c Rd^7 solved for Rd, D = Rd / Ru
std::optional<LensProfile> panasonic_profile(const LensTags& t, int flip);
// plan 20b (P20b-R6): the 19/29/19 and 23/31/23 layouts; knots (source radii, times 1.25 for CropMode 2 or 4), D = 1 + v / 100,
// vignetting gain 100 / v at the source radius
std::optional<LensProfile> fuji_profile(const LensTags& t, int crop_mode, int flip);
struct LensFileInfo {
    std::shared_ptr<const LensProfile> profile;
    LensTags tags;
    bool tangential = false;
    std::vector<std::string> ignored;   // "list 2 id 9 (GainMap)" ...: present in the file, not applied (P20b-R7)
};
LensFileInfo read_lens(const std::filesystem::path& file);   // the CLI's: one LibRaw open, no decode; RawError when the open fails

// Plan 22d, the loader's read: read_preview's picture put on the frame it covers (F1, a Sony or Panasonic RAW only: jpeg_place, a picture of the frame's shape, its
// margins filled by fill_margins; flip = the RAW's) and, from the same LibRaw open, the file's own lens (F2: lens's profile and tags, as
// read_lens; ignored not filled). An image file: read_preview's, lens empty.
Preview read_preview_placed(const std::filesystem::path& file, LensFileInfo& lens);
// F2: the camera did not correct its JPEG's distortion: a Sony profile with distortion and 0x7036 = 0 (the camera's setting Off). Anything
// else (17, 1, absent, another make) is taken as corrected, as before.
bool jpeg_uncorrected(const LensFileInfo& f);

// Tests only (plan 20 task 2 review): exif_cb's lens branch on one entry (id, TIFF type, count len, byte order ord 0x4949 or 0x4D4D),
// its value bytes read from a LibRaw datastream over `stream` (shorter than len * 2: a short read).
void lens_cb_for_test(LensTags& t, uint16_t id, int type, int len, unsigned int ord, std::span<const uint8_t> stream);
// Tests only (plan 20b): one entry as exif_cb (makernote false: tag as LibRaw gives it, e.g. 0x30119 or 0xF00B | 2 << 20) or makernotes_cb
// (makernote true: e.g. 0x2040150A) would take it
void lens_tag_for_test(LensTags& t, int tag, int type, int len, unsigned int ord, std::span<const uint8_t> stream, bool makernote);

// Tests only: sony_profile with the knot offset and the two verified flags given (what Task 3 Step 4 may change).
std::shared_ptr<const LensProfile> sony_profile_for_test(const LensTags& t, double knot_offset, bool ca, bool vignetting);
// dng_profile, and whether the WarpRectilinear read has a tangential term (|kt0| or |kt1| > 1e-4: dropped, as SpektraLab and darktable)
std::shared_ptr<const LensProfile> dng_profile(std::span<const uint8_t> opcode_list3, int flip, bool& tangential);
// The upright frame's share of a share (cx, cy) of the stored frame, by LibRaw flip (as upright(Preview) turns pixels)
Vec2 upright_share(Vec2 stored, int flip);

}  // namespace otaru::raw
