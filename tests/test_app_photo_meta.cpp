// app_photo_meta: the photo info model (plan 14b task 5, P14b-R9): what a key or a menu item asks for, applied to a PhotoMeta. Pure.
#include "app/library_steps.hpp"
#include "app/photo_meta.hpp"
#include "tests/check.hpp"

using namespace otaru::app;

namespace {

void test_valid() {
    CHECK(valid(PhotoMeta{}));
    for (int r = 0; r <= 5; ++r) CHECK(valid(PhotoMeta{r, Flag::None, Label::None}));
    CHECK(!valid(PhotoMeta{6, Flag::None, Label::None}));
    CHECK(!valid(PhotoMeta{-1, Flag::None, Label::None}));
    CHECK(valid(PhotoMeta{5, Flag::Reject, Label::Purple}));
    CHECK(!valid(PhotoMeta{0, Flag(3), Label::None}));
    CHECK(!valid(PhotoMeta{0, Flag::None, Label(6)}));
    CHECK(PhotoMeta{} == PhotoMeta{0, Flag::None, Label::None});
    CHECK(!(PhotoMeta{1, Flag::None, Label::None} == PhotoMeta{}));
}

void test_rating() {
    PhotoMeta m;
    for (int r = 0; r <= 5; ++r) {
        m = apply(m, MetaChange{r, {}, {}});
        CHECK(m.rating == r && m.flag == Flag::None && m.label == Label::None);
    }
    // nothing is clamped: a change the UI builds is valid, and apply passes it on as it is
    CHECK(apply(PhotoMeta{}, MetaChange{6, {}, {}}).rating == 6);
    CHECK(!valid(apply(PhotoMeta{}, MetaChange{-1, {}, {}})));
}

void test_flag() {
    PhotoMeta m{3, Flag::None, Label::Blue};
    m = apply(m, MetaChange{{}, Flag::Pick, {}});
    CHECK((m == PhotoMeta{3, Flag::Pick, Label::Blue}));
    m = apply(m, MetaChange{{}, Flag::Reject, {}});
    CHECK((m == PhotoMeta{3, Flag::Reject, Label::Blue}));
    m = apply(m, MetaChange{{}, Flag::None, {}});
    CHECK((m == PhotoMeta{3, Flag::None, Label::Blue}));
}

void test_label() {
    PhotoMeta m{2, Flag::Pick, Label::None};
    m = apply(m, MetaChange{{}, {}, Label::Red});
    CHECK((m == PhotoMeta{2, Flag::Pick, Label::Red}));
    m = apply(m, MetaChange{{}, {}, Label::Red});   // the same colour again clears
    CHECK((m == PhotoMeta{2, Flag::Pick, Label::None}));
    m = apply(m, MetaChange{{}, {}, Label::Green});
    m = apply(m, MetaChange{{}, {}, Label::Yellow});   // a different one replaces
    CHECK(m.label == Label::Yellow);
    m = apply(m, MetaChange{{}, {}, Label::Purple});   // Purple only by menu: apply does not care
    CHECK(m.label == Label::Purple);
    m = apply(m, MetaChange{{}, {}, Label::None});   // None clears
    CHECK(m.label == Label::None);
    m = apply(m, MetaChange{{}, {}, Label::None});
    CHECK(m.label == Label::None);
    CHECK(m.rating == 2 && m.flag == Flag::Pick);
}

void test_control_of() {
    CHECK(control_of(MetaChange{4, {}, {}}) == "rating");
    CHECK(control_of(MetaChange{0, {}, {}}) == "rating");
    CHECK(control_of(MetaChange{{}, Flag::Pick, {}}) == "flag");
    CHECK(control_of(MetaChange{{}, {}, Label::Blue}) == "label");
    CHECK(control_of(MetaChange{}).empty());
}

// plan 14c task 1 (14b final review M3): which journal kinds change what the film thumbnails show
void test_group_changes_look() {
    CHECK(group_changes_look("paste") && group_changes_look("preset") && group_changes_look("reset") && group_changes_look("orient"));   // plan 15c: Rotate / Flip
    CHECK(!group_changes_look("meta") && !group_changes_look("collection"));
    CHECK(!group_changes_look("preset_list") && !group_changes_look("collection_list"));   // lists, not pictures
    CHECK(group_changes_look("") && group_changes_look("something_newer"));   // unknown: ask again, the safe side
}

}  // namespace

int main() {
    test_valid();
    test_rating();
    test_flag();
    test_label();
    test_control_of();
    test_group_changes_look();
    return check_result();
}
