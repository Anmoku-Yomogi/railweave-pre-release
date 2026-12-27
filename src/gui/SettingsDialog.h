#pragma once

#include "core/Data.h"
#include "gui/AppSettings.h"

#include <QDialog>
#include <functional>
#include <optional>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QSpinBox;
class QTableWidget;
class QTreeWidget;

namespace railweave::gui {

/// 偏好设置与可自定义快捷键配置对话框。
class SettingsDialog : public QDialog {
    Q_OBJECT

public:
    explicit SettingsDialog(QWidget* parent = nullptr,
                            const core::StationLevelConfig* levelConfig = nullptr,
                            const core::ProjectEditorDefaults* projectDefaults = nullptr);

    QSpinBox* defaultDwellSpin() const { return defaultDwellSpin_; }
    QComboBox* branchSectionTypeCombo() const { return branchSectionTypeCombo_; }
    QComboBox* defaultNewStationLevelCombo() const { return defaultNewStationLevelCombo_; }
    QCheckBox* promptContinuousBranchCheck() const { return promptContinuousBranchCheck_; }
    QuickSectionType selectedBranchSectionType() const;
    int selectedDefaultNewStationLevel() const;
    bool selectedAllowSignalBoxTurnback() const;
    QCheckBox* allowSignalBoxTurnbackCheck() const { return allowSignalBoxTurnbackCheck_; }
    QComboBox* doubleTrackHandednessCombo() const { return doubleTrackHandednessCombo_; }
    QCheckBox* smartSnapDragCheck() const { return smartSnapDragCheck_; }
    QComboBox* lodOverviewMinLevelCombo() const { return lodOverviewMinLevelCombo_; }
    QComboBox* lodMidMinLevelCombo() const { return lodMidMinLevelCombo_; }
    QComboBox* lodNearMinLevelCombo() const { return lodNearMinLevelCombo_; }
    QSpinBox* lodOverviewMaxZoomSpin() const { return lodOverviewMaxZoomSpin_; }
    QSpinBox* lodMidMaxZoomSpin() const { return lodMidMaxZoomSpin_; }
    QSpinBox* lodNearMaxZoomSpin() const { return lodNearMaxZoomSpin_; }
    QSpinBox* lodSignalBoxMinZoomSpin() const { return lodSignalBoxMinZoomSpin_; }
    QSpinBox* lodDepotMinZoomSpin() const { return lodDepotMinZoomSpin_; }
    QCheckBox* lodAutoPromoteJunctionsCheck() const { return lodAutoPromoteJunctionsCheck_; }
    QTreeWidget* nimbyTagRulesTree() const { return nimbyTagRulesTree_; }
    QWidget* customTagRulesSection() const { return customTagRulesSection_; }
    QTableWidget* shortcutTable() const { return shortcutTable_; }

    QTableWidget* defaultYardTemplateTable() const { return yardTemplates_; }
    QComboBox* defaultYardTemplateCombo(int level) const;

private slots:
    void onSaveClicked();
    void onResetAllDefaults();
    void onResetShortcutsOnly();

private:
    QTableWidget* yardTemplates_ = nullptr;
    void clearYardTemplates();
    void refreshYardTemplates();
    void buildUi();
    void loadFromSettings();

    QSpinBox* defaultDwellSpin_ = nullptr;
    QComboBox* crossMidnightCombo_ = nullptr;
    QCheckBox* showSecondsCheck_ = nullptr;
    QCheckBox* showGridCheck_ = nullptr;
    QCheckBox* snapGridCheck_ = nullptr;
    QDoubleSpinBox* gridSizeSpin_ = nullptr;
    QComboBox* branchSectionTypeCombo_ = nullptr;
    QComboBox* defaultNewStationLevelCombo_ = nullptr;
    QCheckBox* allowSignalBoxTurnbackCheck_ = nullptr;
    QCheckBox* promptContinuousBranchCheck_ = nullptr;
    QComboBox* doubleTrackHandednessCombo_ = nullptr;
    QCheckBox* smartSnapDragCheck_ = nullptr;

    core::StationLevelConfig levelConfig_;
    std::optional<core::ProjectEditorDefaults> projectDefaults_;

    QComboBox* lodOverviewMinLevelCombo_ = nullptr;
    QComboBox* lodMidMinLevelCombo_ = nullptr;
    QComboBox* lodNearMinLevelCombo_ = nullptr;
    QSpinBox* lodOverviewMaxZoomSpin_ = nullptr;
    QSpinBox* lodMidMaxZoomSpin_ = nullptr;
    QSpinBox* lodNearMaxZoomSpin_ = nullptr;
    QSpinBox* lodSignalBoxMinZoomSpin_ = nullptr;
    QSpinBox* lodDepotMinZoomSpin_ = nullptr;
    QCheckBox* lodAutoPromoteJunctionsCheck_ = nullptr;

    QTreeWidget* nimbyTagRulesTree_ = nullptr;
    QWidget* customTagRulesSection_ = nullptr;
    std::function<void()> commitCustomTagRules_;
    std::function<void()> resetCustomTagRules_;
    QTableWidget* shortcutTable_ = nullptr;
};

}  // namespace railweave::gui
