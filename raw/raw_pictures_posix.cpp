// JPEG previews and thumbnails with libjpeg-turbo, their reduction, and the file read by position (macOS, Linux)
#include "raw/raw_pictures.hpp"

#include "raw/image_frame.hpp"
#include "raw/jpeg_read.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace otaru::raw {

// ---- the file --------------------------------------------------------------------------------------------------------------------

namespace {

struct FileSource : detail::ByteSource {
    int fd = -1;
    uint64_t n = 0;
    std::filesystem::path path;
    explicit FileSource(const std::filesystem::path& p) : path(p) {
        fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) fail(p, "cannot open file (error " + std::to_string(errno) + ")");
        struct stat st{};
        const char* bad = fstat(fd, &st) != 0 ? "read error" : !S_ISREG(st.st_mode) ? "not a file" : st.st_size == 0 ? "empty file" : nullptr;
        if (bad) close(fd), fail(p, bad);
        n = uint64_t(st.st_size);
    }
    ~FileSource() override { close(fd); }
    FileSource(const FileSource&) = delete;
    FileSource& operator=(const FileSource&) = delete;
    uint64_t size() const override { return n; }
    void read(uint64_t offset, size_t length, uint8_t* out) const override {
        detail::g_file_bytes_read += length;
        for (size_t done = 0; done < length;) {
            const ssize_t got = pread(fd, out + done, std::min<size_t>(length - done, 1u << 30), off_t(offset + done));
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) fail(path, "read error (the file changed or cannot be read)");
            done += size_t(got);
        }
    }
};

}  // namespace

std::unique_ptr<detail::ByteSource> open_source(const std::filesystem::path& file) { return std::make_unique<FileSource>(file); }

// ---- JPEG ------------------------------------------------------------------------------------------------------------------------

// libjpeg leaves by longjmp: fn holds nothing with a destructor
template <class F>
void JpegIn::guarded(F fn) {
    if (_setjmp(s_.back)) fail(file_, std::string(memory_ ? "preview decode failed: " : "JPEG: ") + s_.text);
    fn();
    if (s_.in && std::ferror(s_.in)) fail(file_, "read error (the file changed or cannot be read)");
}

JpegIn::JpegIn(const std::filesystem::path& file, const void* data, size_t n) : file_(file), memory_(data != nullptr) {
    s_.c.err = jpeg_std_error(&s_.errors);
    s_.c.client_data = &s_;
    s_.errors.error_exit = [](j_common_ptr c) {
        State& s = *static_cast<State*>(c->client_data);
        c->err->format_message(c, s.text);
        _longjmp(s.back, 1);
    };
    s_.errors.emit_message = [](j_common_ptr, int) {};   // a warning (data cut or damaged in the pixels) is not a refusal
    s_.progress.progress_monitor = [](j_common_ptr c) {   // a small file of thousands of scans would decode for hours
        if (reinterpret_cast<j_decompress_ptr>(c)->input_scan_number <= 500) return;
        State& s = *static_cast<State*>(c->client_data);
        std::strcpy(s.text, "too many scans");
        _longjmp(s.back, 1);
    };
    if (!data && !(s_.in = std::fopen(file.c_str(), "rb"))) fail(file, "cannot open file (error " + std::to_string(errno) + ")");
    guarded([&] {
        jpeg_create_decompress(&s_.c);
        s_.c.progress = &s_.progress;
        if (data) jpeg_mem_src(&s_.c, static_cast<const unsigned char*>(data), static_cast<unsigned long>(n));
        else jpeg_stdio_src(&s_.c, s_.in);
        jpeg_save_markers(&s_.c, JPEG_APP0 + 2, 0xFFFF);
        jpeg_read_header(&s_.c, TRUE);
    });
}

detail::ByteVec JpegIn::icc() {
    JOCTET* p = nullptr;
    unsigned n = 0;
    guarded([&] {
        if (!jpeg_read_icc_profile(&s_.c, &p, &n)) p = nullptr;
    });
    const std::unique_ptr<JOCTET, void (*)(void*)> own(p, std::free);
    return p ? detail::ByteVec(p, p + n) : detail::ByteVec();
}

void JpegIn::start(J_COLOR_SPACE space, int denom) {
    guarded([&] {
        s_.c.out_color_space = space;
        s_.c.scale_num = 1, s_.c.scale_denom = unsigned(denom);
        jpeg_start_decompress(&s_.c);
    });
    // next_row's callers hold rows of exactly this size. A lossless JPEG is never reduced (WIC refuses every one).
    const auto size = [&](uint32_t side) { return (side + unsigned(denom) - 1) / unsigned(denom); };
    if (s_.c.output_width != size(width()) || s_.c.output_height != size(height()) || s_.c.output_components != (space == JCS_RGB ? 3 : 4))
        fail(file_, "a JPEG of a kind that is not read");
}

void JpegIn::next_row(uint8_t* row) {
    guarded([&] { jpeg_read_scanlines(&s_.c, &row, 1); });
}

// ---- the reduction: Catmull-Rom, as wide as the step between the pixels it makes, so nothing aliases. The rows come one at a time and only
// those under the filter are held. -------------------------------------------------------------------------------------------------------

namespace {

struct Taps {
    int n = 0;                    // weights an output pixel
    std::vector<int> first;       // its first source pixel
    std::vector<float> weight;    // n each, the ones past an edge added to the edge pixel's
};
Taps taps_for(int from, int to) {
    const double step = double(from) / to, wide = std::max(step, 1.0);
    const int span = int(std::ceil(4 * wide)) + 1;
    Taps t;
    t.n = std::min(span, from);
    t.first.resize(size_t(to)), t.weight.assign(size_t(to) * size_t(t.n), 0.0f);
    std::vector<double> w(static_cast<size_t>(t.n));
    for (int i = 0; i < to; ++i) {
        const double centre = (i + 0.5) * step - 0.5;
        const int lo = int(std::floor(centre - 2 * wide)) + 1, first = std::clamp(lo, 0, from - t.n);
        std::fill(w.begin(), w.end(), 0.0);
        double sum = 0;
        for (int j = lo; j < lo + span; ++j) {
            const double x = std::abs(j - centre) / wide;
            const double v = x < 1 ? (1.5 * x - 2.5) * x * x + 1 : x < 2 ? ((-0.5 * x + 2.5) * x - 4) * x + 2 : 0;
            w[size_t(std::clamp(j, 0, from - 1) - first)] += v, sum += v;
        }
        t.first[size_t(i)] = first;
        for (int k = 0; k < t.n; ++k) t.weight[size_t(i) * size_t(t.n) + size_t(k)] = float(w[size_t(k)] / sum);
    }
    return t;
}

// next(row) writes the next of sh rows of sw BGRA pixels; dst gets th rows of tw
void reduce(int sw, int sh, const std::function<void(uint8_t*)>& next, int tw, int th, uint8_t* dst, size_t stride) {
    if (sw == tw && sh == th) {
        for (int y = 0; y < th; ++y) next(dst + size_t(y) * stride);
        return;
    }
    const Taps across = taps_for(sw, tw), down = taps_for(sh, th);
    const size_t line = size_t(tw) * 4;
    std::vector<uint8_t> row(size_t(sw) * 4);
    std::vector<float> held(line * size_t(down.n)), sum(line);
    int have = 0;   // source rows read
    for (int y = 0; y < th; ++y) {
        const int first = down.first[size_t(y)];
        for (; have < first + down.n; ++have) {
            next(row.data());
            float* out = &held[line * size_t(have % down.n)];
            for (int x = 0; x < tw; ++x, out += 4) {
                const uint8_t* s = &row[size_t(across.first[size_t(x)]) * 4];
                const float* w = &across.weight[size_t(x) * size_t(across.n)];
                float a[4] = {};
                for (int k = 0; k < across.n; ++k, s += 4)
                    for (int c = 0; c < 4; ++c) a[c] += w[k] * float(s[c]);
                std::memcpy(out, a, sizeof a);
            }
        }
        std::fill(sum.begin(), sum.end(), 0.5f);   // to the nearest code
        for (int k = 0; k < down.n; ++k) {
            const float w = down.weight[size_t(y) * size_t(down.n) + size_t(k)];
            const float* s = &held[line * size_t((first + k) % down.n)];
            for (size_t i = 0; i < line; ++i) sum[i] += w * s[i];
        }
        uint8_t* d = dst + size_t(y) * stride;
        for (size_t i = 0; i < line; ++i) d[i] = uint8_t(std::clamp(sum[i], 0.0f, 255.0f));
    }
}

}  // namespace

Preview decode_jpeg(const std::filesystem::path& file, const void* data, size_t n, int long_side, int max_side, const Cover* cover) {
    const std::string e = lower_ext(file);
    std::unique_ptr<JpegIn> jpeg;
    Frame frame;
    if (data || e == ".jpg" || e == ".jpeg") {
        jpeg = std::make_unique<JpegIn>(file, data, n);
        frame.width = jpeg->width(), frame.height = jpeg->height();
    } else {
        open_frame(file, frame);
    }
    const uint32_t w = frame.width, h = frame.height;
    if (uint64_t(w) * h > kMaxJpegPixels || (max_side > 0 && std::max(w, h) > uint32_t(max_side)))
        fail(file, std::string(data ? "JPEG" : "image") + " too large: " + std::to_string(w) + "x" + std::to_string(h));
    int tw = int(w), th = int(h);   // the size returned
    if (long_side > 0 && std::max(w, h) > uint32_t(long_side)) {
        const double r = double(long_side) / double(std::max(w, h));
        tw = std::max(1, int(std::lround(w * r)));
        th = std::max(1, int(std::lround(h * r)));
    }
    int sw = int(w), sh = int(h);   // the size decoded: a JPEG's smallest DCT step that is not below the target
    std::function<void(uint8_t*)> next;
    std::vector<uint8_t> rgb8;
    std::vector<uint16_t> rgb;
    if (jpeg) {
        int denom = 8;
        const auto size = [&](uint32_t side) { return int((side + uint32_t(denom) - 1) / uint32_t(denom)); };
        while (denom > 1 && (size(w) < tw || size(h) < th)) denom /= 2;
        sw = size(w), sh = size(h);
        jpeg->start(JCS_EXT_BGRA, denom);
        next = [&](uint8_t* row) { jpeg->next_row(row); };
    } else {
        frame_codes(file, frame, rgb8, rgb);
        next = [&, at = size_t(0)](uint8_t* row) mutable {
            for (const uint8_t* end = row + size_t(sw) * 4; row != end; row += 4, at += 3)
                for (size_t c = 0; c < 3; ++c) row[2 - c] = rgb.empty() ? rgb8[at + c] : uint8_t((rgb[at + c] * 255u + 32895u) >> 16), row[3] = 255;
        };
    }
    Preview p;
    p.jpeg_width = int(w);
    p.jpeg_height = int(h);
    const JpegPlace pl = cover ? jpeg_place(cover->frame_w, cover->frame_h, cover->left, cover->top, cover->w, cover->h, tw, th) : JpegPlace{};
    p.width = pl.w > 0 ? pl.w : tw;
    p.height = pl.w > 0 ? pl.h : th;
    p.bgra.resize(size_t(p.width) * size_t(p.height) * 4);
    reduce(sw, sh, next, tw, th, p.bgra.data() + (size_t(pl.y) * size_t(p.width) + size_t(pl.x)) * 4, size_t(p.width) * 4);
    if (pl.w > 0) fill_margins(p.bgra, pl, tw, th);
    return p;
}

std::vector<uint8_t> reduce_bgra(const std::filesystem::path&, int w, int h, const std::function<void(uint8_t* dst, size_t stride)>& fill,
                                 int tw, int th) {
    const size_t stride = size_t(w) * 4;
    std::vector<uint8_t> src(stride * size_t(h)), out(size_t(tw) * size_t(th) * 4);
    fill(src.data(), stride);
    reduce(w, h, [&, s = src.data()](uint8_t* row) mutable { std::memcpy(row, s, stride), s += stride; }, tw, th, out.data(), size_t(tw) * 4);
    return out;
}

ComApartment::ComApartment() = default;
ComApartment::~ComApartment() = default;

}  // namespace otaru::raw
