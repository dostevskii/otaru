#include "app/film_store.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <QFileInfo>

#include "app/film_key.hpp"

namespace otaru::app {
namespace fs = std::filesystem;

namespace {

struct File {
    fs::path path;
    uint64_t size;
    fs::file_time_type used;
};

template <class It>
void collect(It it, std::vector<File>& v, const fs::path& extension) {
    for (It end; it != end;) {
        if constexpr (requires { it.disable_recursion_pending(); })
            if (is_link(it->path())) it.disable_recursion_pending();
        std::error_code e1, e2, e3;
        if (it->is_regular_file(e1) && it->path().extension() == extension) {
            const auto size = it->file_size(e2);
            const auto used = it->last_write_time(e3);
            if (!e1 && !e2 && !e3) v.push_back({it->path(), uint64_t(size), used});
        }
        std::error_code ec;
        it.increment(ec);
        if (ec) break;
    }
}

std::vector<File> files_in(const fs::path& dir, bool recursive, const fs::path& extension) {
    std::vector<File> v;
    if (is_link(dir)) return v;
    std::error_code ec;
    if (recursive) {
        fs::recursive_directory_iterator it(dir, ec);
        if (!ec) collect(std::move(it), v, extension);
    } else {
        fs::directory_iterator it(dir, ec);
        if (!ec) collect(std::move(it), v, extension);
    }
    return v;
}

}  // namespace

bool is_link(const fs::path& p) {   // libstdc++ reports no junction as a link
    const QFileInfo fi(QString::fromStdWString(p.wstring()));
    return fi.isSymLink() || fi.isJunction();
}

FilmStore::FilmStore(fs::path dir, uint64_t limit, std::function<Clock::time_point()> now)
    : dir_(std::move(dir)), limit_(limit), now_(now ? std::move(now) : [] { return Clock::now(); }) {}

fs::path FilmStore::path_of(uint64_t key) const {
    const std::string hex = film_key_hex(key);
    return dir_ / hex.substr(0, 2) / (hex + ".jpg");
}

std::optional<Thumb> FilmStore::read(uint64_t key) {
    if (dir_.empty()) return std::nullopt;
    const fs::path file = path_of(key);
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) return std::nullopt;
    for (int attempt = 0;; ++attempt) {
        try {
            Thumb t = read_thumb_jpeg(file);
            if (ThumbCache::outdated(t)) return std::nullopt;   // write() replaces it
            const auto now = now_();
            const auto used = fs::last_write_time(file, ec);
            if (!ec && now - used > std::chrono::hours(24)) fs::last_write_time(file, now, ec);
            return t;
        } catch (const std::exception&) {
            if (attempt == 0) {   // another writer may be replacing it this moment: look once more before calling it broken
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            fs::remove(file, ec);   // a broken file: gone, made again
            return std::nullopt;
        }
    }
}

void FilmStore::write(uint64_t key, const Thumb& t, bool auto_prune) {
    if (dir_.empty()) throw std::runtime_error("film store: no folder");
    static std::atomic<uint64_t> counter{0};
    const fs::path file = path_of(key);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (ec) throw std::runtime_error("film store: cannot make the folder: " + ec.message());
    fs::path tmp = file;
    tmp.replace_extension(L"." + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()) + L"_" +
                          std::to_wstring(counter.fetch_add(1)) + L".tmp");
    try {
        write_thumb_jpeg(tmp, t);
        fs::rename(tmp, file, ec);   // replaces a file made before
        if (ec) {                    // refused: the file is open (a reader, another store's rename): the key is the picture, so it is there
            fs::remove(tmp);
            if (!fs::is_regular_file(file)) throw std::runtime_error("cannot rename: " + ec.message());
            return;
        }
    } catch (const std::exception& e) {
        fs::remove(tmp, ec);
        throw std::runtime_error(std::string("film store: ") + e.what());
    }
    if (writes_.fetch_add(1) % kPruneEvery == kPruneEvery - 1 && auto_prune) prune();
}

uint64_t prune_cache(const fs::path& dir, bool recursive, uint64_t limit_bytes, std::string_view extension) {
    auto files = files_in(dir, recursive, fs::path(extension));
    uint64_t sum = 0;
    for (const auto& f : files) sum += f.size;
    if (sum <= limit_bytes) return sum;
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.used < b.used; });
    const uint64_t goal = limit_bytes / 4 * 3;
    for (const auto& f : files) {
        if (sum <= goal) break;
        std::error_code ec;
        if (fs::remove(f.path, ec) && !ec) sum -= f.size;
    }
    return sum;
}

uint64_t FilmStore::prune() {
    std::lock_guard lk(prune_mu_);
    return prune_cache(dir_, true, limit_, ".jpg");
}

uint64_t FilmStore::bytes() const {
    uint64_t sum = 0;
    for (const auto& f : files_in(dir_, true, ".jpg")) sum += f.size;
    return sum;
}

}  // namespace otaru::app
