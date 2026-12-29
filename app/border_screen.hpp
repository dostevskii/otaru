#pragma once
// The film border on screen (plan 35, the Fit view): the margins the photo's place needs and the border drawn at the canvas's
// size, its opening not kept. Drawing it takes too long for the UI thread, which hands BorderWorker the wish.
#include <array>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "display/canvas.hpp"
#include "engine/film_marks.hpp"

namespace otaru::app {

// px on every side and the border's margins as shares of the photo's sides (0 with style none), for display::fit_view
display::FitInset border_inset(int px, int img_w, int img_h, const BorderSettings& b, const std::string& film);

// What a drawn border depends on, and nothing else (a slider of the picture leaves it alone)
struct BorderKey {
    BorderSettings border;
    std::string film;
    int img_w = 0, img_h = 0, canvas_w = 0, canvas_h = 0, inset = 0;
    friend bool operator==(const BorderKey&, const BorderKey&) = default;
};
struct BorderRing {
    BorderKey key;
    double mx = 0, my = 0;   // border_inset's shares
    struct Piece {
        int x = 0, y = 0, w = 0, h = 0;   // canvas device px
        std::vector<uint32_t> bgra;       // premultiplied B,G,R,A, sRGB
    };
    std::array<Piece, 4> pieces;   // top, bottom, left, right: what is not the empty middle
};
BorderRing border_ring(const BorderKey& key);

// One thread that draws the ring asked for last; done is called on it.
class BorderWorker {
public:
    explicit BorderWorker(std::function<void(std::shared_ptr<const BorderRing>)> done);
    ~BorderWorker();   // after a ring under way
    void want(const BorderKey& key);

private:
    void run();
    std::function<void(std::shared_ptr<const BorderRing>)> done_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::optional<BorderKey> next_;
    bool stop_ = false;
    std::thread thread_;   // last: it reads the members above
};

}  // namespace otaru::app
