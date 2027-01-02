#include "app/platform.hpp"

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

#include <fcntl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

#include "app/files.hpp"
#include "app/library.hpp"   // crc32c
#include "export/icc.hpp"
#include "raw/image_decode.hpp"

namespace otaru::app {

namespace {

constexpr double kMiB = 1024.0 * 1024.0;

NSView* view_of(uintptr_t native_window) { return (__bridge NSView*)reinterpret_cast<void*>(native_window); }

NSString* text_of(const std::filesystem::path& p) { return [NSString stringWithUTF8String:p.c_str()]; }

task_vm_info_data_t vm_info(bool& ok) {
    task_vm_info_data_t v{};
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    ok = task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&v), &n) == KERN_SUCCESS;
    return v;
}

}  // namespace

// What the Windows manifest sets holds on every Mac
ProcessFacts process_facts() { return {true, 65001, 6}; }

std::optional<bool> dark_frame(uintptr_t native_window) {
    NSWindow* const w = view_of(native_window).window;
    if (!w) return std::nullopt;
    return [[w.effectiveAppearance bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]] isEqualToString:NSAppearanceNameDarkAqua];
}

void show_minimised(uintptr_t native_window, bool minimised) {
    NSWindow* const w = view_of(native_window).window;
    if (minimised) [w miniaturize:nil];
    else [w deminiaturize:nil];
}

// The footprint: what the Activity Monitor shows, the graphics' share of the memory included
double peak_working_set_mib() {
    bool ok;
    const task_vm_info_data_t v = vm_info(ok);
    return ok ? double(v.ledger_phys_footprint_peak) / kMiB : -1;
}

double working_set_mib() {
    bool ok;
    const task_vm_info_data_t v = vm_info(ok);
    return ok ? double(v.phys_footprint) / kMiB : -1;
}

double peak_commit_mib() { return peak_working_set_mib(); }

PcMemory pc_memory() {
    uint64_t ram = 0;
    size_t n = sizeof ram;
    vm_statistics64_data_t v{};
    mach_msg_type_number_t c = HOST_VM_INFO64_COUNT;
    if (sysctlbyname("hw.memsize", &ram, &n, nullptr, 0) != 0 ||
        host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&v), &c) != KERN_SUCCESS)
        return {};
    const uint64_t free = (uint64_t(v.free_count) + v.inactive_count + v.purgeable_count) * vm_kernel_page_size;
    return {ram, free, free};
}

void lowest_thread_priority() { pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0); }

int drag_threshold() { return 4; }   // the system tells none; Windows' default

bool left_button_down() { return (NSEvent.pressedMouseButtons & 1) != 0; }

bool cleartype_on() { return false; }

bool exe_has_icon() { return true; }   // the application bundle's (plan 39 step 7)

Exported read_export(const std::filesystem::path& p, bool, bool codes) {
    const raw::ImageCodes c = raw::decode_image_codes(p);
    Exported e;
    e.w = unsigned(c.width), e.h = unsigned(c.height);
    e.icc = c.icc;
    e.icc_ok = e.icc == otaru::icc_srgb_v2();
    e.orientation = c.exif.orientation;
    for (const raw::ExifTag& t : c.exif.tags) {
        if (t.gps) continue;
        if (t.ifd0 && t.id == 271) e.make.assign(reinterpret_cast<const char*>(t.raw.data()), strnlen(reinterpret_cast<const char*>(t.raw.data()), t.raw.size()));
        if (!t.ifd0 && t.id == 42033) e.serial = true;
    }
    if (const CGImageSourceRef s = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:text_of(p)], nullptr)) {
        NSDictionary* const d = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(s, 0, nullptr));
        e.dpi_x = [d[(__bridge NSString*)kCGImagePropertyDPIWidth] doubleValue];
        e.dpi_y = [d[(__bridge NSString*)kCGImagePropertyDPIHeight] doubleValue];
        CFRelease(s);
    }
    e.wide = c.bits == 16;
    double sum = 0;
    for (const uint16_t v : c.rgb) sum += v;
    e.mean = sum / double(c.rgb.size()) / (e.wide ? 65535.0 : 255.0);
    if (codes) e.codes = c.rgb;
    return e;
}

std::vector<uint16_t> read_tiff16(const std::filesystem::path& p, unsigned& w, unsigned& h) {
    raw::ImageCodes c = raw::decode_image_codes(p);
    if (c.bits != 16) throw std::runtime_error("not a 16-bit TIFF");
    w = unsigned(c.width), h = unsigned(c.height);
    return std::move(c.rgb);
}

namespace {

std::wstring system_text(int code) { return wide(std::filesystem::path(std::strerror(code))); }

// The data on the disk itself, not in the drive's own memory; a file system without that (a server's, some cards') gets the plain call
bool flush(int fd) { return fcntl(fd, F_FULLFSYNC) == 0 || fsync(fd) == 0; }

}  // namespace

bool replace_file(const std::filesystem::path& from, const std::filesystem::path& to, std::wstring& error) {
    const auto fail = [&](int code) {
        error = system_text(code) + L" (error " + std::to_wstring(code) + L")";
        return false;
    };
    const int fd = open(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail(errno);
    const bool flushed = flush(fd);
    const int e = errno;
    close(fd);
    if (!flushed) return fail(e);
    return rename(from.c_str(), to.c_str()) == 0 || fail(errno);
}

void reveal_file(const std::filesystem::path& file) { [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[ [NSURL fileURLWithPath:text_of(file)] ]]; }

bool window_enabled(uintptr_t) { return NSApp.modalWindow == nil; }

namespace {

CAMetalLayer* canvas_layer(NSView* view) {
    for (CALayer* l in view.layer.sublayers)
        if ([l.name isEqualToString:@"otaru-canvas"]) return static_cast<CAMetalLayer*>(l);
    return nil;
}

}  // namespace

uintptr_t canvas_surface(uintptr_t native_window) {
    NSView* const view = view_of(native_window);
    CAMetalLayer* layer = canvas_layer(view);
    if (!layer) {
        view.wantsLayer = YES;
        layer = [CAMetalLayer layer];
        layer.name = @"otaru-canvas";
        layer.opaque = YES;
        [view.layer addSublayer:layer];   // the view's own layer stays Qt's
        fit_canvas_surface(native_window);
    }
    return reinterpret_cast<uintptr_t>((__bridge void*)layer);
}

void fit_canvas_surface(uintptr_t native_window) {
    NSView* const view = view_of(native_window);
    CAMetalLayer* const layer = canvas_layer(view);
    if (!layer) return;
    [CATransaction begin];
    CATransaction.disableActions = YES;   // at once, not as an animation
    layer.frame = view.bounds;
    layer.contentsScale = view.window ? view.window.backingScaleFactor : NSScreen.mainScreen.backingScaleFactor;
    [CATransaction commit];
}

std::filesystem::path documents_folder() {
    NSURL* const u = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    return u ? std::filesystem::path(u.fileSystemRepresentation) : std::filesystem::path();
}

bool claim_selftest_lock() { return hold_name(L"otaru-selftest") != nullptr; }   // never released: it ends with the process

namespace {

// The Windows error numbers import_copy.cpp asks for: the card or the disk is gone, the disk is full. Any other: this system's own number.
uint32_t import_code(int e) {
    switch (e) {
        case ENXIO: case ENODEV: case EIO: case EBADF: return 55;
        case ENOSPC: case EDQUOT: return 112;
        default: return uint32_t(e) + 10000;
    }
}

struct File {   // closed on scope exit; never copied
    int fd = -1;
    bool close_it() {
        const bool ok = fd < 0 || ::close(fd) == 0;
        fd = -1;
        return ok;
    }
    ~File() { close_it(); }
};

// A rename that never replaces a file; a file system without that call (exFAT, a server) gets a look first
bool move_new(const std::string& from, const std::filesystem::path& to) {
    if (renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) == 0) return true;
    if (errno != ENOTSUP && errno != EINVAL) return false;
    struct stat s;
    if (lstat(to.c_str(), &s) == 0) {
        errno = EEXIST;
        return false;
    }
    return rename(from.c_str(), to.c_str()) == 0;
}

}  // namespace

// The five steps of platform_win.cpp's. Only the temp is ever deleted, and only once this call has made it.
CopyResult copy_verified(const std::filesystem::path& src, const std::filesystem::path& dst, const CopyHooks& hooks) {
    constexpr size_t kChunk = 4u << 20;
    const std::string part = dst.native() + ".otaru-part";
    CopyResult r;
    const auto failed = [&r](CopyOutcome o, int e, uint32_t code) {
        r.outcome = o;
        r.error = code;
        r.text = e ? system_text(e) : o == CopyOutcome::Mismatch ? L"size/CRC mismatch" : L"";
        return r;
    };
    struct stat there, from;
    if (lstat(dst.c_str(), &there) == 0) return failed(CopyOutcome::TargetExists, EEXIST, 80);
    File in{open(src.c_str(), O_RDONLY | O_CLOEXEC)};
    if (in.fd < 0 || fstat(in.fd, &from) != 0) return failed(CopyOutcome::SourceFailed, errno, import_code(errno));
    void* mem = nullptr;   // a page-aligned buffer, as reads past the cache want it
    if (posix_memalign(&mem, size_t(getpagesize()), kChunk) != 0) return failed(CopyOutcome::TargetFailed, ENOMEM, import_code(ENOMEM));
    const std::unique_ptr<void, decltype(&free)> release(mem, &free);
    auto* const buf = static_cast<std::byte*>(mem);

    // 1. The temp, OTARU's own name: a stopped import's leftover of that name goes first, so the file is always a new one of this call
    unlink(part.c_str());
    File out{open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644)};
    if (out.fd < 0) return failed(CopyOutcome::TargetFailed, errno, import_code(errno));
    fcntl(out.fd, F_NOCACHE, 1);   // nothing of it stays in the cache: step 4 reads the disk
    File back;
    const auto drop = [&](CopyOutcome o, int e, uint32_t code) {   // from here on: close, delete the temp (only the temp)
        out.close_it();
        back.close_it();
        const int gone = unlink(part.c_str()) == 0 ? 0 : errno;
        failed(o, e, code);
        if (gone) {
            r.temp_left = true;
            r.temp_note = L"the temporary file " + wide(std::filesystem::path(part)) + L" could not be deleted: " + system_text(gone);
        }
        return r;
    };
    const auto broke = [&](CopyOutcome o) {
        const int e = errno;
        return drop(o, e, import_code(e));
    };
    const auto read_whole = [&](int fd, size_t& got) {   // a chunk, less only at the end
        for (got = 0; got < kChunk;) {
            const ssize_t n = read(fd, buf + got, kChunk - got);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) return false;
            if (n == 0) break;
            got += size_t(n);
        }
        return true;
    };

    // 2. 4 MiB at a time: read, CRC of what was read, write.
    uint32_t crc = 0;
    for (;;) {
        if (const uint32_t f = hooks.fault ? hooks.fault(false, r.bytes) : 0) return drop(CopyOutcome::SourceFailed, EIO, f);
        size_t got = 0;
        if (!read_whole(in.fd, got)) return broke(CopyOutcome::SourceFailed);
        if (got == 0) break;   // the end of the source
        const std::span<std::byte> chunk(buf, got);
        crc = crc32c(chunk, crc);
        if (hooks.tamper) hooks.tamper(chunk, r.bytes);
        if (const uint32_t f = hooks.fault ? hooks.fault(true, r.bytes) : 0) return drop(CopyOutcome::TargetFailed, EIO, f);
        for (size_t put = 0; put < got;) {
            const ssize_t n = write(out.fd, buf + put, got - put);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return broke(CopyOutcome::TargetFailed);
            put += size_t(n);
        }
        r.bytes += got;
        if (hooks.on_chunk && !hooks.on_chunk(r.bytes)) return drop(CopyOutcome::Cancelled, 0, 0);
    }
    in.close_it();

    // 3. The source's created and modified times, the data on the disk, closed. A disk that keeps no created time still gets the other.
    const timespec times[2] = {from.st_atimespec, from.st_mtimespec};
    if (futimens(out.fd, times) != 0) return broke(CopyOutcome::TargetFailed);
    attrlist made{};
    made.bitmapcount = ATTR_BIT_MAP_COUNT;
    made.commonattr = ATTR_CMN_CRTIME;
    timespec born = from.st_birthtimespec;
    fsetattrlist(out.fd, &made, &born, sizeof born, 0);
    if (!flush(out.fd) || !out.close_it()) return broke(CopyOutcome::TargetFailed);

    // 4. Read back past the cache: the CRC and size of what is on the disk.
    back.fd = open(part.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (back.fd < 0) return broke(CopyOutcome::TargetFailed);
    fcntl(back.fd, F_NOCACHE, 1);
    uint32_t crc_back = 0;
    uint64_t size_back = 0;
    for (size_t got = kChunk; got == kChunk;) {
        if (!read_whole(back.fd, got)) return broke(CopyOutcome::TargetFailed);
        crc_back = crc32c(std::span<const std::byte>(buf, got), crc_back);
        size_back += got;
    }
    back.close_it();
    if (size_back != r.bytes || crc_back != crc) return drop(CopyOutcome::Mismatch, 0, 0);

    // 5. The photo's name, never over a file.
    if (!move_new(part, dst)) return broke(errno == EEXIST ? CopyOutcome::TargetExists : CopyOutcome::TargetFailed);
    return r;
}

std::vector<Drive> removable_drives() {
    std::vector<Drive> v;
    NSArray<NSURL*>* const all = [NSFileManager.defaultManager mountedVolumeURLsIncludingResourceValuesForKeys:@[ NSURLVolumeIsRemovableKey ]
                                                                                                       options:NSVolumeEnumerationSkipHiddenVolumes];
    for (NSURL* u in all) {
        NSNumber* removable = nil;
        if ([u getResourceValue:&removable forKey:NSURLVolumeIsRemovableKey error:nil] && removable.boolValue) v.push_back({u.fileSystemRepresentation});
    }
    return v;
}

}  // namespace otaru::app
