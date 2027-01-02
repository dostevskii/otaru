// app_photo_filter: filtering (plan 14b task 7, P14b-R11, R12): the conditions, the filtered list (filter_indices) with the
// open photo kept, the partial index, the head's text, and what is remembered per source (FilterBook). Pure.
// Review Focus tests of ruling S2 that this file holds: sticky_open, empty, partial (their last part, the strip and grid
// showing them, is reachable only through MainWindow: Task 8).
#include <algorithm>
#include <chrono>
#include <cwchar>
#include <filesystem>
#include <iostream>
#include <string>

#include "app/info.hpp"
#include "app/photo_filter.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru::app;

namespace {

PhotoRef photo(int i) { return PhotoRef{L"C:\\p\\img" + std::to_wstring(i) + L".arw", 100u + unsigned(i), 1000 + i}; }

std::vector<PhotoRef> photos(int n) {
    std::vector<PhotoRef> v;
    for (int i = 0; i < n; ++i) v.push_back(photo(i));
    return v;
}

PhotoMeta meta(int rating, Flag f = Flag::None, Label l = Label::None) { return PhotoMeta{rating, f, l}; }

void test_matches() {
    PhotoFilter none;
    CHECK(!none.any() && !none.active() && !none.rating_set());
    CHECK(none.matches(meta(0), false) && none.matches(meta(5, Flag::Reject, Label::Red), true));

    PhotoFilter flags;   // Pick or Reject
    flags.flags = {Flag::Pick, Flag::Reject};
    CHECK(flags.any() && flags.active());
    CHECK(flags.matches(meta(0, Flag::Pick), false) && flags.matches(meta(0, Flag::Reject), false) &&
          !flags.matches(meta(0, Flag::None), false));
    PhotoFilter unflagged;
    unflagged.flags = {Flag::None};
    CHECK(unflagged.matches(meta(2), false) && !unflagged.matches(meta(2, Flag::Pick), false));

    // the rating's three operators at their edges: 3 with 0..5
    for (int op = 0; op < 3; ++op) {
        PhotoFilter f;
        f.op = RatingOp(op);
        f.rating = 3;
        CHECK(f.rating_set() && f.any());
        for (int r = 0; r <= 5; ++r) {
            const bool want = op == 0 ? r >= 3 : op == 1 ? r <= 3 : r == 3;
            CHECK(f.matches(meta(r), false) == want);
        }
    }
    PhotoFilter ge0;   // the default: no rating condition
    CHECK(!ge0.rating_set() && ge0.matches(meta(0), false));
    PhotoFilter le0;   // <= 0 and = 0: the unrated ones
    le0.op = RatingOp::AtMost;
    CHECK(le0.rating_set() && le0.matches(meta(0), false) && !le0.matches(meta(1), false));
    PhotoFilter eq0;
    eq0.op = RatingOp::Equal;
    CHECK(eq0.rating_set() && eq0.matches(meta(0), false) && !eq0.matches(meta(5), false));

    PhotoFilter labels;   // Red or No Label
    labels.labels = {Label::Red, Label::None};
    CHECK(labels.matches(meta(0, Flag::None, Label::Red), false) && labels.matches(meta(0), false) &&
          !labels.matches(meta(0, Flag::None, Label::Blue), false));

    PhotoFilter all;   // the three AND
    all.flags = {Flag::Pick};
    all.rating = 3;
    all.labels = {Label::Red};
    CHECK(all.matches(meta(4, Flag::Pick, Label::Red), false));
    CHECK(!all.matches(meta(2, Flag::Pick, Label::Red), false) && !all.matches(meta(4, Flag::None, Label::Red), false) &&
          !all.matches(meta(4, Flag::Pick, Label::Blue), false));

    PhotoFilter edited;   // true, false, none
    edited.edited = true;
    CHECK(edited.any() && edited.matches(meta(0), true) && !edited.matches(meta(0), false));
    edited.edited = false;
    CHECK(!edited.matches(meta(0), true) && edited.matches(meta(0), false));
    edited.edited.reset();
    CHECK(!edited.any() && edited.matches(meta(0), true) && edited.matches(meta(0), false));
    PhotoFilter both;
    both.rating = 2;
    both.edited = true;
    CHECK(both.matches(meta(3), true) && !both.matches(meta(3), false) && !both.matches(meta(1), true));

    PhotoFilter off = all;   // enabled false: the conditions stay, the list is not filtered
    off.enabled = false;
    CHECK(off.any() && !off.active() && off.flags == all.flags && off.rating == 3);
}

void test_filter_indices() {
    const std::vector<PhotoRef> all = photos(8);
    int calls = 0;
    // the odd photos are Picked, rating = their number mod 6
    const auto state_of = [&](const PhotoRef& p) {
        ++calls;
        const int i = int(p.size) - 100;
        return PhotoState{meta(i % 6, i % 2 ? Flag::Pick : Flag::None), i % 3 == 0, true};
    };
    PhotoFilter f;
    f.flags = {Flag::Pick};
    FilterResult r = filter_indices(all, f, state_of, std::nullopt);
    CHECK((r.indices == std::vector<size_t>{1, 3, 5, 7}) && r.matched == 4 && r.known == 8 && r.total == 8 && r.active);
    CHECK(calls == 8);   // once per photo

    f.rating = 4;   // Pick and >= 4: 5 only (1 -> 1, 3 -> 3, 5 -> 5, 7 -> 1)
    r = filter_indices(all, f, state_of, std::nullopt);
    CHECK((r.indices == std::vector<size_t>{5}));

    // not active: every photo, the order of `all`
    PhotoFilter off = f;
    off.enabled = false;
    calls = 0;
    r = filter_indices(all, off, state_of, photo(2));
    CHECK(r.indices.size() == 8 && r.indices.front() == 0 && r.indices.back() == 7 && !r.active && r.matched == 8 && calls == 8);
    r = filter_indices(all, PhotoFilter{}, state_of, std::nullopt);
    CHECK(r.indices.size() == 8 && !r.none());

    // edited
    PhotoFilter e;
    e.edited = true;
    r = filter_indices(all, e, state_of, std::nullopt);
    CHECK((r.indices == std::vector<size_t>{0, 3, 6}));
    e.edited = false;
    r = filter_indices(all, e, state_of, std::nullopt);
    CHECK(r.indices.size() == 5);
}

// the open photo stays in the list after it leaves the filter, until another photo is opened (R11)
void test_sticky_open() {
    const std::vector<PhotoRef> all = photos(6);
    std::vector<PhotoMeta> m(6);
    m[1].flag = m[3].flag = m[4].flag = Flag::Pick;
    const auto state_of = [&](const PhotoRef& p) { return PhotoState{m[size_t(p.size) - 100], false, true}; };
    PhotoFilter f;
    f.flags = {Flag::Pick};
    FilterResult r = filter_indices(all, f, state_of, photo(4));
    CHECK((r.indices == std::vector<size_t>{1, 3, 4}));
    m[4].flag = Flag::None;   // the open photo (4) is unpicked: it stays
    r = filter_indices(all, f, state_of, photo(4));
    CHECK((r.indices == std::vector<size_t>{1, 3, 4}) && r.matched == 2);
    r = filter_indices(all, f, state_of, photo(3));   // photo 3 opened: 4 goes
    CHECK((r.indices == std::vector<size_t>{1, 3}) && r.matched == 2);
    m[3].flag = Flag::None;   // and 3, the open one, goes when 1 is opened
    r = filter_indices(all, f, state_of, photo(1));
    CHECK((r.indices == std::vector<size_t>{1}));
    // a kept photo that matches is in once; one that is not in `all` adds nothing
    m[1].flag = Flag::Pick;
    r = filter_indices(all, f, state_of, photo(1));
    CHECK((r.indices == std::vector<size_t>{1}));
    r = filter_indices(all, f, state_of, photo(40));
    CHECK((r.indices == std::vector<size_t>{1}));
    PhotoRef moved = photo(1);   // the file's size and time changed: the path says it is the same photo
    moved.size += 5;
    m[1].flag = Flag::None;
    r = filter_indices(all, f, state_of, moved);
    CHECK((r.indices == std::vector<size_t>{1}) && r.matched == 0);
}

// plan 16 task 1 (P16-R2): the open photo that is a virtual copy stays (not its original), and a selection carries a copy to the copy's place
void test_keep_copy() {
    PhotoRef c1 = photo(1), c2 = photo(1);
    c1.copy = 1;
    c2.copy = 2;
    const std::vector<PhotoRef> all = {photo(0), photo(1), c1, c2};
    const auto state_of = [](const PhotoRef&) { return PhotoState{meta(1), false, true}; };
    PhotoFilter f;
    f.op = RatingOp::AtLeast;
    f.rating = 4;   // nothing matches
    FilterResult r = filter_indices(all, f, state_of, c1);
    CHECK((r.indices == std::vector<size_t>{2}));
    r = filter_indices(all, f, state_of, photo(1));
    CHECK((r.indices == std::vector<size_t>{1}));
    // carried: the copy goes to the copy's index, the original to the original's
    const std::vector<PhotoRef> shown = {c2, photo(1)};
    CarriedSelection c = carry_selection(all, shown, {2, 3}, 2);
    CHECK((c.indices == std::vector<size_t>{0}) && !c.anchor);   // c1 is not shown: its place is gone, not the original's
    c = carry_selection(all, shown, {3, 1}, 1);
    CHECK((c.indices == std::vector<size_t>{0, 1}) && c.anchor == std::optional<size_t>(1));
}

// an empty result: "No photos match the filter" with Clear, once the whole index is read (R11, R12)
void test_empty() {
    const std::vector<PhotoRef> all = photos(5);
    const auto state_of = [](const PhotoRef&) { return PhotoState{meta(1), false, true}; };
    PhotoFilter f;
    f.op = RatingOp::AtLeast;
    f.rating = 4;
    FilterResult r = filter_indices(all, f, state_of, std::nullopt);
    CHECK(r.indices.empty() && r.matched == 0 && r.none() && !r.reading());
    r = filter_indices(all, f, state_of, photo(2));   // the open photo is still listed; the notice is still due
    CHECK((r.indices == std::vector<size_t>{2}) && r.none());
    r = filter_indices({}, f, state_of, std::nullopt);   // no source: nothing to say
    CHECK(r.indices.empty() && r.matched == 0 && r.total == 0);
    r = filter_indices(all, PhotoFilter{}, state_of, std::nullopt);   // no filter: never the notice
    CHECK(!r.none());
    PhotoFilter off = f;
    off.enabled = false;
    CHECK(!filter_indices(all, off, state_of, std::nullopt).none());
    CHECK(tr(Str::NoPhotosMatch, Lang::En) == L"No photos match the filter" && tr(Str::ActFilterClear, Lang::En) == L"Clear Filter");
}

// filtering while the index is still read: what is known is used, "Reading n / N" is added, no notice yet (R12)
void test_partial() {
    const std::vector<PhotoRef> all = photos(10);
    const auto state_of = [](const PhotoRef& p) {   // only the first four are read; they are rated 5 when even
        const int i = int(p.size) - 100;
        if (i >= 4) return PhotoState{PhotoMeta{}, false, false};
        return PhotoState{meta(i % 2 ? 1 : 5), false, true};
    };
    PhotoFilter f;
    f.rating = 3;
    FilterResult r = filter_indices(all, f, state_of, std::nullopt);
    CHECK((r.indices == std::vector<size_t>{0, 2}) && r.matched == 2 && r.known == 4 && r.total == 10 && r.reading() && !r.none());
    CHECK(filtered_count_text(r, f) == L"2 of 10 photos \u00B7 Filter: \u2605\u22653 \u00B7 Reading 4 / 10");
    // an unknown photo counts with the defaults: rating 0, no flag, no label, not edited
    PhotoFilter unrated;
    unrated.op = RatingOp::Equal;
    r = filter_indices(all, unrated, state_of, std::nullopt);
    CHECK(r.indices.size() == 6 && r.indices.front() == 4 && r.matched == 6);   // the four read ones are rated 1 or 5
    // nothing matches yet but the index is not read: no notice
    PhotoFilter five;
    five.rating = 5;
    five.op = RatingOp::Equal;
    const auto none_known = [](const PhotoRef&) { return PhotoState{PhotoMeta{}, false, false}; };
    r = filter_indices(all, five, none_known, std::nullopt);
    CHECK(r.indices.empty() && r.reading() && !r.none());
    CHECK(filtered_count_text(r, five).ends_with(L"Reading 0 / 10"));
    // all read: the piece goes
    r = filter_indices(all, f, [&](const PhotoRef&) { return PhotoState{meta(4), false, true}; }, std::nullopt);
    CHECK(!r.reading() && filtered_count_text(r, f) == L"10 of 10 photos \u00B7 Filter: \u2605\u22653");
}

void test_describe_and_head() {
    PhotoFilter f;
    CHECK(f.describe().empty());
    f.rating = 3;
    f.flags = {Flag::Pick};
    CHECK(f.describe() == L"\u2605\u22653, Picked");
    f.op = RatingOp::AtMost;
    CHECK(f.describe() == L"\u2605\u22643, Picked");
    f.op = RatingOp::Equal;
    f.flags = {Flag::Reject, Flag::None, Flag::Pick};   // Lightroom's order whatever the set's
    f.labels = {Label::None, Label::Purple, Label::Red};
    f.edited = false;
    CHECK(f.describe() == L"\u2605=3, Picked, Unflagged, Rejected, Red, Purple, No Label, Unedited");
    f.edited = true;
    CHECK(f.describe().ends_with(L"No Label, Edited"));

    FilterResult r;
    r.total = r.members = 3708;
    r.matched = 12;
    r.known = 3708;
    r.active = true;
    PhotoFilter g;
    g.rating = 3;
    g.flags = {Flag::Pick};
    CHECK(filtered_count_text(r, g) == L"12 of 3,708 photos \u00B7 Filter: \u2605\u22653, Picked");
    r.known = 1204;
    CHECK(filtered_count_text(r, g) == L"12 of 3,708 photos \u00B7 Filter: \u2605\u22653, Picked \u00B7 Reading 1,204 / 3,708");
    r.active = false;   // no filter: the plain count, as the head always said
    r.known = 3708;
    CHECK(filtered_count_text(r, g) == L"3,708 photos");
    r.total = r.members = 1;
    CHECK(filtered_count_text(r, g) == L"1 photo");
    r.active = true;
    r.matched = 0;
    CHECK(filtered_count_text(r, g) == L"0 of 1 photo \u00B7 Filter: \u2605\u22653, Picked");
    r.total = r.members = 3708;
    r.matched = 12;
    set_language(Lang::Ko);
    CHECK(filtered_count_text(r, g) == L"\uC0AC\uC9C4 3,708\uC7A5 \uC911 12\uC7A5 \u00B7 \uD544\uD130\uB9C1: \u2605\u22653, \uACE0\uB984");
    set_language(Lang::En);
    CHECK(tr(Str::MenuFilter, Lang::En) == L"Filter" && tr(Str::MenuFilter, Lang::Ko) == L"\uD544\uD130\uB9C1");
}

void test_speed() {
    const std::vector<PhotoRef> all = photos(3708);
    const auto state_of = [](const PhotoRef& p) { return PhotoState{meta(int(p.size) % 6, Flag::None, Label::Red), p.size % 2 == 0, true}; };
    PhotoFilter f;
    f.rating = 3;
    f.labels = {Label::Red};
    f.edited = true;
    const auto t0 = std::chrono::steady_clock::now();
    const FilterResult r = filter_indices(all, f, state_of, photo(5));
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(r.total == 3708 && !r.indices.empty());
    CHECK(ms < 5.0);   // 3,708 photos, a debug build
}

FilterBook parse(const std::string& text, FilterBook::Read want) {
    FilterBook b;
    CHECK(FilterBook::parse(text, b) == want);
    return b;
}

void test_book() {
    PhotoFilter a;
    a.flags = {Flag::Pick, Flag::None};
    a.op = RatingOp::AtMost;
    a.rating = 4;
    a.labels = {Label::Green, Label::None};
    a.edited = true;
    PhotoFilter b;
    b.enabled = false;
    b.rating = 2;
    FilterBook book;
    book.lock = true;
    book.remember("c:\\photos\\a", a);
    book.remember("c:\\photos\\b", b);
    book.remember(std::string(kCatalogSourceKey), PhotoFilter{});   // no condition: nothing kept
    CHECK(book.by_source.size() == 2);

    // JSON round trip, whole
    FilterBook back = parse(book.dump(), FilterBook::Read::Ok);
    CHECK(back.lock && back.by_source.size() == 2 && back.by_source.at("c:\\photos\\a") == a && back.by_source.at("c:\\photos\\b") == b);
    CHECK(back.dump() == book.dump());
    CHECK(book.dump().starts_with("{\"version\":1,"));
    // edited true / false / missing survive
    for (const std::optional<bool> e : {std::optional<bool>(true), std::optional<bool>(false), std::optional<bool>()}) {
        FilterBook one;
        PhotoFilter f;
        f.edited = e;
        f.rating = 1;
        one.remember("k", f);
        CHECK(parse(one.dump(), FilterBook::Read::Ok).by_source.at("k").edited == e);
    }

    // a value this OTARU does not know is skipped, the rest read
    FilterBook odd = parse(
        R"({"version":1,"lock":"yes","by_source":{"x":{"enabled":false,"op":"zz","rating":9,"flags":["pick","starred",7,"reject"],
            "labels":["red","teal"],"edited":"maybe","future":1},"y":5,"z":{"flags":["sparkle"]}},"extra":[1]})",
        FilterBook::Read::Ok);
    CHECK(!odd.lock && odd.by_source.size() == 1);   // y is not a filter, z has no condition left
    const PhotoFilter& x = odd.by_source.at("x");
    CHECK(!x.enabled && x.op == RatingOp::AtLeast && x.rating == 0 && (x.flags == std::set<Flag>{Flag::Pick, Flag::Reject}) &&
          (x.labels == std::set<Label>{Label::Red}) && !x.edited);

    // a file that cannot be read is no filters; a newer one is read and says so
    for (const char* bad : {"", "not json", "[]", "{}", "{\"version\":\"1\"}", "{\"version\":0}", "{\"version\":1.5,\"by_source\":{}}"})
        CHECK(parse(bad, FilterBook::Read::Broken).by_source.empty());
    FilterBook newer = parse(R"({"version":3,"lock":true,"by_source":{"k":{"rating":3}},"more":{}})", FilterBook::Read::Newer);
    CHECK(newer.lock && newer.by_source.at("k").rating == 3);
    CHECK(parse(R"({"version":1})", FilterBook::Read::Ok).by_source.empty());
}

// source A's filter -> source B (none) -> back to A: A's; Lock keeps the filter that is on; enabled false keeps the conditions
void test_book_sources() {
    FilterBook book;
    PhotoFilter live;   // what is on now
    const auto enter = [&](const std::string& key) { live = book.for_source(key, live); };
    const auto change = [&](const std::string& key, const PhotoFilter& f) {
        live = f;
        book.remember(key, live);
    };
    PhotoFilter picked;
    picked.flags = {Flag::Pick};
    change("a", picked);
    enter("b");
    CHECK(!live.any() && live.enabled);
    enter("a");
    CHECK(live == picked);
    // a source never seen has none
    enter("never");
    CHECK(live == PhotoFilter{});
    // Lock: B shows A's filter, and a change there is B's
    enter("a");
    book.lock = true;
    enter("b");
    CHECK(live == picked);
    PhotoFilter four;
    four.rating = 4;
    change("b", four);
    enter("c");
    CHECK(live == four);
    book.lock = false;
    enter("a");
    CHECK(live == picked);   // a is as it was left
    // plan 14c task 3: a collection's source key is "c:<id>" and its filter is kept apart from a folder's and the catalog's
    CHECK(collection_source_key(3) == "c:3" && collection_source_key(12) == "c:12");
    CHECK(is_collection_source_key("c:3") && is_collection_source_key("c:12") && !is_collection_source_key("c:") && !is_collection_source_key("c:\\tmp\\photos") && !is_collection_source_key("d:3"));
    PhotoFilter rated;
    rated.rating = 2;
    change(collection_source_key(3), rated);
    change(std::string(kCatalogSourceKey), picked);
    change("c:\\photos\\a", four);
    enter(collection_source_key(3));
    CHECK(live == rated);
    enter(collection_source_key(4));
    CHECK(live == PhotoFilter{});
    enter(std::string(kCatalogSourceKey));
    CHECK(live == picked);
    enter("c:\\photos\\a");
    CHECK(live == four);
    enter("b");
    CHECK(live == four);     // b has the one changed there
    // Ctrl+L: enabled false keeps the conditions, remembered
    PhotoFilter off = picked;
    off.enabled = false;
    change("a", off);
    enter("b");
    enter("a");
    CHECK(live == off && live.any() && !live.active());
    // Clear removes the key
    change("a", PhotoFilter{});
    CHECK(!book.by_source.contains("a"));
}

// the selection over a list that grew, shrank, lost a selected photo or emptied (P14b-R11, review I1)
void test_carry_selection() {
    const std::vector<PhotoRef> old_list = photos(6);   // 0..5
    const auto sub = [&](std::initializer_list<int> ids) {
        std::vector<PhotoRef> v;
        for (const int i : ids) v.push_back(photo(i));
        return v;
    };
    // grew: photos came in before and after; the selected ones move to their new numbers, the anchor with them
    CarriedSelection c = carry_selection(old_list, sub({0, 1, 2, 3, 4, 5, 6, 7}), {2, 3}, 2);
    CHECK((c.indices == std::vector<size_t>{2, 3}) && c.anchor == 2);
    c = carry_selection(sub({2, 3, 4}), sub({0, 1, 2, 3, 4, 5}), {0, 1}, 1);
    CHECK((c.indices == std::vector<size_t>{2, 3}) && c.anchor == 3);
    // shrank: the ones still there are renumbered
    c = carry_selection(old_list, sub({1, 3, 5}), {1, 3, 4}, 3);
    CHECK((c.indices == std::vector<size_t>{0, 1}) && c.anchor == 1);
    // a selected photo left the list: it drops, the anchor with it when it was that one
    c = carry_selection(old_list, sub({0, 1, 3, 4, 5}), {1, 2, 3}, 2);
    CHECK((c.indices == std::vector<size_t>{1, 2}) && !c.anchor);
    // an empty result, an empty selection, an index past the old list
    c = carry_selection(old_list, {}, {0, 1}, 0);
    CHECK(c.indices.empty() && !c.anchor);
    c = carry_selection(old_list, old_list, {}, std::nullopt);
    CHECK(c.indices.empty() && !c.anchor);
    c = carry_selection(old_list, old_list, {1, 9}, 9);
    CHECK((c.indices == std::vector<size_t>{1}) && !c.anchor);
    // unchanged: the same
    c = carry_selection(old_list, old_list, {0, 4}, 4);
    CHECK((c.indices == std::vector<size_t>{0, 4}) && c.anchor == 4);
}

// Lock off: the source shown keeps the filter it shows
void test_unlock() {
    FilterBook book;
    PhotoFilter picked;
    picked.flags = {Flag::Pick};
    book.remember("a", picked);
    book.set_lock(true, "a", picked);
    PhotoFilter live = book.for_source("b", picked);   // b shows a's filter
    CHECK(live == picked && !book.by_source.contains("b"));
    book.set_lock(false, "b", live);   // unlocked on b: b keeps it
    CHECK(book.by_source.at("b") == picked && !book.lock);
    CHECK(book.for_source("c", live) == PhotoFilter{});
    CHECK(book.for_source("a", live) == picked);
    book.set_lock(true, "b", picked);   // turning it on writes nothing new
    CHECK(book.lock && book.by_source.size() == 2);
    book.set_lock(false, "", PhotoFilter{});   // no source: nothing remembered
    CHECK(book.by_source.size() == 2);
}

// ---- plan 26 task 1: the text and keyword conditions, the smart rules, filters.json version 2, the speed gate ----

using Words = std::vector<std::wstring>;

PhotoMetadata kyoto_meta() {
    PhotoMetadata m;
    m.keywords = {L"Japan > Kyoto", L"Temple"};
    m.fields[size_t(MetaField::City)] = L"Kyoto";
    return m;
}

PhotoState state_with(const SearchFacts* facts, PhotoMeta m = {}) {
    PhotoState s;
    s.meta = m;
    s.search = facts;
    return s;
}

void test_search_words() {
    CHECK(search_words(L" Kyoto\tTEMPLE  ") == (Words{L"kyoto", L"temple"}));
    CHECK(search_words(L"  ").empty() && search_words(L"").empty());
    CHECK(search_words(L"교토 절").size() == 2);
    CHECK(search_words(L"kyoto\u3000temple") == (Words{L"kyoto", L"temple"}));   // plan 26 final review: U+3000 and U+00A0 split too
    CHECK(search_words(L"kyoto\u00A0temple") == (Words{L"kyoto", L"temple"}));
    CHECK(search_words(L"\u3000\u00A0").empty());
    CHECK(fold(L"KyOto") == L"kyoto");
    CHECK(filter_text(L"a\tb\nc") == L"a b c");
    CHECK(filter_text(std::wstring(300, L'x')).size() == 256);
}

void test_text_match() {
    const SearchFacts f = search_facts(here(L"C:\\p\\DSC0001.ARW"), kyoto_meta());
    CHECK(f.name == L"dsc0001.arw" && f.type == L"arw" && f.keywords.size() == 2 && f.keywords[0] == L"japan > kyoto");
    for (const wchar_t* t : {L"dsc0001", L"arw", L"KYOTO temple", L"japan"}) {
        PhotoFilter p;
        p.text = t;
        CHECK(p.any() && p.matches(state_with(&f)));
    }
    PhotoFilter osaka;
    osaka.text = L"kyoto osaka";   // AND: osaka is nowhere
    CHECK(!osaka.matches(state_with(&f)));
    PhotoFilter blank;
    blank.text = L"   \t ";
    CHECK(!blank.any() && !blank.active() && blank.matches(state_with(&f)));
}

void test_keyword_match() {
    const SearchFacts kyoto = search_facts(L"C:\\p\\a.arw", PhotoMetadata{{L"Kyoto"}, {}});
    const SearchFacts parent = search_facts(L"C:\\p\\b.arw", PhotoMetadata{{L"Japan > Kyoto"}, {}});
    const SearchFacts osaka = search_facts(L"C:\\p\\c.arw", PhotoMetadata{{L"Osaka"}, {}});
    PhotoFilter one;
    one.keywords = {L"kyoto"};
    CHECK(one.any() && one.matches(state_with(&kyoto)) && !one.matches(state_with(&parent)) && !one.matches(state_with(&osaka)));
    PhotoFilter two;
    two.keywords = {L"Kyoto", L"Osaka"};
    CHECK(two.matches(state_with(&kyoto)) && two.matches(state_with(&osaka)) && !two.matches(state_with(&parent)));
    CHECK(!one.matches(state_with(nullptr)));
}

void test_and_with_attrs() {
    const SearchFacts f = search_facts(L"C:\\p\\a.arw", kyoto_meta());
    PhotoFilter p;
    p.text = L"kyoto";
    p.rating = 3;
    CHECK(!p.matches(state_with(&f, meta(2))) && p.matches(state_with(&f, meta(3))));
    CHECK(!p.matches(state_with(nullptr, meta(5))));   // no facts: no text matches
    CHECK(p.matches(meta(3), false));                  // the attribute part alone says nothing of the text
}

void test_describe_text() {
    set_language(Lang::En);
    PhotoFilter p;
    p.rating = 3;
    p.text = L"kyoto";
    p.keywords = {L"Kyoto"};
    CHECK(p.describe() == L"\u2605\u22653, Text: \"kyoto\", Keyword: Kyoto");
    p.keywords = {L"Kyoto", L"Temple"};
    p.rating = 0;
    p.text = L"  kyoto \t temple ";
    CHECK(p.describe() == L"Text: \"kyoto temple\", Keyword: Kyoto, Temple");
    set_language(Lang::Ko);
    CHECK(p.describe() == L"글자: \"kyoto temple\", 키워드: Kyoto, Temple");
    set_language(Lang::En);
}

void test_filters_version() {
    PhotoFilter rated;
    rated.rating = 3;
    FilterBook plain;
    plain.by_source["k"] = rated;
    CHECK(plain.dump() == R"({"version":1,"lock":false,"by_source":{"k":{"enabled":true,"op":"ge","rating":3,"flags":[],"labels":[]}}})");

    FilterBook with_text = plain;
    PhotoFilter t;
    t.text = L"kyoto temple";
    t.keywords = {L"Kyoto", L"교토"};
    with_text.by_source["t"] = t;
    const std::string d = with_text.dump();
    CHECK(d.starts_with("{\"version\":2,") && d.find("\"text\":\"kyoto temple\"") != std::string::npos);
    FilterBook back = parse(d, FilterBook::Read::Ok);
    CHECK(back.by_source == with_text.by_source && back.dump() == d);
    PhotoFilter only_kw;   // keywords alone make version 2 too
    only_kw.keywords = {L"Kyoto"};
    FilterBook kw;
    kw.by_source["x"] = only_kw;
    CHECK(kw.dump().starts_with("{\"version\":2,"));

    FilterBook newer = parse(R"({"version":3,"by_source":{"k":{"rating":3,"text":"abc"}}})", FilterBook::Read::Newer);
    CHECK(newer.by_source.at("k").rating == 3 && newer.by_source.at("k").text == L"abc");
    FilterBook odd = parse(R"({"version":2,"by_source":{"k":{"rating":3,"text":5,"keywords":"x"},"j":{"keywords":["Kyoto",7,"kyoto","a, b"]}}})",
                           FilterBook::Read::Ok);
    CHECK(odd.by_source.at("k").rating == 3 && odd.by_source.at("k").text.empty() && odd.by_source.at("k").keywords.empty());
    CHECK(odd.by_source.at("j").keywords == (Words{L"Kyoto", normalize_keyword(L"a, b")}));   // 7 skipped, "kyoto" is a second Kyoto, the comma goes through normalize_keyword
}

void test_rules_table() {
    using F = RuleField;
    using O = RuleOp;
    const std::vector<O> text4 = {O::Contains, O::NotContains, O::Is, O::IsEmpty};
    CHECK(rule_ops(F::FileName) == (std::vector<O>{O::Contains, O::NotContains, O::Is}));
    CHECK(rule_ops(F::Keyword) == (std::vector<O>{O::Contains, O::NotContains, O::Is, O::IsNot, O::IsEmpty}));
    CHECK(rule_ops(F::AnyText) == (std::vector<O>{O::Contains, O::NotContains}));
    for (const F f : {F::Title, F::Caption, F::Creator, F::Copyright, F::Sublocation, F::City, F::State, F::Country, F::Camera, F::Lens})
        CHECK(rule_ops(f) == text4);
    CHECK(rule_ops(F::CaptureDate) == (std::vector<O>{O::InLastDays, O::Before, O::After, O::Between}));
    CHECK(rule_ops(F::Rating) == (std::vector<O>{O::AtLeast, O::AtMost, O::Is}));
    CHECK(rule_ops(F::Flag) == (std::vector<O>{O::Is, O::IsNot}) && rule_ops(F::Label) == (std::vector<O>{O::Is, O::IsNot}));
    CHECK(rule_ops(F::Edited) == (std::vector<O>{O::Is}));
    CHECK(rule_ops(F::FileType) == (std::vector<O>{O::Is, O::IsNot}) && rule_ops(F::Film) == (std::vector<O>{O::Is, O::IsNot}));
    for (int i = 0; i <= int(F::Film); ++i) {
        const SmartRule d = default_rule(F(i));
        CHECK(d.field == F(i) && d.op == rule_ops(F(i)).front() && d.text.empty() && d.number == 0 && d.day == 0 && d.day2 == 0);
    }

    SmartRule r;   // Keyword Contains, empty
    CHECK(!rule_valid(r));
    r.text = L"kyoto";
    CHECK(rule_valid(r));
    r.op = RuleOp::IsEmpty;
    CHECK(rule_valid(r));
    r = default_rule(F::Rating);
    CHECK(rule_valid(r));   // AtLeast 0
    r.number = 6;
    CHECK(!rule_valid(r));
    r.number = -1;
    CHECK(!rule_valid(r));
    r = default_rule(F::CaptureDate);
    r.number = 0;
    CHECK(!rule_valid(r));   // InLastDays 0
    r.number = 36500;
    CHECK(rule_valid(r));
    r.number = 36501;
    CHECK(!rule_valid(r));
    r = default_rule(F::Keyword);
    r.op = RuleOp::AtLeast;
    r.text = L"x";
    CHECK(!rule_valid(r));   // a pair that is not in the table
    r = default_rule(F::Film);
    r.op = RuleOp::Is;
    CHECK(rule_valid(r));    // "" = Film None
    r = default_rule(F::Flag);
    r.number = 3;
    CHECK(!rule_valid(r));
    r = default_rule(F::Edited);
    r.number = 2;
    CHECK(!rule_valid(r));
    r = default_rule(F::FileType);
    CHECK(!rule_valid(r));   // Is with no extension
}

SmartRule rule(RuleField f, RuleOp op, std::wstring text = {}, int number = 0, int32_t day = 0, int32_t day2 = 0) {
    SmartRule r;
    r.field = f;
    r.op = op;
    r.text = std::move(text);
    r.number = number;
    r.day = day;
    r.day2 = day2;
    return r;
}

bool hit(const SmartRule& r, const PhotoState& s, int32_t today = 0) {
    SmartRules rs;
    rs.rules = {r};
    CHECK(rule_valid(r));
    return rs.matches(s, today);
}

IndexEntry taken_on(const char* date) {
    IndexEntry e;
    e.taken = std::string(date) + " 10:00:00";
    return e;
}

void test_rules_match() {
    using F = RuleField;
    using O = RuleOp;
    const SearchFacts f = search_facts(here(L"C:\\p\\DSC.ARW"), kyoto_meta());
    PhotoState s = state_with(&f, PhotoMeta{4, Flag::Pick, Label::Red});
    s.edited = true;
    s.film = "kodak_portra_400";
    IndexEntry e;
    e.make = "SONY";
    e.model = "ILCE-7M4";
    e.lens = "FE 24-70mm";
    s.index = e;

    CHECK(hit(rule(F::FileName, O::Contains, L"dsc"), s) && hit(rule(F::FileName, O::Is, L"dsc.arw"), s) && !hit(rule(F::FileName, O::Is, L"dsc"), s));
    CHECK(hit(rule(F::FileName, O::NotContains, L"xyz"), s) && !hit(rule(F::FileName, O::NotContains, L"DSC"), s));
    CHECK(hit(rule(F::Keyword, O::Contains, L"kyo"), s) && !hit(rule(F::Keyword, O::NotContains, L"kyo"), s));   // "Japan > Kyoto"
    CHECK(hit(rule(F::Keyword, O::Is, L"TEMPLE"), s) && !hit(rule(F::Keyword, O::Is, L"kyoto"), s));
    CHECK(hit(rule(F::Keyword, O::IsNot, L"kyoto"), s) && !hit(rule(F::Keyword, O::IsNot, L"temple"), s));
    CHECK(!hit(rule(F::Keyword, O::IsEmpty), s));
    const SearchFacts bare = search_facts(L"C:\\p\\x.arw", PhotoMetadata{});
    CHECK(hit(rule(F::Keyword, O::IsEmpty), state_with(&bare)) && hit(rule(F::Title, O::IsEmpty), state_with(&bare)));
    CHECK(hit(rule(F::Keyword, O::IsEmpty), state_with(nullptr)) && !hit(rule(F::Keyword, O::Contains, L"a"), state_with(nullptr)));
    CHECK(hit(rule(F::AnyText, O::Contains, L"kyoto"), s) && hit(rule(F::AnyText, O::NotContains, L"osaka"), s));
    CHECK(hit(rule(F::City, O::Is, L"kyoto"), s) && hit(rule(F::Title, O::IsEmpty), s) && !hit(rule(F::City, O::IsEmpty), s));
    CHECK(hit(rule(F::Camera, O::Contains, L"sony"), s) && camera_text(e) == L"SONY ILCE-7M4" && hit(rule(F::Camera, O::Is, L"sony ilce-7m4"), s));
    CHECK(hit(rule(F::Lens, O::Contains, L"24-70"), s) && !hit(rule(F::Lens, O::IsEmpty), s));
    CHECK(hit(rule(F::Rating, O::AtLeast, L"", 4), s) && !hit(rule(F::Rating, O::AtLeast, L"", 5), s) && hit(rule(F::Rating, O::AtMost, L"", 4), s) &&
          hit(rule(F::Rating, O::Is, L"", 4), s) && !hit(rule(F::Rating, O::Is, L"", 3), s));
    CHECK(hit(rule(F::Flag, O::Is, L"", int(Flag::Pick)), s) && hit(rule(F::Flag, O::IsNot, L"", int(Flag::Reject)), s) &&
          !hit(rule(F::Flag, O::Is, L"", int(Flag::None)), s));
    CHECK(hit(rule(F::Label, O::Is, L"", int(Label::Red)), s) && !hit(rule(F::Label, O::IsNot, L"", int(Label::Red)), s));
    CHECK(hit(rule(F::Edited, O::Is, L"", 1), s) && !hit(rule(F::Edited, O::Is, L"", 0), s));
    CHECK(hit(rule(F::FileType, O::Is, L"ARW"), s) && hit(rule(F::FileType, O::IsNot, L"dng"), s) && !hit(rule(F::FileType, O::Is, L"dng"), s));
    CHECK(hit(rule(F::Film, O::Is, L"kodak_portra_400"), s) && !hit(rule(F::Film, O::Is, L""), s) && hit(rule(F::Film, O::IsNot, L""), s));
    PhotoState none_film = s;
    none_film.film.clear();
    CHECK(hit(rule(F::Film, O::Is, L""), none_film) && !hit(rule(F::Film, O::Is, L"kodak_portra_400"), none_film));

    // not indexed: the camera is empty, a date never matches
    PhotoState bare_state = state_with(&f);
    CHECK(hit(rule(F::Camera, O::IsEmpty), bare_state) && !hit(rule(F::Camera, O::Contains, L"sony"), bare_state));
    const int32_t today = *parse_day("2026-12-17");
    const auto date = [&](const char* d) {
        PhotoState x = state_with(&f);
        x.index = taken_on(d);
        return x;
    };
    const auto d = [](const char* t) { return *parse_day(t); };
    const SmartRule last7 = rule(F::CaptureDate, O::InLastDays, L"", 7);
    CHECK(hit(last7, date("2026-12-11"), today) && hit(last7, date("2026-12-17"), today) && !hit(last7, date("2026-12-10"), today) &&
          !hit(last7, date("2026-12-18"), today));
    const SmartRule before = rule(F::CaptureDate, O::Before, L"", 0, d("2026-12-17"));
    CHECK(hit(before, date("2026-12-16"), today) && !hit(before, date("2026-12-17"), today));
    const SmartRule after = rule(F::CaptureDate, O::After, L"", 0, d("2026-12-17"));
    CHECK(hit(after, date("2026-12-18"), today) && !hit(after, date("2026-12-17"), today));
    const SmartRule between = rule(F::CaptureDate, O::Between, L"", 0, d("2026-12-20"), d("2026-12-10"));   // swapped: still 12-10..12-20
    CHECK(hit(between, date("2026-12-10"), today) && hit(between, date("2026-12-20"), today) && hit(between, date("2026-12-15"), today) &&
          !hit(between, date("2026-12-21"), today) && !hit(between, date("2026-12-09"), today));
    PhotoState no_time = state_with(&f);
    no_time.index = IndexEntry{};   // indexed, but no capture time
    for (const SmartRule& r : {last7, before, after, between}) CHECK(!hit(r, no_time, today) && !hit(r, bare_state, today));
    CHECK(day_of(86'400'000LL * 5 + 3) == 5 && day_of(0) == 0 && day_of(86'399'999) == 0);
    CHECK(day_text(today) == "2026-12-17" && !parse_day("2026-13-01") && !parse_day("2026-1-5") && !parse_day("x") && !parse_day(""));
    CHECK(parse_day("1970-01-01") == 0);
}

void test_rules_any_all() {
    const SearchFacts f = search_facts(L"C:\\p\\a.arw", kyoto_meta());
    const PhotoState s = state_with(&f, meta(4));
    SmartRules rs;
    CHECK(!rs.matches(s, 0));   // no rules: nothing
    rs.any = true;
    CHECK(!rs.matches(s, 0));
    rs.rules = {rule(RuleField::Keyword, RuleOp::Contains, L"kyoto"), rule(RuleField::Rating, RuleOp::AtLeast, L"", 5)};
    rs.any = false;
    CHECK(!rs.matches(s, 0));   // only one holds
    rs.any = true;
    CHECK(rs.matches(s, 0));
    CHECK(!rs.needs_index());
    rs.rules.push_back(rule(RuleField::Lens, RuleOp::IsEmpty));
    CHECK(rs.needs_index());
}

void test_rules_json() {
    const std::string ex =
        R"({"any":false,"rules":[{"f":"keyword","op":"contains","v":"Kyoto"},{"f":"rating","op":"ge","n":3},{"f":"date","op":"between","d":"2026-01-01","d2":"2026-01-31"},{"f":"flag","op":"is_not","v":"reject"}]})";
    const auto rs = smart_rules_from_json(ex);
    CHECK(rs && rs->rules.size() == 4 && !rs->any && rs->rules[1].number == 3 && rs->rules[3].number == int(Flag::Reject));
    CHECK(rs && smart_rules_json(*rs) == ex);
    CHECK(rs && smart_rules_from_json(smart_rules_json(*rs)) == rs);
    const std::string more =
        R"({"any":true,"rules":[{"f":"film","op":"is","v":""},{"f":"edited","op":"is","n":1},{"f":"date","op":"last_days","n":30},{"f":"date","op":"before","d":"2026-05-01"},{"f":"label","op":"is","v":"red"},{"f":"title","op":"empty"},{"f":"file_type","op":"is","v":"arw"},{"f":"camera","op":"not_contains","v":"교토"}]})";
    const auto m = smart_rules_from_json(more);
    CHECK(m && m->any && smart_rules_json(*m) == more);
    // m2: a rule that cannot be valid (a flag or label number past its table) is never written
    for (const RuleField f : {RuleField::Flag, RuleField::Label}) {
        SmartRules oob;
        oob.rules.push_back(default_rule(f));
        oob.rules[0].number = 9;
        bool refused = false;
        try {
            smart_rules_json(oob);
        } catch (const std::invalid_argument&) {
            refused = true;
        }
        CHECK(refused);
    }
    const auto bad = [](const char* json) { return !smart_rules_from_json(json).has_value(); };
    CHECK(bad(R"({"any":false,"rules":[{"f":"gps","op":"contains","v":"x"}]})"));
    CHECK(bad(R"({"any":false,"rules":[{"f":"keyword","op":"near","v":"x"}]})"));
    CHECK(bad(R"({"any":false,"rules":[{"f":"keyword","op":"ge","v":"x","n":3}]})"));   // a pair that is not in the table (the value is valid)
    CHECK(bad(R"({"any":false,"rules":[{"f":"rating","op":"ge","n":"3"}]})"));         // the wrong type
    CHECK(bad(R"({"any":false,"rules":[{"f":"keyword","op":"contains","v":""}]})"));   // an empty text
    CHECK(bad(R"({"any":false,"rules":[{"f":"rating","op":"ge","n":9}]})"));
    CHECK(bad(R"({"any":false,"rules":[{"f":"date","op":"before","d":"2026-02-30"}]})"));
    CHECK(bad(R"({"any":false,"rules":[{"f":"flag","op":"is","v":"star"}]})"));
    CHECK(bad(R"({"any":false,"rules":[{"f":"keyword","op":"contains","v":"ok"},{"f":"gps","op":"is","v":"x"}]})"));   // one bad: all bad
    CHECK(bad(R"({"any":false,"rules":[]})") && bad(R"({"any":false})") && bad(R"({"rules":[{"f":"title","op":"empty"}]})"));
    CHECK(bad("") && bad("[]") && bad("not json"));
    std::string many = R"({"any":false,"rules":[)";
    for (int i = 0; i < 21; ++i) many += std::string(i ? "," : "") + R"({"f":"title","op":"empty"})";
    CHECK(bad((many + "]}").c_str()));
}

void test_base_members() {
    const std::vector<PhotoRef> all = photos(5);
    // photos 0..4: rating 0 2 3 4 0; 1..3 are in the base (rating >= 1); only photo 3 is picked
    const auto state_of = [](const PhotoRef& p) {
        const int i = int(p.size) - 100;
        const int rating[] = {0, 2, 3, 4, 0};
        return PhotoState{meta(rating[i], i == 3 ? Flag::Pick : Flag::None), false, true};
    };
    SmartRules base;
    base.rules = {rule(RuleField::Rating, RuleOp::AtLeast, L"", 1)};
    PhotoFilter picked;
    picked.flags = {Flag::Pick};
    FilterResult r = filter_indices(all, picked, state_of, std::nullopt, &base, 0);
    CHECK(r.members == 3 && r.matched == 1 && r.indices == std::vector<size_t>{3} && r.total == 5 && r.known == 5);
    CHECK(filtered_count_pieces(r, picked)[0] == L"1 of 3 photos" && filtered_count_text(r, picked).starts_with(L"1 of 3 photos"));
    r = filter_indices(all, PhotoFilter{}, state_of, std::nullopt, &base, 0);   // no filter: the base's members
    CHECK(r.members == 3 && r.matched == 3 && (r.indices == std::vector<size_t>{1, 2, 3}) && !r.active);
    CHECK(filtered_count_text(r, PhotoFilter{}) == L"3 photos");
    r = filter_indices(all, picked, state_of, photo(0), &base, 0);   // photo 0 is outside the base: kept, once, not counted
    CHECK((r.indices == std::vector<size_t>{0, 3}) && r.members == 3 && r.matched == 1);
    r = filter_indices(all, picked, state_of, photo(2), &base, 0);   // in the base, not picked: kept
    CHECK((r.indices == std::vector<size_t>{2, 3}) && r.members == 3 && r.matched == 1);
    r = filter_indices(all, PhotoFilter{}, state_of, std::nullopt);   // no base: all of them
    CHECK(r.members == 5 && r.indices.size() == 5);
    SmartRules empty_base;   // no rules: nothing
    r = filter_indices(all, PhotoFilter{}, state_of, std::nullopt, &empty_base, 0);
    CHECK(r.members == 0 && r.indices.empty());
}

void test_perf() {
    constexpr int kN = 10'000;
    const int32_t today = *parse_day("2026-12-17");
    std::vector<PhotoRef> all;
    std::vector<PhotoMetadata> metas;
    std::vector<PhotoState> states;
    all.reserve(kN);
    for (int i = 0; i < kN; ++i) {
        wchar_t name[40];
        std::swprintf(name, 40, L"IMG_%05d.ARW", i);
        PhotoRef p{std::filesystem::path(L"C:\\perf") / name, 1000u + unsigned(i), 5000 + i};
        PhotoMetadata m;
        m.keywords = {L"Japan > Kyoto", i % 2 ? L"Osaka" : L"Kyoto", L"Temple", L"Autumn", L"Street"};
        m.fields[size_t(MetaField::Title)] = L"Evening at the temple " + std::to_wstring(i);
        m.fields[size_t(MetaField::City)] = L"Kyoto";
        PhotoState s;
        s.meta = meta(i % 6);
        s.film = "kodak_portra_400";
        IndexEntry e;
        e.photo = p;
        e.taken = "2026-12-10 10:00:00";
        e.make = "SONY";
        e.model = "ILCE-7M4";
        e.lens = "FE 24-70mm F2.8 GM";
        s.index = e;
        all.push_back(std::move(p));
        metas.push_back(std::move(m));
        states.push_back(std::move(s));
    }
    std::vector<SearchFacts> facts;
    facts.reserve(kN);
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kN; ++i) facts.push_back(search_facts(all[size_t(i)].path, metas[size_t(i)]));
    const double facts_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    for (int i = 0; i < kN; ++i) states[size_t(i)].search = &facts[size_t(i)];
    std::cout << "perf: facts_ms=" << facts_ms << std::endl;

    PhotoFilter f;
    f.text = L"kyo tem";
    f.keywords = {L"Kyoto"};
    f.rating = 2;
    SmartRules base;
    base.rules = {rule(RuleField::Keyword, RuleOp::Contains, L"japan"), rule(RuleField::CaptureDate, RuleOp::InLastDays, L"", 3650),
                  rule(RuleField::Camera, RuleOp::Contains, L"sony"), rule(RuleField::Rating, RuleOp::AtLeast, L"", 1),
                  rule(RuleField::Film, RuleOp::Is, L"kodak_portra_400")};
    for (const SmartRule& r : base.rules) CHECK(rule_valid(r));
    std::vector<double> ms;
    FilterResult r;
    for (int run = 0; run < 5; ++run) {
        size_t k = 0;
        const auto state_of = [&](const PhotoRef&) { return states[k++]; };
        const auto t = std::chrono::steady_clock::now();
        r = filter_indices(all, f, state_of, std::nullopt, &base, today);
        ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
    }
    std::ranges::sort(ms);
    std::cout << "perf: pass_ms=" << ms[2] << std::endl;
    CHECK(r.members == 8333 && r.matched > 0 && r.matched < r.members);   // rating >= 1: 5 of 6
    CHECK(ms[2] <= 100.0);
}

}  // namespace

int main() {
    test_search_words();
    test_text_match();
    test_keyword_match();
    test_and_with_attrs();
    test_describe_text();
    test_filters_version();
    test_rules_table();
    test_rules_match();
    test_rules_any_all();
    test_rules_json();
    test_base_members();
    test_perf();
    test_matches();
    test_filter_indices();
    test_sticky_open();
    test_keep_copy();
    test_empty();
    test_partial();
    test_describe_and_head();
    test_speed();
    test_book();
    test_book_sources();
    test_carry_selection();
    test_unlock();
    return check_result();
}
