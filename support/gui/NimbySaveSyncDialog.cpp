#include "support/gui/NimbySaveSyncDialog.h"

#include "gui/QtSessionBridge.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPixmap>
#include <QProgressBar>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <algorithm>
#include <optional>
#include <unordered_map>

namespace topodia::gui {

namespace {

constexpr int kMaxSyncTreeDetailRows = 120;

class ScopedSyncWaitCursor {
public:
    ScopedSyncWaitCursor() { QApplication::setOverrideCursor(Qt::WaitCursor); }
    ~ScopedSyncWaitCursor() { QApplication::restoreOverrideCursor(); }
    ScopedSyncWaitCursor(const ScopedSyncWaitCursor&) = delete;
    ScopedSyncWaitCursor& operator=(const ScopedSyncWaitCursor&) = delete;
};

struct SyncTask final : NimbyImportTask {
    import::NimbySyncDiffPlan diff;
    import::NimbySyncNumberingOptions choices;
    std::unordered_map<std::string, bool> splits;

    void calculate() override {
        if (kind == Kind::Numbering) {
            import::NimbyImportProgress::checkpoint("匹配既有车次与号段");
            diff.numberingOptions.numberingConfig = config;
            import::NimbySaveSyncDiff::refreshDispatchPlan(*document, diff, timetableOptions);
            numbering = diff.numberingPlan;
            timetable = diff.timetablePlan;
            return;
        }
        choices.numberingConfig = config;
        diff = import::NimbySaveSyncDiff::buildSyncDiffPlan(
            *document, layout, parsed, options, timetableOptions, path, choices, stations);
        if (diff.saveFingerprint != fingerprint)
            throw std::runtime_error("存档已改变，请重新读取。");
        for (auto& item : diff.stationItems) {
            if (item.category == import::SyncDiffCategory::Unchanged) item.selected = false;
            else if (auto it = stations.find(item.stationId); it != stations.end())
                item.selected = it->second;
        }
        for (auto& item : diff.splitProposals) {
            auto it = splits.find(item.existingSectionId + "|" + item.insertedStationId);
            if (it != splits.end()) item.selected = it->second;
        }
        for (auto& item : diff.timetableItems) {
            if (auto it = types.find(item.scheduleId);
                it != types.end() && item.timetablePlanIndex < diff.timetablePlan.items.size())
                diff.timetablePlan.items[item.timetablePlanIndex].targetTrainTypeName = it->second;
            if (item.category == import::SyncDiffCategory::Unchanged) item.selected = false;
            else if (auto it = lines.find(item.scheduleId); it != lines.end())
                item.selected = it->second;
        }
        if (!lines.empty() || !types.empty())
            import::NimbySaveSyncDiff::refreshDispatchPlan(*document, diff, timetableOptions);
        plan = diff.stationPlan;
        timetable = diff.timetablePlan;
        numbering = diff.numberingPlan;
    }

    void prepareCommand() override {
        command = import::NimbySaveSyncDiff::buildIncrementalSyncCommand(
            *document, layout, diff, options, timetableOptions, path, true, watch, {}, &issues);
    }
};

}  // namespace

std::shared_ptr<NimbyImportTask> NimbySaveSyncDialog::createTask(TaskKind kind) {
    if (!syncDiffMode_) return NimbySaveImportDialog::createTask(kind);
    auto task = std::make_shared<SyncTask>();
    if (kind == TaskKind::Commit || kind == TaskKind::Numbering) task->diff = std::move(diffPlan_);
    else if (kind != TaskKind::Load) {
        task->choices = diffPlan_.numberingOptions;
        const auto copy = [](const auto& src, auto& dst) {
            for (auto it = src.cbegin(); it != src.cend(); ++it)
                dst.emplace(QtSessionBridge::fromQString(it.key()), it.value());
        };
        copy(diffStationOverrides_, task->stations);
        copy(diffSplitOverrides_, task->splits);
        copy(diffTimetableOverrides_, task->lines);
    }
    return task;
}

void NimbySaveSyncDialog::installTask(NimbyImportTask& task) {
    if (!syncDiffMode_) return;
    diffPlan_ = std::move(static_cast<SyncTask&>(task).diff);
    if (task.kind != TaskKind::Commit) refreshSplitProposalsUi();
}

void NimbySaveSyncDialog::configureSyncMode() {
    syncDiffMode_ = true;
    diffPlan_.numberingOptions.ambiguousResolutions.clear();
    if (numberingPanel_) {
        numberingPanel_->show();
        numberingPanel_->setTitle(QStringLiteral("同步保号与新增班次分号"));
    }
    if (ttNumberingTable_) {
        ttNumberingTable_->setColumnHidden(0, true);
        ttNumberingTable_->setColumnWidth(4, 200);
        if (auto* hdr4 = ttNumberingTable_->horizontalHeaderItem(4)) {
            hdr4->setText(QStringLiteral("保留 / 待分新号 / 待确认"));
        }
    }
    if (chkOnlyDiff_) {
        const QSignalBlocker b(chkOnlyDiff_);
        chkOnlyDiff_->setVisible(true);
        chkOnlyDiff_->setChecked(true);
    }
    if (chkOnlyIncremental_) {
        chkOnlyIncremental_->setVisible(false);
    }
    if (chkBindAndWatch_) {
        chkBindAndWatch_->setVisible(true);
        const bool inheritedWatch =
            bridge_ ? bridge_->document().nimbySyncBinding.autoWatchSave : false;
        chkBindAndWatch_->setChecked(inheritedWatch);
    }
    if (lblBindWatchDesc_) {
        lblBindWatchDesc_->setVisible(true);
    }
}

void NimbySaveSyncDialog::openInSyncDiffModeAsync(
    const QString& path, std::shared_ptr<const import::NimbySaveParseResult> cached,
    const QString& fingerprint) {
    configureSyncMode();
    startTask(TaskKind::Load, path, std::move(cached), fingerprint);
}

NimbySaveSyncDialog::NimbySaveSyncDialog(
    QtSessionBridge* bridge,
    int defaultStationLevel,
    const QPointF& fallbackCenter,
    QWidget* parent,
    app::DoubleTrackHandedness defaultHandedness)
    : NimbySaveImportDialog(bridge, defaultStationLevel, fallbackCenter, parent, defaultHandedness) {
    // 1. 步骤 2 顶部栏插入「仅显示新增与变更」开关
    if (selectTopBarLayout_) {
        chkOnlyDiff_ = new QCheckBox(QStringLiteral("仅显示新增与变更"), this);
        chkOnlyDiff_->setChecked(false);
        chkOnlyDiff_->setVisible(false);
        connect(chkOnlyDiff_, &QCheckBox::toggled, this, &NimbySaveSyncDialog::onOnlyDiffToggled);
        selectTopBarLayout_->addWidget(chkOnlyDiff_);
    }

    // 2. Tab 1 底部插入「中间插站自动拆分既有区间」建议区
    if (netTabLayout_) {
        splitProposalGroup_ = new QGroupBox(
            QStringLiteral("中间插站自动拆分既有区间（勾选后无损迁移线路与既有车次）"),
            this);
        splitProposalGroup_->setVisible(false);
        auto* splitLayout = new QVBoxLayout(splitProposalGroup_);
        splitLayout->setContentsMargins(8, 6, 8, 6);
        splitLayout->setSpacing(4);
        splitProposalList_ = new QListWidget(splitProposalGroup_);
        splitProposalList_->setMaximumHeight(110);
        splitProposalList_->setAlternatingRowColors(true);
        connect(splitProposalList_, &QListWidget::itemChanged, this,
                &NimbySaveSyncDialog::onSplitProposalItemChanged);
        splitLayout->addWidget(splitProposalList_);
        netTabLayout_->addWidget(splitProposalGroup_);
    }

    // 3. 分号面板底部插入「多义匹配确认」表
    if (numberingPanelLayout_ && numberingPanel_) {
        ambiguities_ = new QTableWidget(0, 3, numberingPanel_);
        ambiguities_->setObjectName(QStringLiteral("syncAmbiguities"));
        ambiguities_->setHorizontalHeaderLabels({
            QStringLiteral("多义匹配确认 · 新班次"),
            QStringLiteral("发车时刻"),
            QStringLiteral("选择旧车次或作为新增")});
        ambiguities_->setColumnWidth(0, 260);
        ambiguities_->horizontalHeader()->setStretchLastSection(true);
        ambiguities_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        ambiguities_->hide();
        numberingPanelLayout_->addWidget(ambiguities_);
    }
}

void NimbySaveSyncDialog::onSaveLoadedResetCustomState() {
    diffPlan_.numberingOptions.ambiguousResolutions.clear();
    diffStationOverrides_.clear();
    diffSplitOverrides_.clear();
    diffTimetableOverrides_.clear();
}

void NimbySaveSyncDialog::onTimetableOptionsResetCustomState() {
    diffPlan_.numberingOptions.ambiguousResolutions.clear();
}

bool NimbySaveSyncDialog::openInSyncDiffMode(
    const QString& savePath,
    std::shared_ptr<import::NimbySaveParseResult> preParsed,
    QString* outError) {
    if (busy_) cancelImportTask();
    asyncMode_ = false;
    hasLoadedSave_ = false;
    clearLoadError();
    if (editPath_) editPath_->setText(savePath);
    if (loadProgressBar_) loadProgressBar_->setValue(20);
    if (lblLoadStatus_) lblLoadStatus_->setText(QStringLiteral("正在读取存档并准备差异比对..."));

    if (preParsed) {
        parseResult_ = *preParsed;
    } else {
        ScopedSyncWaitCursor waitCursor;
        auto res = import::NimbySaveStationImporter::parseSaveFile(
            QtSessionBridge::fromQString(savePath));
        if (!res.success) {
            const QString errMsg = QtSessionBridge::toQString(res.errorMessage);
            if (outError) *outError = errMsg;
            showLoadError(savePath, errMsg);
            goToStep(StepSource);
            return false;
        }
        parseResult_ = std::move(res.value);
    }

    if (loadProgressBar_) loadProgressBar_->setValue(65);
    if (lblLoadStatus_) lblLoadStatus_->setText(QStringLiteral("正在比对车站、区间与时刻表差异..."));

    configureSyncMode();
    loadedSavePath_ = savePath;
    hasLoadedSave_ = true;
    hasEffectiveNetwork_ = false;
    hasCommittedImport_ = false;
    lastCommitError_.clear();
    manualCheckOverrides_.clear();
    ttSelectionOverrides_.clear();
    ttTrainTypeOverrides_.clear();
    numberingConfig_ = {};
    diffStationOverrides_.clear();
    diffSplitOverrides_.clear();
    diffTimetableOverrides_.clear();
    selectedStationTagIds_.clear();
    filterUntaggedStations_ = false;

    if (editPath_) editPath_->setText(savePath);
    if (chkImportTimetables_) {
        const QSignalBlocker blocker(chkImportTimetables_);
        const bool hasTt = !parseResult_.timetables.lineTimetables.empty();
        chkImportTimetables_->setChecked(hasTt);
        chkSplitRoundTrips_->setEnabled(hasTt);
        chkExpandDispatches_->setEnabled(hasTt);
        cmbOperatingDay_->setEnabled(hasTt && chkExpandDispatches_->isChecked());
        chkAllowDirFallback_->setEnabled(hasTt);
    }

    rebuildStationTagFilterMenu();
    rebuildSyncDiffPlan();
    if (loadProgressBar_) loadProgressBar_->setValue(100);
    if (lblLoadStatus_) lblLoadStatus_->setText(QStringLiteral("差异比对完成"));
    updateDisabledReasonHints();
    refreshSourceSummaryCard();
    goToStep(StepSelect);
    return true;
}

void NimbySaveSyncDialog::onOnlyDiffToggled(bool /*checked*/) {
    refreshTable();
    refreshTimetableTable();
}

void NimbySaveSyncDialog::onSplitProposalItemChanged(QListWidgetItem* item) {
    if (!item || !syncDiffMode_) return;
    const std::size_t idx = static_cast<std::size_t>(item->data(Qt::UserRole).toULongLong());
    if (idx >= diffPlan_.splitProposals.size()) return;
    auto& prop = diffPlan_.splitProposals[idx];
    const bool checked = (item->checkState() == Qt::Checked);
    prop.selected = checked;
    const QString key = QtSessionBridge::toQString(prop.existingSectionId + "|" +
                                                   prop.insertedStationId);
    diffSplitOverrides_.insert(key, checked);
    updateSummaryLabels();
}

void NimbySaveSyncDialog::rebuildPlan() {
    if (syncDiffMode_) {
        rebuildSyncDiffPlan();
    } else {
        NimbySaveImportDialog::rebuildPlan();
    }
}

void NimbySaveSyncDialog::rebuildSectionsOnly() {
    if (syncDiffMode_) {
        rebuildSyncDiffPlan();
    } else {
        NimbySaveImportDialog::rebuildSectionsOnly();
    }
}

void NimbySaveSyncDialog::rebuildTimetablesOnly() {
    if (syncDiffMode_) {
        rebuildSyncDiffPlan();
    } else {
        NimbySaveImportDialog::rebuildTimetablesOnly();
    }
}

void NimbySaveSyncDialog::rebuildSyncDiffPlan() {
    if (!bridge_ || !hasLoadedSave_) return;
    if (asyncMode_) return startTask(TaskKind::Rebuild, loadedSavePath_);
    ScopedSyncWaitCursor waitCursor;

    const auto opts = currentOptions();
    const auto ttOpts = currentTimetableOptions();
    std::unordered_map<core::StationID, bool> stationOverrides;
    for (auto it = diffStationOverrides_.cbegin(); it != diffStationOverrides_.cend(); ++it)
        stationOverrides.emplace(QtSessionBridge::fromQString(it.key()), it.value());
    diffPlan_ = import::NimbySaveSyncDiff::buildSyncDiffPlan(
        bridge_->document(), bridge_->activeLayoutId(), parseResult_, opts, ttOpts,
        QtSessionBridge::fromQString(loadedSavePath_), diffPlan_.numberingOptions, stationOverrides);

    for (auto& sItem : diffPlan_.stationItems) {
        if (sItem.category == import::SyncDiffCategory::Unchanged) {
            sItem.selected = false;
            continue;
        }
        const QString key = QtSessionBridge::toQString(sItem.stationId);
        if (diffStationOverrides_.contains(key)) {
            sItem.selected = diffStationOverrides_.value(key);
        }
    }

    for (auto& prop : diffPlan_.splitProposals) {
        const QString key = QtSessionBridge::toQString(prop.existingSectionId + "|" +
                                                       prop.insertedStationId);
        if (diffSplitOverrides_.contains(key)) {
            prop.selected = diffSplitOverrides_.value(key);
        }
    }

    for (auto& tItem : diffPlan_.timetableItems) {
        const QString key = QtSessionBridge::toQString(tItem.scheduleId);
        if (tItem.timetablePlanIndex < diffPlan_.timetablePlan.items.size() &&
            ttTrainTypeOverrides_.contains(key)) {
            diffPlan_.timetablePlan.items[tItem.timetablePlanIndex].targetTrainTypeName =
                QtSessionBridge::fromQString(ttTrainTypeOverrides_.value(key));
        }
        if (tItem.category == import::SyncDiffCategory::Unchanged) {
            tItem.selected = false;
            continue;
        }
        if (diffTimetableOverrides_.contains(key)) {
            tItem.selected = diffTimetableOverrides_.value(key);
        }
    }

    plan_ = diffPlan_.stationPlan;
    ttPlan_ = diffPlan_.timetablePlan;

    refreshTable();
    refreshSplitProposalsUi();
    refreshTimetableTable();
    updateSummaryLabels();
}

void NimbySaveSyncDialog::refreshSplitProposalsUi() {
    if (!splitProposalGroup_ || !splitProposalList_) return;
    if (!syncDiffMode_ || diffPlan_.splitProposals.empty()) {
        splitProposalGroup_->setVisible(false);
        return;
    }

    const QSignalBlocker blocker(splitProposalList_);
    splitProposalList_->clear();
    for (std::size_t i = 0; i < diffPlan_.splitProposals.size(); ++i) {
        const auto& prop = diffPlan_.splitProposals[i];
        auto* item = new QListWidgetItem(QtSessionBridge::toQString(prop.summary),
                                         splitProposalList_);
        item->setData(Qt::UserRole, static_cast<qulonglong>(i));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setCheckState(prop.selected ? Qt::Checked : Qt::Unchecked);
    }
    splitProposalGroup_->setVisible(true);
}

void NimbySaveSyncDialog::refreshTable() {
    if (!syncDiffMode_) {
        NimbySaveImportDialog::refreshTable();
        return;
    }
    if (!table_) return;
    const QString keyword = editSearch_ ? editSearch_->text().trimmed() : QString();
    const bool onlyDiff = chkOnlyDiff_ && chkOnlyDiff_->isChecked();

    std::vector<std::size_t> visibleIndices;
    visibleIndices.reserve(diffPlan_.stationItems.size());
    for (std::size_t i = 0; i < diffPlan_.stationItems.size(); ++i) {
        const auto& sItem = diffPlan_.stationItems[i];
        if (onlyDiff && sItem.category == import::SyncDiffCategory::Unchanged) {
            continue;
        }
        const import::NimbyPlannedStation* psFilter =
            (sItem.stationPlanIndex < diffPlan_.stationPlan.items.size())
                ? &diffPlan_.stationPlan.items[sItem.stationPlanIndex]
                : nullptr;
        static const std::vector<uint64_t> kEmptyTags;
        if (!matchesStationTagFilter(psFilter ? psFilter->tagIds : kEmptyTags)) {
            continue;
        }
        if (!keyword.isEmpty()) {
            const QString newNm = QtSessionBridge::toQString(sItem.newName);
            const QString oldNm = QtSessionBridge::toQString(sItem.oldName);
            const QString newSn = QtSessionBridge::toQString(sItem.newShortName);
            const QString oldSn = QtSessionBridge::toQString(sItem.oldShortName);
            const QString nid = QtSessionBridge::toQString(sItem.nimbyId);
            const QString sid = QtSessionBridge::toQString(sItem.stationId);
            if (!newNm.contains(keyword, Qt::CaseInsensitive) &&
                !oldNm.contains(keyword, Qt::CaseInsensitive) &&
                !newSn.contains(keyword, Qt::CaseInsensitive) &&
                !oldSn.contains(keyword, Qt::CaseInsensitive) &&
                !nid.contains(keyword, Qt::CaseInsensitive) &&
                !sid.contains(keyword, Qt::CaseInsensitive)) {
                continue;
            }
        }
        visibleIndices.push_back(i);
    }

    if (lblStationFilterMatch_) {
        if (!anyStationHasTag_ && hasLoadedSave_) {
            lblStationFilterMatch_->setText(
                QStringLiteral("当前存档无车站标签，已保留按站名筛选 · 命中 %1 / %2 站")
                    .arg(visibleIndices.size())
                    .arg(diffPlan_.stationItems.size()));
        } else {
            lblStationFilterMatch_->setText(
                QStringLiteral("筛选命中 %1 / %2 站")
                    .arg(visibleIndices.size())
                    .arg(diffPlan_.stationItems.size()));
        }
    }

    const int count = static_cast<int>(visibleIndices.size());
    populateRows(table_, count, [this, visibleIndices = std::move(visibleIndices)](int row) {
        const std::size_t idx = visibleIndices[static_cast<std::size_t>(row)];
        const auto& sItem = diffPlan_.stationItems[idx];
        const import::NimbyPlannedStation* ps =
            (sItem.stationPlanIndex < diffPlan_.stationPlan.items.size())
                ? &diffPlan_.stationPlan.items[sItem.stationPlanIndex]
                : nullptr;

        auto* chkItem = new QTableWidgetItem();
        chkItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
        if (sItem.category == import::SyncDiffCategory::Unchanged) {
            chkItem->setFlags(Qt::ItemIsSelectable);
            chkItem->setCheckState(Qt::Unchecked);
        } else {
            chkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable |
                              Qt::ItemIsUserCheckable);
            chkItem->setCheckState(sItem.selected ? Qt::Checked : Qt::Unchecked);
        }

        QString statusText;
        QColor statusColor("#64748B");
        std::optional<QColor> rowBg;
        switch (sItem.category) {
            case import::SyncDiffCategory::Added:
                statusText = (ps && ps->isUnnamedPlaceholder)
                                 ? QStringLiteral("新增（未命名占位）")
                                 : QStringLiteral("新增");
                if (ps && !ps->topoDiaTagSummary.empty()) {
                    statusText += QStringLiteral(" · ") + QtSessionBridge::toQString(ps->topoDiaTagSummary);
                    if (table_->columnWidth(1) < 230) table_->setColumnWidth(1, 230);
                }
                statusColor = QColor("#059669");
                rowBg = QColor("#F0FDF4");
                break;
            case import::SyncDiffCategory::Modified:
                statusText = sItem.changeSummary.empty()
                                 ? QStringLiteral("变更")
                                 : QStringLiteral("变更（%1）")
                                       .arg(QtSessionBridge::toQString(sItem.changeSummary));
                statusColor = QColor("#D97706");
                rowBg = QColor("#FFFBEB");
                break;
            case import::SyncDiffCategory::Unchanged:
                statusText = QStringLiteral("未变化");
                statusColor = QColor("#64748B");
                break;
            case import::SyncDiffCategory::RemovedInSave:
                statusText = QStringLiteral("游戏已删（默认保留）");
                statusColor = QColor("#B91C1C");
                rowBg = QColor("#FEF2F2");
                break;
        }
        auto* statusItem = new QTableWidgetItem(statusText);
        statusItem->setToolTip(statusText);
        statusItem->setForeground(statusColor);

        const bool isRemoved = (sItem.category == import::SyncDiffCategory::RemovedInSave);
        auto* mainItem = new QTableWidgetItem(
            QtSessionBridge::toQString(isRemoved ? sItem.oldName : sItem.newName));
        auto* shortItem = new QTableWidgetItem(
            QtSessionBridge::toQString(isRemoved ? sItem.oldShortName : sItem.newShortName));

        QString levelText;
        if (ps && ps->targetKind == core::StationKind::Depot) {
            levelText = QStringLiteral("列车所");
        } else if (ps && ps->targetKind == core::StationKind::SignalBox) {
            levelText = QStringLiteral("独立信号场");
        } else if (isRemoved) {
            levelText = QStringLiteral("Lv.%1").arg(sItem.oldLevel);
        } else if (sItem.category == import::SyncDiffCategory::Modified &&
                   sItem.oldLevel != sItem.newLevel) {
            levelText = QStringLiteral("Lv.%1 -> Lv.%2").arg(sItem.oldLevel).arg(sItem.newLevel);
        } else if (ps && (!chkAutoInferLevel_ || chkAutoInferLevel_->isChecked()) &&
                   ps->platformCount > 0) {
            levelText =
                QStringLiteral("Lv.%1 (%2轨)").arg(sItem.newLevel).arg(ps->platformCount);
        } else {
            levelText = QStringLiteral("Lv.%1").arg(sItem.newLevel);
        }
        auto* levelItem = new QTableWidgetItem(levelText);

        QString coordText = QStringLiteral("-");
        if (ps) {
            coordText = QStringLiteral("(%1, %2)")
                            .arg(ps->finalPos.x, 0, 'f', 1)
                            .arg(ps->finalPos.y, 0, 'f', 1);
        }
        auto* coordItem = new QTableWidgetItem(coordText);
        auto* rawItem = new QTableWidgetItem(
            ps ? QtSessionBridge::toQString(ps->rawName)
               : QtSessionBridge::toQString(sItem.stationId));

        if (sItem.category == import::SyncDiffCategory::Unchanged) {
            const QColor dim("#94A3B8");
            mainItem->setForeground(dim);
            shortItem->setForeground(dim);
            levelItem->setForeground(dim);
            coordItem->setForeground(dim);
            rawItem->setForeground(dim);
        }
        if (rowBg.has_value()) {
            const QBrush bgBrush(*rowBg);
            chkItem->setBackground(bgBrush);
            statusItem->setBackground(bgBrush);
            mainItem->setBackground(bgBrush);
            shortItem->setBackground(bgBrush);
            levelItem->setBackground(bgBrush);
            coordItem->setBackground(bgBrush);
            rawItem->setBackground(bgBrush);
        }

        table_->setItem(row, 0, chkItem);
        table_->setItem(row, 1, statusItem);
        table_->setItem(row, 2, mainItem);
        table_->setItem(row, 3, shortItem);
        table_->setItem(row, 4, levelItem);
        table_->setItem(row, 5, coordItem);
        table_->setItem(row, 6, rawItem);
    });
}

void NimbySaveSyncDialog::refreshAmbiguities() {
    if (!ambiguities_) return;
    const auto q = QtSessionBridge::toQString;
    auto& resolutions = diffPlan_.numberingOptions.ambiguousResolutions;
    ambiguities_->setRowCount(0);
    for (const auto& item : diffPlan_.timetableItems) {
        for (const auto& e : item.dispatchMatches) {
            if (e.candidateExistingTrains.empty()) continue;
            const int row = ambiguities_->rowCount();
            ambiguities_->insertRow(row);
            auto* name = new QTableWidgetItem(QStringLiteral("%1 · 第 %2 程 · 班次 %3")
                .arg(q(item.lineName)).arg(e.legIndex + 1).arg(e.dispatchListIndex + 1));
            name->setToolTip(q(e.matchKey + " " + e.matchReason));
            ambiguities_->setItem(row, 0, name);
            ambiguities_->setItem(row, 1, new QTableWidgetItem(formatClockSeconds(e.newDepartureSec)));
            auto* box = new QComboBox(ambiguities_);
            box->addItem(QStringLiteral("请选择旧车次…"));
            box->addItem(QStringLiteral("作为新增班次分配新号"), QString());
            for (const auto& c : e.candidateExistingTrains) {
                box->addItem(QStringLiteral("%1 · %2 · %3 (%4)").arg(
                    q(c.trainNumber), formatClockSeconds(c.baselineDepartureSec),
                    q(c.trainName), q(c.trainId)), q(c.trainId));
            }
            if (auto it = resolutions.find(e.matchKey); it != resolutions.end()) {
                box->setCurrentIndex(
                    it->second.empty() ? 1 : std::max(0, box->findData(q(it->second))));
            }
            connect(box, &QComboBox::currentIndexChanged, this,
                    [this, box, key = e.matchKey](int index) {
                        auto& choices = diffPlan_.numberingOptions.ambiguousResolutions;
                        if (!index) choices.erase(key);
                        else choices[key] = QtSessionBridge::fromQString(box->currentData().toString());
                        if (asyncMode_) return startTask(TaskKind::Numbering, loadedSavePath_);
                        refreshNumbering();
                    });
            ambiguities_->setCellWidget(row, 2, box);
        }
    }
    ambiguities_->setVisible(ambiguities_->rowCount() > 0);
}

void NimbySaveSyncDialog::refreshNumbering() {
    if (!syncDiffMode_) {
        NimbySaveImportDialog::refreshNumbering();
        return;
    }
    if (!bridge_ || !ttNumberingTable_) return;
    using Mode = import::NimbyLegNumberingMode;
    using Parity = app::TrainNumberParity;
    const auto q = QtSessionBridge::toQString;
    const auto& doc = bridge_->document();

    struct Counts { int preserved = 0, fresh = 0, ambiguous = 0; };
    std::unordered_map<std::string, Counts> counts;
    Counts total;
    if (!installing_) {
        diffPlan_.numberingOptions.numberingConfig = numberingConfig_;
        import::NimbySaveSyncDiff::refreshDispatchPlan(doc, diffPlan_, currentTimetableOptions());
        currentNumberingPlan_ = diffPlan_.numberingPlan;
    }
    for (const auto& item : diffPlan_.timetableItems) {
        total.preserved += int(item.preservedCount);
        total.fresh += int(item.newDispatchCount);
        total.ambiguous += int(item.ambiguousCount);
        for (const auto& e : item.dispatchMatches) {
            auto& count = counts[item.scheduleId + "#" + std::to_string(e.legIndex)];
            if (e.state == import::NimbyDispatchMatchState::Preserved) ++count.preserved;
            else if (e.state == import::NimbyDispatchMatchState::NewDispatch) ++count.fresh;
            else ++count.ambiguous;
        }
    }
    refreshAmbiguities();

    const auto& plan = currentNumberingPlan_;
    auto* table = ttNumberingTable_;
    std::vector<std::pair<std::size_t, std::size_t>> indices;
    for (std::size_t l = 0; l < ttPlan_.items.size(); ++l) {
        const auto& line = ttPlan_.items[l];
        if (!line.routeValid) continue;
        for (std::size_t i = 0; i < line.legs.size(); ++i)
            if (plan.legs.count(import::numberingKey(line, line.legs[i])))
                indices.emplace_back(l, i);
    }
    populateRows(table, int(plan.legs.size()),
        [this, table, q, counts = std::move(counts), indices = std::move(indices)](int row) mutable {
            if (std::size_t(row) >= indices.size()) return;
            const auto [l, i] = indices[row];
            const auto& line = ttPlan_.items[l];
            const auto& leg = line.legs[i];
            const auto& doc = bridge_->document();
            const auto key = import::numberingKey(line, leg);
            const auto& p = currentNumberingPlan_.legs.at(key);
            const bool inferred = diffPlan_.inferredRules.count(key) > 0;
            const auto& rule = inferred ? diffPlan_.inferredRules.at(key)
                                        : numberingConfig_.ruleByLegKey[key];
            auto put = [&](int col, const QString& text) {
                auto* cell = new QTableWidgetItem(text);
                cell->setToolTip(text);
                table->setItem(row, col, cell);
                return cell;
            };
            auto* check = put(0, {});
            check->setData(Qt::UserRole, q(key));
            check->setCheckState(p.excluded ? Qt::Unchecked : Qt::Checked);
            put(1, q(line.name + " " + line.code))->setData(Qt::UserRole, q(key));
            auto dir = line.topologyKind == import::NimbyLineTopologyKind::Circular
                ? QStringLiteral("环线 ") : QStringLiteral("第 %1 程 ").arg(i + 1);
            dir += q(leg.originStationName + "→" + leg.destStationName);
            if (!rule.directionGroupLabel.empty()) dir += " · " + q(rule.directionGroupLabel);
            put(2, dir);
            auto type = q(line.targetTrainTypeName);
            if (p.effectiveTypeId && doc.trainTypes.count(*p.effectiveTypeId)) {
                auto name = q(doc.trainTypes.at(*p.effectiveTypeId).name);
                if (name != type) type += "（号段默认 " + name + "）";
            }
            put(3, type);
            const auto c = counts[key];
            put(4, QStringLiteral("%1 / %2 / %3").arg(c.preserved).arg(c.fresh).arg(c.ambiguous));
            QString mode = QStringLiteral("保留原始命名");
            if (rule.mode == Mode::AutoSequential) {
                mode = QStringLiteral("自动连续：%1%2 步长 %3")
                           .arg(q(rule.autoPrefix))
                           .arg(rule.autoStartNumber)
                           .arg(rule.autoStep);
            } else if (rule.mode != Mode::KeepOriginal) {
                mode = (rule.mode == Mode::UseExistingRange ? QStringLiteral("已有号段：")
                                                            : QStringLiteral("新建号段：")) +
                       q(p.range ? app::formatTrainNumberRangeDisplay(*p.range) : rule.rangeId);
            }
            if (inferred) mode = p.dispatchCount ? "自动续号 · " + mode : QStringLiteral("保留原号");
            put(5, mode);
            QString parity = rule.parity == Parity::Odd ? QStringLiteral("奇数")
                           : rule.parity == Parity::Even ? QStringLiteral("偶数")
                                                         : QStringLiteral("顺序");
            if (!rule.directionGroupLabel.empty()) parity += " · " + q(rule.directionGroupLabel);
            put(6, parity);
            auto* capacity = put(7, p.range ? QString::number(p.remainingCapacity) : QStringLiteral("—"));
            QStringList numbers;
            for (const auto& n : p.assignedNumbersByDispatchIdx) {
                numbers << (n.empty() ? QStringLiteral("待定") : q(n));
            }
            auto* preview = put(8, numbers.size() > 4
                                       ? numbers.mid(0, 3).join(", ") + " … " + numbers.last()
                                       : numbers.join(", "));
            preview->setToolTip(numbers.mid(0, 40).join(", "));
            if (!p.issue.empty()) {
                capacity->setText(q(p.issue));
                capacity->setForeground(QColor(Qt::red));
                capacity->setToolTip(q(p.issue));
                preview->setToolTip(q(p.issue));
            }
        });
    auto status = QStringLiteral("保留车次 %1 · 待分新号 %2 · 待确认多义 %3 · 缺号 %4")
        .arg(total.preserved).arg(total.fresh).arg(total.ambiguous).arg(plan.totalShortageCount);
    if (!plan.issues.empty()) status += "  " + q(plan.issues.front());
    if (numberingSummary_) {
        numberingSummary_->setWordWrap(true);
        numberingSummary_->setText(status);
    }
    updateSummaryLabels();
}

import::NimbyLegNumberingRule NimbySaveSyncDialog::resolveCurrentNumberingRule(
    const std::string& key) const {
    if (syncDiffMode_) {
        if (auto it = diffPlan_.inferredRules.find(key); it != diffPlan_.inferredRules.end()) {
            return it->second;
        }
    }
    return NimbySaveImportDialog::resolveCurrentNumberingRule(key);
}

void NimbySaveSyncDialog::onAfterNumberingSyncChanged() {
    if (syncDiffMode_) {
        rebuildSyncDiffPlan();
    } else {
        NimbySaveImportDialog::onAfterNumberingSyncChanged();
    }
}

void NimbySaveSyncDialog::refreshTimetableTable() {
    if (!syncDiffMode_) {
        NimbySaveImportDialog::refreshTimetableTable();
        return;
    }
    if (!asyncMode_ || installing_) refreshNumbering();
    if (!ttTable_) return;
    const QString keyword = editTtSearch_ ? editTtSearch_->text().trimmed() : QString();
    const bool onlyDiff = chkOnlyDiff_ && chkOnlyDiff_->isChecked();

    std::vector<std::size_t> visibleIndices;
    visibleIndices.reserve(diffPlan_.timetableItems.size());
    for (std::size_t i = 0; i < diffPlan_.timetableItems.size(); ++i) {
        const auto& tItem = diffPlan_.timetableItems[i];
        if (onlyDiff && tItem.category == import::SyncDiffCategory::Unchanged) {
            continue;
        }
        const import::NimbyPlannedTimetableLine* pl =
            (tItem.timetablePlanIndex < diffPlan_.timetablePlan.items.size())
                ? &diffPlan_.timetablePlan.items[tItem.timetablePlanIndex]
                : nullptr;
        if (!keyword.isEmpty()) {
            const QString nm = QtSessionBridge::toQString(tItem.lineName);
            const QString cd = QtSessionBridge::toQString(tItem.lineCode);
            const QString ttNm =
                pl ? QtSessionBridge::toQString(pl->targetTrainTypeName) : QString();
            if (!nm.contains(keyword, Qt::CaseInsensitive) &&
                !cd.contains(keyword, Qt::CaseInsensitive) &&
                !ttNm.contains(keyword, Qt::CaseInsensitive)) {
                continue;
            }
        }
        visibleIndices.push_back(i);
    }

    const int count = static_cast<int>(visibleIndices.size());
    populateRows(ttTable_, count, [this, visibleIndices = std::move(visibleIndices)](int row) {
        const std::size_t idx = visibleIndices[static_cast<std::size_t>(row)];
        const auto& tItem = diffPlan_.timetableItems[idx];
        const import::NimbyPlannedTimetableLine* pl =
            (tItem.timetablePlanIndex < diffPlan_.timetablePlan.items.size())
                ? &diffPlan_.timetablePlan.items[tItem.timetablePlanIndex]
                : nullptr;

        const bool canCheck =
            (tItem.category == import::SyncDiffCategory::RemovedInSave) ||
            (tItem.category != import::SyncDiffCategory::Unchanged && pl && pl->routeValid);

        auto* chkItem = new QTableWidgetItem();
        chkItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
        if (!canCheck) {
            chkItem->setFlags(Qt::ItemIsSelectable);
            chkItem->setCheckState(Qt::Unchecked);
        } else {
            chkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable |
                              Qt::ItemIsUserCheckable);
            chkItem->setCheckState(tItem.selected ? Qt::Checked : Qt::Unchecked);
        }

        auto* nameItem = new QTableWidgetItem(QtSessionBridge::toQString(tItem.lineName));
        nameItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);

        auto* codeItem = new QTableWidgetItem(QtSessionBridge::toQString(tItem.lineCode));
        codeItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);

        auto* typeItem = new QTableWidgetItem(
            pl ? QtSessionBridge::toQString(pl->targetTrainTypeName) : QStringLiteral("-"));
        typeItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
        typeItem->setFlags((pl && pl->routeValid)
                               ? (Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable)
                               : Qt::ItemIsSelectable);
        if (pl && !pl->targetTrainTypeColor.empty()) {
            QPixmap swatch(12, 12);
            swatch.fill(QColor(QtSessionBridge::toQString(pl->targetTrainTypeColor)));
            typeItem->setIcon(QIcon(swatch));
        }

        QString topoText = QStringLiteral("-");
        QString stopText = QStringLiteral("-");
        QString countText = QStringLiteral("-");
        if (pl) {
            switch (pl->topologyKind) {
                case import::NimbyLineTopologyKind::OneWay:
                    topoText = QStringLiteral("单程");
                    break;
                case import::NimbyLineTopologyKind::RoundTripSplit:
                    topoText = QStringLiteral("折返拆为%1程").arg(pl->legs.size());
                    break;
                case import::NimbyLineTopologyKind::Circular:
                    topoText = QStringLiteral("闭环单程");
                    break;
                case import::NimbyLineTopologyKind::Incomplete:
                    topoText = QStringLiteral("不可用");
                    break;
            }
            stopText =
                QStringLiteral("%1 / %2 站").arg(pl->matchedStopCount).arg(pl->rawStopCount);
            std::size_t legDispatches = 0;
            for (const auto& lg : pl->legs) {
                legDispatches += lg.dispatchCount();
            }
            if (!pl->routeValid) {
                countText = QStringLiteral("-");
            } else if (!pl->hasSimulatedTimings) {
                countText = QStringLiteral("%1 骨架模板").arg(pl->legs.size());
            } else {
                countText = QStringLiteral("%1 模板 / %2 班次")
                                .arg(pl->legs.size())
                                .arg(chkExpandDispatches_->isChecked() ? legDispatches : 0);
            }
        } else if (tItem.category == import::SyncDiffCategory::RemovedInSave) {
            countText = QStringLiteral("%1 模板 / %2 班次")
                            .arg(tItem.matchedTemplateTrainIds.size())
                            .arg(tItem.matchedDerivedTrainIds.size());
        }

        auto* topoItem = new QTableWidgetItem(topoText);
        topoItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        auto* stopItem = new QTableWidgetItem(stopText);
        stopItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        auto* countItem = new QTableWidgetItem(countText);
        countItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);

        QString statusText;
        QColor statusColor("#64748B");
        std::optional<QColor> rowBg;
        switch (tItem.category) {
            case import::SyncDiffCategory::Added:
                statusText = (pl && !pl->statusText.empty())
                                 ? QStringLiteral("新增 · %1")
                                       .arg(QtSessionBridge::toQString(pl->statusText))
                                 : QStringLiteral("新增");
                statusColor = (pl && !pl->routeValid) ? QColor("#DC2626") : QColor("#059669");
                rowBg = QColor("#F0FDF4");
                break;
            case import::SyncDiffCategory::Modified:
                statusText = tItem.changeSummary.empty()
                                 ? QStringLiteral("变更")
                                 : QStringLiteral("变更（%1）")
                                       .arg(QtSessionBridge::toQString(tItem.changeSummary));
                statusColor = QColor("#D97706");
                rowBg = QColor("#FFFBEB");
                break;
            case import::SyncDiffCategory::Unchanged:
                statusText = QStringLiteral("未变化");
                statusColor = QColor("#64748B");
                break;
            case import::SyncDiffCategory::RemovedInSave:
                statusText = QStringLiteral("游戏已删（默认保留）");
                statusColor = QColor("#B91C1C");
                rowBg = QColor("#FEF2F2");
                break;
        }
        auto* statusItem = new QTableWidgetItem(statusText);
        statusItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        statusItem->setForeground(statusColor);

        if (rowBg.has_value()) {
            const QBrush bgBrush(*rowBg);
            chkItem->setBackground(bgBrush);
            nameItem->setBackground(bgBrush);
            codeItem->setBackground(bgBrush);
            typeItem->setBackground(bgBrush);
            topoItem->setBackground(bgBrush);
            stopItem->setBackground(bgBrush);
            countItem->setBackground(bgBrush);
            statusItem->setBackground(bgBrush);
        }

        ttTable_->setItem(row, 0, chkItem);
        ttTable_->setItem(row, 1, nameItem);
        ttTable_->setItem(row, 2, codeItem);
        ttTable_->setItem(row, 3, typeItem);
        ttTable_->setItem(row, 4, topoItem);
        ttTable_->setItem(row, 5, stopItem);
        ttTable_->setItem(row, 6, countItem);
        ttTable_->setItem(row, 7, statusItem);
    });
}

void NimbySaveSyncDialog::onTableItemChangedImpl(QTableWidgetItem* item) {
    if (!syncDiffMode_) {
        NimbySaveImportDialog::onTableItemChangedImpl(item);
        return;
    }
    if (!item || item->column() != 0) return;
    const std::size_t idx = static_cast<std::size_t>(item->data(Qt::UserRole).toULongLong());
    if (idx >= diffPlan_.stationItems.size()) return;
    auto& sItem = diffPlan_.stationItems[idx];
    if (sItem.category == import::SyncDiffCategory::Unchanged) return;
    const bool checked = (item->checkState() == Qt::Checked);
    sItem.selected = checked;
    diffStationOverrides_.insert(QtSessionBridge::toQString(sItem.stationId), checked);
    if (sItem.stationPlanIndex < plan_.items.size() &&
        !plan_.items[sItem.stationPlanIndex].topoDiaTagSummary.empty()) {
        rebuildSyncDiffPlan();
        return;
    }
    updateSummaryLabels();
}

void NimbySaveSyncDialog::onTtTableItemChangedImpl(QTableWidgetItem* item) {
    if (!syncDiffMode_) {
        NimbySaveImportDialog::onTtTableItemChangedImpl(item);
        return;
    }
    if (!item) return;
    const std::size_t idx = static_cast<std::size_t>(item->data(Qt::UserRole).toULongLong());
    if (idx >= diffPlan_.timetableItems.size()) return;
    auto& tItem = diffPlan_.timetableItems[idx];
    const QString key = QtSessionBridge::toQString(tItem.scheduleId);
    if (item->column() == 0) {
        if (tItem.category == import::SyncDiffCategory::Unchanged) return;
        const bool checked = (item->checkState() == Qt::Checked);
        tItem.selected = checked;
        diffTimetableOverrides_.insert(key, checked);
        if (asyncMode_) return startTask(TaskKind::Numbering, loadedSavePath_);
        refreshNumbering();
        updateSummaryLabels();
    } else if (item->column() == 3) {
        if (tItem.timetablePlanIndex >= diffPlan_.timetablePlan.items.size()) return;
        const QString newTypeName = item->text().trimmed();
        if (newTypeName.isEmpty()) {
            ttTrainTypeOverrides_.remove(key);
            rebuildSyncDiffPlan();
        } else {
            ttTrainTypeOverrides_.insert(key, newTypeName);
            diffPlan_.timetablePlan.items[tItem.timetablePlanIndex].targetTrainTypeName =
                QtSessionBridge::fromQString(newTypeName);
            if (asyncMode_) return startTask(TaskKind::Numbering, loadedSavePath_);
            ttPlan_ = diffPlan_.timetablePlan;
            refreshNumbering();
            updateSummaryLabels();
        }
    }
}

void NimbySaveSyncDialog::onSelectAllVisibleNewImpl() {
    if (!syncDiffMode_) return NimbySaveImportDialog::onSelectAllVisibleNewImpl();
    setVisibleDiffStations(true);
}

void NimbySaveSyncDialog::onUnselectAllVisibleNewImpl() {
    if (!syncDiffMode_) return NimbySaveImportDialog::onUnselectAllVisibleNewImpl();
    setVisibleDiffStations(false);
}

void NimbySaveSyncDialog::setVisibleDiffStations(bool selected) {
    if (busy_ || !table_) return;
    bool changed = false;
    for (int row = 0; row < table_->rowCount(); ++row) {
        auto* chk = table_->item(row, 0);
        if (!chk || table_->isRowHidden(row)) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= diffPlan_.stationItems.size()) continue;
        auto& sItem = diffPlan_.stationItems[idx];
        if (sItem.category == import::SyncDiffCategory::Unchanged ||
            (selected && sItem.category == import::SyncDiffCategory::RemovedInSave)) continue;
        changed |= sItem.selected != selected;
        sItem.selected = selected;
        diffStationOverrides_.insert(QtSessionBridge::toQString(sItem.stationId), selected);
    }
    if (changed) rebuildSyncDiffPlan();
}

void NimbySaveSyncDialog::onUnselectDepotsImpl() {
    if (!syncDiffMode_) {
        NimbySaveImportDialog::onUnselectDepotsImpl();
        return;
    }
    for (auto& sItem : diffPlan_.stationItems) {
        if (sItem.category == import::SyncDiffCategory::Unchanged) continue;
        const QString nameToCheck =
            QtSessionBridge::toQString(!sItem.newName.empty() ? sItem.newName : sItem.oldName);
        if (isDepotLikeStationName(nameToCheck)) {
            sItem.selected = false;
            diffStationOverrides_.insert(QtSessionBridge::toQString(sItem.stationId), false);
        }
    }
    rebuildSyncDiffPlan();
}

void NimbySaveSyncDialog::onTtSelectAllVisibleImpl() {
    if (!syncDiffMode_) return NimbySaveImportDialog::onTtSelectAllVisibleImpl();
    setVisibleDiffTimetables(true);
}

void NimbySaveSyncDialog::onTtUnselectAllVisibleImpl() {
    if (!syncDiffMode_) return NimbySaveImportDialog::onTtUnselectAllVisibleImpl();
    setVisibleDiffTimetables(false);
}

void NimbySaveSyncDialog::setVisibleDiffTimetables(bool selected) {
    if (busy_ || !ttTable_) return;
    bool changed = false;
    for (int row = 0; row < ttTable_->rowCount(); ++row) {
        auto* chk = ttTable_->item(row, 0);
        if (!chk || ttTable_->isRowHidden(row)) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= diffPlan_.timetableItems.size()) continue;
        auto& tItem = diffPlan_.timetableItems[idx];
        if (tItem.category == import::SyncDiffCategory::Unchanged) continue;
        if (selected) {
            if (tItem.category == import::SyncDiffCategory::RemovedInSave ||
                tItem.timetablePlanIndex >= diffPlan_.timetablePlan.items.size()) continue;
            const auto& pl = diffPlan_.timetablePlan.items[tItem.timetablePlanIndex];
            if (!pl.routeValid || !pl.hasSimulatedTimings) continue;
        }
        changed |= tItem.selected != selected;
        tItem.selected = selected;
        diffTimetableOverrides_.insert(QtSessionBridge::toQString(tItem.scheduleId), selected);
    }
    if (!changed) return;
    if (asyncMode_) return startTask(TaskKind::Numbering, loadedSavePath_);
    refreshTimetableTable();
    updateSummaryLabels();
}

void NimbySaveSyncDialog::onTtSelectScheduledOnlyImpl() {
    if (!syncDiffMode_) {
        NimbySaveImportDialog::onTtSelectScheduledOnlyImpl();
        return;
    }
    for (auto& item : diffPlan_.timetableItems) {
        if (item.category == import::SyncDiffCategory::Unchanged) continue;
        const bool hasSched =
            (item.category != import::SyncDiffCategory::RemovedInSave) &&
            (item.timetablePlanIndex < diffPlan_.timetablePlan.items.size()) &&
            diffPlan_.timetablePlan.items[item.timetablePlanIndex].routeValid &&
            diffPlan_.timetablePlan.items[item.timetablePlanIndex].hasScheduledDispatches;
        item.selected = hasSched;
        diffTimetableOverrides_.insert(QtSessionBridge::toQString(item.scheduleId), hasSched);
    }
    rebuildSyncDiffPlan();
}

void NimbySaveSyncDialog::onTtBatchSetTrainTypeImpl() {
    if (!syncDiffMode_) {
        NimbySaveImportDialog::onTtBatchSetTrainTypeImpl();
        return;
    }
    if (!bridge_ || !ttTable_) return;
    const auto& sourceItems = diffPlan_.timetablePlan.items;
    std::vector<std::size_t> targetIndices;
    for (int row = 0; row < ttTable_->rowCount(); ++row) {
        auto* chk = ttTable_->item(row, 0);
        if (!chk) continue;
        if (chk->checkState() == Qt::Checked || chk->isSelected()) {
            const std::size_t tIdx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
            if (tIdx >= diffPlan_.timetableItems.size()) continue;
            const std::size_t idx = diffPlan_.timetableItems[tIdx].timetablePlanIndex;
            if (idx < sourceItems.size() && sourceItems[idx].routeValid) {
                targetIndices.push_back(idx);
            }
        }
    }
    if (targetIndices.empty()) {
        QMessageBox::information(this, QStringLiteral("批量设置目标种别"),
                                 QStringLiteral("请先勾选或选中需要统一设置目标列车种别的运行线。"));
        return;
    }

    QStringList choices;
    for (const auto& [_, tt] : bridge_->document().trainTypes) {
        if (!tt.name.empty()) {
            choices << QtSessionBridge::toQString(tt.name);
        }
    }
    choices.removeDuplicates();
    choices.sort();
    const QString firstCur =
        QtSessionBridge::toQString(sourceItems[targetIndices.front()].targetTrainTypeName);
    if (!firstCur.isEmpty() && !choices.contains(firstCur)) {
        choices.prepend(firstCur);
    }

    bool ok = false;
    const QString chosen = QInputDialog::getItem(
        this, QStringLiteral("批量设置目标种别"),
        QStringLiteral("将已选 %1 条运行线统一归入列车种别（可直接输入新种别名称）：")
            .arg(targetIndices.size()),
        choices, 0, true, &ok);
    if (!ok || chosen.trimmed().isEmpty()) {
        return;
    }
    const QString trimmed = chosen.trimmed();
    for (std::size_t idx : targetIndices) {
        ttTrainTypeOverrides_.insert(QtSessionBridge::toQString(sourceItems[idx].scheduleId),
                                     trimmed);
    }
    rebuildSyncDiffPlan();
}

void NimbySaveSyncDialog::updateSummaryLabels() {
    if (!syncDiffMode_) {
        NimbySaveImportDialog::updateSummaryLabels();
        return;
    }
    if (!hasLoadedSave_) {
        NimbySaveImportDialog::updateSummaryLabels();
        return;
    }

    const QString relText = parseResult_.saveRelease.empty()
                                ? QStringLiteral("未知版本")
                                : QtSessionBridge::toQString(parseResult_.saveRelease);
    lblSummary_->setText(
        QStringLiteral(
            "【差异同步】版本 %1 · 车站（+%2 新增 / %3 变更 / %4 已删） · 区间（+%5 新增 / %6 拆分建议） · 运行线（+%7 新增 / %8 变更 / %9 已删）")
            .arg(relText)
            .arg(diffPlan_.addedStationCount)
            .arg(diffPlan_.modifiedStationCount)
            .arg(diffPlan_.removedStationCount)
            .arg(diffPlan_.addedSectionPairCount)
            .arg(diffPlan_.splitProposalCount)
            .arg(diffPlan_.addedLineCount)
            .arg(diffPlan_.modifiedLineCount)
            .arg(diffPlan_.removedLineCount));

    std::size_t selStAdd = 0, selStMod = 0, selStDel = 0;
    for (const auto& s : diffPlan_.stationItems) {
        if (!s.selected) continue;
        if (s.category == import::SyncDiffCategory::Added) ++selStAdd;
        else if (s.category == import::SyncDiffCategory::Modified) ++selStMod;
        else if (s.category == import::SyncDiffCategory::RemovedInSave) ++selStDel;
    }
    std::size_t selSplits = 0;
    for (const auto& sp : diffPlan_.splitProposals) {
        if (sp.selected) ++selSplits;
    }
    std::size_t selTtAdd = 0, selTtMod = 0, selTtDel = 0;
    std::size_t totalPreserved = 0, totalNewDispatches = 0, totalAmbiguous = 0;
    for (const auto& t : diffPlan_.timetableItems) {
        if (!t.selected) continue;
        if (t.category == import::SyncDiffCategory::Added) ++selTtAdd;
        else if (t.category == import::SyncDiffCategory::Modified) ++selTtMod;
        else if (t.category == import::SyncDiffCategory::RemovedInSave) ++selTtDel;
        totalPreserved += t.preservedCount;
        totalNewDispatches += t.newDispatchCount;
        totalAmbiguous += t.ambiguousCount;
    }

    if (lblNetScopeSummary_) {
        lblNetScopeSummary_->setText(
            QStringLiteral("已选车站 +%1 / 改%2 / 删%3 · 新增区间 %4 对 · 拆分建议 %5 / %6 · 信号场 %7")
                .arg(selStAdd).arg(selStMod).arg(selStDel)
                .arg(diffPlan_.addedSectionPairCount)
                .arg(selSplits).arg(diffPlan_.splitProposals.size())
                .arg(chkImportTrackSections_->isChecked()
                         ? diffPlan_.stationPlan.plannedSignalBoxCount : 0)
                + QStringLiteral(" · ") + yardAndTagSummary());
    }
    if (lblTtScopeSummary_) {
        if (!chkImportTimetables_->isChecked()) {
            lblTtScopeSummary_->setText(QStringLiteral("时刻表同步已关闭（本次不修改运行模板与车次）"));
        } else {
            lblTtScopeSummary_->setText(
                QStringLiteral("已选运行线 +%1 / 改%2 / 删%3 · 保留车次 %4 · 新增班次 %5 · 待确认多义 %6")
                    .arg(selTtAdd).arg(selTtMod).arg(selTtDel)
                    .arg(totalPreserved).arg(totalNewDispatches).arg(totalAmbiguous));
        }
    }

    lblSelectionFooter_->setText(
        QStringLiteral("待同步：车站 +%1 / 改%2 / 删%3 · 区间拆分 %4 / 新增 %5 对 · 运行线 +%6 / 改%7 / 删%8")
            .arg(selStAdd).arg(selStMod).arg(selStDel)
            .arg(selSplits).arg(diffPlan_.addedSectionPairCount)
            .arg(selTtAdd).arg(selTtMod).arg(selTtDel));

    if (currentStepIndex() == StepConfirm) {
        refreshConfirmDiffPage();
    }
    updateStepHeaderAndFooter();
}

bool NimbySaveSyncDialog::hasExecutableWork() const {
    if (!syncDiffMode_) {
        return NimbySaveImportDialog::hasExecutableWork();
    }
    if (!hasLoadedSave_) return false;
    const auto opts = currentOptions();
    const auto ttOpts = currentTimetableOptions();

    for (const auto& s : diffPlan_.stationItems) {
        if (s.selected) return true;
    }
    for (const auto& sp : diffPlan_.splitProposals) {
        if (sp.selected) return true;
    }
    if (opts.importTrackSections &&
        (diffPlan_.addedSectionPairCount > 0 ||
         diffPlan_.stationPlan.plannedSignalBoxCount > 0)) {
        return true;
    }
    if (ttOpts.importTimetables) {
        for (const auto& t : diffPlan_.timetableItems) {
            if (t.selected) return true;
        }
    }
    return false;
}

void NimbySaveSyncDialog::refreshConfirmDiffPage() {
    if (!syncDiffMode_) {
        NimbySaveImportDialog::refreshConfirmDiffPage();
        return;
    }
    if (!diffConfirmTree_ || !bridge_) return;

    const auto q = QtSessionBridge::toQString;
    const auto opts = currentOptions();
    const auto ttOpts = currentTimetableOptions();
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;

    diffConfirmTree_->clear();
    auto* grpAdded = new QTreeWidgetItem(diffConfirmTree_, {QStringLiteral("新增对象"), QString(), QString()});
    auto* grpModified = new QTreeWidgetItem(diffConfirmTree_, {QStringLiteral("变更对象"), QString(), QString()});
    auto* grpSkipped = new QTreeWidgetItem(diffConfirmTree_, {QStringLiteral("跳过对象"), QString(), QString()});
    auto* grpAttention = new QTreeWidgetItem(diffConfirmTree_, {QStringLiteral("需要确认的对象"), QString(), QString()});

    int addedCount = 0;
    int modifiedCount = 0;
    int skippedCount = 0;
    int attentionCount = 0;
    QStringList blockerLines;

    auto stationNameOf = [&](const core::StationID& id) -> QString {
        if (const auto* st = net.getStation(id)) {
            return q(st->name);
        }
        return q(id);
    };

    // 1. 车站差异
    auto* addStNode = new QTreeWidgetItem(grpAdded, {QStringLiteral("新增车站"), QString(), QString()});
    auto* modStNode = new QTreeWidgetItem(grpModified, {QStringLiteral("车站属性变更"), QString(), QString()});
    auto* delStNode = new QTreeWidgetItem(grpModified, {QStringLiteral("同步删除车站"), QString(), QString()});
    auto* skipStNode = new QTreeWidgetItem(grpSkipped, {QStringLiteral("跳过车站"), QString(), QString()});

    int addStCnt = 0, modStCnt = 0, delStCnt = 0, skipStCnt = 0;
    for (const auto& s : diffPlan_.stationItems) {
        if (s.category == import::SyncDiffCategory::Added) {
            const auto& station = diffPlan_.stationPlan.items.at(s.stationPlanIndex);
            const auto summary = q(station.topoDiaTagSummary);
            if (s.selected) {
                ++addStCnt;
                if (addStCnt <= kMaxSyncTreeDetailRows) {
                    addConfirmTreeRow(addStNode, station.targetKind == core::StationKind::Depot
                                          ? QStringLiteral("[库] ") + q(s.newName) : q(s.newName),
                                      QStringLiteral("新增 · Lv.%1 %2").arg(s.newLevel).arg(summary).trimmed(),
                                      s.newShortName.empty() ? QStringLiteral("新增车站")
                                                             : QStringLiteral("副站名：%1").arg(q(s.newShortName)));
                }
            } else {
                ++skipStCnt;
                if (skipStCnt <= kMaxSyncTreeDetailRows) {
                    addConfirmTreeRow(skipStNode, q(s.newName), QStringLiteral("未勾选新增"),
                                      summary.isEmpty() ? QStringLiteral("用户取消勾选") : summary);
                }
            }
        } else if (s.category == import::SyncDiffCategory::Modified) {
            QStringList changes;
            if (s.oldName != s.newName) {
                changes << QStringLiteral("名称：%1 → %2").arg(q(s.oldName), q(s.newName));
            }
            if (s.oldShortName != s.newShortName) {
                changes << QStringLiteral("副站名：%1 → %2")
                               .arg(s.oldShortName.empty() ? QStringLiteral("无") : q(s.oldShortName),
                                    s.newShortName.empty() ? QStringLiteral("无") : q(s.newShortName));
            }
            if (s.oldLevel != s.newLevel) {
                changes << QStringLiteral("等级：Lv.%1 → Lv.%2").arg(s.oldLevel).arg(s.newLevel);
            }
            const QString detail =
                changes.isEmpty() ? q(s.changeSummary) : changes.join(QStringLiteral("；"));
            if (s.selected) {
                ++modStCnt;
                if (modStCnt <= kMaxSyncTreeDetailRows) {
                    addConfirmTreeRow(modStNode, q(s.oldName), detail,
                                      QStringLiteral("保留既有画布坐标，仅更新属性"));
                }
            } else {
                ++skipStCnt;
                if (skipStCnt <= kMaxSyncTreeDetailRows) {
                    addConfirmTreeRow(skipStNode, q(s.oldName), detail,
                                      QStringLiteral("未勾选更新，保留工程既有手工修改"));
                }
            }
        } else if (s.category == import::SyncDiffCategory::RemovedInSave) {
            if (s.selected) {
                ++delStCnt;
                addConfirmTreeRow(delStNode, q(s.oldName), QStringLiteral("游戏已删 → 将从工程移除"),
                                  QStringLiteral("同时清理关联区间"));
                ++attentionCount;
                addConfirmTreeRow(grpAttention, QStringLiteral("删除车站：%1").arg(q(s.oldName)),
                                  QStringLiteral("已勾选随存档删除"),
                                  QStringLiteral("请确认是否移除该既有车站"));
            } else {
                ++skipStCnt;
                if (skipStCnt <= kMaxSyncTreeDetailRows) {
                    addConfirmTreeRow(skipStNode, q(s.oldName), QStringLiteral("游戏已删（默认保留）"),
                                      QStringLiteral("保留工程既有车站"));
                }
                ++attentionCount;
                addConfirmTreeRow(grpAttention, QStringLiteral("游戏已删车站：%1").arg(q(s.oldName)),
                                  QStringLiteral("默认保留在工程中"),
                                  QStringLiteral("如需同步删除可返回上一步勾选"));
            }
        } else {
            ++skipStCnt;
        }
    }
    grpAdded->setText(1, yardAndTagSummary());
    grpAdded->setToolTip(1, yardAndTagSummary());
    if (addStCnt > kMaxSyncTreeDetailRows) {
        addConfirmTreeRow(addStNode, QStringLiteral("... 其余 %1 座新增车站").arg(addStCnt - kMaxSyncTreeDetailRows),
                          QString(), QString());
    }
    if (addStCnt > 0) {
        addStNode->setText(0, QStringLiteral("新增车站 (%1)").arg(addStCnt));
        addedCount += addStCnt;
    } else {
        delete addStNode;
    }
    if (modStCnt > 0) {
        modStNode->setText(0, QStringLiteral("车站属性变更 (%1)").arg(modStCnt));
        modifiedCount += modStCnt;
    } else {
        delete modStNode;
    }
    if (delStCnt > 0) {
        delStNode->setText(0, QStringLiteral("同步删除车站 (%1)").arg(delStCnt));
        modifiedCount += delStCnt;
    } else {
        delete delStNode;
    }
    if (skipStCnt > 0) {
        skipStNode->setText(0, QStringLiteral("跳过/未变化车站 (%1)").arg(skipStCnt));
        skippedCount += skipStCnt;
    } else {
        delete skipStNode;
    }

    // 2. 区间拆分建议与新增区间/信号场
    if (!diffPlan_.splitProposals.empty()) {
        auto* splitNode = new QTreeWidgetItem(grpModified, {QStringLiteral("区间拆分与线路迁移"), QString(), QString()});
        int splitSelCnt = 0;
        for (const auto& prop : diffPlan_.splitProposals) {
            const QString nameA = stationNameOf(prop.endpointA);
            const QString nameB = stationNameOf(prop.endpointB);
            const QString nameC = q(prop.insertedStationName);
            const QString beforeAfter = QStringLiteral("原区间 %1 — %2 → 拆分为 %1 — %3 — %2")
                                            .arg(nameA, nameB, nameC);

            QStringList affectedLines;
            for (const auto& [_, line] : net.lines()) {
                if (line.containsSection(prop.existingSectionId)) {
                    affectedLines << q(line.name);
                }
            }
            int affectedTrainCount = 0;
            for (const auto& [_, tr] : doc.trains) {
                if (std::find(tr.route.sectionIds.begin(), tr.route.sectionIds.end(),
                              prop.existingSectionId) != tr.route.sectionIds.end()) {
                    ++affectedTrainCount;
                }
            }
            const QString impact = QStringLiteral("受影响线路：%1；经过列车：%2 趟")
                                       .arg(affectedLines.isEmpty()
                                                ? QStringLiteral("无")
                                                : affectedLines.join(QStringLiteral("、")))
                                       .arg(affectedTrainCount);
            if (prop.selected) {
                ++splitSelCnt;
                addConfirmTreeRow(splitNode, QStringLiteral("拆分 %1 — %2").arg(nameA, nameB),
                                  beforeAfter, impact);
            } else {
                ++skippedCount;
                addConfirmTreeRow(grpSkipped, QStringLiteral("未拆分区间 %1 — %2").arg(nameA, nameB),
                                  beforeAfter, QStringLiteral("未勾选拆分；%1").arg(impact));
                ++attentionCount;
                addConfirmTreeRow(grpAttention, QStringLiteral("区间拆分建议未勾选：%1 — %2").arg(nameA, nameB),
                                  beforeAfter, impact);
            }
        }
        if (splitSelCnt > 0) {
            splitNode->setText(0, QStringLiteral("区间拆分与线路迁移 (%1)").arg(splitSelCnt));
            modifiedCount += splitSelCnt;
        } else {
            delete splitNode;
        }
    }

    if (opts.importTrackSections && diffPlan_.addedSectionPairCount > 0) {
        addConfirmTreeRow(grpAdded,
                          QStringLiteral("新增站间区间 (%1 对)").arg(diffPlan_.addedSectionPairCount),
                          QStringLiteral("依物理轨道图自动增量补全"),
                          QStringLiteral("单线 %1 / 双线 %2")
                              .arg(diffPlan_.stationPlan.plannedSingleTrackPairs)
                              .arg(diffPlan_.stationPlan.plannedDoubleTrackPairs));
        addedCount += static_cast<int>(diffPlan_.addedSectionPairCount);
    }
    if (opts.importTrackSections && diffPlan_.stationPlan.plannedSignalBoxCount > 0) {
        addConfirmTreeRow(grpAdded,
                          QStringLiteral("新增野外分叉信号场 (%1 座)")
                              .arg(diffPlan_.stationPlan.plannedSignalBoxCount),
                          QStringLiteral("含 %1 对非顺向禁行进路")
                              .arg(diffPlan_.stationPlan.plannedForbiddenTransitionPairCount),
                          QStringLiteral("自动推导信号场拓扑"));
        addedCount += static_cast<int>(diffPlan_.stationPlan.plannedSignalBoxCount);
    }

    // 3. 运行线、模板关联与班次变化
    auto* addTtNode = new QTreeWidgetItem(grpAdded, {QStringLiteral("新增运行线与班次"), QString(), QString()});
    auto* modTtNode = new QTreeWidgetItem(grpModified, {QStringLiteral("既有运行线与保号更新"), QString(), QString()});
    auto* skipTtNode = new QTreeWidgetItem(grpSkipped, {QStringLiteral("跳过/未变化运行线"), QString(), QString()});
    int addTtCnt = 0, modTtCnt = 0, skipTtCnt = 0;

    for (const auto& t : diffPlan_.timetableItems) {
        const import::NimbyPlannedTimetableLine* pl =
            (t.timetablePlanIndex < diffPlan_.timetablePlan.items.size())
                ? &diffPlan_.timetablePlan.items[t.timetablePlanIndex]
                : nullptr;

        QStringList preservedNums;
        QStringList newNums;
        for (const auto& m : t.dispatchMatches) {
            if (m.state == import::NimbyDispatchMatchState::Preserved &&
                !m.preservedTrainNumber.empty()) {
                if (preservedNums.size() < 4) preservedNums << q(m.preservedTrainNumber);
            } else if (m.state == import::NimbyDispatchMatchState::NewDispatch &&
                       !m.assignedTrainNumber.empty()) {
                if (newNums.size() < 4) newNums << q(m.assignedTrainNumber);
            } else if (m.state == import::NimbyDispatchMatchState::Ambiguous) {
                ++attentionCount;
                QStringList cands;
                for (const auto& c : m.candidateExistingTrains) {
                    cands << QStringLiteral("%1(%2)").arg(
                        q(c.trainNumber), formatClockSeconds(c.baselineDepartureSec));
                }
                const QString ambDesc = QStringLiteral("新班次 %1 · 候选旧车次：%2")
                                            .arg(formatClockSeconds(m.newDepartureSec),
                                                 cands.join(QStringLiteral(" / ")));
                addConfirmTreeRow(grpAttention,
                                  QStringLiteral("待确认多义：%1 第 %2 程")
                                      .arg(q(t.lineName))
                                      .arg(m.legIndex + 1),
                                  ambDesc, QStringLiteral("需返回步骤 2 确认归属旧车次或分配新号"));
            }
        }

        const QString templateInfo =
            pl ? QStringLiteral("模板 %1 个 · 保留 %2 / 新增 %3 / 移除 %4")
                     .arg(pl->legs.size())
                     .arg(t.preservedCount)
                     .arg(t.newDispatchCount)
                     .arg(t.removedDispatchCount)
               : QStringLiteral("既有模板 %1 / 派生班次 %2")
                     .arg(t.matchedTemplateTrainIds.size())
                     .arg(t.matchedDerivedTrainIds.size());

        QString numDetail;
        if (!preservedNums.isEmpty()) {
            numDetail += QStringLiteral("保留原号（含手工修改）：%1")
                             .arg(preservedNums.join(QStringLiteral(", ")));
        }
        if (!newNums.isEmpty()) {
            if (!numDetail.isEmpty()) numDetail += QStringLiteral("；");
            numDetail += QStringLiteral("新分号预览：%1").arg(newNums.join(QStringLiteral(", ")));
        }
        if (numDetail.isEmpty()) {
            numDetail = t.changeSummary.empty() ? QStringLiteral("按模板同步")
                                                : q(t.changeSummary);
        }

        if (!ttOpts.importTimetables) {
            ++skipTtCnt;
            if (skipTtCnt <= kMaxSyncTreeDetailRows) {
                addConfirmTreeRow(skipTtNode, q(t.lineName), QStringLiteral("已关闭时刻表同步"),
                                  templateInfo);
            }
            continue;
        }

        if (t.category == import::SyncDiffCategory::Added && t.selected) {
            ++addTtCnt;
            addConfirmTreeRow(addTtNode, q(t.lineName), templateInfo, numDetail);
        } else if (t.category == import::SyncDiffCategory::Modified && t.selected) {
            ++modTtCnt;
            addConfirmTreeRow(modTtNode, q(t.lineName), templateInfo, numDetail);
        } else if (t.category == import::SyncDiffCategory::RemovedInSave && t.selected) {
            ++modTtCnt;
            addConfirmTreeRow(modTtNode, QStringLiteral("删除运行线：%1").arg(q(t.lineName)),
                              QStringLiteral("将移除 %1 模板 / %2 班次")
                                  .arg(t.matchedTemplateTrainIds.size())
                                  .arg(t.matchedDerivedTrainIds.size()),
                              QStringLiteral("已勾选随存档删除"));
            ++attentionCount;
            addConfirmTreeRow(grpAttention, QStringLiteral("删除运行线：%1").arg(q(t.lineName)),
                              QStringLiteral("已勾选同步移除"),
                              QStringLiteral("请确认是否移除既有时刻表"));
        } else {
            ++skipTtCnt;
            if (skipTtCnt <= kMaxSyncTreeDetailRows) {
                QString skipReason = QStringLiteral("无变化");
                if (t.category == import::SyncDiffCategory::RemovedInSave) {
                    skipReason = QStringLiteral("游戏已删（默认保留）");
                } else if (pl && !pl->routeValid) {
                    skipReason = QStringLiteral("路网不可达：%1").arg(q(pl->statusText));
                } else if (t.category != import::SyncDiffCategory::Unchanged) {
                    skipReason = QStringLiteral("用户未勾选");
                }
                addConfirmTreeRow(skipTtNode, q(t.lineName), skipReason, templateInfo);
            }
        }
    }
    if (addTtCnt > 0) {
        addTtNode->setText(0, QStringLiteral("新增运行线与班次 (%1)").arg(addTtCnt));
        addedCount += addTtCnt;
    } else {
        delete addTtNode;
    }
    if (modTtCnt > 0) {
        modTtNode->setText(0, QStringLiteral("变更/保号更新运行线 (%1)").arg(modTtCnt));
        modifiedCount += modTtCnt;
    } else {
        delete modTtNode;
    }
    if (skipTtCnt > 0) {
        skipTtNode->setText(0, QStringLiteral("跳过/未变化运行线 (%1)").arg(skipTtCnt));
        skippedCount += skipTtCnt;
    } else {
        delete skipTtNode;
    }

    for (const auto& iss : currentNumberingPlan_.issues) {
        const QString qIss = q(iss);
        blockerLines << qIss;
        ++attentionCount;
        addConfirmTreeRow(grpAttention, QStringLiteral("同步分号/多义阻断项"), qIss,
                          QStringLiteral("必须解决后才可执行同步"));
    }

    grpAdded->setText(0, QStringLiteral("新增对象 (%1)").arg(addedCount));
    grpModified->setText(0, QStringLiteral("变更对象 (%1)").arg(modifiedCount));
    grpSkipped->setText(0, QStringLiteral("跳过对象 (%1)").arg(skippedCount));
    grpAttention->setText(0, QStringLiteral("需要确认的对象 (%1)").arg(attentionCount));

    if (grpAdded->childCount() == 0) {
        addConfirmTreeRow(grpAdded, QStringLiteral("无新增对象"), QString(), QString());
    }
    if (grpModified->childCount() == 0) {
        addConfirmTreeRow(grpModified, QStringLiteral("无变更对象"), QString(), QString());
    }
    if (grpSkipped->childCount() == 0) {
        addConfirmTreeRow(grpSkipped, QStringLiteral("无跳过对象"), QString(), QString());
    }
    if (grpAttention->childCount() == 0) {
        addConfirmTreeRow(grpAttention, QStringLiteral("无待确认问题，可直接执行"), QString(), QString());
    }

    grpAdded->setExpanded(addedCount > 0);
    grpModified->setExpanded(modifiedCount > 0);
    grpSkipped->setExpanded(false);
    grpAttention->setExpanded(attentionCount > 0);

    if (lblConfirmAddedCount_) lblConfirmAddedCount_->setText(QString::number(addedCount));
    if (lblConfirmModifiedCount_) lblConfirmModifiedCount_->setText(QString::number(modifiedCount));
    if (lblConfirmSkippedCount_) lblConfirmSkippedCount_->setText(QString::number(skippedCount));
    if (lblConfirmAttentionCount_) lblConfirmAttentionCount_->setText(QString::number(attentionCount));

    confirmHasBlockers_ = !blockerLines.isEmpty();
    if (confirmBlockerFrame_ && lblConfirmBlockerText_) {
        confirmBlockerFrame_->setVisible(confirmHasBlockers_);
        if (confirmHasBlockers_) {
            lblConfirmBlockerText_->setText(
                QStringLiteral("检测到 %1 处阻断问题，无法继续执行：\n%2")
                    .arg(blockerLines.size())
                    .arg(blockerLines.mid(0, 4).join(QStringLiteral("\n"))));
        }
    }

    const bool hasWork = hasExecutableWork();
    if (confirmEmptyFrame_) {
        confirmEmptyFrame_->setVisible(!hasWork && !confirmHasBlockers_);
    }

    if (chkBindAndWatch_ && lblBindWatchDesc_) {
        if (chkBindAndWatch_->isChecked()) {
            lblBindWatchDesc_->setText(QStringLiteral(
                "后续自动监听（已开启）：工程将记录该存档路径与指纹；今后在 NIMBY Rails 保存游戏时，软件会在后台自动检测并提示差异同步。"));
        } else {
            lblBindWatchDesc_->setText(QStringLiteral(
                "后续自动监听（未开启）：本次完成后不会自动监听存档变动；后续如需同步，可随时通过菜单手动选择存档比对。"));
        }
    }
}

void NimbySaveSyncDialog::collectPlannedSkipNotices(
    std::vector<ResultNoticeItem>& outNotices) const {
    if (!syncDiffMode_) {
        NimbySaveImportDialog::collectPlannedSkipNotices(outNotices);
        return;
    }
    outNotices.clear();
    const auto q = QtSessionBridge::toQString;
    const auto ttOpts = currentTimetableOptions();

    for (const auto& s : diffPlan_.stationItems) {
        if (s.selected || s.category == import::SyncDiffCategory::Unchanged) continue;
        if (s.category == import::SyncDiffCategory::RemovedInSave) {
            outNotices.push_back(ResultNoticeItem{
                0,
                QStringLiteral("车站「%1」已保留").arg(q(s.oldName)),
                QStringLiteral("存档中已删除，按默认安全策略保留在工程中"),
                false});
        } else {
            outNotices.push_back(ResultNoticeItem{
                0,
                QStringLiteral("车站「%1」已跳过").arg(q(s.newName.empty() ? s.oldName : s.newName)),
                QStringLiteral("用户在步骤 2 未勾选该车站变更"),
                false});
        }
    }
    for (const auto& sp : diffPlan_.splitProposals) {
        if (!sp.selected) {
            outNotices.push_back(ResultNoticeItem{
                0,
                QStringLiteral("区间拆分建议已跳过：%1").arg(q(sp.summary)),
                QStringLiteral("用户未勾选该无损区间拆分建议"),
                false});
        }
    }
    for (const auto& t : diffPlan_.timetableItems) {
        if (t.selected || t.category == import::SyncDiffCategory::Unchanged) continue;
        const import::NimbyPlannedTimetableLine* pl =
            (t.timetablePlanIndex < diffPlan_.timetablePlan.items.size())
                ? &diffPlan_.timetablePlan.items[t.timetablePlanIndex]
                : nullptr;
        QString reason = QStringLiteral("用户未勾选该运行线");
        if (!ttOpts.importTimetables) {
            reason = QStringLiteral("已关闭时刻表同步");
        } else if (t.category == import::SyncDiffCategory::RemovedInSave) {
            reason = QStringLiteral("存档中已删除，按默认策略保留既有时刻表");
        } else if (pl && !pl->routeValid) {
            reason = QStringLiteral("路网不可达：%1").arg(q(pl->statusText));
        }
        outNotices.push_back(ResultNoticeItem{
            1,
            QStringLiteral("运行线「%1」已跳过").arg(q(t.lineName)),
            reason,
            false});
    }
}

bool NimbySaveSyncDialog::acceptImportNow() {
    if ((busy_ && !committing_) || (asyncMode_ && previewConsumed_)) return false;
    if (!syncDiffMode_) {
        return NimbySaveImportDialog::acceptImportNow();
    }

    const auto opts = currentOptions();
    const auto ttOpts = currentTimetableOptions();

    lastCommitSuccess_ = false;
    lastCommitError_.clear();
    lastCommitProblemTab_ = 0;
    lastResultNotices_.clear();
    lastSplitAppliedCount_ = 0;
    lastModifiedStationCount_ = 0;
    lastRemovedStationCount_ = 0;
    lastRemovedTimetableCount_ = 0;
    lastSkippedCount_ = 0;

    if (!bridge_ || !hasLoadedSave_) {
        return failCommit(QStringLiteral("尚未加载有效的 NIMBY Rails 存档。"), 0);
    }

    std::vector<ResultNoticeItem> plannedSkips;
    collectPlannedSkipNotices(plannedSkips);

    if (!hasExecutableWork()) {
        return failCommit(QStringLiteral("当前没有检测到需要同步的差异或变更。"), 0);
    }

    ScopedSyncWaitCursor waitCursor;
    const bool autoWatch = chkBindAndWatch_ && chkBindAndWatch_->isChecked();
    std::vector<std::string> issues;
    if (prepared_) issues = prepared_->issues;
    auto cmd = prepared_ ? std::move(prepared_->command)
                         : import::NimbySaveSyncDiff::buildIncrementalSyncCommand(
        bridge_->document(), bridge_->activeLayoutId(), diffPlan_, opts, ttOpts,
        QtSessionBridge::fromQString(loadedSavePath_), /*updateBinding=*/true, autoWatch, {},
        &issues);
    if (!issues.empty()) {
        refreshNumbering();
        std::vector<ResultNoticeItem> errs;
        for (const auto& iss : issues) {
            errs.push_back(ResultNoticeItem{
                1, QStringLiteral("同步分号/多义校验未通过"), QtSessionBridge::toQString(iss),
                true});
        }
        return failCommit(QtSessionBridge::toQString(issues.front()), 1, errs);
    }
    if (!cmd || cmd->size() == 0) {
        return failCommit(QStringLiteral("当前没有勾选任何需要同步的变更。"), 0);
    }

    std::size_t stAdd = 0, stMod = 0, stDel = 0;
    for (const auto& s : diffPlan_.stationItems) {
        if (!s.selected) continue;
        if (s.category == import::SyncDiffCategory::Added) ++stAdd;
        else if (s.category == import::SyncDiffCategory::Modified) ++stMod;
        else if (s.category == import::SyncDiffCategory::RemovedInSave) ++stDel;
    }
    std::size_t splitApplied = 0;
    for (const auto& sp : diffPlan_.splitProposals) {
        if (sp.selected) ++splitApplied;
    }
    std::size_t ttApplied = 0, ttDel = 0, dispatchApplied = 0;
    for (const auto& t : diffPlan_.timetableItems) {
        if (!t.selected) continue;
        if (t.category == import::SyncDiffCategory::Added ||
            t.category == import::SyncDiffCategory::Modified) {
            ++ttApplied;
            dispatchApplied += t.newDispatchCount;
        } else if (t.category == import::SyncDiffCategory::RemovedInSave) {
            ++ttDel;
        }
    }

    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        return failCommit(QtSessionBridge::toQString(res.errorMessage), 0);
    }

    importedStationCount_ = static_cast<int>(stAdd + stMod);
    lastModifiedStationCount_ = static_cast<int>(stMod);
    lastRemovedStationCount_ = static_cast<int>(stDel);
    importedSignalBoxCount_ =
        opts.importTrackSections ? static_cast<int>(diffPlan_.stationPlan.plannedSignalBoxCount)
                                 : 0;
    importedSectionCount_ = static_cast<int>(diffPlan_.addedSectionPairCount);
    lastSplitAppliedCount_ = static_cast<int>(splitApplied);
    importedTrainTypeCount_ = 0;
    importedTemplateTrainCount_ = static_cast<int>(ttApplied);
    importedDispatchedTrainCount_ = static_cast<int>(dispatchApplied);
    lastRemovedTimetableCount_ = static_cast<int>(ttDel);
    lastCommitHadBinding_ = !loadedSavePath_.isEmpty();
    lastCommitAutoWatch_ = autoWatch;
    lastResultNotices_ = std::move(plannedSkips);
    lastSkippedCount_ = static_cast<int>(lastResultNotices_.size());
    hasCommittedImport_ = true;
    lastCommitSuccess_ = true;

    refreshResultPage();
    goToStep(StepResult);
    return true;
}

}  // namespace topodia::gui
