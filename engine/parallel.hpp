#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <thread>
#include <vector>

namespace otaru {

// fn(begin, end) over [0, n) split into contiguous chunks on up to `threads` threads (<= 0: every core); a value never depends on the split.
// An exception (a thread that cannot start, bad_alloc in fn) is thrown here after every started thread is joined, the first one.
template <class Int, class Fn>
void parallel_chunks(Int n, int threads, const Fn& fn) {
    if (threads <= 0) threads = int(std::max(1u, std::thread::hardware_concurrency()));
    const int64_t total = int64_t(n), t = std::clamp<int64_t>(threads, 1, std::max<int64_t>(total, 1));
    if (t == 1) return fn(Int(0), n);
    std::vector<std::exception_ptr> err(static_cast<size_t>(t));
    const auto part = [&](int64_t i) {
        try {
            const Fn own = fn;   // each thread its own copy: through a shared one the compiler reads every capture again in the inner loop
            own(Int(total * i / t), Int(total * (i + 1) / t));
        } catch (...) {
            err[size_t(i)] = std::current_exception();
        }
    };
    std::vector<std::thread> pool;
    try {
        pool.reserve(size_t(t));
        for (int64_t i = 1; i < t; ++i) pool.emplace_back(part, i);
    } catch (...) {
        err[0] = std::current_exception();
    }
    if (!err[0]) part(0);
    for (std::thread& th : pool) th.join();
    for (const std::exception_ptr& e : err)
        if (e) std::rethrow_exception(e);
}

}  // namespace otaru
