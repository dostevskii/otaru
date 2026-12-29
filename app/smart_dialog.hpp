#pragma once
// The smart collection's rule window (plan 26 task 3, P26-R11): from the top the name box, "Match [all|any] of the following rules:", one kRowHeight row
// per rule (item box, comparison box, the value, [-]), [+ Add Rule], OK and Cancel. 1..kMaxRules rows: [-] is off at one row, [+] at kMaxRules. The value
// is what the item and the comparison ask for: a text box (FieldEdit), a spin box (a rating 0..5; a number of days 1..36500 and "days"), a QDateEdit
// (yyyy-MM-dd, a calendar; "is between" has two with "and" between), a box (flag, color label, edited, film: "None" and the films the owner gives; a
// stock that is not in the list is shown by its id and kept), or nothing ("is empty"). A new item resets the comparison to the item's first and the value
// to its default (default_rule; a date is today, a number of days 30). OK is off while the name is empty or a row is not a usable rule (rule_valid). The
// window is plain: the owner (MainWindow) shows it with exec(); the tests use it never shown.
#include <QDialog>

#include <string>
#include <vector>

#include "app/photo_filter.hpp"
#include "app/strings.hpp"

class QComboBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QVBoxLayout;

namespace otaru::app {

class ChoiceBox;

struct FilmName {
    std::string stock;   // the profile's stock id
    std::wstring name;   // what the box shows
};
struct SmartAnswer {
    std::wstring name;   // trimmed
    SmartRules rules;
};

Str smart_field_str(RuleField);   // the item's name in the window (the words other panels use, or this task's)
Str smart_op_str(RuleOp);         // the comparison's words

class SmartCollectionDialog : public QDialog {
public:
    SmartCollectionDialog(QWidget* parent, std::vector<FilmName> films);
    // The window's title, the name and the rules shown (a new one: one default_rule(Keyword), no name). More than kMaxRules are cut.
    void set(std::wstring title, std::wstring name, const SmartRules& rules);
    SmartAnswer answer() const;
    bool ok_enabled() const;
    size_t rows() const;
    void add_row();                     // [+]; nothing at kMaxRules
    void remove_row(size_t);            // [-]; nothing when one row is left (or the row is not there)
    void set_rule(size_t row, const SmartRule&);
    QComboBox* field_box(size_t row) const;   // tests
    QComboBox* op_box(size_t row) const;
    QComboBox* match_box() const;
    QLineEdit* name_edit() const;
    QWidget* value_widget(size_t row) const;   // the first value editor of the row (the only one but for "is between")

private:
    struct Row {
        QWidget* box;          // the whole row; the other pointers are its children
        ChoiceBox* field;
        ChoiceBox* op;
        QWidget* value;        // the first value editor
        QLabel* mid;           // "days" / "and", else hidden
        QWidget* value2;       // the second date of "is between", else null
        QPushButton* remove;
        QHBoxLayout* line;
        int kind = 0;          // what `value` / `value2` are (the .cpp's Kind)
    };
    SmartRule rule_of(const Row&) const;
    void fill_row(Row&, const SmartRule&);      // the boxes and the value editors for `rule`
    void add_rule_row(const SmartRule&);
    void refresh();                             // OK, [+] and [-] follow the rows
    size_t index_of(const QWidget* row_widget) const;
    void field_changed(size_t row);
    void op_changed(size_t row);

    std::vector<FilmName> films_;
    QLineEdit* name_;
    ChoiceBox* match_;
    QVBoxLayout* rows_layout_;
    QPushButton* add_ = nullptr;
    QPushButton* ok_ = nullptr;
    std::vector<Row> rows_;
    bool filling_ = false;   // a row is being filled: its boxes' signals mean nothing
};

}  // namespace otaru::app
