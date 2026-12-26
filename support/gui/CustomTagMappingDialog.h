#pragma once

#include "support/import/NimbyCustomTagRules.h"

#include <QDialog>
#include <QGroupBox>
#include <QStringList>

class QTableWidget;

namespace railweave::gui {

std::vector<import::CustomStationTagRule> loadSavedCustomTagRules();
bool saveCustomTagRules(const std::vector<import::CustomStationTagRule>& rules);

class CustomTagMappingWidget final : public QGroupBox {
public:
    explicit CustomTagMappingWidget(QWidget* parent,
                                    const std::vector<import::NimbyRawTag>& availableTags = {});
    void resetDefaults();
    bool save();

private:
    void refresh(int row);
    void editRule(int row);
    void moveRule(int delta);
    void importJson();
    void exportJson();

    QTableWidget* table_ = nullptr;
    std::vector<import::CustomStationTagRule> rules_;
    QStringList paths_;
    QStringList names_;
    bool dirty_ = false;
};

class CustomTagMappingDialog final : public QDialog {
public:
    CustomTagMappingDialog(QWidget* parent, const std::vector<import::NimbyRawTag>& availableTags);
};

}  // namespace railweave::gui
