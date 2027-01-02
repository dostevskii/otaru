#pragma once
#include "engine/colormath.hpp"
#include "engine/ndarray.hpp"
#include <filesystem>
#include <map>
#include <string>

namespace otaru {

struct ColourSpace { Vec2 whitepoint; Mat3 rgb_to_xyz, xyz_to_rgb; };
struct CmaxTable { NdArray l_grid, h_grid, table; };   // {64}, {720}, {64,720}
struct OutputSpaceTables {            // tables needed for one output colour space
    ColourSpace space;
    Mat3 out_to_out;                  // colour.matrix_RGB_to_RGB(name, name)
    CmaxTable cmax_oklch;             // cmax_oklch_<slug>_{l,h,table}.npy: _get_output_c_max_table('oklch', name) (28bf883)
    CmaxTable cmax_cam16;             // cmax_cam16ucs_<slug>_{l,h,table}.npy: ('cam16ucs', name), today's bytes (F4)
};
struct Baked {
    NdArray wavelengths;              // {81}
    NdArray cmfs;                     // {81,3}
    std::map<std::string, NdArray> illuminants;   // "D50","D55","D65","T","K75P","TH-KG3" -> {81}, mean-normalised to 1
    NdArray dichroic;                 // {81,3}
    NdArray locus_hull_xy;            // {1025,2}, closed: inscribed_locus_hull(D65, 5.0) (P10-R14)
    NdArray irradiance_xy_tc;         // {192,192,81}
    ColourSpace prophoto, aces;       // input colour spaces
    Mat3 cat02, cat16;
    Mat3 aces_to_prophoto;            // colour.matrix_RGB_to_RGB('ACES2065-1','ProPhoto RGB','CAT02')
    std::map<std::string, OutputSpaceTables> outputs;   // colour name -> tables
};

std::filesystem::path data_root();                                 // resource_dir() / "data"
// Reads data_root/"baked" (outputs from baked/outputs.json) and data_root/"spektrafilm".
Baked load_baked(const std::filesystem::path& data_root);

}  // namespace otaru
