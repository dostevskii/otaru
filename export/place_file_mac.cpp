#include "export/image_writer_os.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

namespace otaru::wic {

void move_into_place(const std::filesystem::path& from, const std::filesystem::path& to, const char* label) {
    const auto check = [&](bool ok, const char* what) {
        if (!ok) throw std::runtime_error(std::string(label) + " write failed: " + what + " (" + std::strerror(errno) + ")");
    };
    // the data on the disk itself, not in the drive's own memory; a file system without that (a server's, some cards') gets the plain call
    const int fd = open(from.c_str(), O_RDONLY | O_CLOEXEC);
    check(fd >= 0, "cannot open the temp file");
    const bool flushed = fcntl(fd, F_FULLFSYNC) == 0 || fsync(fd) == 0;
    const int e = errno;
    close(fd);
    errno = e;
    check(flushed, "cannot flush to the disk");
    if (renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) == 0) return;
    check(errno == ENOTSUP || errno == EINVAL, "cannot move into place");
    // no such rename here (exFAT, a server): a look first, then the plain one
    struct stat s;
    const bool there = lstat(to.c_str(), &s) == 0;
    if (there) errno = EEXIST;
    check(!there && rename(from.c_str(), to.c_str()) == 0, "cannot move into place");
}

}  // namespace otaru::wic
