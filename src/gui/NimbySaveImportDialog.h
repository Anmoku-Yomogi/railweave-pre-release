#pragma once

#include "import/NimbySaveStationImporter.h"
#include "import/NimbySaveTimetableImporter.h"
#include "gui/NimbyImportTask.h"

#include <QDialog>
#include <QElapsedTimer>
#include <QHash>
#include <QPointF>
#include <QSet>
#include <QString>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

class QCheckBox;
class QCloseEvent;
class QComboBox;
class QDoubleSpinBox;
class QDragEnterEvent;
class QDragLeaveEvent;
class QDropEvent;
class QFrame;
class QGroupBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QMenu;
class QProgressBar;
class QPushButton;
class QStackedWidget;
class QTabWidget;
class QTableWidget;
class QTableWidgetItem;
class QTreeWidget;
class QTreeWidgetItem;
class QVBoxLayout;
class QWidget;

namespace topodia::gui {

class QtSessionBridge;

/// 「导入NimbyRails存档」四步向导对话框（选择来源 -> 选择内容 -> 确认差异 -> 展示结果）。
/// 纯 Free 单向导入基类；Support 版差异同步向导通过子类扩展。
class NimbySaveImportDialog : public QDialog {
    Q_OBJECT

public:
    enum StepIndex {
        StepSource = 0,
        StepSelect = 1,
        StepConfirm = 2,
        StepResult = 3,
    };

    NimbySaveImportDialog(
        QtSessionBridge* bridge,
        int defaultStationLevel,
        const QPointF& fallbackCenter,
        QWidget* parent = nullptr,
        app::DoubleTrackHandedness defaultHandedness = app::DoubleTrackHandedness::Left);

    /// 编程辅助接口：加载 `.nimbyrails5` 存档并构建增量导入预演计划。
    bool loadSaveFile(const QString& filePath, QString* outError = nullptr);
    void loadSaveFileAsync(const QString& filePath);
    void acceptImportAsync();
    void cancelImportTask();
    bool importTaskRunning() const { return busy_; }

signals:
    void importTaskProgress(const QString& stage, quint64 completed, quint64 total, qint64 elapsedMs);
    void importTaskFinished(bool success);

public:

    /// 执行当前勾选的导入计划（单步可撤销 MacroCommand，不弹阻塞模态框）。
    virtual bool acceptImportNow();

    virtual bool isSyncDiffMode() const { return false; }
    bool hasCommittedImport() const { return hasCommittedImport_; }
    int currentStepIndex() const;
    void goToStep(int stepIndex);

    int importedStationCount() const { return importedStationCount_; }
    int importedSignalBoxCount() const { return importedSignalBoxCount_; }
    int importedSectionCount() const { return importedSectionCount_; }
    int importedTrainTypeCount() const { return importedTrainTypeCount_; }
    int importedTemplateTrainCount() const { return importedTemplateTrainCount_; }
    int importedDispatchedTrainCount() const { return importedDispatchedTrainCount_; }
    const import::NimbyImportPlan& currentPlan() const { return plan_; }
    const import::NimbyTimetableImportPlan& currentTimetablePlan() const { return ttPlan_; }
    QTabWidget* tabWidget() const { return tabs_; }
    QDoubleSpinBox* scaleMultiplierSpin() const { return spnScaleMultiplier_; }
    QCheckBox* autoLayoutLabelsCheck() const { return chkAutoLayoutLabels_; }
    QCheckBox* autoInferLevelCheck() const { return chkAutoInferLevel_; }
    QCheckBox* importTrackSectionsCheck() const { return chkImportTrackSections_; }
    QCheckBox* includePlannedTracksCheck() const { return chkIncludePlannedTracks_; }
    QCheckBox* importTrackWaypointsCheck() const { return chkImportTrackWaypoints_; }
    QCheckBox* autoCreateSignalBoxesCheck() const { return chkAutoCreateSignalBoxes_; }
    QCheckBox* splitMultiTrackCheckBox() const { return chkSplitMultiTrack_; }
    QCheckBox* importTimetablesCheck() const { return chkImportTimetables_; }
    QCheckBox* splitRoundTripsCheck() const { return chkSplitRoundTrips_; }
    QCheckBox* expandDispatchesCheck() const { return chkExpandDispatches_; }
    QComboBox* operatingDayCombo() const { return cmbOperatingDay_; }
    QTableWidget* previewTable() const { return table_; }
    QTableWidget* numberingPreviewTable() const { return ttNumberingTable_; }
    const import::NimbyNumberingAssignmentPlan& currentNumberingPlan() const {
        return currentNumberingPlan_;
    }
    QTableWidget* timetablePreviewTable() const { return ttTable_; }
    QCheckBox* bindAndWatchCheckBox() const { return chkBindAndWatch_; }

    // 四步向导与标签筛选轻量测试访问器
    QLineEdit* pathEdit() const { return editPath_; }
    QLabel* loadErrorLabel() const { return lblLoadError_; }
    QPushButton* stationTagFilterButton() const { return btnStationTagFilter_; }
    QPushButton* customTagRulesButton() const { return btnCustomTagRules_; }
    QMenu* stationTagFilterMenu() const { return stationTagMenu_; }
    QLabel* stationFilterMatchLabel() const { return lblStationFilterMatch_; }
    QTreeWidget* diffConfirmTree() const { return diffConfirmTree_; }
    QLabel* resultSummaryLabel() const { return lblResultSummary_; }
    QListWidget* resultSkippedList() const { return resultSkippedList_; }
    QWidget* netAdvancedPanel() const { return netAdvancedPanel_; }
    QWidget* timetableAdvancedPanel() const { return ttAdvancedPanel_; }
    QLabel* trackDisabledHintLabel() const { return lblTrackDisabledHint_; }
    QLabel* timetableDisabledHintLabel() const { return lblTtDisabledHint_; }

protected:
    struct ResultNoticeItem {
        int targetTabIndex = 0;  // 0=车站与轨道，1=列车与时刻表
        QString title;
        QString reason;
        bool isError = false;
    };

    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void done(int result) override;

    using TaskKind = NimbyImportTask::Kind;
    virtual std::shared_ptr<NimbyImportTask> createTask(TaskKind kind);
    virtual void installTask(NimbyImportTask&) {}
    void startTask(TaskKind kind, const QString& path,
                   std::shared_ptr<const import::NimbySaveParseResult> cached = {},
                   const QString& fingerprint = {});
    void populateRows(QTableWidget* table, int count, std::function<void(int)> fill);
    bool asyncMode_ = false;
    bool previewConsumed_ = false;
    bool installing_ = false;
    bool committing_ = false;
    bool busy_ = false;
    std::shared_ptr<NimbyImportTask> prepared_;

    QString yardAndTagSummary() const;
    import::NimbyStationImportOptions currentOptions() const;
    import::NimbyTimetableImportOptions currentTimetableOptions() const;
    void showLoadError(const QString& filePath, const QString& errorMessage);
    void clearLoadError();
    void updateStepHeaderAndFooter();
    void updateDisabledReasonHints();

    void rebuildStationTagFilterMenu();
    void updateStationTagFilterButtonText();
    bool matchesStationTagFilter(const std::vector<uint64_t>& tagIds) const;

    void refreshEffectiveNetworkAndTimetables();
    void editNumbering(bool create, bool swap);
    void refreshSourceSummaryCard();
    bool failCommit(const QString& reason,
                    int problemTab,
                    const std::vector<ResultNoticeItem>& extraNotices = {});

    static bool isDepotLikeStationName(const QString& text);
    static QString formatClockSeconds(int64_t seconds);
    static QTreeWidgetItem* addConfirmTreeRow(QTreeWidgetItem* parent,
                                              const QString& col0,
                                              const QString& col1,
                                              const QString& col2);

    // 供子类扩展的虚钩子（基类默认实现纯 Free 单向导入逻辑）
    virtual void onSaveLoadedResetCustomState() {}
    virtual void onTimetableOptionsResetCustomState() {}
    virtual void rebuildPlan();
    virtual void rebuildSectionsOnly();
    virtual void rebuildTimetablesOnly();
    virtual void refreshTable();
    virtual void refreshTimetableTable();
    virtual void refreshNumbering();
    virtual import::NimbyLegNumberingRule resolveCurrentNumberingRule(
        const std::string& key) const;
    virtual void onAfterNumberingSyncChanged();
    virtual void onTableItemChangedImpl(QTableWidgetItem* item);
    virtual void onTtTableItemChangedImpl(QTableWidgetItem* item);
    virtual void onSelectAllVisibleNewImpl();
    virtual void onUnselectAllVisibleNewImpl();
    virtual void onUnselectDepotsImpl();
    virtual void onTtSelectAllVisibleImpl();
    virtual void onTtUnselectAllVisibleImpl();
    virtual void onTtSelectScheduledOnlyImpl();
    virtual void onTtBatchSetTrainTypeImpl();
    virtual void updateSummaryLabels();
    virtual void refreshConfirmDiffPage();
    virtual void collectPlannedSkipNotices(std::vector<ResultNoticeItem>& outNotices) const;
    virtual void refreshResultPage();
    virtual bool hasExecutableWork() const;

    QtSessionBridge* bridge_ = nullptr;
    int defaultStationLevel_ = 0;
    QPointF fallbackCenter_;
    app::DoubleTrackHandedness defaultHandedness_ = app::DoubleTrackHandedness::Left;

    QString loadedSavePath_;
    import::NimbySaveParseResult parseResult_;
    bool hasLoadedSave_ = false;
    import::NimbyImportPlan plan_;
    core::RailwayNetwork effectiveNetwork_;
    bool hasEffectiveNetwork_ = false;
    import::NimbyTimetableImportPlan ttPlan_;
    QHash<QString, bool> manualCheckOverrides_;
    QHash<QString, bool> ttSelectionOverrides_;
    QHash<QString, QString> ttTrainTypeOverrides_;

    import::NimbyNumberingConfigSet numberingConfig_;
    import::NimbyNumberingAssignmentPlan currentNumberingPlan_;

    // 车站标签筛选状态（仅控制可见行，绝不清空跨页勾选）
    QSet<quint64> selectedStationTagIds_;
    bool filterUntaggedStations_ = false;
    bool anyStationHasTag_ = false;
    QHash<quint64, QString> stationTagPathById_;

    // 执行与结果摘要状态
    bool hasCommittedImport_ = false;
    bool lastCommitSuccess_ = false;
    QString lastCommitError_;
    int lastCommitProblemTab_ = 0;
    bool lastCommitHadBinding_ = false;
    bool lastCommitAutoWatch_ = false;
    int lastSplitAppliedCount_ = 0;
    int lastModifiedStationCount_ = 0;
    int lastRemovedStationCount_ = 0;
    int lastRemovedTimetableCount_ = 0;
    int lastSkippedCount_ = 0;
    std::vector<ResultNoticeItem> lastResultNotices_;

    int importedStationCount_ = 0;
    int importedSignalBoxCount_ = 0;
    int importedSectionCount_ = 0;
    int importedTrainTypeCount_ = 0;
    int importedTemplateTrainCount_ = 0;
    int importedDispatchedTrainCount_ = 0;

    // 顶部四步导航栏与主堆栈
    QPushButton* stepNavButtons_[4] = {nullptr, nullptr, nullptr, nullptr};
    QLabel* lblModeBadge_ = nullptr;
    QStackedWidget* stepsStack_ = nullptr;

    // 步骤 1：选择来源
    QLineEdit* editPath_ = nullptr;
    QFrame* dropZoneFrame_ = nullptr;
    QLabel* lblDropZoneHint_ = nullptr;
    QProgressBar* loadProgressBar_ = nullptr;
    QLabel* lblLoadStatus_ = nullptr;
    QFrame* loadErrorFrame_ = nullptr;
    QLabel* lblLoadError_ = nullptr;
    QPushButton* btnRetryBrowse_ = nullptr;
    QFrame* sourceSummaryCard_ = nullptr;
    QLabel* lblSourceSummary_ = nullptr;
    QLabel* lblSourceActionHint_ = nullptr;

    // 步骤 2：选择内容
    QHBoxLayout* selectTopBarLayout_ = nullptr;
    QLabel* lblSummary_ = nullptr;
    QTabWidget* tabs_ = nullptr;

    // Tab 1：车站与轨道
    QVBoxLayout* netTabLayout_ = nullptr;
    QLabel* lblNetScopeSummary_ = nullptr;
    QPushButton* btnNetAdvancedToggle_ = nullptr;
    QWidget* netAdvancedPanel_ = nullptr;
    QLabel* lblTrackDisabledHint_ = nullptr;
    QDoubleSpinBox* spnScaleMultiplier_ = nullptr;
    QDoubleSpinBox* spnTargetSpacing_ = nullptr;
    QCheckBox* chkAutoLayoutLabels_ = nullptr;
    QCheckBox* chkAutoSplitAlias_ = nullptr;
    QCheckBox* chkAutoAlignExisting_ = nullptr;
    QCheckBox* chkSkipUnnamed_ = nullptr;
    QCheckBox* chkAutoInferLevel_ = nullptr;
    QCheckBox* chkImportStationYards_ = nullptr;
    QCheckBox* chkApplyTopoDiaTags_ = nullptr;
    QCheckBox* chkImportTrackSections_ = nullptr;
    QCheckBox* chkIncludePlannedTracks_ = nullptr;
    QCheckBox* chkImportTrackWaypoints_ = nullptr;
    QCheckBox* chkAutoCreateSignalBoxes_ = nullptr;
    QCheckBox* chkSplitMultiTrack_ = nullptr;

    QLineEdit* editSearch_ = nullptr;
    QPushButton* btnStationTagFilter_ = nullptr;
    QMenu* stationTagMenu_ = nullptr;
    QLabel* lblStationFilterMatch_ = nullptr;
    QCheckBox* chkOnlyIncremental_ = nullptr;
    QPushButton* btnSelectVisible_ = nullptr;
    QPushButton* btnUnselectVisible_ = nullptr;
    QPushButton* btnUnselectDepots_ = nullptr;
    QPushButton* btnCustomTagRules_ = nullptr;
    QTableWidget* table_ = nullptr;

    // Tab 2：列车与时刻表
    QLabel* lblTtScopeSummary_ = nullptr;
    QPushButton* btnTtAdvancedToggle_ = nullptr;
    QWidget* ttAdvancedPanel_ = nullptr;
    QLabel* lblTtDisabledHint_ = nullptr;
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
    QTableWidget* ttNumberingTable_ = nullptr;
    QLabel* numberingSummary_ = nullptr;
    QGroupBox* numberingPanel_ = nullptr;
    QVBoxLayout* numberingPanelLayout_ = nullptr;

    // 步骤 3：确认差异
    QLabel* lblConfirmAddedCount_ = nullptr;
    QLabel* lblConfirmModifiedCount_ = nullptr;
    QLabel* lblConfirmSkippedCount_ = nullptr;
    QLabel* lblConfirmAttentionCount_ = nullptr;
    QFrame* confirmEmptyFrame_ = nullptr;
    QLabel* lblConfirmEmptyHint_ = nullptr;
    QFrame* confirmBlockerFrame_ = nullptr;
    QLabel* lblConfirmBlockerText_ = nullptr;
    QPushButton* btnConfirmJumpFix_ = nullptr;
    QTreeWidget* diffConfirmTree_ = nullptr;
    QLabel* lblBindScopeDesc_ = nullptr;
    QCheckBox* chkBindAndWatch_ = nullptr;
    QLabel* lblBindWatchDesc_ = nullptr;
    bool confirmHasBlockers_ = false;

    // 步骤 4：展示结果
    QFrame* resultBannerFrame_ = nullptr;
    QLabel* lblResultBannerTitle_ = nullptr;
    QLabel* lblResultUndoHint_ = nullptr;
    QLabel* lblResultSummary_ = nullptr;
    QLabel* lblResultSkippedHeader_ = nullptr;
    QListWidget* resultSkippedList_ = nullptr;
    QPushButton* btnResultBackToSettings_ = nullptr;

    // 底部公共导航栏
    QLabel* lblSelectionFooter_ = nullptr;
    QPushButton* btnPrevStep_ = nullptr;
    QPushButton* btnNextStep_ = nullptr;
    QPushButton* btnImport_ = nullptr;
    QPushButton* btnFinish_ = nullptr;
    QPushButton* btnCancel_ = nullptr;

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

    void onPrevStepClicked();
    void onNextStepClicked();
    void onExecuteImportClicked();
    void onReturnToSettingsFromResult();
    void onBindWatchToggled(bool checked);

private:
    struct Rows {
        QTableWidget* table;
        int count;
        std::function<void(int)> fill;
        int next = 0;
    };
    std::deque<Rows> pendingRows_;
    NimbyTaskRunner runner_;
    QElapsedTimer elapsed_;
    QTimer progressTimer_;
    std::shared_ptr<const core::ProjectDocument> snapshot_;
    std::string loadedFingerprint_;
    quint64 generation_ = 0;
    void invalidatePreview(const QString& reason);
    void stopTask();
    void updateTaskProgress(const QString& stage, quint64 completed = 0, quint64 total = 0);
    void finishTask(const std::shared_ptr<NimbyImportTask>& task, const std::string& error);
    void fillNextRows(quint64 generation);
    void setVisibleStationSelection(bool selected);
    void setVisibleTimetableSelection(bool selected);
    void resetLoadedSave(const QString& path);
    void buildUi();
    QWidget* buildStep1SourcePage();
    QWidget* buildStep2SelectPage();
    QWidget* buildStep3ConfirmPage();
    QWidget* buildStep4ResultPage();
    void setDropHighlight(bool active);
};

}  // namespace topodia::gui
