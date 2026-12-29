#include "app/border_screen.hpp"

#include <algorithm>
#include <utility>

#include "app/film_border.hpp"

namespace otaru::app {

display::FitInset border_inset(int px, int img_w, int img_h, const BorderSettings& b, const std::string& film) {
    if (b.style == "none" || img_w <= 0 || img_h <= 0) return px;
    const BorderMargins m = border_margins(img_w, img_h, b, film);
    return {px, double(m.x) / img_w, double(m.y) / img_h};
}

BorderRing border_ring(const BorderKey& k) {
    BorderRing out{k};
    const display::FitInset in = border_inset(k.inset, k.img_w, k.img_h, k.border, k.film);
    out.mx = in.mx, out.my = in.my;
    const display::CanvasRect at =
        display::image_rect(display::fit_view(k.img_w, k.img_h, k.canvas_w, k.canvas_h, in), k.img_w, k.img_h, k.canvas_w, k.canvas_h);
    if (k.border.style == "none" || at.w <= 0 || at.h <= 0) return out;
    // the strip lies along the longer side: a photo near square keeps its own turn when its place here is rounded the other way
    // (the ring covers the px the drawn opening leaves out)
    int pw = at.w, ph = at.h;
    if (k.img_h <= k.img_w) ph = std::min(ph, pw);
    else if (ph <= pw) pw = std::max(1, ph - 1);
    const BorderPicture p = draw_border(pw, ph, k.border, k.film);
    const int mx = (p.w - pw) / 2, my = (p.h - ph) / 2;
    // how far the border reaches into the photo (a rough edge, a rounded corner): the middle past that is empty
    int deep = 0;
    for (int y = 0; y < ph; ++y)
        for (int x = 0; x < pw; ++x)
            if (p.rgba[(size_t(y + my) * size_t(p.w) + size_t(x + mx)) * 4 + 3])
                deep = std::max(deep, 1 + std::min({x, pw - 1 - x, y, ph - 1 - y}));
    const int top = std::min(my + deep, (p.h + 1) / 2), bottom = std::min(my + deep, p.h - top);
    const int left = std::min(mx + deep, (p.w + 1) / 2), right = std::min(mx + deep, p.w - left), middle = p.h - top - bottom;
    const std::array<std::array<int, 4>, 4> boxes{
        {{0, 0, p.w, top}, {0, p.h - bottom, p.w, bottom}, {0, top, left, middle}, {p.w - right, top, right, middle}}};
    for (size_t i = 0; i < 4; ++i) {
        const auto [bx, by, w, h] = boxes[i];
        if (w <= 0 || h <= 0) continue;
        BorderRing::Piece& to = out.pieces[i];
        to = {at.x - mx + bx, at.y - my + by, w, h, std::vector<uint32_t>(size_t(w) * size_t(h))};
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const uint8_t* c = &p.rgba[(size_t(by + y) * size_t(p.w) + size_t(bx + x)) * 4];
                const auto mul = [a = uint32_t(c[3])](uint32_t v) { return (v * a + 127) / 255; };
                to.bgra[size_t(y) * size_t(w) + size_t(x)] = uint32_t(c[3]) << 24 | mul(c[0]) << 16 | mul(c[1]) << 8 | mul(c[2]);
            }
    }
    return out;
}

BorderWorker::BorderWorker(std::function<void(std::shared_ptr<const BorderRing>)> done) : done_(std::move(done)), thread_([this] { run(); }) {}

BorderWorker::~BorderWorker() {
    {
        const std::lock_guard lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void BorderWorker::want(const BorderKey& key) {
    {
        const std::lock_guard lk(mu_);
        next_ = key;
    }
    cv_.notify_all();
}

void BorderWorker::run() {
    std::unique_lock lk(mu_);
    for (;;) {
        cv_.wait(lk, [&] { return stop_ || next_; });
        if (stop_) return;
        const BorderKey key = std::move(*next_);
        next_.reset();
        lk.unlock();
        try {
            done_(std::make_shared<const BorderRing>(border_ring(key)));
        } catch (const std::exception&) {}   // no memory: the last ring stays
        lk.lock();
    }
}

}  // namespace otaru::app
