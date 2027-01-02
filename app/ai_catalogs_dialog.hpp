#pragma once
// Settings › Catalogs AI Can See… (owner 2027-01-01): whether an AI program registered with otaru-mcp may see the catalogs ticked here or every one, under
// the warning of where the photos go. The ticks are kept while "All catalogs" is chosen.
#include <QDialog>

#include <filesystem>
#include <vector>

class QListWidget;
class QRadioButton;

namespace otaru::app {

class AiCatalogsDialog : public QDialog {
public:
    // catalogs: opened_catalogs; ticked: AppConfig::ai_catalogs (upper and lower case are the same)
    AiCatalogsDialog(const std::vector<std::filesystem::path>& catalogs, bool all, const std::vector<std::filesystem::path>& ticked, QWidget* parent);
    bool all() const;
    std::vector<std::filesystem::path> ticked() const;

private:
    std::vector<std::filesystem::path> catalogs_;
    QRadioButton* all_ = nullptr;
    QListWidget* list_ = nullptr;   // a row for each catalog, in their order
};

}  // namespace otaru::app
