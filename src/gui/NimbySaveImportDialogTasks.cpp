#include "gui/NimbySaveImportDialog.h"
#include "app/ImportCommitProbe.h"
#include "gui/QtSessionBridge.h"
#include "gui/SupportExtension.h"

#include <QCheckBox>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTableWidget>
#include <algorithm>
#include <unordered_set>

namespace topodia::gui {

using Progress = import::NimbyImportProgress;

void NimbyImportTask::run() {
    if (kind == Kind::Load) {
        Progress::checkpoint("读取存档");
        if (!path.empty()) {
            auto current = nimbyFingerprint(path);
            if (fingerprint != current) cached.reset();
            fingerprint = std::move(current);
        }
        if (cached) {
            parsed = *cached;
        } else {
            auto result = import::NimbySaveStationImporter::parseSaveFile(path);
            if (!result.success) throw std::runtime_error(result.errorMessage);
            parsed = std::move(result.value);
        }
        timetableOptions.importTimetables = !parsed.timetables.lineTimetables.empty();
    }
    Progress::checkpoint();
    if (kind == Kind::Commit) {
        Progress::checkpoint("校验并准备可撤销命令");
        prepareCommand();
    } else {
        app::ImportCommitProbe phase("worker.release_preview");
        // 旧预览包含大量路网和运行线数据。在工作线程释放将被重算的部分，
        // 避免主线程安装新结果时同步析构上一份预览。
        if (kind == Kind::Rebuild) plan = {};
        if (kind == Kind::Rebuild || kind == Kind::Sections) network = {};
        if (kind == Kind::Rebuild || kind == Kind::Sections || kind == Kind::Timetables)
            timetable = {};
        if (kind != Kind::Load && kind != Kind::Numbering) numbering = {};
        phase.next("worker.calculate_preview");
        calculate();
    }
    Progress::checkpoint();
    if (!path.empty() && fingerprint != nimbyFingerprint(path))
        throw std::runtime_error("计算期间存档已改变，请重新读取。");
}

void NimbyImportTask::calculate() {
    using Stations = import::NimbySaveStationImporter;
    if (kind == Kind::TimetableSelection) {
        // 仅批量勾选变动。路径、各程及排班均不依赖勾选状态，
        // 与 buildTimetablePlan 的汇总保持一致，再按原流程校验并分号。
        Progress::checkpoint("更新运行线选择与班次统计");
        std::unordered_set<std::string> typesSeen;
        for (const auto& [id, type] : document->trainTypes) typesSeen.insert(type.name);
        timetable.plannedNewTrainTypeCount = 0;
        timetable.plannedTemplateTrainCount = 0;
        timetable.plannedDispatchedTrainCount = 0;
        timetable.selectedLineCount = 0;
        for (auto& line : timetable.items) {
            if (const auto it = lines.find(line.scheduleId); it != lines.end())
                line.selectedForImport = it->second && line.routeValid;
            if (!line.selectedForImport || !line.routeValid) continue;
            ++timetable.selectedLineCount;
            if (!line.targetTrainTypeName.empty() && typesSeen.insert(line.targetTrainTypeName).second)
                ++timetable.plannedNewTrainTypeCount;
            if (timetableOptions.createTemplateTrains) timetable.plannedTemplateTrainCount += line.legs.size();
            for (const auto& leg : line.legs)
                timetable.plannedDispatchedTrainCount += import::plannedRunCount(timetableOptions, line, leg);
        }
    }
    if (kind == Kind::Numbering || kind == Kind::TimetableSelection) {
        Progress::checkpoint("重新分配车次号段");
        numbering = import::buildTimetableNumberingPlan(*document, timetable, timetableOptions, config);
        return;
    }
    if (kind == Kind::Load || kind == Kind::Rebuild) {
        plan = Stations::buildImportPlan(*document, layout, parsed.stations, options, parsed.tags);
        plan.selectedImportCount = 0;
        for (auto& item : plan.items) {
            if (item.alreadyExists) item.selectedForImport = false;
            else if (auto it = stations.find(item.nimbyId); it != stations.end())
                item.selectedForImport = it->second;
            if (item.selectedForImport) ++plan.selectedImportCount;
        }
    }
    if (kind != Kind::Timetables) {
        Stations::rebuildPlannedSections(*document, layout, parsed.trackNodes, options, plan,
                                        &parsed.timetables, &parsed.trackSignals());
        hasNetwork = false;
    }
    if (timetableOptions.importTimetables && !parsed.timetables.lineTimetables.empty()) {
        if (!hasNetwork) {
            network = Stations::buildEffectiveNetworkPreview(*document, layout, plan, options);
            hasNetwork = true;
        }
        timetable = import::NimbySaveTimetableImporter::buildTimetablePlan(
            *document, network, parsed.timetables, timetableOptions, types, lines, &plan.corridorIndex);
    }
    Progress::checkpoint("预演车次号段");
    numbering = import::buildTimetableNumberingPlan(*document, timetable, timetableOptions, config);
}

void NimbyImportTask::prepareCommand() {
    app::ImportCommitProbe phase("worker.network");
    command = import::NimbySaveStationImporter::buildImportCommand(*document, layout, plan, options);
    if (!command) command = std::make_unique<app::MacroCommand>("导入NimbyRails存档");
    if (timetableOptions.importTimetables && timetable.selectedLineCount &&
        std::any_of(numbering.legs.begin(), numbering.legs.end(),
                    [](const auto& entry) { return !entry.second.excluded; })) {
        Progress::checkpoint("准备车次与时刻表");
        phase.next("worker.trains");
        import::NimbySaveTimetableImporter::appendImportCommands(
            *document, timetable, timetableOptions, *command, &createdTypes,
            &createdTemplates, &createdRuns, &numbering);
    }
}

std::shared_ptr<NimbyImportTask> NimbySaveImportDialog::createTask(TaskKind) {
    return std::make_shared<NimbyImportTask>();
}

void NimbySaveImportDialog::loadSaveFileAsync(const QString& filePath) {
    startTask(TaskKind::Load, filePath);
}

void NimbySaveImportDialog::acceptImportAsync() {
    if (!busy_ && !previewConsumed_ && hasLoadedSave_ && !confirmHasBlockers_ && hasExecutableWork())
        startTask(TaskKind::Commit, loadedSavePath_);
}

void NimbySaveImportDialog::startTask(TaskKind kind, const QString& path,
                                    std::shared_ptr<const import::NimbySaveParseResult> cached,
                                    const QString& fingerprint) {
    if (!bridge_ || committing_ || (busy_ && kind != TaskKind::Load)) return;
    stopTask();
    const auto generation = generation_;
    asyncMode_ = true;
    elapsed_.start();
    if (kind == TaskKind::Load) {
        hasLoadedSave_ = false;
        snapshot_.reset();
        clearLoadError();
        sourceSummaryCard_->hide();
        editPath_->setText(path);
        goToStep(StepSource);
    }
    busy_ = true;
    stepsStack_->setEnabled(false);
    updateStepHeaderAndFooter();
    progressTimer_.start(80);
    updateTaskProgress(kind == TaskKind::Sections ? QStringLiteral("正在按所选车站更新区间和运行线")
        : kind == TaskKind::TimetableSelection ? QStringLiteral("正在更新运行线选择和车次编号")
        : QStringLiteral("准备工程快照"));
    if (!busy_ || generation_ != generation) return;
    auto task = createTask(kind);
    task->kind = kind;
    task->path = QtSessionBridge::fromQString(path);
    task->layout = bridge_->activeLayoutId();
    if (!snapshot_) snapshot_ = nimbySnapshot(bridge_->document(), task->layout, isSyncDiffMode());
    task->document = snapshot_;
    task->options = currentOptions();
    task->timetableOptions = currentTimetableOptions();
    task->watch = isSupportEditionEnabled() && chkBindAndWatch_->isChecked();
    if (kind == TaskKind::Load) {
        task->cached = std::move(cached);
        task->fingerprint = QtSessionBridge::fromQString(fingerprint);
    } else {
        task->fingerprint = loadedFingerprint_;
        task->parsed = std::move(parseResult_);
        task->config = numberingConfig_;
        for (auto it = manualCheckOverrides_.cbegin(); it != manualCheckOverrides_.cend(); ++it)
            task->stations.emplace(QtSessionBridge::fromQString(it.key()), it.value());
        for (auto it = ttSelectionOverrides_.cbegin(); it != ttSelectionOverrides_.cend(); ++it)
            task->lines.emplace(QtSessionBridge::fromQString(it.key()), it.value());
        for (auto it = ttTrainTypeOverrides_.cbegin(); it != ttTrainTypeOverrides_.cend(); ++it)
            task->types.emplace(QtSessionBridge::fromQString(it.key()), QtSessionBridge::fromQString(it.value()));
        task->plan = std::move(plan_);
        task->network = std::move(effectiveNetwork_);
        task->hasNetwork = kind != TaskKind::Rebuild && kind != TaskKind::Sections && hasEffectiveNetwork_;
        task->timetable = std::move(ttPlan_);
        task->numbering = std::move(currentNumberingPlan_);
    }
    runner_.start([task] { task->run(); },
                  [this, task](const std::string& error) { finishTask(task, error); });
}

void NimbySaveImportDialog::finishTask(const std::shared_ptr<NimbyImportTask>& task,
                                      const std::string& error) {
    app::ImportCommitProbe phase(task->kind == TaskKind::Commit ? "main.finish_task" : "main.install_preview");
    progressTimer_.stop();
    if (!error.empty() || !bridge_ || task->layout != bridge_->activeLayoutId()) {
        invalidatePreview(error.empty() ? QStringLiteral("布局已改变，请重新读取存档。")
                                        : QtSessionBridge::toQString(error));
        return;
    }
    parseResult_ = std::move(task->parsed);
    loadedFingerprint_ = task->fingerprint;
    if (task->kind == TaskKind::Load) resetLoadedSave(QtSessionBridge::toQString(task->path));
    plan_ = std::move(task->plan);
    effectiveNetwork_ = std::move(task->network);
    hasEffectiveNetwork_ = task->hasNetwork;
    ttPlan_ = std::move(task->timetable);
    currentNumberingPlan_ = std::move(task->numbering);
    installTask(*task);
    if (task->kind == TaskKind::Commit) {
        const auto generation = generation_;
        btnCancel_->setEnabled(false);
        updateTaskProgress(QStringLiteral("正在提交单步可撤销变更，提交期间无法取消"));
        if (generation != generation_) return;
        lblSelectionFooter_->repaint();
        prepared_ = task;
        committing_ = true;
        const bool ok = acceptImportNow();
        committing_ = false;
        prepared_.reset();
        if (ok) {
            snapshot_.reset();
            previewConsumed_ = true;
        }
        stopTask();
        lblSelectionFooter_->setText(ok ? QStringLiteral("已完成单步提交，可在主窗口撤销。")
                                        : QStringLiteral("提交失败，请查看结果。"));
        emit importTaskFinished(ok);
        return;
    }
    previewConsumed_ = false;
    installing_ = true;
    if (task->kind != TaskKind::Numbering && task->kind != TaskKind::Timetables &&
        task->kind != TaskKind::TimetableSelection)
        refreshTable();
    refreshTimetableTable();
    installing_ = false;
    phase.next(nullptr);
    const auto generation = generation_;
    updateTaskProgress(QStringLiteral("显示预演结果"));
    fillNextRows(generation);
}

void NimbySaveImportDialog::populateRows(QTableWidget* table, int count, std::function<void(int)> fill) {
    const QSignalBlocker block(table);
    table->setRowCount(count);
    if (installing_) {
        pendingRows_.push_back({table, count, std::move(fill)});
        return;
    }
    table->setUpdatesEnabled(false);
    for (int i = 0; i < count; ++i) fill(i);
    table->setUpdatesEnabled(true);
}

void NimbySaveImportDialog::fillNextRows(quint64 generation) {
    if (generation != generation_) return;
    QElapsedTimer slice;
    slice.start();
    while (!pendingRows_.empty()) {
        auto& rows = pendingRows_.front();
        const QSignalBlocker block(rows.table);
        while (rows.next < rows.count) {
            rows.fill(rows.next++);
            if (slice.elapsed() >= 10) {
                const auto stage = rows.table == table_ ? QStringLiteral("显示车站")
                    : rows.table == ttTable_ ? QStringLiteral("显示运行线") : QStringLiteral("显示号段");
                QTimer::singleShot(1, this, [this, generation] { fillNextRows(generation); });
                updateTaskProgress(stage, rows.next, rows.count);
                return;
            }
        }
        pendingRows_.pop_front();
    }
    stopTask();
    loadProgressBar_->setValue(100);
    lblLoadStatus_->setText(QStringLiteral("预演完成 · 用时 %1 秒").arg(elapsed_.elapsed() / 1000., 0, 'f', 1));
    updateDisabledReasonHints();
    refreshSourceSummaryCard();
    goToStep(StepSelect);
    updateSummaryLabels();
    emit importTaskFinished(true);
}

void NimbySaveImportDialog::updateTaskProgress(const QString& stage, quint64 completed, quint64 total) {
    const auto ms = elapsed_.elapsed();
    const QString counts = total ? QStringLiteral(" %1 / %2").arg(completed).arg(total) : QString();
    const auto text = QStringLiteral("%1%2 · 已用 %3 秒").arg(stage, counts).arg(ms / 1000., 0, 'f', 1);
    lblSelectionFooter_->setText(text);
    lblLoadStatus_->setText(text);
    loadProgressBar_->setRange(0, int(total));
    if (total) loadProgressBar_->setValue(int(completed));
    emit importTaskProgress(stage, completed, total, ms);
}

void NimbySaveImportDialog::stopTask() {
    ++generation_;
    runner_.cancel();
    progressTimer_.stop();
    pendingRows_.clear();
    busy_ = false;
    stepsStack_->setEnabled(true);
    btnCancel_->setEnabled(true);
    loadProgressBar_->setRange(0, 100);
    updateStepHeaderAndFooter();
}

void NimbySaveImportDialog::invalidatePreview(const QString& reason) {
    hasLoadedSave_ = false;
    snapshot_.reset();
    stopTask();
    showLoadError(editPath_->text(), reason);
    goToStep(StepSource);
    lblSelectionFooter_->setText(reason);
    emit importTaskFinished(false);
}

void NimbySaveImportDialog::cancelImportTask() {
    if (busy_ && !committing_) invalidatePreview(QStringLiteral("任务已取消，可重新选择存档。"));
}

void NimbySaveImportDialog::done(int result) {
    if (committing_) return;
    if (busy_) {
        hasLoadedSave_ = false;
        stopTask();
    }
    QDialog::done(result);
}

} // namespace topodia::gui
