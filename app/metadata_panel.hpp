#pragma once
// The Library right card's Keywords, Keyword List and Metadata sections (plan 25 task 3, P25-R5..R7): three folding sections (SectionHeader),
// open at first, in one widget that the window puts under the Info section in a scroll area.
//   Keywords      the Keyword Tags box: the targets' keywords as text, ", " between, a "*" after those not on every target.
//   Keyword List  one kRowHeight row per KeywordRow: the check (every / some / none of the targets), the name indented by its depth, the file
//                 count at the right. A press on a keyword row asks on_list(keyword, add): add unless every target has it. A parent that is no
//                 keyword has no check and does nothing.
//   Metadata      eight fields, the name at the left, the box at the right at the Info section's value column x. A field whose targets differ
//                 shows an empty box and the hint "Mixed"; it is committed only with a non-empty text.
// A box is committed on Enter and when it loses the focus, with the MetadataView it was SHOWN for (so a window that changes its targets calls
// set_view, which commits the pending text first, before the targets change): keyword_diff(shown view, text) for the keywords box (nothing when it
// changes nothing), the text for a field (nothing when it is as shown). Esc puts the shown text back, calls on_leave (the window moves the focus
// to the grid) and commits nothing. enabled == false (no photo, a busy window, an unusable store): every box is read only and a press does nothing.
// The widget keeps no photo data; the callbacks are the window's to turn into one library step.
#include <QRectF>
#include <QWidget>

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "app/metadata_store.hpp"

class QLineEdit;

namespace otaru::app {

class SectionHeader;
class ListBody;
class FieldsBody;

class MetadataPanel : public QWidget {
public:
    explicit MetadataPanel(QWidget* parent);
    // Commits what is typed (with the view it was shown for), then shows `view` and the Keyword List `rows`.
    void set_view(MetadataView view, std::vector<KeywordRow> rows, bool enabled);
    void commit();           // commits what is typed in any box, as a loss of focus would (the window calls it before it closes or swaps the catalog, or walks the journal)
    void focus_keywords();   // the Keyword Tags box gets the focus and its text is selected (a folded Keywords section opens)
    bool typing() const;     // one of the boxes has the focus
    void retranslate();      // the titles, hints and names in the current language
    std::function<void(KeywordDiff)> on_keywords;
    std::function<void(MetaField, std::wstring)> on_field;
    std::function<void(std::wstring keyword, bool add)> on_list;   // R6
    std::function<void()> on_leave;                                // Esc: the window gives the focus to the grid
    // plan 26 (P26-R5): the arrow `›` at a keyword row's right end (kKeywordArrow wide, after the count): a press on it is on_filter_keyword(keyword, Ctrl held),
    // not on_list, and works while the boxes are read only (it asks for no edit; the window decides when it does nothing).
    std::function<void(std::wstring keyword, bool ctrl)> on_filter_keyword;
    void set_filter_keywords(std::vector<std::wstring>);   // the keywords of the filter shown: their arrows are drawn in accent, the others muted
    QRectF arrow_rect(size_t row) const;                   // in this widget's coordinates; empty for a parent row (no keyword) or a row that is not there
    QLineEdit* keyword_edit() const { return keywords_; }
    QLineEdit* field_edit(MetaField f) const { return fields_[size_t(f)]; }
    QRectF row_rect(size_t row) const;   // a Keyword List row, in this widget's coordinates
    const std::vector<KeywordRow>& rows() const { return rows_; }   // the Keyword List as shown (the window's self-tests read it)

protected:
    void mousePressEvent(QMouseEvent*) override;   // the list's rows (the list body ignores the press, so it comes up here)
    bool eventFilter(QObject*, QEvent*) override;   // Esc in a box

private:
    void commit_keywords();
    void commit_field(size_t i);
    void revert(QLineEdit* box);
    QString field_text(size_t i) const;   // what field i shows: its value, "" for a mixed one

    MetadataView view_;
    std::vector<KeywordRow> rows_;
    bool enabled_ = false;
    QString keywords_base_;   // the box's text as last shown or committed: a commit with the same text is nothing
    std::array<QString, kMetaFieldCount> base_;

    SectionHeader* head_keywords_;
    SectionHeader* head_list_;
    SectionHeader* head_meta_;
    QWidget* keywords_body_;
    QLineEdit* keywords_;
    ListBody* list_;
    FieldsBody* fields_body_;
    std::array<QLineEdit*, kMetaFieldCount> fields_;
};

}  // namespace otaru::app
