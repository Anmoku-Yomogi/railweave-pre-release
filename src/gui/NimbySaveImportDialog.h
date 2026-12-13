#pragma once

#include "import/NimbySaveStationImporter.h"
#include "import/NimbySaveSyncDiff.h"
#include "import/NimbySaveTimetableImporter.h"

#include <QDialog>
#include <QHash>
#include <QPointF>
#include <QString>
#include <memory>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QDragEnterEvent;
class QDragLeaveEvent;
class QDropEvent;
class QGroupBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTableWidgetItem;

namespace railweave::gui {

class QtSessionBridge;

/// 「导入NimbyRails存档」统一向导对话框（车站/轨道/信号场 + 列车种别/时刻表）。
class NimbySaveImportDialog : public QDialog {
    Q_OBJECT

public:
    NimbySaveImportDialog(
        QtSessionBridge* bridge,
        int defaultStationLevel,
        const QPointF& fallbackCenter,
        QWidget* parent = nullptr,
        app::DoubleTrackHandedness defaultHandedness = app::DoubleTrackHandedness::Left);

    /// 编程辅助接口：加载 `.nimbyrails5` 存档并构建增量导入预演计划。
    bool loadSaveFile(const QString& filePath, QString* outError = nullptr);

    /// 以四态差异增量同步模式打开存档（可复用后台线程预解析结果以避免二次解压）。
    bool openInSyncDiffMode(
        const QString& savePath,
        std::shared_ptr<import::NimbySaveParseResult> preParsed = nullptr,
        QString* outError = nullptr);

    /// 执行当前勾选的增量导入或差异同步计划（单步可撤销 MacroCommand）。
    bool acceptImportNow();

    bool isSyncDiffMode() const { return syncDiffMode_; }
    int importedStationCount() const { return importedStationCount_; }
    int importedSignalBoxCount() const { return importedSignalBoxCount_; }
    int importedSectionCount() const { return importedSectionCount_; }
    int importedTrainTypeCount() const { return importedTrainTypeCount_; }
    int importedTemplateTrainCount() const { return importedTemplateTrainCount_; }
    int importedDispatchedTrainCount() const { return importedDispatchedTrainCount_; }
    const import::NimbyImportPlan& currentPlan() const { return plan_; }
    const import::NimbyTimetableImportPlan& currentTimetablePlan() const { return ttPlan_; }
    const import::NimbySyncDiffPlan& currentSyncDiffPlan() const { return diffPlan_; }
    QTabWidget* tabWidget() const { return tabs_; }
    QDoubleSpinBox* scaleMultiplierSpin() const { return spnScaleMultiplier_; }
    QDoubleSpinBox* targetSpacingSpin() const { return spnTargetSpacing_; }
    QDoubleSpinBox* minSpacingSpin() const { return spnMinSpacing_; }
    QCheckBox* autoInferLevelCheck() const { return chkAutoInferLevel_; }
    QCheckBox* importTrackSectionsCheck() const { return chkImportTrackSections_; }
    QCheckBox* includePlannedTracksCheck() const { return chkIncludePlannedTracks_; }
    QCheckBox* importTrackWaypointsCheck() const { return chkImportTrackWaypoints_; }
    QCheckBox* autoCreateSignalBoxesCheck() const { return chkAutoCreateSignalBoxes_; }
    QCheckBox* importTimetablesCheck() const { return chkImportTimetables_; }
    QCheckBox* splitRoundTripsCheck() const { return chkSplitRoundTrips_; }
    QCheckBox* expandDispatchesCheck() const { return chkExpandDispatches_; }
    QComboBox* operatingDayCombo() const { return cmbOperatingDay_; }
    QTableWidget* previewTable() const { return table_; }
    QTableWidget* timetablePreviewTable() const { return ttTable_; }
    QCheckBox* onlyDiffCheckBox() const { return chkOnlyDiff_; }
    QCheckBox* bindAndWatchCheckBox() const { return chkBindAndWatch_; }
    QGroupBox* splitProposalGroup() const { return splitProposalGroup_; }

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private slots:
    void onBrowseSaveClicked();
    void onOptionsChanged();
    void onTrackOptionsChanged();
    void onFilterChanged();
    void onSelectAllVisibleNew();
    void onUnselectAllVisibleNew();
    void onUnselectDepots();
    void onTableItemChanged(QTableWidgetItem* item);

    void onTimetableOptionsChanged();
    void onTimetableFilterChanged();
    void onTtSelectAllVisible();
    void onTtUnselectAllVisible();
    void onTtSelectScheduledOnly();
    void onTtBatchSetTrainType();
    void onTtTableItemChanged(QTableWidgetItem* item);
    void onOnlyDiffToggled(bool checked);
    void onSplitProposalItemChanged(QListWidgetItem* item);

private:
    void buildUi();
    import::NimbyStationImportOptions currentOptions() const;
    import::NimbyTimetableImportOptions currentTimetableOptions() const;
    void setDropHighlight(bool active);
    void rebuildPlan();
    void rebuildSyncDiffPlan();
    void rebuildSectionsOnly();
    void refreshEffectiveNetworkAndTimetables();
    void rebuildTimetablesOnly();
    void refreshTable();
    void refreshSplitProposalsUi();
    void refreshTimetableTable();
    void updateSummaryLabels();

    QtSessionBridge* bridge_ = nullptr;
    int defaultStationLevel_ = 0;
    QPointF fallbackCenter_;
    app::DoubleTrackHandedness defaultHandedness_ = app::DoubleTrackHandedness::Left;

    bool syncDiffMode_ = false;
    QString loadedSavePath_;
    import::NimbySaveParseResult parseResult_;
    bool hasLoadedSave_ = false;
    import::NimbyImportPlan plan_;
    import::NimbySyncDiffPlan diffPlan_;
    core::RailwayNetwork effectiveNetwork_;
    bool hasEffectiveNetwork_ = false;
    import::NimbyTimetableImportPlan ttPlan_;
    QHash<QString, bool> manualCheckOverrides_;
    QHash<QString, bool> ttSelectionOverrides_;
    QHash<QString, QString> ttTrainTypeOverrides_;
    QHash<QString, bool> diffStationOverrides_;
    QHash<QString, bool> diffSplitOverrides_;
    QHash<QString, bool> diffTimetableOverrides_;
    int importedStationCount_ = 0;
    int importedSignalBoxCount_ = 0;
    int importedSectionCount_ = 0;
    int importedTrainTypeCount_ = 0;
    int importedTemplateTrainCount_ = 0;
    int importedDispatchedTrainCount_ = 0;

    QLineEdit* editPath_ = nullptr;
    QLabel* lblSummary_ = nullptr;
    QTabWidget* tabs_ = nullptr;

    // 选项卡 1：车站与轨道拓扑
    QDoubleSpinBox* spnScaleMultiplier_ = nullptr;
    QDoubleSpinBox* spnTargetSpacing_ = nullptr;
    QDoubleSpinBox* spnMinSpacing_ = nullptr;
    QCheckBox* chkAutoSplitAlias_ = nullptr;
    QCheckBox* chkAutoAlignExisting_ = nullptr;
    QCheckBox* chkSkipUnnamed_ = nullptr;
    QCheckBox* chkAutoInferLevel_ = nullptr;
    QCheckBox* chkImportTrackSections_ = nullptr;
    QCheckBox* chkIncludePlannedTracks_ = nullptr;
    QCheckBox* chkImportTrackWaypoints_ = nullptr;
    QCheckBox* chkAutoCreateSignalBoxes_ = nullptr;

    QLineEdit* editSearch_ = nullptr;
    QCheckBox* chkOnlyIncremental_ = nullptr;
    QCheckBox* chkOnlyDiff_ = nullptr;
    QPushButton* btnSelectVisible_ = nullptr;
    QPushButton* btnUnselectVisible_ = nullptr;
    QPushButton* btnUnselectDepots_ = nullptr;
    QTableWidget* table_ = nullptr;
    QGroupBox* splitProposalGroup_ = nullptr;
    QListWidget* splitProposalList_ = nullptr;

    // 选项卡 2：列车种别与时刻表
    QCheckBox* chkImportTimetables_ = nullptr;
    QCheckBox* chkSplitRoundTrips_ = nullptr;
    QCheckBox* chkExpandDispatches_ = nullptr;
    QComboBox* cmbOperatingDay_ = nullptr;
    QCheckBox* chkAllowDirFallback_ = nullptr;
    QLineEdit* editTtSearch_ = nullptr;
    QPushButton* btnTtSelectAll_ = nullptr;
    QPushButton* btnTtUnselectAll_ = nullptr;
    QPushButton* btnTtSelectScheduled_ = nullptr;
    QPushButton* btnTtBatchTrainType_ = nullptr;
    QTableWidget* ttTable_ = nullptr;

    QCheckBox* chkBindAndWatch_ = nullptr;
    QLabel* lblSelectionFooter_ = nullptr;
    QPushButton* btnImport_ = nullptr;
};

}  // namespace railweave::gui
