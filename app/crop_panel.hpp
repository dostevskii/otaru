#pragma once
// The Crop & Rotate section's body (plan 15c task 5, P15c-R11): from the top the tool button (the crop mode's own QAction, checked = crop mode),
// the Aspect box with the lock and swap buttons (W : H boxes while Custom), the Angle slider (Panel makes it from the section's one control) and four
// round buttons (rotate left, right, flip horizontal, vertical: their QActions). It changes no setting itself: its callbacks go to MainWindow, which
// makes the steps (Photo menu, keys and these buttons are one path). The aspect, lock and custom values are view settings (app.json).
#include <QWidget>

#include <array>
#include <functional>

class QAction;
class QLineEdit;
class QToolButton;
class QVBoxLayout;

namespace otaru::app {

class ChoiceBox;

class CropPanel : public QWidget {
public:
    explicit CropPanel(QWidget* parent);
    void add_angle(QWidget* angle);   // the Angle SliderRow, taken as a child, under the aspect rows and over the round buttons
    // The tool button (checkable) and the four buttons' actions: Rotate Left, Rotate Right, Flip Horizontal, Flip Vertical
    void set_actions(QAction* tool, const std::array<QAction*, 4>& turns);
    // The aspect box (AspectPreset index), the lock, the custom values: shown without a callback
    void show_aspect(int preset, bool lock, double custom_w, double custom_h);
    std::function<void(int)> on_aspect;
    std::function<void(bool)> on_lock;
    std::function<void()> on_swap;
    std::function<void(double, double)> on_custom;   // both boxes read, each 0.01..100
    ChoiceBox* aspect_box() const { return aspect_; }
    QToolButton* lock_button() const { return lock_; }
    QToolButton* swap_button() const { return swap_; }
    QToolButton* tool_button() const { return tool_; }
    const std::array<QToolButton*, 4>& turn_buttons() const { return turns_; }
    QWidget* custom_row() const { return custom_row_; }
    void retranslate();

private:
    void read_custom();
    QVBoxLayout* column_;
    QToolButton* tool_ = nullptr;
    ChoiceBox* aspect_ = nullptr;
    QToolButton *lock_ = nullptr, *swap_ = nullptr;
    QWidget* custom_row_ = nullptr;
    QLineEdit *cw_ = nullptr, *ch_ = nullptr;
    std::array<QToolButton*, 4> turns_{};
};

}  // namespace otaru::app
