// Files and folders on a Mac: files.hpp, and the functions of library.hpp that depend on the system.
#include "app/files.hpp"
#include "app/library.hpp"

#include <arm_acle.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <cstring>

#include <QDir>

namespace otaru::app {

namespace fs = std::filesystem;

namespace {
// The length of /Volumes/NAME in p's text; 0 for a path on the start disk.
size_t volume_length(const std::string& s) {
    constexpr std::string_view kVolumes = "/Volumes/";
    if (!s.starts_with(kVolumes) || s.size() == kVolumes.size()) return 0;
    return std::min(s.find('/', kVolumes.size()), s.size());
}
}  // namespace

fs::path disk_root(const fs::path& p) {
    const size_t n = volume_length(p.native());
    return n ? fs::path(p.native().substr(0, n) + "/") : p.root_path();
}

std::wstring network_place(const fs::path&) { return {}; }   // a server is connected in the Finder; a look at a path signs in nowhere

std::optional<uint64_t> free_bytes(const fs::path& folder) {
    struct statvfs v;
    if (statvfs(folder.c_str(), &v) != 0) return std::nullopt;
    return uint64_t(v.f_bavail) * v.f_frsize;
}

fs::path normal_path(const fs::path& p) {
    // One spelling of a Korean name: the disk takes both the whole and the taken-apart letters for the same file
    const QString s = QString::fromStdString(fs::absolute(p).lexically_normal().native());
    return s.normalized(QString::NormalizationForm_C).toStdString();
}

std::wstring real_folder(const fs::path& p) {
    std::error_code ec;
    const fs::path r = fs::canonical(p, ec);
    return ec ? std::wstring() : fold_case(wide(normal_path(r)));
}

fs::path long_path(const fs::path&) { return {}; }

uint32_t crc32c(std::span<const std::byte> bytes, uint32_t crc) {
    const std::byte* p = bytes.data();
    size_t n = bytes.size();
    uint32_t c = ~crc;
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t v;
        std::memcpy(&v, p, 8);
        c = __crc32cd(c, v);
    }
    for (; n > 0; ++p, --n) c = __crc32cb(c, uint8_t(*p));
    return ~c;
}

// A rename works while others read the file, and the name is never away meanwhile
bool in_use(const fs::path&, const QString&, bool) { return false; }
bool read_passes(const QString&) { return false; }
bool being_saved(const fs::path&) { return false; }

void* hold_name(const std::wstring& name) {   // a lock on a file of the user's own temporary folder
    const QByteArray file = QFile::encodeName(QDir(QDir::tempPath()).filePath(QString::fromStdWString(name) + QStringLiteral(".lock")));
    const int fd = open(file.constData(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return nullptr;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) return new int(fd);
    close(fd);
    return nullptr;
}

void release_name(void* held) {
    int* const fd = static_cast<int*>(held);
    close(*fd);
    delete fd;
}

}  // namespace otaru::app
