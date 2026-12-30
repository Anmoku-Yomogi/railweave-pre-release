#pragma once

#include "gui/NimbySaveImportDialog.h"
#include "support/import/NimbySaveSyncDiff.h"

class QCheckBox;
class QGroupBox;
class QListWidget;
class QListWidgetItem;
class QTableWidget;

namespace topodia::gui {

/// Support Edition 专属：NIMBY Rails 存档四态差异同步、保号续编与多义确认向导。
/// 继承纯 Free 单向导入基类，复用四步框架、标签筛选、高级设置与确认/结果页骨架。
class NimbySaveSyncDialog : public NimbySaveImportDialog {
    Q_OBJECT

public:
    NimbySaveSyncDialog(
        QtSessionBridge* bridge,
        int defaultStationLevel,
        const QPointF& fallbackCenter,
        QWidget* parent = nullptr,
        app::DoubleTrackHandedness defaultHandedness = app::DoubleTrackHandedness::Left);

    /// 以四态差异增量同步模式打开存档（可复用后台线程预解析结果以避免二次解压）。
    bool openInSyncDiffMode(
        const QString& savePath,
        std::shared_ptr<import::NimbySaveParseResult> preParsed = nullptr,
        QString* outError = nullptr);
    void openInSyncDiffModeAsync(
        const QString& savePath, std::shared_ptr<const import::NimbySaveParseResult> cached = {},
        const QString& fingerprint = {});

    bool isSyncDiffMode() const override { return syncDiffMode_; }
    bool acceptImportNow() override;

    const import::NimbySyncDiffPlan& currentSyncDiffPlan() const { return diffPlan_; }
    QCheckBox* onlyDiffCheckBox() const { return chkOnlyDiff_; }

protected:
    std::shared_ptr<NimbyImportTask> createTask(TaskKind kind) override;
    void installTask(NimbyImportTask& task) override;
    void onSaveLoadedResetCustomState() override;
    void onTimetableOptionsResetCustomState() override;
    void rebuildPlan() override;
    void rebuildSectionsOnly() override;
    void rebuildTimetablesOnly() override;
    void refreshTable() override;
    void refreshTimetableTable() override;
    void refreshNumbering() override;
    import::NimbyLegNumberingRule resolveCurrentNumberingRule(
        const std::string& key) const override;
    void onAfterNumberingSyncChanged() override;
    void onTableItemChangedImpl(QTableWidgetItem* item) override;
    void onTtTableItemChangedImpl(QTableWidgetItem* item) override;
    void onSelectAllVisibleNewImpl() override;
    void onUnselectAllVisibleNewImpl() override;
    void onUnselectDepotsImpl() override;
    void onTtSelectAllVisibleImpl() override;
    void onTtUnselectAllVisibleImpl() override;
    void onTtSelectScheduledOnlyImpl() override;
    void onTtBatchSetTrainTypeImpl() override;
    void updateSummaryLabels() override;
    void refreshConfirmDiffPage() override;
    void collectPlannedSkipNotices(std::vector<ResultNoticeItem>& outNotices) const override;
    bool hasExecutableWork() const override;

private slots:
    void onOnlyDiffToggled(bool checked);
    void onSplitProposalItemChanged(QListWidgetItem* item);

private:
    void configureSyncMode();
    void rebuildSyncDiffPlan();
    void setVisibleDiffStations(bool selected);
    void setVisibleDiffTimetables(bool selected);
    void refreshSplitProposalsUi();
    void refreshAmbiguities();

    bool syncDiffMode_ = false;
    import::NimbySyncDiffPlan diffPlan_;
    QHash<QString, bool> diffStationOverrides_;
    QHash<QString, bool> diffSplitOverrides_;
    QHash<QString, bool> diffTimetableOverrides_;

    QCheckBox* chkOnlyDiff_ = nullptr;
    QGroupBox* splitProposalGroup_ = nullptr;
    QListWidget* splitProposalList_ = nullptr;
    QTableWidget* ambiguities_ = nullptr;
};

}  // namespace topodia::gui
