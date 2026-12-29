#pragma once
#include "engine/baked.hpp"
#include "engine/colormath.hpp"
#include "engine/ndarray.hpp"
#include "engine/settings.hpp"

namespace otaru {

// Per-film constants of filming.expose (research A.3 E1, A.4, A.5 "Input").
struct FilmingConstants {
    Vec2 xy_ref;          // spd_xy(film reference illuminant)
    Mat3 m_first;         // ProPhoto linear RGB -> XYZ, then CAT16 from the ProPhoto white to xy_ref
    NdArray tc_lut;       // {192,192,3}: window normalised on the reconstructed white, spectral sum, input gamut remap
    double film_gain;     // 2^film_exposure_ev
};
FilmingConstants precompute_filming(const Digested& d, const Baked& b);
// precompute_filming(d, b) of d's film, made once per process and film name (mutex; P11-R8: the pipelines and the app's
// metering share it). film_gain is not used (it is NaN here: it belongs to the settings). The returned reference lives
// until the process ends. The key is (film name, camera_filter) (P13-R4): it ignores b and the data dir d was digested from, so every
// caller must pass the process's one Baked (load_baked(data_root())) and data_dir() (the app's GPU thread, loader and
// UI do: RenderThread::baked()). Its statics go at exit: the threads that call it (the app's loader) end before main
// returns.
const FilmingConstants& shared_filming(const Digested& d, const Baked& b);

// xy chromaticity -> tc coordinates of the tc_lut (utils/spectral_upsampling.py:49-61), clamped to [0,1].
Vec2 tri2quad(Vec2 xy);
// Mitchell-Netravali bicubic lookup of a {L,L,C} LUT at tc (research D.3), CPU double: all C channels (the {n,n,81}
// spectra too). lookup_tc_lut is its first three for a {L,L,3} tc_lut; the GPU expose shader mirrors it.
std::vector<double> lookup_tc(const NdArray& lut, Vec2 tc);
Vec3 lookup_tc_lut(const NdArray& lut, Vec2 tc);

}  // namespace otaru
