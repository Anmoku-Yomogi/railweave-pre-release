#pragma once

#include "app/Commands.h"
#include "core/Data.h"
#include "gui/GraphicsItems.h"
#include "logic/TimeUtils.h"

#include <QDialog>
#include <QHash>
#include <QKeySequence>
#include <QObject>
#include <QString>
#include <QStringList>
#include <optional>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QSpinBox;
class QTableWidget;

namespace railweave::gui {

enum class QuickSectionType {
    Bidirectional = 0,
    DoubleTrack = 1,
    ForwardOnly = 2,
    BackwardOnly = 3
};

inline core::DefaultBranchSectionType toCoreBranchSectionType(QuickSectionType type) {
    switch (type) {
        case QuickSectionType::Bidirectional: return core::DefaultBranchSectionType::Bidirectional;
        case QuickSectionType::DoubleTrack: return core::DefaultBranchSectionType::DoubleTrack;
        case QuickSectionType::ForwardOnly: return core::DefaultBranchSectionType::ForwardOnly;
        case QuickSectionType::BackwardOnly: return core::DefaultBranchSectionType::BackwardOnly;
    }
    return core::DefaultBranchSectionType::Bidirectional;
}

inline QuickSectionType fromCoreBranchSectionType(core::DefaultBranchSectionType type) {
    switch (type) {
        case core::DefaultBranchSectionType::Bidirectional: return QuickSectionType::Bidirectional;
        case core::DefaultBranchSectionType::DoubleTrack: return QuickSectionType::DoubleTrack;
        case core::DefaultBranchSectionType::ForwardOnly: return QuickSectionType::ForwardOnly;
        case core::DefaultBranchSectionType::BackwardOnly: return QuickSectionType::BackwardOnly;
    }
    return QuickSectionType::Bidirectional;
}

inline QString quickSectionTypeLabel(QuickSectionType type) {
    switch (type) {
        case QuickSectionType::Bidirectional: return QStringLiteral("双向单线");
        case QuickSectionType::DoubleTrack: return QStringLiteral("对向双线 (复线)");
        case QuickSectionType::ForwardOnly: return QStringLiteral("单向正向");
        case QuickSectionType::BackwardOnly: return QStringLiteral("单向反向");
    }
    return QStringLiteral("双向单线");
}

inline QString doubleTrackHandednessLabel(app::DoubleTrackHandedness handedness) {
    return (handedness == app::DoubleTrackHandedness::Left)
               ? QStringLiteral("左行（左侧通行）")
               : QStringLiteral("右行（右侧通行）");
}

struct ShortcutSpec {
    QString id;
    QString category;
    QString label;
    QString defaultSequence;
};

/// 应用程序级用户偏好与快捷键管理器（基于 QSettings 持久化，零核心层耦合）。
class AppSettings : public QObject {
    Q_OBJECT

public:
    static AppSettings& instance();
    static const std::vector<ShortcutSpec>& defaultShortcutSpecs();

    int defaultDwellSeconds() const { return defaultDwellSeconds_; }
    void setDefaultDwellSeconds(int seconds);

    logic::CrossMidnightStyle defaultCrossMidnightStyle() const { return defaultCrossMidnightStyle_; }
    void setDefaultCrossMidnightStyle(logic::CrossMidnightStyle style);

    bool defaultShowSeconds() const { return defaultShowSeconds_; }
    void setDefaultShowSeconds(bool show);

    bool defaultShowGrid() const { return defaultShowGrid_; }
    void setDefaultShowGrid(bool show);

    bool defaultSnapToGrid() const { return defaultSnapToGrid_; }
    void setDefaultSnapToGrid(bool snap);

    double defaultGridSize() const { return defaultGridSize_; }
    void setDefaultGridSize(double size);

    QuickSectionType defaultBranchSectionType() const { return defaultBranchSectionType_; }
    void setDefaultBranchSectionType(QuickSectionType type);

    int defaultNewStationLevel() const { return defaultNewStationLevel_; }
    void setDefaultNewStationLevel(int level);

    bool promptStationDialogOnContinuousBranch() const {
        return promptStationDialogOnContinuousBranch_;
    }
    void setPromptStationDialogOnContinuousBranch(bool enabled);

    app::DoubleTrackHandedness defaultDoubleTrackHandedness() const {
        return defaultDoubleTrackHandedness_;
    }
    void setDefaultDoubleTrackHandedness(app::DoubleTrackHandedness handedness);

    bool defaultSmartSnapDrag() const { return defaultSmartSnapDrag_; }
    void setDefaultSmartSnapDrag(bool enabled);

    const LodDisplayConfig& lodDisplayConfig() const { return lodDisplayConfig_; }
    void setLodDisplayConfig(const LodDisplayConfig& config);

    QKeySequence shortcut(const QString& id) const;
    void setShortcut(const QString& id, const QKeySequence& seq);

    QString ocrHomePath() const { return ocrHomePath_; }
    void setOcrHomePath(const QString& path);

    QStringList ignoredConflictKeys() const { return ignoredConflictKeys_; }
    void setIgnoredConflictKeys(const QStringList& keys);
    void addIgnoredConflictKey(const QString& key);
    void clearIgnoredConflictKeys();

    void load();
    void save();
    void resetToDefaults();
    void resetShortcutsToDefaults();

signals:
    void settingsChanged();

private:
    explicit AppSettings(QObject* parent = nullptr);

    int defaultDwellSeconds_ = 60;
    logic::CrossMidnightStyle defaultCrossMidnightStyle_ = logic::CrossMidnightStyle::Extended24;
    bool defaultShowSeconds_ = false;
    bool defaultShowGrid_ = true;
    bool defaultSnapToGrid_ = false;
    double defaultGridSize_ = 40.0;
    QuickSectionType defaultBranchSectionType_ = QuickSectionType::Bidirectional;
    int defaultNewStationLevel_ = 0;
    bool promptStationDialogOnContinuousBranch_ = true;
    app::DoubleTrackHandedness defaultDoubleTrackHandedness_ = app::DoubleTrackHandedness::Left;
    bool defaultSmartSnapDrag_ = true;
    LodDisplayConfig lodDisplayConfig_;
    QHash<QString, QKeySequence> shortcuts_;
    QString ocrHomePath_;
    QStringList ignoredConflictKeys_;
};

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
    QComboBox* doubleTrackHandednessCombo() const { return doubleTrackHandednessCombo_; }
    QCheckBox* smartSnapDragCheck() const { return smartSnapDragCheck_; }
    QComboBox* lodOverviewMinLevelCombo() const { return lodOverviewMinLevelCombo_; }
    QComboBox* lodMidMinLevelCombo() const { return lodMidMinLevelCombo_; }
    QComboBox* lodNearMinLevelCombo() const { return lodNearMinLevelCombo_; }
    QSpinBox* lodOverviewMaxZoomSpin() const { return lodOverviewMaxZoomSpin_; }
    QSpinBox* lodMidMaxZoomSpin() const { return lodMidMaxZoomSpin_; }
    QSpinBox* lodNearMaxZoomSpin() const { return lodNearMaxZoomSpin_; }
    QSpinBox* lodSignalBoxMinZoomSpin() const { return lodSignalBoxMinZoomSpin_; }
    QCheckBox* lodAutoPromoteJunctionsCheck() const { return lodAutoPromoteJunctionsCheck_; }
    QTableWidget* shortcutTable() const { return shortcutTable_; }

private slots:
    void onSaveClicked();
    void onResetAllDefaults();
    void onResetShortcutsOnly();

private:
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
    QCheckBox* lodAutoPromoteJunctionsCheck_ = nullptr;

    QTableWidget* shortcutTable_ = nullptr;
};

}  // namespace railweave::gui
