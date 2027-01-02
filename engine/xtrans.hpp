#pragma once
// LibRaw's X-Trans demosaic (third_party/libraw-otaru/xtrans_demosaic.cpp, three passes) on the graphics card, the same bits (plan 37 task 4)
#include <cstdint>

namespace otaru {

// What the demosaic knows when its tiles start: its own tables, and `image` with the green limits set
struct XtransJob {
    uint16_t (*image)[4];
    int width, height;
    int sgrow, sgcol;       // where the lone green pixels are
    int bands, columns;     // of tiles
    int most;               // tiles in one wave at most
    const short* hex;       // [3][3][2][8]
    const char* pattern;    // [6][6]
    const float* xyz_cam;   // [3][4]
    const float* cbrt;      // [65536]
};

// True: image holds what the tiles would have made. False: image is untouched and the CPU does it (no card of its own, too little memory
// free on it, or a failure). Any thread; one photo at a time is on the card.
bool xtrans_on_card(const XtransJob& job) noexcept;

// What xtrans_demosaic.cpp asks first; null: the CPU does it (LibRaw alone, and tests)
inline bool (*xtrans_card)(const XtransJob&) noexcept = nullptr;

}  // namespace otaru
