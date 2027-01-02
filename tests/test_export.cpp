// write_jpeg8 / write_tiff16 / icc_srgb_v2 / export_icc: ICC bytes (per export colour space), EXIF whitelist read back
// through WIC, pixel rounding, no overwrite, no ProPhoto RGB JPEG. Plan 24 task 6 (GPU): the masks on the export path (namespace masks).
// argv[1] (optional): output folder; the JPEG and TIFF written here are read again by tools/oracle/icc_check.py.
#define _WIN32_WINNT 0x0A00   // BCryptHash (CNG one-shot hash) needs Windows 10 headers
#include "check.hpp"
#include "scene.hpp"
#include "engine/baked.hpp"
#include "engine/code_value.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/lens.hpp"
#include "engine/mask.hpp"
#include "engine/mask_planes.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "export/icc.hpp"
#include "export/image_writer.hpp"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <wincodec.h>
#else
#include "picture_mac.hpp"
#include <CommonCrypto/CommonDigest.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using otaru::raw::ExifTag;
using otaru::raw::ExifTags;

static std::string sha256_hex(const std::vector<uint8_t>& data) {
    uint8_t digest[32] = {};
#ifdef _WIN32
    CHECK(BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, PUCHAR(data.data()), ULONG(data.size()), digest, 32)));
#else
    CC_SHA256(data.data(), CC_LONG(data.size()), digest);
#endif
    static const char* hex = "0123456789ABCDEF";
    std::string s;
    for (uint8_t b : digest) s += hex[b >> 4], s += hex[b & 15];
    return s;
}

static std::vector<uint8_t> read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// ---- synthetic EXIF tags (little-endian unless noted)
static void put(std::vector<uint8_t>& v, uint64_t x, int bytes, bool le) {
    for (int i = 0; i < bytes; ++i) v.push_back(uint8_t(x >> (8 * (le ? i : bytes - 1 - i))));
}
static ExifTag ascii(bool ifd0, uint16_t id, const std::string& s) {
    ExifTag t;
    t.ifd0 = ifd0, t.id = id, t.type = 2, t.count = uint32_t(s.size() + 1);
    t.raw.assign(s.begin(), s.end());
    t.raw.push_back(0);
    return t;
}
static ExifTag rationals(uint16_t id, std::vector<std::pair<uint32_t, uint32_t>> v, bool le) {
    ExifTag t;
    t.ifd0 = false, t.id = id, t.type = 5, t.count = uint32_t(v.size()), t.little_endian = le;
    for (auto [n, d] : v) put(t.raw, n, 4, le), put(t.raw, d, 4, le);
    return t;
}
static ExifTag long_tag(bool ifd0, uint16_t id, uint32_t v) {
    ExifTag t;
    t.ifd0 = ifd0, t.id = id, t.type = 4, t.count = 1;
    put(t.raw, v, 4, true);
    return t;
}
static ExifTags synthetic_exif() {
    return {ascii(true, 0x010F, "TESTMAKE"),
            ascii(true, 0x0110, "TESTMODEL"),
            ascii(false, 0x9003, "2026:11:14 10:20:30"),
            rationals(0x829A, {{1, 60}}, true),
            rationals(0xA432, {{24, 1}, {70, 1}, {28, 10}, {28, 10}}, true),
            rationals(0x920A, {{50, 1}}, false),    // big-endian file: values must still come out right
            // the privacy list: the exporter must drop these even though the caller passes them
            ascii(true, 0x013B, "SOME ARTIST"),
            ascii(true, 0x8298, "(c) SOME OWNER"),
            long_tag(true, 0x8825, 1234),           // GPSInfo IFD pointer
            ascii(false, 0xA431, "BODYSERIAL123"),
            ascii(false, 0xA435, "LENSSERIAL456"),
            ascii(false, 0xA420, "UNIQUEID0123456789"),
            ascii(false, 0xA430, "CAMERA OWNER"),
            ascii(false, 0x927C, "MAKERNOTEBYTES")};
}

// ---- WIC read-back
#ifdef _WIN32
template <class T>
struct Rel {
    T* p = nullptr;
    ~Rel() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() { return p; }
};

struct Pv {
    PROPVARIANT v;
    Pv() { PropVariantInit(&v); }
    ~Pv() { PropVariantClear(&v); }
};

struct Opened {
    Rel<IWICImagingFactory> f;
    Rel<IWICBitmapDecoder> dec;
    Rel<IWICBitmapFrameDecode> fr;
    UINT w = 0, h = 0;
    GUID fmt{};
    bool jpeg = false;
};
static void open(Opened& o, const fs::path& p, bool jpeg) {
    o.jpeg = jpeg;
    CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&o.f))));
    CHECK(SUCCEEDED(o.f->CreateDecoderFromFilename(p.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &o.dec)));
    CHECK(SUCCEEDED(o.dec->GetFrame(0, &o.fr)));
    CHECK(SUCCEEDED(o.fr->GetSize(&o.w, &o.h)));
    CHECK(SUCCEEDED(o.fr->GetPixelFormat(&o.fmt)));
}

static bool meta(Opened& o, bool ifd0, unsigned id, Pv& pv) {
    Rel<IWICMetadataQueryReader> r;
    if (FAILED(o.fr->GetMetadataQueryReader(&r))) return false;
    wchar_t name[96];
    swprintf(name, 96, L"%ls%ls/{ushort=%u}", o.jpeg ? L"/app1/ifd" : L"/ifd", ifd0 ? L"" : L"/exif", id);
    return SUCCEEDED(r->GetMetadataByName(name, &pv.v));
}
static std::string str_tag(Opened& o, bool ifd0, unsigned id) {
    Pv pv;
    if (!meta(o, ifd0, id, pv) || pv.v.vt != VT_LPSTR) return "<missing>";
    return pv.v.pszVal;
}
// RATIONAL entries as "num/den" strings
static std::vector<std::string> rat_tag(Opened& o, unsigned id) {
    Pv pv;
    std::vector<std::string> out;
    if (!meta(o, false, id, pv)) return {"<missing>"};
    auto one = [&](ULARGE_INTEGER u) { out.push_back(std::to_string(u.LowPart) + "/" + std::to_string(u.HighPart)); };
    if (pv.v.vt == VT_UI8) one(pv.v.uhVal);
    else if (pv.v.vt == (VT_VECTOR | VT_UI8)) for (ULONG i = 0; i < pv.v.cauh.cElems; ++i) one(pv.v.cauh.pElems[i]);
    else out.push_back("<bad vt " + std::to_string(pv.v.vt) + ">");
    return out;
}
static long long int_tag(Opened& o, bool ifd0, unsigned id) {
    Pv pv;
    if (!meta(o, ifd0, id, pv)) return -1;
    if (pv.v.vt == VT_UI2) return pv.v.uiVal;
    if (pv.v.vt == VT_UI4) return pv.v.ulVal;
    return -2;
}
#else   // the tags through wic::read_text (image_read_posix.cpp), the codes through ImageIO
struct Pv {
    std::string text;
};
struct Opened {
    fs::path file;
    picture::Codes codes;
    int w = 0, h = 0;
    bool jpeg = false;
};
static void open(Opened& o, const fs::path& p, bool jpeg) {
    o.file = p, o.jpeg = jpeg, o.codes = picture::read(p), o.w = o.codes.w, o.h = o.codes.h;
}
static bool meta(Opened& o, bool ifd0, unsigned id, Pv& pv) {
    const auto t = otaru::wic::read_text(o.file, std::wstring(o.jpeg ? L"/app1/ifd" : L"/ifd") + (ifd0 ? L"" : L"/exif") + L"/{ushort=" + std::to_wstring(id) + L"}");
    if (t) pv.text = fs::path(*t).string();
    return t.has_value();
}
static std::string str_tag(Opened& o, bool ifd0, unsigned id) {
    Pv pv;
    return meta(o, ifd0, id, pv) ? pv.text : "<missing>";
}
static std::vector<std::string> rat_tag(Opened& o, unsigned id) {   // "n/d,n/d"
    std::vector<std::string> out(1);
    for (char c : str_tag(o, false, id))
        if (c == ',') out.emplace_back();
        else out.back() += c;
    return out;
}
static long long int_tag(Opened& o, bool ifd0, unsigned id) {
    Pv pv;
    return meta(o, ifd0, id, pv) ? std::stoll(pv.text) : -1;
}
#endif

static void check_file(const fs::path& p, bool jpeg, int w, int h, const std::vector<uint8_t>& icc, const std::vector<float>& rgb) {
    Opened o;
    open(o, p, jpeg);
    CHECK_EQ(int(o.w), w);
    CHECK_EQ(int(o.h), h);
#ifdef _WIN32
    CHECK(IsEqualGUID(o.fmt, jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat48bppRGB));

    UINT n = 0;
    CHECK(SUCCEEDED(o.fr->GetColorContexts(0, nullptr, &n)));
    CHECK_EQ(int(n), 1);
    if (n == 1) {
        Rel<IWICColorContext> cc;
        CHECK(SUCCEEDED(o.f->CreateColorContext(&cc)));
        IWICColorContext* list[1] = {cc.p};
        UINT got = 0;
        CHECK(SUCCEEDED(o.fr->GetColorContexts(1, list, &got)));
        UINT len = 0;
        CHECK(SUCCEEDED(cc->GetProfileBytes(0, nullptr, &len)));
        std::vector<uint8_t> bytes(len);
        CHECK(SUCCEEDED(cc->GetProfileBytes(len, bytes.data(), &len)));
        CHECK(bytes == icc);
    }
#else
    CHECK_EQ(o.codes.bits, jpeg ? 8 : 16);
    CHECK(otaru::wic::read_icc(p) == icc);
#endif

    CHECK_EQ(str_tag(o, true, 0x010F), std::string("TESTMAKE"));
    CHECK_EQ(str_tag(o, true, 0x0110), std::string("TESTMODEL"));
    CHECK_EQ(str_tag(o, false, 0x9003), std::string("2026:11:14 10:20:30"));
    CHECK(rat_tag(o, 0x829A) == std::vector<std::string>{"1/60"});
    CHECK(rat_tag(o, 0xA432) == (std::vector<std::string>{"24/1", "70/1", "28/10", "28/10"}));
    CHECK(rat_tag(o, 0x920A) == std::vector<std::string>{"50/1"});
    CHECK_EQ(int_tag(o, true, 0x0112), 1LL);
    CHECK_EQ(str_tag(o, true, 0x0131), std::string("OTARU"));
    CHECK_EQ(int_tag(o, false, 0xA002), (long long)w);
    CHECK_EQ(int_tag(o, false, 0xA003), (long long)h);
    const std::string dt = str_tag(o, true, 0x0132);
    CHECK(dt.size() == 19 && dt[4] == ':' && dt[10] == ' ');
    // privacy list: synthetic_exif() passes every one of these in; none may come out. Plan 30 task 2: Artist, Copyright and the two serial
    // numbers are written when the caller passes them (what to pass is export_meta's decision), so they are read back here and tested for
    // being absent in test_export_formats when not passed.
    for (unsigned id : {0xA420u, 0xA430u, 0x927Cu}) {
        Pv pv;
        CHECK(!meta(o, false, id, pv));
    }
    {
        Pv pv;
        CHECK(!meta(o, true, 0x8825u, pv));
    }
    CHECK_EQ(str_tag(o, true, 0x013B), std::string("SOME ARTIST"));
    CHECK_EQ(str_tag(o, true, 0x8298), std::string("(c) SOME OWNER"));
    CHECK_EQ(str_tag(o, false, 0xA431), std::string("BODYSERIAL123"));
    CHECK_EQ(str_tag(o, false, 0xA435), std::string("LENSSERIAL456"));

    if (!jpeg) {   // 48bpp RGB, exactly lround(clip(v) * 65535)
        std::vector<uint16_t> px(size_t(w) * h * 3);
#ifdef _WIN32
        CHECK(SUCCEEDED(o.fr->CopyPixels(nullptr, UINT(w) * 6, UINT(px.size() * 2), reinterpret_cast<BYTE*>(px.data()))));
#else
        CHECK_EQ(o.codes.px.size(), px.size() * 2);
        if (o.codes.px.size() == px.size() * 2) std::memcpy(px.data(), o.codes.px.data(), px.size() * 2);
#endif
        size_t bad = 0;
        for (size_t i = 0; i < px.size(); ++i) {
            const double v = rgb[i] > 0.0f ? std::min(double(rgb[i]), 1.0) : 0.0;   // NaN -> 0
            if (px[i] != uint16_t(std::lround(v * 65535.0))) ++bad;
        }
        CHECK_EQ(bad, size_t(0));
    }
}

// ---- Plan 24 task 6 (P24-R3, R6, R14, R16; Review Focus 2, 5): the masks on the export path, as the render thread composes them on the
// engine: one MaskPlanes shared by the full (export) and preview pipelines, set_masks_of with the photo's FULL upright size, the scene
// input. The render thread's own wiring is a gui test (Task 13, rule 14); these check the pieces it uses, on the GPU.
namespace masks {
using namespace otaru;

std::vector<float> render_out(Pipeline& p, const RenderSettings& s) {
    p.configure(s);
    p.render_gpu();
    std::vector<float> out(size_t(p.width()) * size_t(p.height()) * 3);
    p.read_output(out);
    return out;
}

std::vector<float> view_m(gpu::Context& ctx, const Pipeline& p, size_t n) {   // the last render's mask_view, n floats
    const gpu::Buffer* b = p.mask_view();
    CHECK(b != nullptr);
    if (!b) return std::vector<float>(n, -1.f);
    gpu::Buffer host(ctx, n * sizeof(float), gpu::Memory::Host);
    gpu::copy_buffer(ctx, const_cast<gpu::Buffer&>(*b), host, n * sizeof(float));
    std::vector<float> v(n);
    std::memcpy(v.data(), host.data(), n * sizeof(float));
    return v;
}

bool same_bits(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// mask 1: a radial, a soft brush (two strokes, feather 50 / 60) and a linear subtracted; a visible pointwise edit
Mask the_mask() {
    const auto stroke = [](Vec2 a, Vec2 b, int n, double r, double feather, double flow) {
        Stroke s;
        s.r = r, s.feather = feather, s.flow = flow;
        for (int i = 0; i < n; ++i) {
            const double t = double(i) / (n - 1);
            s.pts.push_back(pack_point({a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t + 0.05 * std::sin(t * 6.283185307179586)}));
        }
        return StrokeRef(std::move(s));
    };
    MaskPart radial, brush, linear;
    radial.id = 11, radial.kind = PartKind::radial, radial.centre = {0.55, 0.45}, radial.rx = 0.25, radial.ry = 0.15, radial.angle = -15,
    radial.feather = 0.6;
    brush.id = 12, brush.kind = PartKind::brush, brush.strokes = {stroke({0.15, 0.3}, {0.85, 0.45}, 30, 0.07, 50, 90),
                                                                  stroke({0.3, 0.75}, {0.7, 0.25}, 20, 0.05, 60, 70)};
    linear.id = 13, linear.kind = PartKind::linear, linear.join = Join::subtract, linear.a = {0.1, 0.9}, linear.b = {0.3, 0.6};
    Mask m;
    m.id = 1;
    m.edit.contrast = 30, m.edit.saturation = 40, m.edit.shadows = 20;
    m.parts = {radial, brush, linear};
    return m;
}

// export_masks: the original-size export and its preview share the planes (the preview stamps and bakes nothing) and their m agree:
// the export's m box-reduced to the preview's size, and the "keep grain size" export (render_reduced_grain) at that size, each against
// the preview's m, mean |d| <= 0.01 [estimate]. The masks change the exported picture, which is written as a JPEG.
void export_masks(gpu::Context& ctx, const Baked& baked, const fs::path& dir) {
    const int W = 1536, H = 1024;   // the photo's full upright size = the export's
    MaskPlanes planes(ctx);
    Pipeline full(ctx, baked), prev(ctx, baked);
    full.set_input(scene(W, H), W, H);
    prev.set_input_downscaled(full, 512);
    const int w = prev.width(), h = prev.height();
    RenderSettings s;
    s.masks = {the_mask()};
    full.set_mask_view(1);
    prev.set_mask_view(1);
    set_masks_of(full, &planes, s, W, H, false);
    const std::vector<float> out = render_out(full, s);
    const std::vector<float> mf = view_m(ctx, full, size_t(W) * H);
    const Counters c_full = planes.counters();
    set_masks_of(prev, &planes, s, W, H, false);   // the full upright size for the preview too (R3)
    render_out(prev, s);
    const std::vector<float> mp = view_m(ctx, prev, size_t(w) * h);
    const Counters c_prev = planes.counters();
    std::vector<float> reduced(size_t(w) * h * 3);
    full.configure(s);
    full.render_reduced_grain(w, h, reduced);
    const std::vector<float> mr = view_m(ctx, full, size_t(w) * h);
    const Counters c_red = planes.counters();
    double box = 0, red = 0, msum = 0;
    for (int v = 0; v < h; ++v)
        for (int u = 0; u < w; ++u) {
            const int x0 = u * W / w, x1 = (u + 1) * W / w, y0 = v * H / h, y1 = (v + 1) * H / h;
            double a = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) a += mf[size_t(y) * W + size_t(x)];
            a /= double(x1 - x0) * (y1 - y0);
            const size_t i = size_t(v) * size_t(w) + size_t(u);
            box += std::abs(a - mp[i]);
            red += std::abs(double(mr[i]) - mp[i]);
            msum += mp[i];
        }
    box /= double(w) * h, red /= double(w) * h;
    RenderSettings bare = s;
    bare.masks.clear();
    set_masks_of(full, &planes, bare, W, H, false);
    const std::vector<float> plain = render_out(full, bare);
    otaru::write_jpeg8(dir / "export_masks.jpg", out, W, H, 95, ExifTags{});
    const auto plane = MaskPlanes::plane_size(W, H);
    std::printf("export_masks: %dx%d export m boxed to %dx%d vs the preview: mean |d| %.4g; reduced-grain export m vs the preview %.4g "
                "(mean m %.3f); planes after the export %zu B (one %dx%d plane %zu B), dabs %llu, rebakes %llu; after the preview %zu B, "
                "dabs %llu, rebakes %llu; after the reduced export %zu B, dabs %llu; the masks change the export %d\n",
                W, H, w, h, box, red, msum / (double(w) * h), c_full.plane_bytes, plane[0], plane[1],
                size_t(plane[0]) * size_t(plane[1]) * sizeof(float), (unsigned long long)c_full.dabs_stamped,
                (unsigned long long)c_full.rebakes, c_prev.plane_bytes, (unsigned long long)c_prev.dabs_stamped,
                (unsigned long long)c_prev.rebakes, c_red.plane_bytes, (unsigned long long)c_red.dabs_stamped, int(!same_bits(out, plain)));
    CHECK(box <= 0.01 && red <= 0.01 && msum > 0);
    CHECK(c_full.plane_bytes == size_t(plane[0]) * size_t(plane[1]) * sizeof(float) && c_full.dabs_stamped > 0);
    CHECK(c_prev.plane_bytes == c_full.plane_bytes && c_prev.dabs_stamped == c_full.dabs_stamped && c_prev.rebakes == c_full.rebakes);
    CHECK(c_red.plane_bytes == c_full.plane_bytes && c_red.dabs_stamped == c_full.dabs_stamped && c_red.rebakes == c_full.rebakes);
    CHECK(!same_bits(out, plain));
    CHECK(fs::exists(dir / "export_masks.jpg"));
}

// export_no_mask (R16): settings without masks export today's bytes: a pipeline never given masks against one that rendered masks
// first and then the settings without them through set_masks_of (the render thread's path); the floats and the JPEG bytes equal.
void export_no_mask(gpu::Context& ctx, const Baked& baked, const fs::path& dir) {
    const int W = 300, H = 200;
    const std::vector<float> in = scene(W, H);
    RenderSettings s;
    Pipeline today(ctx, baked);
    today.set_input(in, W, H);
    const std::vector<float> a = render_out(today, s);
    MaskPlanes planes(ctx);
    Pipeline p(ctx, baked);
    p.set_input(in, W, H);
    RenderSettings sm = s;
    sm.masks = {the_mask()};
    set_masks_of(p, &planes, sm, W, H, false);
    const std::vector<float> with = render_out(p, sm);
    set_masks_of(p, &planes, s, W, H, false);
    const std::vector<float> b = render_out(p, s);
    otaru::write_jpeg8(dir / "no_mask_today.jpg", a, W, H, 95, ExifTags{});
    otaru::write_jpeg8(dir / "no_mask_now.jpg", b, W, H, 95, ExifTags{});
    const bool bytes = read_file(dir / "no_mask_today.jpg") == read_file(dir / "no_mask_now.jpg");
    std::printf("export_no_mask: floats same %d, JPEG bytes same %d (%zu B), the mask render differed %d\n", int(same_bits(a, b)), int(bytes),
                size_t(fs::file_size(dir / "no_mask_now.jpg")), int(!same_bits(a, with)));
    CHECK(same_bits(a, b) && bytes && !same_bits(a, with));
}

// lens_toggle_app (Review Focus 5, R14, controller ruling 2): the lens is in the input (RenderThread::load_inputs: the map through
// lens_geometry_fill when it acts, else the plain upload); the masks keep the photo's upright size and frame. The Manual tab (no profile)
// on, off, on: m the same (so the same in S), no plane stamped or baked again, the output on again = the first, bit for bit, and the lens
// moved the picture.
void lens_toggle_app(gpu::Context& ctx, const Baked& baked) {
    const int W = 300, H = 200;
    const std::vector<float> img = scene(W, H);   // the decoded photo, upright
    MaskPlanes planes(ctx);
    Pipeline p(ctx, baked);
    RenderSettings s;
    s.masks = {the_mask()};
    p.set_mask_view(1);
    std::vector<std::vector<float>> outs, ms;
    std::vector<Counters> cs;
    bool maps = true;
    for (const bool on : {true, false, true}) {
        s.lens.manual_distortion = on ? 40 : 0;
        const std::optional<LensMap> map = lens_map(nullptr, s.lens, W, H);
        maps = maps && map.has_value() == on;
        if (map)
            p.set_input_fill(W, H, std::nullopt, [&](size_t first, size_t count, float* out) {
                lens_geometry_fill(Samples<float>{img}, W, H, &*map, Geometry{}, Transform{}, first, count, out);
            });
        else
            p.set_input(img, W, H);
        set_masks_of(p, &planes, s, W, H, false);
        outs.push_back(render_out(p, s));
        ms.push_back(view_m(ctx, p, size_t(W) * H));
        cs.push_back(planes.counters());
    }
    std::printf("lens_toggle_app: maps %d, m same off %d on again %d, dabs %llu %llu %llu, rebakes %llu %llu %llu, on again = first %d, "
                "lens moved the picture %d\n",
                int(maps), int(same_bits(ms[0], ms[1])), int(same_bits(ms[0], ms[2])), (unsigned long long)cs[0].dabs_stamped,
                (unsigned long long)cs[1].dabs_stamped, (unsigned long long)cs[2].dabs_stamped, (unsigned long long)cs[0].rebakes,
                (unsigned long long)cs[1].rebakes, (unsigned long long)cs[2].rebakes, int(same_bits(outs[0], outs[2])),
                int(!same_bits(outs[0], outs[1])));
    CHECK(maps && same_bits(ms[0], ms[1]) && same_bits(ms[0], ms[2]));
    CHECK(cs[1].dabs_stamped == cs[0].dabs_stamped && cs[2].dabs_stamped == cs[0].dabs_stamped && cs[2].rebakes == cs[0].rebakes);
    CHECK(same_bits(outs[0], outs[2]) && !same_bits(outs[0], outs[1]));
}

void run(const fs::path& dir) {
    try {
        gpu::Context ctx(true);
        const Baked baked = load_baked(data_root());
        export_masks(ctx, baked, dir);
        export_no_mask(ctx, baked, dir);
        lens_toggle_app(ctx, baked);
        std::printf("masks: validation errors %u\n", ctx.validation_errors());
        CHECK(ctx.validation_errors() == 0);
    } catch (const std::exception& e) {
        std::cerr << "masks threw: " << e.what() << "\n";
        CHECK(false);
    }
}

}  // namespace masks

int main(int argc, char** argv) {
#ifdef _WIN32
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
#endif

    const auto icc = otaru::icc_srgb_v2();
    CHECK_EQ(icc.size(), size_t(2524));
    CHECK_EQ(sha256_hex(icc), std::string("5C81785722EBF303C83EBFBC9C2BE23A0B9CACF76D11B67E7F5BF206528C30EB"));
    CHECK(icc == otaru::icc_srgb_v2());

    const fs::path dir = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / u8"otaru export 한글";
    fs::remove_all(dir);
    fs::create_directories(dir);

    const int w = 61, h = 37;
    std::vector<float> rgb(size_t(w) * h * 3);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    for (float& v : rgb) v = u(rng);
    rgb[0] = 0.0f, rgb[1] = 1.0f, rgb[2] = 0.5f;
    rgb[3] = -0.25f, rgb[4] = 1.75f, rgb[5] = std::nanf("");   // clipped and NaN -> 0
    const ExifTags exif = synthetic_exif();

    const fs::path jpg = dir / u8"export_test.jpg", tif = dir / u8"export_test.tif";
    otaru::write_jpeg8(jpg, rgb, w, h, 95, exif);
    otaru::write_tiff16(tif, rgb, w, h, exif);
    check_file(jpg, true, w, h, icc, rgb);
    check_file(tif, false, w, h, icc, rgb);
    std::ofstream(dir / "otaru-srgb.icc", std::ios::binary).write(reinterpret_cast<const char*>(icc.data()), std::streamsize(icc.size()));

    // quality changes the file
    otaru::write_jpeg8(dir / "q50.jpg", rgb, w, h, 50, exif);
    otaru::write_jpeg8(dir / "q100.jpg", rgb, w, h, 100, exif);
    CHECK(fs::file_size(dir / "q50.jpg") < fs::file_size(dir / "q100.jpg"));

    // an existing file is never overwritten, never touched, and no temp file stays behind
    for (const fs::path& p : {jpg, tif}) {
        const auto before = read_file(p);
        bool threw = false;
        try {
            if (p == jpg) otaru::write_jpeg8(p, rgb, w, h, 80, ExifTags{});
            else otaru::write_tiff16(p, rgb, w, h, ExifTags{});
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw);
        CHECK(read_file(p) == before);
        CHECK(!fs::exists(fs::path(p) += ".otaru-tmp"));
    }

    // The export colour spaces (P10-R24, controller ruling 2026-11-20 for ProPhoto): the profile embedded per space.
    const fs::path icc_dir = otaru::data_dir() / "icc";
    using otaru::ExportSpace;
    CHECK(otaru::export_icc(ExportSpace::sRGB, icc_dir) == otaru::icc_srgb_v2());
    CHECK(otaru::export_icc(ExportSpace::DisplayP3, icc_dir) == read_file(icc_dir / "saucecontrol" / "DisplayP3-v2-micro.icc"));
    CHECK(otaru::export_icc(ExportSpace::AdobeRGB, icc_dir) == read_file(icc_dir / "ellelstone" / "ClayRGB-elle-V2-g22.icc"));
    CHECK(otaru::export_icc(ExportSpace::ProPhotoRGB, icc_dir) == read_file(icc_dir / "saucecontrol" / "ProPhoto-v2-micro.icc"));
    {   // Rec.709 Gamma 2.4: sRGB's profile but for the name and the curve, which is the 2.4 power
        const std::vector<uint8_t> g24 = otaru::export_icc(ExportSpace::Rec709G24, icc_dir);
        const auto u32 = [](const std::vector<uint8_t>& b, size_t at) { return size_t(b[at]) << 24 | size_t(b[at + 1]) << 16 | size_t(b[at + 2]) << 8 | b[at + 3]; };
        const auto tag = [&](const std::vector<uint8_t>& b, const char* name) {
            for (size_t i = 0; i < u32(b, 128); ++i)
                if (std::equal(name, name + 4, b.begin() + ptrdiff_t(132 + 12 * i))) {
                    const auto from = b.begin() + ptrdiff_t(u32(b, 136 + 12 * i));
                    return std::vector<uint8_t>(from, from + ptrdiff_t(u32(b, 140 + 12 * i)));
                }
            return std::vector<uint8_t>{};
        };
        for (const char* t : {"wtpt", "rXYZ", "gXYZ", "bXYZ"}) CHECK(!tag(g24, t).empty() && tag(g24, t) == tag(icc, t));
        const std::vector<uint8_t> curve = tag(g24, "rTRC");
        CHECK(u32(g24, 0) == g24.size() && curve.size() == 12 + 2 * 1024 && tag(g24, "gTRC") == curve && tag(g24, "bTRC") == curve);
        for (size_t i = 0; i < 1024 && curve.size() == 12 + 2 * 1024; ++i)
            CHECK(std::abs((curve[12 + 2 * i] << 8 | curve[13 + 2 * i]) - 65535 * std::pow(double(i) / 1023, 2.4)) <= 0.5001);
    }
    for (const auto s : {ExportSpace::DisplayP3, ExportSpace::AdobeRGB, ExportSpace::ProPhotoRGB}) {
        CHECK(otaru::export_icc(s, icc_dir).size() > 128);   // the files are there, not empty
        bool unreadable = false;
        try {
            otaru::export_icc(s, dir / "no icc here");
        } catch (const std::runtime_error&) {
            unreadable = true;
        }
        CHECK(unreadable);
    }
    // Written into the files: a Display P3 TIFF and an Adobe RGB JPEG read back as above (pixels, tags, profile).
    otaru::write_tiff16(dir / "p3.tif", rgb, w, h, exif, ExportSpace::DisplayP3, icc_dir);
    check_file(dir / "p3.tif", false, w, h, otaru::export_icc(ExportSpace::DisplayP3, icc_dir), rgb);
    otaru::write_jpeg8(dir / "adobergb.jpg", rgb, w, h, 95, exif, ExportSpace::AdobeRGB, icc_dir);
    check_file(dir / "adobergb.jpg", true, w, h, otaru::export_icc(ExportSpace::AdobeRGB, icc_dir), rgb);
    // NaN pixels (an Adobe RGB render's encoding of negative light, colour's gamma_function "Indeterminate") are
    // written as 0 by both writers (clip01, ruling 2026-11-20): an all-NaN Adobe RGB TIFF 16 and JPEG 8 read back as 0.
    {
        const int nw = 16, nh = 8;
        const std::vector<float> nan_px(size_t(nw) * nh * 3, std::nanf(""));
        otaru::write_tiff16(dir / "nan.tif", nan_px, nw, nh, ExifTags{}, ExportSpace::AdobeRGB, icc_dir);
        otaru::write_jpeg8(dir / "nan.jpg", nan_px, nw, nh, 100, ExifTags{}, ExportSpace::AdobeRGB, icc_dir);
        for (const bool jpeg : {false, true}) {
            Opened o;
            open(o, dir / (jpeg ? "nan.jpg" : "nan.tif"), jpeg);
            std::vector<uint8_t> px(size_t(nw) * nh * (jpeg ? 3 : 6), 0xFF);
#ifdef _WIN32
            CHECK(SUCCEEDED(o.fr->CopyPixels(nullptr, UINT(nw) * (jpeg ? 3 : 6), UINT(px.size()), px.data())));
#else
            CHECK_EQ(o.codes.px.size(), px.size());
            px = o.codes.px;
#endif
            CHECK(std::all_of(px.begin(), px.end(), [](uint8_t b) { return b == 0; }));
        }
    }
    // ProPhoto RGB is 16-bit only: a JPEG is refused before anything is written
    bool prophoto_jpeg = false;
    try {
        otaru::write_jpeg8(dir / "prophoto.jpg", rgb, w, h, 95, exif, ExportSpace::ProPhotoRGB, icc_dir);
    } catch (const std::invalid_argument&) {
        prophoto_jpeg = true;
    }
    CHECK(prophoto_jpeg);
    CHECK(!fs::exists(dir / "prophoto.jpg") && !fs::exists(dir / "prophoto.jpg.otaru-tmp"));

    // wrong buffer size
    bool threw = false;
    try {
        otaru::write_jpeg8(dir / "bad.jpg", std::span<const float>(rgb).first(10), w, h, 95, exif);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(!fs::exists(dir / "bad.jpg"));

    masks::run(dir);   // plan 24 task 6 (GPU)

#ifdef _WIN32
    CoUninitialize();
#endif
    return check_result();
}
