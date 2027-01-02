// app_photo_sort: sorting the photo list (plan 14c task 5, P14c-R11): name and capture time, the missing last, ties in base
// order, 3,708 photos fast, and SortBook (library\view.json). Pure.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <random>
#include <string>

#include "app/photo_sort.hpp"
#include "tests/check.hpp"

using namespace otaru::app;

namespace {

PhotoRef photo(int i) { return PhotoRef{L"C:\\p\\img" + std::to_wstring(i) + L".arw", 100u + unsigned(i), 1000 + i}; }

std::vector<PhotoRef> photos(int n) {
    std::vector<PhotoRef> v;
    for (int i = 0; i < n; ++i) v.push_back(photo(i));
    return v;
}

std::vector<int> numbers(const std::vector<PhotoRef>& v) {
    std::vector<int> out;
    for (const PhotoRef& p : v) out.push_back(int(p.size) - 100);
    return out;
}

using Times = std::map<std::filesystem::path::string_type, int64_t>;
std::function<int64_t(const PhotoRef&)> from(const Times& t) {
    return [&t](const PhotoRef& p) {
        const auto it = t.find(p.path.native());
        return it == t.end() ? int64_t(-1) : it->second;
    };
}

void test_name() {
    const auto base = photos(5);
    const auto none = [](const PhotoRef&) { return int64_t(-1); };
    CHECK(sorted_photos(base, {SortKey::Name, false}, none) == base);
    CHECK(numbers(sorted_photos(base, {SortKey::Name, true}, none)) == (std::vector<int>{4, 3, 2, 1, 0}));
}

void test_sort_missing_last() {
    const auto base = photos(5);   // [t5, none, t1, none, t3]
    Times t{{base[0].path.native(), 5}, {base[2].path.native(), 1}, {base[4].path.native(), 3}};
    CHECK(numbers(sorted_photos(base, {SortKey::Time, false}, from(t))) == (std::vector<int>{2, 4, 0, 1, 3}));
    CHECK(numbers(sorted_photos(base, {SortKey::Time, true}, from(t))) == (std::vector<int>{0, 4, 2, 1, 3}));
}

void test_sort_ties() {
    const auto base = photos(6);
    // 2001: the same second as 2000 but a later subsec digit
    Times t{{base[0].path.native(), 2000}, {base[1].path.native(), 1000}, {base[2].path.native(), 2000},
            {base[3].path.native(), 1000}, {base[4].path.native(), 2001}, {base[5].path.native(), 1000}};
    CHECK(numbers(sorted_photos(base, {SortKey::Time, false}, from(t))) == (std::vector<int>{1, 3, 5, 0, 2, 4}));
    CHECK(numbers(sorted_photos(base, {SortKey::Time, true}, from(t))) == (std::vector<int>{4, 0, 2, 1, 3, 5}));
}

void test_stable_big() {
    const auto base = photos(3708);
    std::mt19937 rng(7);
    Times t;
    for (int i = 0; i < 1000; ++i) t[base[rng() % base.size()].path.native()] = int64_t(rng() % 300);   // many ties
    for (const bool desc : {false, true}) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto got = sorted_photos(base, {SortKey::Time, desc}, from(t));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("sorted_photos 3,708 photos, %s: %.2f ms\n", desc ? "desc" : "asc", ms);
        CHECK(ms < 50);
        auto want = base;   // the reference: stable_sort, the photos without a time last
        const auto of = from(t);
        std::ranges::stable_sort(want, [&](const PhotoRef& a, const PhotoRef& b) {
            const int64_t x = of(a), y = of(b);
            if ((x < 0) != (y < 0)) return x >= 0;
            if (x < 0) return false;
            return desc ? x > y : x < y;
        });
        CHECK(got == want);
        auto a = numbers(got), b = numbers(base);
        std::ranges::sort(a);
        CHECK(a == b);   // a permutation
    }
}

void test_book() {
    SortBook b;
    b.remember("c:\\a", {SortKey::Time, true});
    b.remember("<catalog>", {SortKey::Name, true});
    b.remember("c:3", {SortKey::Time, false});
    b.remember("c:\\default", {});   // a default is not written
    SortBook back;
    CHECK(SortBook::parse(b.dump(), back) == SortBook::Read::Ok);
    CHECK(back.by_source == b.by_source && back.by_source.size() == 3);
    CHECK(b.dump().find("default") == std::string::npos);
    CHECK(back.for_source("c:\\a") == (SortSpec{SortKey::Time, true}) && back.for_source("none") == SortSpec{});
    b.remember("c:\\a", {});   // back to the default: forgotten
    CHECK(b.by_source.size() == 2);

    // an unknown sort word: that entry skipped; a default entry is not kept
    CHECK(SortBook::parse(R"({"version":1,"by_source":{"x":{"sort":"size"},"y":{"sort":"time"},"z":{"sort":"name","desc":false},"w":5}})", back) ==
          SortBook::Read::Ok);
    CHECK(back.by_source.size() == 1 && back.by_source.contains("y"));
    CHECK(SortBook::parse(R"({"version":2,"by_source":{"y":{"sort":"time","desc":true},"q":{"sort":"future"}}})", back) == SortBook::Read::Newer);
    CHECK(back.by_source.size() == 1);
    for (const char* bad : {"", "not json", "[]", R"({"by_source":{}})", R"({"version":"1"})", R"({"version":0})"}) {
        back.by_source["junk"] = {};
        CHECK(SortBook::parse(bad, back) == SortBook::Read::Broken && back.by_source.empty());
    }
}

}  // namespace

int main() {
    test_name();
    test_sort_missing_last();
    test_sort_ties();
    test_stable_big();
    test_book();
    return check_result();
}
