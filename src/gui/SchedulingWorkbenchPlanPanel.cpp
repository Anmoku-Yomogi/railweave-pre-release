#include "gui/TrackPickerDialog.h"
#include "gui/SchedulingWorkbench.h"

#include "app/TrainCommands.h"
#include "gui/AppSettings.h"
#include "gui/BatchGenerateTrainsDialog.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/RoutePanel.h"
#include "gui/StationSearchUtils.h"
#include "gui/SupportExtension.h"
#include "gui/TrainPanels.h"
#include "gui/TrainPickerWidget.h"
#include "logic/TimetableService.h"

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QToolButton>
#include <QTimer>
#include <algorithm>
#include <memory>
#include <tuple>
#include <vector>

namespace topodia::gui {

namespace {

QString formatCompactTime(const std::optional<core::ServiceTime>& t) {
    if (!t.has_value()) {
        return QString();
    }
    const bool needSec = (t->seconds % 60 != 0);
    return QtSessionBridge::toQString(
        logic::TimeFormatter::formatServiceTime(*t, needSec, logic::CrossMidnightStyle::Extended24));
}

// 列车改轨必须满足通行方向和两端接续条件，纵轴的反向展示回退不适用于此处。
std::optional<core::TraversalDirection> trainHopDirection(const core::RailwayNetwork& net,
                                                         const core::TrainRoute& route,
                                                         std::size_t hop,
                                                         const core::Section& sec) {
    const auto& u = route.occurrences[hop].stationId;
    const auto& v = route.occurrences[hop + 1].stationId;
    if (!net.canSectionLeaveStation(sec, u) || !net.canSectionEnterStation(sec, v)) {
        return std::nullopt;
    }
    if (hop > 0 && !net.isNodeTransitionAllowed(u, route.sectionIds[hop - 1], sec.id, true)) {
        return std::nullopt;
    }
    if (hop + 1 < route.sectionIds.size() &&
        !net.isNodeTransitionAllowed(v, sec.id, route.sectionIds[hop + 1], true)) {
        return std::nullopt;
    }
    return sec.startStationId == u ? core::TraversalDirection::StartToEnd
                                   : core::TraversalDirection::EndToStart;
}

}  // namespace

void SchedulingWorkbench::selectTrainForScheduling(const core::TrainID& trainId) {
    ensureCurrent();
    if (currentTrainId_ == trainId && !trainId.empty()) {
        if (schedTrainPicker_ && schedTrainPicker_->currentTrainId() != trainId) {
            schedTrainPicker_->setCurrentTrainId(trainId, false);
        }
        syncTemplateControlsFromCurrentTrain();
        return;
    }

    if (previewSource_ != PreviewSource::None) clearSchedulePreview();
    cacheCurrentPlan();
    currentTrainId_ = trainId;
    setPlanDirty(false);
    {
        ScopedBoolGuard guard(populating_);
        if (schedTrainPicker_) {
            schedTrainPicker_->setCurrentTrainId(trainId, false);
        }
    }

    loadPlanForTrain(trainId);
    diagramCanvas_->setSelectedTrainId(trainId);
    if (trainsPage_ && !trainId.empty()) {
        ScopedBoolGuard guard(populating_);
        trainsPage_->syncTrainSelection(trainId);
    }
    if (focusSnapshot_) focusCurrentTrain(true);
}

void SchedulingWorkbench::setStationStopTypeInPlan(std::size_t row,
                                                  core::StopType stopType,
                                                  std::optional<int64_t> customDwellSec) {
    if (row >= currentPlan_.stationRules.size()) {
        return;
    }
    if (bridge_) {
        const core::Station* st =
            bridge_->document().railwayNetwork.getStation(currentPlan_.stationRules[row].stationId);
        if (st && st->isSignalBox()) {
            if (stopType == core::StopType::Stop) {
                stopType = core::StopType::Pass;
            }
            customDwellSec.reset();
        }
    }
    currentPlan_.stationRules[row].stopType = stopType;
    currentPlan_.stationRules[row].customDwellSeconds = customDwellSec;
    cacheCurrentPlan();
    setPlanDirty(true);

    ScopedBoolGuard guard(populating_);
    const int r = static_cast<int>(row);
    if (auto* combo = qobject_cast<QComboBox*>(planTable_->cellWidget(r, PlanStopType))) {
        QSignalBlocker b(combo);
        const int cIdx = combo->findData(static_cast<int>(stopType));
        if (cIdx >= 0) {
            combo->setCurrentIndex(cIdx);
        }
    }
    if (auto* dwellItem = planTable_->item(r, PlanDwell)) {
        dwellItem->setText(customDwellSec.has_value()
                               ? QString::number(*customDwellSec)
                               : QString());
    }
}

core::OperationResult<core::Schedule> SchedulingWorkbench::generateCurrentSchedule(
    const core::Train& train) const {
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;
    const auto& route = train.route;
    const auto n = route.occurrences.size();
    auto invalid = [] {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_SCHEDULE_ROUTE", "列车路径已失效，请检查站序和区间后重新预览。");
    };
    if (n < 2 || route.sectionIds.size() + 1 != n || currentPlan_.stationRules.size() != n)
        return invalid();
    for (std::size_t i = 0; i < n; ++i) {
        const auto& occ = route.occurrences[i];
        const auto& rule = currentPlan_.stationRules[i];
        if (!net.getStation(occ.stationId) || rule.occurrenceId != occ.occurrenceId ||
            rule.stationId != occ.stationId) return invalid();
        if (i + 1 < n) {
            const auto* sec = net.getSection(route.sectionIds[i]);
            if (!sec || !trainHopDirection(net, route, i, *sec)) return invalid();
        }
    }
    if (draftTimes_.empty())
        return logic::DiagramService::generateScheduleFromPlan(doc, train, currentPlan_);

    // 预览中直接改到发时刻仅锁定草稿行，重算和写入共用同一份输入。
    auto candidate = train;
    auto& records = candidate.schedule.records;
    for (const auto& [id, draft] : draftTimes_) {
        const auto it = std::find_if(records.begin(), records.end(),
            [&](const auto& r) { return r.occurrenceId == id; });
        if (it == records.end()) records.push_back(draft);
        else *it = draft;
    }
    return logic::DiagramService::generateScheduleFromPlan(doc, candidate, currentPlan_);
}

bool SchedulingWorkbench::applyCurrentSchedulePlan() {
    if (planPreviewStale_) {
        previewPlan();
        emit statusHintChanged(planPreviewStale_
            ? QStringLiteral("预览已失效，无法重新推算，请检查车次和路径。")
            : QStringLiteral("原预览已失效，已按最新数据重新预览，请核对后再写入。"), true);
        return false;
    }
    if (!bridge_ || currentTrainId_.empty()) {
        emit statusHintChanged(QStringLiteral("请先选择要排图的目标列车。"), true);
        return false;
    }
    const auto& doc = bridge_->document();
    auto trIt = doc.trains.find(currentTrainId_);
    if (trIt == doc.trains.end()) {
        emit statusHintChanged(QStringLiteral("未找到目标列车。"), true);
        return false;
    }
    const core::Train& train = trIt->second;
    if (train.route.occurrences.size() < 2) {
        emit statusHintChanged(QStringLiteral("该列车尚未配置完整路径（至少需 2 个车站），请先配置路径。"), true);
        QMessageBox::information(this, QStringLiteral("排图提示"),
                                 QStringLiteral("该列车尚未配置完整运行路径，请先配置路径后再生成时刻表。"));
        return false;
    }

    const auto parsedAnchor = logic::TimeParser::parseServiceTime(
        QtSessionBridge::fromQString(anchorTimeEdit_->text().trimmed()));
    if (!parsedAnchor.success) {
        emit statusHintChanged(QtSessionBridge::toQString(parsedAnchor.errorMessage), true);
        QMessageBox::warning(this, QStringLiteral("基准时刻格式错误"),
                             QtSessionBridge::toQString(parsedAnchor.errorMessage));
        return false;
    }

    syncCurrentPlanFromUiParams();
    currentPlan_.anchorTime = parsedAnchor.value;
    cacheCurrentPlan();

    auto schedRes = generateCurrentSchedule(train);
    if (!schedRes.success) {
        emit statusHintChanged(QtSessionBridge::toQString(schedRes.errorMessage), true);
        QMessageBox::warning(this, QStringLiteral("生成时刻表失败"),
                             QtSessionBridge::toQString(schedRes.errorMessage));
        return false;
    }

    auto cmd = std::make_unique<app::ModifyScheduleCommand>(
        train.id, std::move(schedRes.value), "应用自定义排图计划");
    ScopedBoolGuard applying(applyingPlan_);
    auto execRes = bridge_->execute(std::move(cmd), false);
    if (!execRes.success) {
        emit statusHintChanged(QtSessionBridge::toQString(execRes.errorMessage), true);
        QMessageBox::warning(this, QStringLiteral("写入时刻表失败"),
                             QtSessionBridge::toQString(execRes.errorMessage));
        return false;
    }

    clearSchedulePreview();
    setPlanDirty(false);
    diagramCanvas_->setSelectedTrainId(train.id);
    emit statusHintChanged(
        QStringLiteral("已生成并写入车次 %1 的时刻表")
            .arg(QtSessionBridge::toQString(train.trainNumber)),
        false);
    return true;
}

void SchedulingWorkbench::applyDefaultDwellSetting(int seconds) {
    const int clamped = std::max(0, seconds);
    if (defaultDwellSpin_) {
        QSignalBlocker b(defaultDwellSpin_);
        defaultDwellSpin_->setValue(clamped);
    }
    currentPlan_.defaultDwellSeconds = clamped;
    if (!currentTrainId_.empty()) {
        cacheCurrentPlan();
        if (isPlanPreviewActive()) setPlanDirty(true);
    }
}

void SchedulingWorkbench::setParamSectionExpanded(bool expanded) {
    if (paramToggleBtn_) {
        QSignalBlocker b(paramToggleBtn_);
        paramToggleBtn_->setChecked(expanded);
        paramToggleBtn_->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    }
    if (paramContentWidget_) {
        paramContentWidget_->setVisible(expanded);
    }
}

void SchedulingWorkbench::flushPlanPreviewNow() {
    if (isPlanPreviewActive() && !planPreviewStale_) previewPlan();
}

void SchedulingWorkbench::invalidatePlanPreview() {
    planPreviewStale_ = true;
    resetPreviewResults();
    updatePreviewBar();
}

void SchedulingWorkbench::updatePreviewBar() {
    planPreviewBar_->show();
    planPreviewConflictList_->clear();
    planPreviewStatusLabel_->setStyleSheet(planPreviewStale_
        ? QStringLiteral("color: #C2410C; font-weight: bold;") : QStringLiteral("color: #1E40AF;"));
    planPreviewRefreshBtn_->setStyleSheet(planPreviewStale_
        ? QStringLiteral("color: #9A3412; background: #FFEDD5; font-weight: bold;") : QString());
    if (planPreviewStale_) {
        planPreviewStatusLabel_->setText(QStringLiteral("外部数据已变动，当前预览已失效，请重新预览或取消"));
        return;
    }
    planPreviewStatusLabel_->setText(QStringLiteral("预计消除 %1 条 · 新增 %2 条 · 仍存在 %3 条")
        .arg(previewDiff_.resolved.size()).arg(previewDiff_.introduced.size()).arg(previewDiff_.persisting.size()));
    auto append = [this](const QString& prefix, const auto& group, const QColor& color) {
        for (const auto& c : group) {
            const QString text = QStringLiteral("[%1] %2–%3  %4").arg(prefix,
                formatCompactTime(core::ServiceTime{c.startSeconds}),
                formatCompactTime(core::ServiceTime{c.endSeconds}), QtSessionBridge::toQString(c.description));
            auto* item = new QListWidgetItem(text, planPreviewConflictList_);
            item->setToolTip(text);
            item->setForeground(color);
            item->setData(Qt::UserRole, QtSessionBridge::toQString(c.conflictKey));
        }
    };
    append(QStringLiteral("消除"), previewDiff_.resolved, QColor("#047857"));
    append(QStringLiteral("新增"), previewDiff_.introduced, QColor("#B91C1C"));
    append(QStringLiteral("仍存在"), previewDiff_.persisting, QColor("#475569"));
}

void SchedulingWorkbench::previewPlan() {
    if (!bridge_) return;
    planPreviewDebounceTimer_->stop();
    auto fail = [this](const QString& message) {
        if (isPlanPreviewActive()) {
            resetPreviewResults();
            planPreviewStatusLabel_->setText((planPreviewStale_ ? QStringLiteral("预览已失效。") : QString()) + message);
            planPreviewStatusLabel_->setStyleSheet(QStringLiteral("color: #C2410C;"));
        }
        emit statusHintChanged(message, true);
    };
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end()) return fail(QStringLiteral("请重新选择目标列车。"));
    const auto anchor = logic::TimeParser::parseServiceTime(
        QtSessionBridge::fromQString(anchorTimeEdit_->text().trimmed()));
    if (!anchor.success) {
        return fail(QtSessionBridge::toQString(anchor.errorMessage));
    }
    syncCurrentPlanFromUiParams();
    auto result = generateCurrentSchedule(it->second);
    if (!result.success) return fail(QtSessionBridge::toQString(result.errorMessage));
    auto overrides = isTemplateTrainManualUiEnabled()
        ? logic::DiagramService::expandPreviewWithSyncedChildren(doc, currentTrainId_, result.value)
        : std::vector<logic::SchedulePreviewOverride>{{currentTrainId_, result.value}};
    auto opts = AppSettings::instance().conflictOptions();
    for (const auto& key : AppSettings::instance().ignoredConflictKeys())
        opts.ignoredConflictKeys.insert(QtSessionBridge::fromQString(key));
    const auto diff = logic::ConflictChecker::compareSchedulePreview(doc, overrides, opts);
    previewSource_ = PreviewSource::SchedulePlan;
    planPreviewStale_ = false;
    previewSchedule_ = std::move(result.value);
    applySchedulePreview(overrides, diff, {});
    refreshPlanTableTimesOnly();
}

void SchedulingWorkbench::updatePlanSummary() {
    cancelPlanBtn_->setEnabled(planDirty_ || isPlanPreviewActive());
    if (!bridge_ || currentPlan_.stationRules.empty()) return;
    const auto& trains = bridge_->document().trains;
    const auto it = trains.find(currentTrainId_);
    if (it == trains.end()) return;
    const auto& schedule = previewSchedule_ ? *previewSchedule_ : it->second.schedule;
    std::optional<core::ServiceTime> first, last;
    for (const auto& record : schedule.records) {
        if (record.stopType == core::StopType::None) continue;
        if (!first) first = record.departureTime ? record.departureTime : record.arrivalTime;
        if (record.arrivalTime || record.departureTime)
            last = record.arrivalTime ? record.arrivalTime : record.departureTime;
    }
    QString duration = QStringLiteral("待试算");
    if (first && last && first->isValid() && last->seconds >= first->seconds) {
        const auto mins = (last->seconds - first->seconds + 59) / 60;
        duration = mins < 60 ? QStringLiteral("%1 分").arg(mins)
                             : QStringLiteral("%1 小时 %2 分").arg(mins / 60).arg(mins % 60);
        if (planDirty_ && !previewSchedule_) duration += QStringLiteral("（现行）");
    }
    int stops = 0, passes = 0, synced = 0;
    for (const auto& rule : currentPlan_.stationRules) {
        if (rule.stopType == core::StopType::Stop) ++stops;
        if (rule.stopType == core::StopType::Pass) ++passes;
    }
    if (isTemplateTrainManualUiEnabled()) {
        for (const auto& entry : trains)
            if (entry.second.baseTrainId == currentTrainId_ && entry.second.syncWithBase) ++synced;
    }
    const auto scope = synced ? QStringLiteral("本车 + %1 趟同步派生班次").arg(synced)
                              : QStringLiteral("仅本车");
    auto summary = QStringLiteral("预计总历时 %1 · 停站 %2 / 通过 %3 · 影响范围：%4")
        .arg(duration).arg(stops).arg(passes).arg(scope);
    if (previewSchedule_) summary += QStringLiteral(" · 试算预览");
    if (planDirty_ || previewSchedule_) summary += QStringLiteral(" · 待写入");
    planSummaryLabel_->setText(summary);
}

void SchedulingWorkbench::setPlanDirty(bool dirty) {
    planDirty_ = dirty;
    if (dirty && isPlanPreviewActive() && !planPreviewStale_) {
        planPreviewDebounceTimer_->start();
        planPreviewStatusLabel_->setText(QStringLiteral("正在重新推算…"));
        planPreviewConflictList_->clear();
    }
    updatePlanSummary();
    if (applyPlanBtn_) {
        applyPlanBtn_->setText(planDirty_
                                   ? QStringLiteral("写入时刻表 *")
                                   : QStringLiteral("写入时刻表"));
    }
}

bool SchedulingWorkbench::confirmDiscardOrSavePlan(const QString& actionLabel) {
    if (!planDirty_ || currentTrainId_.empty()) {
        return true;
    }
    const QMessageBox::StandardButton choice = QMessageBox::question(
        this,
        QStringLiteral("未保存的排图修改"),
        QStringLiteral("当前车次的排图方案或停站设置尚未写入时刻表，是否在%1前先生成并写入？")
            .arg(actionLabel),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);
    if (choice == QMessageBox::Save) {
        return applyCurrentSchedulePlan();
    }
    if (choice == QMessageBox::Discard) {
        clearSchedulePreview();
        // 切换车次前会缓存当前方案，先从已保存的时刻表还原，避免切回后恢复已丢弃的草稿。
        planCache_.erase(currentTrainId_);
        loadPlanForTrain(currentTrainId_);
        setPlanDirty(false);
        return true;
    }
    return false;
}

bool SchedulingWorkbench::switchEditingTrain(core::TrainID trainId) {
    if (populating_ || trainId.empty()) return false;
    ScopedBoolGuard guard(populating_);
    if (trainId != currentTrainId_ && !confirmDiscardOrSavePlan(QStringLiteral("切换目标列车"))) {
        schedTrainPicker_->setCurrentTrainId(currentTrainId_, false);
        diagramCanvas_->setSelectedTrainId(currentTrainId_);
        return false;
    }
    selectTrainForScheduling(trainId);
    return true;
}

void SchedulingWorkbench::onSchedTrainChanged(const core::TrainID& tid) {
    if (switchEditingTrain(tid) && !focusSnapshot_) focusCurrentTrain(true);
}

void SchedulingWorkbench::onTemplateOnlyToggled(bool checked) {
    if (populating_ || !bridge_ || currentTrainId_.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end()) {
        return;
    }
    const core::Train& tr = it->second;
    if (tr.isTemplateOnly == checked) {
        return;
    }
    auto cmd = std::make_unique<app::SetTrainTemplateOptionsCommand>(
        tr.id, checked, tr.baseTrainId, tr.syncWithBase, tr.baseTimeOffsetSeconds);
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("更新模板状态失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        syncTemplateControlsFromCurrentTrain();
        return;
    }
    emit statusHintChanged(
        checked ? QStringLiteral("已设为仅作基底模板（不在运行图绘制）")
                : QStringLiteral("已取消仅作模板限制（恢复在运行图绘制）"),
        false);
}

void SchedulingWorkbench::onSyncWithBaseToggled(bool checked) {
    if (populating_ || !bridge_ || currentTrainId_.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end()) {
        return;
    }
    const core::Train& tr = it->second;
    if (!tr.baseTrainId.has_value() || tr.baseTrainId->empty()) {
        syncTemplateControlsFromCurrentTrain();
        return;
    }
    if (tr.syncWithBase == checked) {
        return;
    }
    auto cmd = std::make_unique<app::SetTrainTemplateOptionsCommand>(
        tr.id, tr.isTemplateOnly, tr.baseTrainId, checked, tr.baseTimeOffsetSeconds);
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("更新基底同步失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        syncTemplateControlsFromCurrentTrain();
        return;
    }
    emit statusHintChanged(
        checked ? QStringLiteral("已启用随基底停站变动同步")
                : QStringLiteral("已关闭随基底同步"),
        false);
}

void SchedulingWorkbench::saveTrainProperties() {
    if (!bridge_ || currentTrainId_.empty() || typeEdit_->currentIndex() < 0) return;
    const auto value = [](QLineEdit* edit) { return QtSessionBridge::fromQString(edit->text().trimmed()); };
    cacheCurrentPlan();
    auto result = bridge_->execute(std::make_unique<app::ModifyTrainCommand>(
        currentTrainId_, value(numberEdit_), value(nameEdit_),
        QtSessionBridge::fromQString(typeEdit_->currentData().toString()),
        value(formationEdit_), value(directionEdit_)), false);
    if (!result.success)
        QMessageBox::warning(this, QStringLiteral("保存失败"), QtSessionBridge::toQString(result.errorMessage));
}

void SchedulingWorkbench::refreshTrainDetails() {
    batchPanel_->syncBaseTrain(currentTrainId_);
    typeEdit_->clear();
    const bool valid = bridge_ && bridge_->document().trains.count(currentTrainId_);
    savePropertiesBtn_->setEnabled(valid);
    if (!valid) {
        for (auto* edit : {numberEdit_, nameEdit_, formationEdit_, directionEdit_}) edit->clear();
        return;
    }
    const auto& doc = bridge_->document();
    const auto& train = doc.trains.at(currentTrainId_);
    const auto q = [](const std::string& s) { return QtSessionBridge::toQString(s); };
    numberEdit_->setText(q(train.trainNumber));
    nameEdit_->setText(q(train.trainName));
    formationEdit_->setText(q(train.formation));
    directionEdit_->setText(q(train.directionLabel));
    for (const auto& [id, type] : doc.trainTypes) typeEdit_->addItem(q(type.name), q(id));
    typeEdit_->model()->sort(0);
    typeEdit_->setCurrentIndex(typeEdit_->findData(q(train.trainTypeId)));

}

void SchedulingWorkbench::syncTemplateControlsFromCurrentTrain() {
    refreshTrainDetails();
    if (!templateOnlyCheck_ || !syncWithBaseCheck_) {
        return;
    }
    const bool showTemplateUi = isTemplateTrainManualUiEnabled();
    templateOnlyCheck_->setVisible(showTemplateUi);
    syncWithBaseCheck_->setVisible(showTemplateUi);
    QSignalBlocker b1(templateOnlyCheck_);
    QSignalBlocker b2(syncWithBaseCheck_);

    if (!bridge_ || currentTrainId_.empty()) {
        templateOnlyCheck_->setChecked(false);
        templateOnlyCheck_->setEnabled(false);
        syncWithBaseCheck_->setChecked(false);
        syncWithBaseCheck_->setEnabled(false);
        return;
    }

    const auto& doc = bridge_->document();
    auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end()) {
        templateOnlyCheck_->setChecked(false);
        templateOnlyCheck_->setEnabled(false);
        syncWithBaseCheck_->setChecked(false);
        syncWithBaseCheck_->setEnabled(false);
        return;
    }

    const core::Train& tr = it->second;
    templateOnlyCheck_->setEnabled(true);
    templateOnlyCheck_->setChecked(tr.isTemplateOnly);

    const bool hasBase = tr.baseTrainId.has_value() && !tr.baseTrainId->empty() &&
                         doc.trains.count(*tr.baseTrainId) > 0;
    syncWithBaseCheck_->setEnabled(hasBase);
    syncWithBaseCheck_->setChecked(hasBase && tr.syncWithBase);
    if (hasBase) {
        const QString baseNum = QtSessionBridge::toQString(doc.trains.at(*tr.baseTrainId).trainNumber);
        syncWithBaseCheck_->setToolTip(
            QStringLiteral("基底车次: %1（勾选后随基底停站与时刻变动同步）").arg(baseNum));
    } else {
        syncWithBaseCheck_->setToolTip(
            QStringLiteral("仅关联基底车次的子车次可启用随基底同步"));
    }
}

void SchedulingWorkbench::onPlanParamsChanged() {
    if (populating_) {
        return;
    }
    syncCurrentPlanFromUiParams();
    cacheCurrentPlan();
    setPlanDirty(true);
}

void SchedulingWorkbench::onPlanTableItemChanged(QTableWidgetItem* item) {
    if (populating_ || !item) {
        return;
    }
    const int rowInt = item->row();
    const int colInt = item->column();
    if (rowInt < 0 || static_cast<std::size_t>(rowInt) >= currentPlan_.stationRules.size()) {
        return;
    }
    const auto row = static_cast<std::size_t>(rowInt);
    auto& rule = currentPlan_.stationRules[row];
    const bool isSignalBoxRow =
        (bridge_ != nullptr &&
         bridge_->document().railwayNetwork.getStation(rule.stationId) != nullptr &&
         bridge_->document().railwayNetwork.getStation(rule.stationId)->isSignalBox());

    if (colInt == PlanDwell) {
        if (isSignalBoxRow) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            rule.customDwellSeconds.reset();
            item->setText(QString());
            return;
        }
        const QString txt = item->text().trimmed();
        if (txt.isEmpty()) {
            rule.customDwellSeconds.reset();
        } else {
            bool ok = false;
            const qlonglong val = txt.toLongLong(&ok);
            if (ok && val >= 0) {
                rule.customDwellSeconds = static_cast<int64_t>(val);
            } else {
                ScopedBoolGuard guard(populating_);
                QSignalBlocker b(planTable_);
                item->setText(rule.customDwellSeconds ? QString::number(*rule.customDwellSeconds) : QString());
                emit statusHintChanged(QStringLiteral("定制停站时长必须为非负整数（秒）。"), true);
                return;
            }
        }
    } else if (colInt == PlanRunTime) {
        if (row == 0) {
            return;
        }
        const QString txt = item->text().trimmed();
        if (txt.isEmpty()) {
            rule.overrideRunTimeSeconds.reset();
        } else {
            bool ok = false;
            const qlonglong val = txt.toLongLong(&ok);
            if (ok && val > 0) {
                rule.overrideRunTimeSeconds = static_cast<int64_t>(val);
            } else {
                ScopedBoolGuard guard(populating_);
                QSignalBlocker b(planTable_);
                item->setText(rule.overrideRunTimeSeconds ? QString::number(*rule.overrideRunTimeSeconds) : QString());
                emit statusHintChanged(QStringLiteral("区间时分覆盖必须为正整数（秒）。"), true);
                return;
            }
        }
    } else if (colInt == PlanPlatform) {
        const auto* station = bridge_->document().railwayNetwork.getStation(rule.stationId);
        if (station && station->hasStationYard()) return;
        rule.trackId.reset();
        rule.platform = QtSessionBridge::fromQString(item->text().trimmed());
    } else if (colInt == PlanLock) {
        rule.lockExistingTimes = (item->checkState() == Qt::Checked);
        if (!rule.lockExistingTimes) draftTimes_.erase(rule.occurrenceId);
    } else if ((colInt == PlanArrival || colInt == PlanDeparture) && bridge_ && !currentTrainId_.empty()) {
        if (isSignalBoxRow) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            item->setText(item->data(Qt::UserRole).toString());
            return;
        }
        const auto& doc = bridge_->document();
        auto trIt = doc.trains.find(currentTrainId_);
        if (trIt == doc.trains.end()) {
            return;
        }
        const core::Train& train = trIt->second;
        const std::size_t n = train.route.occurrences.size();
        if (row >= n) {
            return;
        }
        if ((colInt == PlanArrival && row == 0) || (colInt == PlanDeparture && row + 1 == n)) {
            return;
        }

        const QString prevText = item->data(Qt::UserRole).toString();
        const QString txt = item->text().trimmed();
        if (txt.isEmpty()) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            item->setText(prevText);
            return;
        }

        const auto parsed = logic::TimeParser::parseServiceTime(QtSessionBridge::fromQString(txt));
        if (!parsed.success) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            item->setText(prevText);
            emit statusHintChanged(QtSessionBridge::toQString(parsed.errorMessage), true);
            return;
        }

        core::Schedule sched = previewSchedule_ ? *previewSchedule_ : train.schedule;
        if (isPlanPreviewActive()) {
            if (!previewSchedule_ || planPreviewStale_) {
                QSignalBlocker b(planTable_);
                item->setText(prevText);
                emit statusHintChanged(QStringLiteral("请先重新预览再调整时刻。"), true);
                return;
            }
            if (auto draft = draftTimes_.find(rule.occurrenceId); draft != draftTimes_.end())
                sched.records[row] = draft->second;
        }
        if (sched.records.size() != n) {
            sched = logic::TimetableService::initializeSchedule(
                doc, train.route, train.trainTypeId, logic::ScheduleInitMode::Blank,
                sched.id.empty() ? ("sched_" + train.id) : sched.id);
        }

        const core::Duration defaultDwell{
            defaultDwellSpin_ ? defaultDwellSpin_->value()
                              : AppSettings::instance().defaultDwellSeconds()};
        auto quickRes =
            (colInt == PlanArrival)
                ? logic::TimetableService::applyQuickArrivalInput(
                      sched, row, parsed.value, true, defaultDwell, &doc.railwayNetwork)
                : logic::TimetableService::applyQuickDepartureInput(
                      sched, row, parsed.value, true, &doc.railwayNetwork);
        if (!quickRes.success) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            item->setText(prevText);
            emit statusHintChanged(QtSessionBridge::toQString(quickRes.errorMessage), true);
            return;
        }

        sched = std::move(quickRes.value);
        if (isPlanPreviewActive()) {
            draftTimes_[rule.occurrenceId] = sched.records[row];
            rule.lockExistingTimes = true;
            rule.stopType = sched.records[row].stopType;
            QSignalBlocker blocker(planTable_);
            planTable_->item(rowInt, PlanLock)->setCheckState(Qt::Checked);
            setStationStopTypeInPlan(row, rule.stopType, rule.customDwellSeconds);
            return;
        }
        for (std::size_t k = 0; k < sched.records.size() && k < currentPlan_.stationRules.size(); ++k) {
            currentPlan_.stationRules[k].stopType = sched.records[k].stopType;
            ScopedBoolGuard guard(populating_);
            if (auto* combo = qobject_cast<QComboBox*>(planTable_->cellWidget(static_cast<int>(k), PlanStopType))) {
                QSignalBlocker b(combo);
                const int cIdx = combo->findData(static_cast<int>(sched.records[k].stopType));
                if (cIdx >= 0) {
                    combo->setCurrentIndex(cIdx);
                }
            }
        }
        cacheCurrentPlan();

        auto cmd = std::make_unique<app::ModifyScheduleCommand>(
            train.id, std::move(sched),
            colInt == PlanArrival ? "直接编辑到达时刻" : "直接编辑出发时刻");
        const auto execRes = bridge_->execute(std::move(cmd), false);
        if (!execRes.success) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            item->setText(prevText);
            emit statusHintChanged(QtSessionBridge::toQString(execRes.errorMessage), true);
            return;
        }
        previewSchedule_.reset();
        refreshPlanTableTimesOnly();
        applyPlanTableFilter();
        return;
    } else {
        return;
    }

    cacheCurrentPlan();
    setPlanDirty(true);
}

std::optional<core::ScheduleRecord> SchedulingWorkbench::planTrackRecord(std::size_t row) const {
    if (!bridge_ || row >= currentPlan_.stationRules.size()) return {};
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end()) return {};
    const auto& rule = currentPlan_.stationRules[row];
    const auto* st = doc.railwayNetwork.getStation(rule.stationId);
    if (!st || !st->hasStationYard() || rule.stopType == core::StopType::None) return {};
    auto preview = generateCurrentSchedule(it->second);
    core::ScheduleRecord rec;
    if (preview.success && row < preview.value.records.size()) rec = preview.value.records[row];
    rec.stationId = rule.stationId;
    rec.occurrenceId = rule.occurrenceId;
    rec.stopType = rule.stopType;
    rec.trackId = rule.trackId;
    rec.platform = rule.platform;
    return rec;
}

std::vector<logic::ReachableTrackOption> SchedulingWorkbench::availablePlanTracksForRow(std::size_t row) const {
    auto rec = planTrackRecord(row);
    if (!rec) return {};
    return TrackPickerDialog::available(bridge_->document(), currentTrainId_, *rec);
}

bool SchedulingWorkbench::selectPlanTrackForRow(std::size_t row, std::optional<core::StationTrackID> id) {
    auto rec = planTrackRecord(row);
    if (!rec || !TrackPickerDialog::assign(bridge_->document(), currentTrainId_, *rec, id)) return false;
    auto& rule = currentPlan_.stationRules[row];
    rule.trackId = rec->trackId;
    rule.platform = rec->platform;
    cacheCurrentPlan();
    setPlanDirty(true);
    populatePlanTable();
    return true;
}

void SchedulingWorkbench::pickPlanTrack(int row, int col) {
    if (col != PlanPlatform || row < 0) return;
    auto rec = planTrackRecord(row);
    if (rec && TrackPickerDialog::pick(bridge_->document(), currentTrainId_, *rec, this))
        selectPlanTrackForRow(row, rec->trackId);
}

void SchedulingWorkbench::onPlanTableContextMenu(const QPoint& pos) {
    if (!planTable_) {
        return;
    }
    const QModelIndex idx = planTable_->indexAt(pos);
    if (!idx.isValid()) {
        return;
    }
    const int rowInt = idx.row();
    const std::size_t n = currentPlan_.stationRules.size();
    if (idx.column() == PlanPlatform && bridge_ && static_cast<std::size_t>(rowInt) < n) {
        const auto& rule = currentPlan_.stationRules[rowInt];
        const auto* station = bridge_->document().railwayNetwork.getStation(rule.stationId);
        if (station && station->hasStationYard() && rule.stopType != core::StopType::None) {
            QMenu menu(planTable_);
            auto* action = menu.addAction(QStringLiteral("选择可达股道..."));
            if (menu.exec(planTable_->viewport()->mapToGlobal(pos)) == action) pickPlanTrack(rowInt, PlanPlatform);
            return;
        }
    }
    if (rowInt <= 0 || static_cast<std::size_t>(rowInt) + 1 >= n) {
        return;
    }

    const auto row = static_cast<std::size_t>(rowInt);
    const core::StopType curType = currentPlan_.stationRules[row].stopType;
    const QString stName = stationDisplayName(currentPlan_.stationRules[row].stationId);
    const bool isSignalBoxRow =
        (bridge_ != nullptr &&
         bridge_->document().railwayNetwork.getStation(currentPlan_.stationRules[row].stationId) != nullptr &&
         bridge_->document().railwayNetwork.getStation(currentPlan_.stationRules[row].stationId)->isSignalBox());

    QMenu menu(planTable_);
    if (isSignalBoxRow) {
        if (curType != core::StopType::Pass) {
            QAction* toPassAct = menu.addAction(
                QStringLiteral("设为通过 (Pass) — %1").arg(stName));
            connect(toPassAct, &QAction::triggered, this, [this, row]() {
                setStationStopTypeInPlan(row, core::StopType::Pass, std::nullopt);
                applyPlanTableFilter();
            });
        }
        if (curType != core::StopType::None) {
            QAction* toNoneAct = menu.addAction(QStringLiteral("设为无 (None)"));
            connect(toNoneAct, &QAction::triggered, this, [this, row]() {
                setStationStopTypeInPlan(row, core::StopType::None, std::nullopt);
                applyPlanTableFilter();
            });
        }
    } else if (curType == core::StopType::Stop) {
        QAction* toPassAct = menu.addAction(
            QStringLiteral("设为通过 (Pass) — %1").arg(stName));
        connect(toPassAct, &QAction::triggered, this, [this, row]() {
            setStationStopTypeInPlan(row, core::StopType::Pass,
                                     currentPlan_.stationRules[row].customDwellSeconds);
            applyPlanTableFilter();
        });
        QAction* toNoneAct = menu.addAction(QStringLiteral("设为无 (None)"));
        connect(toNoneAct, &QAction::triggered, this, [this, row]() {
            setStationStopTypeInPlan(row, core::StopType::None, std::nullopt);
            applyPlanTableFilter();
        });
    } else {
        QAction* toStopAct = menu.addAction(
            QStringLiteral("设为停车 (Stop) — %1").arg(stName));
        connect(toStopAct, &QAction::triggered, this, [this, row]() {
            setStationStopTypeInPlan(row, core::StopType::Stop,
                                     currentPlan_.stationRules[row].customDwellSeconds);
            applyPlanTableFilter();
        });
        if (curType == core::StopType::None) {
            QAction* toPassAct = menu.addAction(QStringLiteral("设为通过 (Pass)"));
            connect(toPassAct, &QAction::triggered, this, [this, row]() {
                setStationStopTypeInPlan(row, core::StopType::Pass, std::nullopt);
                applyPlanTableFilter();
            });
        } else {
            QAction* toNoneAct = menu.addAction(QStringLiteral("设为无 (None)"));
            connect(toNoneAct, &QAction::triggered, this, [this, row]() {
                setStationStopTypeInPlan(row, core::StopType::None, std::nullopt);
                applyPlanTableFilter();
            });
        }
    }

    menu.exec(planTable_->viewport()->mapToGlobal(pos));
}

void SchedulingWorkbench::onApplyStopPreset(int presetMode) {
    if (!bridge_ || currentPlan_.stationRules.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    int minLv = minLevelSpin_->value();
    if (presetMode == 1) {
        auto trIt = doc.trains.find(currentTrainId_);
        if (trIt != doc.trains.end()) {
            auto ttIt = doc.trainTypes.find(trIt->second.trainTypeId);
            if (ttIt != doc.trainTypes.end()) {
                minLv = ttIt->second.defaultStopLevel;
            }
        }
    }

    logic::DiagramService::applyStopPresetToPlan(doc, currentPlan_, presetMode, minLv);
    cacheCurrentPlan();
    setPlanDirty(true);
    populatePlanTable();
}

void SchedulingWorkbench::repopulateSchedTrainCombo() {
    if (!bridge_ || !schedTrainPicker_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    const auto& doc = bridge_->document();

    if (!currentTrainId_.empty() && doc.trains.count(currentTrainId_) == 0) {
        if (isPlanPreviewActive()) {
            // 删除目标后等待用户显式换车或取消，防止写到自动选中的下一车。
            schedTrainPicker_->refresh();
            schedTrainPicker_->setCurrentTrainId({}, false);
            return;
        }
        currentTrainId_.clear();
        setPlanDirty(false);
    }
    if (currentTrainId_.empty() && !doc.trains.empty()) {
        std::vector<const core::Train*> trains;
        trains.reserve(doc.trains.size());
        for (const auto& [tid, tr] : doc.trains) {
            (void)tid;
            trains.push_back(&tr);
        }
        auto firstIt = std::min_element(
            trains.begin(), trains.end(), [](const core::Train* a, const core::Train* b) {
                if (a->trainNumber != b->trainNumber) return a->trainNumber < b->trainNumber;
                return a->id < b->id;
            });
        currentTrainId_ = (*firstIt)->id;
    }
    schedTrainPicker_->refresh();
    schedTrainPicker_->setCurrentTrainId(currentTrainId_, false);
}

// 已保存的计划跟随外部编辑和撤销，未提交的草稿保留自己的选择。
static bool syncSavedTracks(logic::TrainSchedulePlan& plan, const core::Schedule& schedule) {
    bool changed = false;
    for (std::size_t i = 0; i < plan.stationRules.size() && i < schedule.records.size(); ++i) {
        auto& rule = plan.stationRules[i];
        const auto& rec = schedule.records[i];
        if (rule.occurrenceId != rec.occurrenceId || rule.stationId != rec.stationId) continue;
        if (rule.trackId == rec.trackId && rule.platform == rec.platform) continue;
        rule.trackId = rec.trackId;
        rule.platform = rec.platform;
        changed = true;
    }
    return changed;
}

void SchedulingWorkbench::loadPlanForTrain(const core::TrainID& trainId) {
    if (!isPlanPreviewActive()) previewSchedule_.reset();
    cancelPlanBtn_->setEnabled(planDirty_ || isPlanPreviewActive());
    if (!bridge_ || trainId.empty()) {
        setPlanDirty(false);
        currentPlan_ = logic::TrainSchedulePlan{};
        syncTemplateControlsFromCurrentTrain();
        syncPlanUiFromCurrentPlan();
        populatePlanTable();
        return;
    }

    const auto& doc = bridge_->document();
    auto trIt = doc.trains.find(trainId);
    if (trIt == doc.trains.end()) {
        currentPlan_ = logic::TrainSchedulePlan{};
        syncTemplateControlsFromCurrentTrain();
        syncPlanUiFromCurrentPlan();
        populatePlanTable();
        return;
    }

    syncTemplateControlsFromCurrentTrain();
    const core::Train& train = trIt->second;
    auto cacheIt = planCache_.find(trainId);
    if (cacheIt != planCache_.end()) {
        const auto& cached = cacheIt->second;
        bool routeMatches = (cached.stationRules.size() == train.route.occurrences.size());
        if (routeMatches) {
            for (std::size_t i = 0; i < cached.stationRules.size(); ++i) {
                if (cached.stationRules[i].occurrenceId != train.route.occurrences[i].occurrenceId ||
                    cached.stationRules[i].stationId != train.route.occurrences[i].stationId) {
                    routeMatches = false;
                    break;
                }
            }
        }
        if (routeMatches) {
            currentPlan_ = cached;
            if (!planDirty_ && syncSavedTracks(currentPlan_, train.schedule)) cacheCurrentPlan();
            syncPlanUiFromCurrentPlan();
            populatePlanTable();
            return;
        }
    }

    draftTimes_.clear();
    currentPlan_ = logic::DiagramService::buildDefaultSchedulePlan(doc, train);
    cacheCurrentPlan();
    setPlanDirty(false);
    syncPlanUiFromCurrentPlan();
    populatePlanTable();
}

void SchedulingWorkbench::syncPlanUiFromCurrentPlan() {
    ScopedBoolGuard guard(populating_);

    {
        QSignalBlocker b(anchorModeCombo_);
        const int idx = anchorModeCombo_->findData(currentPlan_.anchorByArrival);
        if (idx >= 0) {
            anchorModeCombo_->setCurrentIndex(idx);
        }
    }
    {
        QSignalBlocker b(anchorTimeEdit_);
        anchorTimeEdit_->setText(formatCompactTime(currentPlan_.anchorTime));
    }
    {
        QSignalBlocker b(defaultDwellSpin_);
        defaultDwellSpin_->setValue(static_cast<int>(currentPlan_.defaultDwellSeconds));
    }
    {
        QSignalBlocker b(penaltySpin_);
        penaltySpin_->setValue(static_cast<int>(currentPlan_.stopAccelDecelPenaltySeconds));
    }
    {
        QSignalBlocker b(fallbackRunSpin_);
        fallbackRunSpin_->setValue(static_cast<int>(currentPlan_.fallbackSectionRunSeconds));
    }
    {
        QSignalBlocker b(factorOverrideSpin_);
        factorOverrideSpin_->setValue(currentPlan_.runTimeFactorOverride);
    }
    {
        QSignalBlocker b(roundingCombo_);
        const int idx = roundingCombo_->findData(static_cast<int>(currentPlan_.roundingSeconds));
        if (idx >= 0) {
            roundingCombo_->setCurrentIndex(idx);
        }
    }
}

void SchedulingWorkbench::syncCurrentPlanFromUiParams() {
    currentPlan_.anchorByArrival = anchorModeCombo_->currentData().toBool();
    const auto parsed = logic::TimeParser::parseServiceTime(
        QtSessionBridge::fromQString(anchorTimeEdit_->text().trimmed()));
    if (parsed.success) {
        currentPlan_.anchorTime = parsed.value;
    }
    currentPlan_.defaultDwellSeconds = defaultDwellSpin_->value();
    currentPlan_.stopAccelDecelPenaltySeconds = penaltySpin_->value();
    currentPlan_.fallbackSectionRunSeconds = fallbackRunSpin_->value();
    currentPlan_.runTimeFactorOverride = factorOverrideSpin_->value();
    currentPlan_.roundingSeconds = roundingCombo_->currentData().toInt();
}

bool SchedulingWorkbench::switchCurrentTrainHopSection(std::size_t hopIndex,
                                                       const core::SectionID& targetSectionId) {
    if (!bridge_ || currentTrainId_.empty()) return false;
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(currentTrainId_);
    const auto* target = doc.railwayNetwork.getSection(targetSectionId);
    if (it == doc.trains.end() || !target) return false;
    const auto& route = it->second.route;
    if (hopIndex >= route.sectionIds.size() || hopIndex + 1 >= route.occurrences.size() ||
        hopIndex >= route.directions.size() || route.sectionIds[hopIndex] == targetSectionId) {
        return false;
    }
    const auto direction = trainHopDirection(doc.railwayNetwork, route, hopIndex, *target);
    if (!direction) return false;

    auto updated = route;
    updated.sectionIds[hopIndex] = targetSectionId;
    updated.directions[hopIndex] = *direction;
    // 站序与过站 ID 完全不变，启用时刻对齐以保留原记录，禁止与前一条命令合并。
    auto command = std::make_unique<app::SetTrainRouteCommand>(
        currentTrainId_, std::move(updated), true, "切换列车区间线网");
    return bridge_->execute(std::move(command), false).success;
}

void SchedulingWorkbench::populatePlanNetCell(int row, const core::Train* train) {
    const auto& net = bridge_->document().railwayNetwork;
    const auto i = static_cast<std::size_t>(row);
    const core::Section* current = nullptr;
    if (train && i > 0 && i <= train->route.sectionIds.size() && i < train->route.occurrences.size()) {
        current = net.getSection(train->route.sectionIds[i - 1]);
    }
    auto netName = [&net](const core::Section& sec) {
        const auto* sn = net.getSectionNet(sec.sectionNetId);
        return QtSessionBridge::toQString(sn && !sn->name.empty() ? sn->name : sec.sectionNetId);
    };
    std::vector<const core::Section*> options;
    if (current) {
        const auto& route = train->route;
        options.push_back(current);
        for (const auto* sec : net.getSectionsBetween(route.occurrences[i - 1].stationId,
                                                      route.occurrences[i].stationId)) {
            if (sec->id != current->id && trainHopDirection(net, route, i - 1, *sec)) {
                options.push_back(sec);
            }
        }
    }
    if (options.size() < 2) {
        auto* item = new QTableWidgetItem(current ? netName(*current) : QStringLiteral("—"));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        item->setTextAlignment(Qt::AlignCenter);
        if (current) {
            item->setToolTip(formatSectionLabel(net, current->id));
            if (current->sectionNetId != core::RailwayNetwork::kDefaultNetId) {
                QColor tint = deterministicNetColor(current->sectionNetId);
                tint.setAlpha(32);
                item->setBackground(tint);
            }
        }
        planTable_->setItem(row, PlanNet, item);
        return;
    }

    std::sort(options.begin(), options.end(), [](const auto* a, const auto* b) {
        const bool aDefault = a->sectionNetId == core::RailwayNetwork::kDefaultNetId;
        const bool bDefault = b->sectionNetId == core::RailwayNetwork::kDefaultNetId;
        if (aDefault != bDefault) return aDefault;
        return std::tie(a->sectionNetId, a->id) < std::tie(b->sectionNetId, b->id);
    });
    auto* combo = new QComboBox(planTable_);
    combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    combo->setToolTip(formatSectionLabel(net, current->id));
    for (const auto* sec : options) {
        QString label = netName(*sec);
        if (std::any_of(options.begin(), options.end(), [sec](const auto* other) {
                return sec != other && other->sectionNetId == sec->sectionNetId;
            })) {
            label += QStringLiteral(" · ") + formatSectionLabel(net, sec->id, false);
        }
        combo->addItem(makeColorSwatchIcon(deterministicNetColor(sec->sectionNetId)),
                       label, QtSessionBridge::toQString(sec->id));
        combo->setItemData(combo->count() - 1, formatSectionLabel(net, sec->id), Qt::ToolTipRole);
    }
    const int selected = combo->findData(QtSessionBridge::toQString(current->id));
    combo->setCurrentIndex(selected);
    planTable_->setCellWidget(row, PlanNet, combo);
    connect(combo, &QComboBox::currentIndexChanged, this, [this, combo, row, selected](int index) {
        if (populating_ || index < 0 || planTable_->cellWidget(row, PlanNet) != combo) return;
        const auto id = QtSessionBridge::fromQString(combo->itemData(index).toString());
        if (!switchCurrentTrainHopSection(static_cast<std::size_t>(row - 1), id)) {
            QSignalBlocker blocker(combo);
            combo->setCurrentIndex(selected);
        }
    });
}

void SchedulingWorkbench::populatePlanTable() {
    ScopedBoolGuard guard(populating_);
    QSignalBlocker bTable(planTable_);

    const std::size_t n = currentPlan_.stationRules.size();
    planTable_->horizontalHeaderItem(PlanPlatform)->setText(QStringLiteral("股道/站台"));
    connect(planTable_, &QTableWidget::cellDoubleClicked, this, &SchedulingWorkbench::pickPlanTrack,
            Qt::UniqueConnection);
    planTable_->clearContents();
    planTable_->setRowCount(static_cast<int>(n));

    if (!bridge_ || currentTrainId_.empty() || n == 0) {
        planSummaryLabel_->setText(
            currentTrainId_.empty()
                ? QStringLiteral("请选择一趟列车开始排图。")
                : QStringLiteral("当前列车尚未配置运行路径（需先通过“路径构路”或“配置路径”添加站序）。"));
        return;
    }

    const auto& doc = bridge_->document();
    const auto trIt = doc.trains.find(currentTrainId_);
    const core::Train* trainPtr = (trIt != doc.trains.end()) ? &trIt->second : nullptr;

    for (std::size_t i = 0; i < n; ++i) {
        const auto& rule = currentPlan_.stationRules[i];
        const int r = static_cast<int>(i);

        // Col 0: 序
        auto* seqItem = new QTableWidgetItem(QString::number(i + 1));
        seqItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        seqItem->setTextAlignment(Qt::AlignCenter);
        planTable_->setItem(r, PlanSequence, seqItem);

        // Col 1: 车站（同时显式标出车站等级或信号场）
        const core::Station* st = doc.railwayNetwork.getStation(rule.stationId);
        const bool isSb = (st != nullptr && st->isSignalBox());
        const QString stName = st ? QtSessionBridge::toQString(st->name)
                                  : QtSessionBridge::toQString(rule.stationId);
        QString stDisplay = stName;
        if (st && st->isDepot()) stDisplay = tr("[库] %1").arg(stName);
        else if (isSb) {
            stDisplay = QStringLiteral("[信] %1  [信号场]").arg(stName);
        } else if (st) {
            const QString levelName = QtSessionBridge::toQString(
                doc.railwayNetwork.stationLevelConfig().getName(st->level));
            stDisplay = QStringLiteral("%1  [L%2 %3]").arg(stName).arg(st->level).arg(levelName);
        }
        auto* stItem = new QTableWidgetItem(stDisplay);
        stItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        if (isSb) {
            stItem->setBackground(QColor(QStringLiteral("#F0FDFA")));
            stItem->setForeground(QColor(QStringLiteral("#0F766E")));
            stItem->setToolTip(QStringLiteral("[信] %1 (独立信号场 · 禁止停站)").arg(stName));
        } else if (st) {
            stItem->setToolTip(QStringLiteral("%1 (等级 L%2 %3)")
                                   .arg(stName)
                                   .arg(st->level)
                                   .arg(QtSessionBridge::toQString(
                                       doc.railwayNetwork.stationLevelConfig().getName(st->level))));
        }
        planTable_->setItem(r, PlanStation, stItem);

        // Col 2: 停站类型
        auto* stopCombo = new QComboBox(planTable_);
        if (!isSb) {
            stopCombo->addItem(QStringLiteral("停车"), static_cast<int>(core::StopType::Stop));
        }
        stopCombo->addItem(QStringLiteral("通过"), static_cast<int>(core::StopType::Pass));
        stopCombo->addItem(QStringLiteral("无"), static_cast<int>(core::StopType::None));
        int stopIdx = stopCombo->findData(static_cast<int>(rule.stopType));
        if (stopIdx < 0 && isSb) {
            stopIdx = stopCombo->findData(static_cast<int>(core::StopType::Pass));
        }
        if (stopIdx >= 0) {
            stopCombo->setCurrentIndex(stopIdx);
        }
        connect(stopCombo, qOverload<int>(&QComboBox::currentIndexChanged),
                this, [this, i, stopCombo](int) {
                    if (populating_ || i >= currentPlan_.stationRules.size()) {
                        return;
                    }
                    currentPlan_.stationRules[i].stopType =
                        static_cast<core::StopType>(stopCombo->currentData().toInt());
                    cacheCurrentPlan();
                    setPlanDirty(true);
                    applyPlanTableFilter();
                });
        planTable_->setCellWidget(r, PlanStopType, stopCombo);

        // Col 3: 定制停站(s)
        auto* dwellItem = new QTableWidgetItem(
            (!isSb && rule.customDwellSeconds.has_value())
                ? QString::number(*rule.customDwellSeconds)
                : QString());
        dwellItem->setTextAlignment(Qt::AlignCenter);
        if (isSb || i == 0 || i + 1 == n) {
            dwellItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            dwellItem->setToolTip(isSb ? QStringLiteral("信号场不可停站")
                                       : QStringLiteral("首末站无中间停站时长"));
        } else {
            dwellItem->setToolTip(QStringLiteral("留空使用默认停站时长 (%1s)")
                                      .arg(currentPlan_.defaultDwellSeconds));
        }
        planTable_->setItem(r, PlanDwell, dwellItem);

        // Col 4: 区间时分(s)
        auto* runItem = new QTableWidgetItem(
            (i > 0 && rule.overrideRunTimeSeconds.has_value())
                ? QString::number(*rule.overrideRunTimeSeconds)
                : QString());
        runItem->setTextAlignment(Qt::AlignCenter);
        if (i == 0) {
            runItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            runItem->setToolTip(QStringLiteral("始发站无前序区间"));
        } else {
            QString hint = QStringLiteral("留空自动按区间基准时分 × 系数 + 起停附加计算");
            if (trainPtr && i - 1 < trainPtr->route.sectionIds.size()) {
                const core::Section* sec = doc.railwayNetwork.getSection(trainPtr->route.sectionIds[i - 1]);
                if (sec && sec->baseRunTime.has_value()) {
                    hint = QStringLiteral("上一站->本站基准运行时间: %1s（留空自动计算）")
                               .arg(sec->baseRunTime->seconds);
                }
            }
            runItem->setToolTip(hint);
        }
        planTable_->setItem(r, PlanRunTime, runItem);

        // Col 5: 从上一站进入本站的线网
        populatePlanNetCell(r, trainPtr);

        // Col 6: 站台
        auto* platItem = new QTableWidgetItem;
        core::ScheduleRecord display;
        display.stopType = rule.stopType;
        display.trackId = rule.trackId;
        display.platform = rule.platform;
        TrackPickerDialog::formatItem(platItem, st, display);
        platItem->setTextAlignment(Qt::AlignCenter);
        planTable_->setItem(r, PlanPlatform, platItem);

        // Col 7: 锁定
        auto* lockItem = new QTableWidgetItem();
        lockItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        lockItem->setCheckState(rule.lockExistingTimes ? Qt::Checked : Qt::Unchecked);
        lockItem->setToolTip(QStringLiteral("勾选时保留该站已有时刻，不随重算覆盖"));
        planTable_->setItem(r, PlanLock, lockItem);

        // Col 8 & 9: 到达 / 出发时刻（支持在非首站通过/无停站行直接填写到达时刻自动转为 Stop）
        const core::ScheduleRecord* recPtr =
            (trainPtr && i < trainPtr->schedule.records.size()) ? &trainPtr->schedule.records[i] : nullptr;

        const QString arrStr = (!isSb && recPtr) ? formatCompactTime(recPtr->arrivalTime) : QString();
        auto* arrItem = new QTableWidgetItem((isSb || i == 0) ? QStringLiteral("—") : arrStr);
        arrItem->setTextAlignment(Qt::AlignCenter);
        arrItem->setData(Qt::UserRole, (isSb || i == 0) ? QStringLiteral("—") : arrStr);
        if (isSb || i == 0) {
            arrItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            arrItem->setToolTip(isSb ? QStringLiteral("信号场不可停站")
                                     : QStringLiteral("始发站无到达时刻"));
        } else {
            arrItem->setToolTip(QStringLiteral("可直接输入到达时刻（若原为通过/无，将自动转为停车）"));
        }
        planTable_->setItem(r, PlanArrival, arrItem);

        const QString depStr = recPtr ? formatCompactTime(recPtr->departureTime) : QString();
        auto* depItem = new QTableWidgetItem((isSb || i + 1 == n) ? QStringLiteral("—") : depStr);
        depItem->setTextAlignment(Qt::AlignCenter);
        depItem->setData(Qt::UserRole, (isSb || i + 1 == n) ? QStringLiteral("—") : depStr);
        if (isSb || i + 1 == n) {
            depItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            depItem->setToolTip(isSb ? QStringLiteral("信号场不可停站")
                                     : QStringLiteral("终到站无出发时刻"));
        } else {
            depItem->setToolTip(QStringLiteral("可直接输入出发/通过时刻"));
        }
        planTable_->setItem(r, PlanDeparture, depItem);
    }

    if (previewSchedule_) refreshPlanTableTimesOnly();
    else updatePlanSummary();
    applyPlanTableFilter();
}

void SchedulingWorkbench::refreshPlanTableTimesOnly() {
    if (!bridge_ || !planTable_ || currentTrainId_.empty()) {
        return;
    }
    const auto& trains = bridge_->document().trains;
    auto trIt = trains.find(currentTrainId_);
    if (trIt == trains.end()) {
        return;
    }
    const core::Train& train = trIt->second;
    if (!previewSchedule_ && !planDirty_ && syncSavedTracks(currentPlan_, train.schedule)) {
        cacheCurrentPlan();
        populatePlanTable();
        return;
    }
    const std::size_t n = currentPlan_.stationRules.size();

    ScopedBoolGuard guard(populating_);
    QSignalBlocker bTable(planTable_);
    for (std::size_t i = 0; i < n && i < static_cast<std::size_t>(planTable_->rowCount()); ++i) {
        const int r = static_cast<int>(i);
        const auto& records = previewSchedule_ ? previewSchedule_->records : train.schedule.records;
        for (const auto col : {PlanArrival, PlanDeparture}) {
            auto* item = planTable_->item(r, col);
            if (!item || !item->flags().testFlag(Qt::ItemIsEditable)) continue;
            const auto value = i >= records.size() ? QString()
                : formatCompactTime(col == PlanArrival ? records[i].arrivalTime : records[i].departureTime);
            item->setText(value);
            item->setData(Qt::UserRole, value);
            item->setBackground(previewSchedule_ ? QBrush(QColor("#DBEAFE")) : QBrush());
        }
    }
    updatePlanSummary();
}

void SchedulingWorkbench::filterPlanStations(const QString& keyword, int stopFilterIndex) {
    if (planStationSearchEdit_) {
        QSignalBlocker b(planStationSearchEdit_);
        planStationSearchEdit_->setText(keyword);
    }
    if (planStopFilterCombo_ && stopFilterIndex >= 0 &&
        stopFilterIndex < planStopFilterCombo_->count()) {
        QSignalBlocker b(planStopFilterCombo_);
        planStopFilterCombo_->setCurrentIndex(stopFilterIndex);
    }
    applyPlanTableFilter();
}

int SchedulingWorkbench::visiblePlanRowCount() const {
    if (!planTable_) {
        return 0;
    }
    int visible = 0;
    for (int r = 0; r < planTable_->rowCount(); ++r) {
        if (!planTable_->isRowHidden(r)) {
            ++visible;
        }
    }
    return visible;
}

void SchedulingWorkbench::applyPlanTableFilter() {
    if (!planTable_ || !bridge_) {
        return;
    }
    const QString keyword =
        planStationSearchEdit_ ? planStationSearchEdit_->text().trimmed().toLower() : QString();
    const int filterMode = planStopFilterCombo_ ? planStopFilterCombo_->currentData().toInt() : 0;
    const auto& net = bridge_->document().railwayNetwork;

    for (int r = 0; r < planTable_->rowCount(); ++r) {
        bool show = true;
        const std::size_t idx = static_cast<std::size_t>(r);
        if (idx < currentPlan_.stationRules.size()) {
            const auto& rule = currentPlan_.stationRules[idx];
            const core::Station* st = net.getStation(rule.stationId);

            if (filterMode == 1 && rule.stopType != core::StopType::Stop) {
                show = false;
            } else if (filterMode == 2 && rule.stopType != core::StopType::Pass) {
                show = false;
            } else if (filterMode == 3 && rule.stopType != core::StopType::None) {
                show = false;
            } else if (filterMode == 4 && (!st || st->level < 3)) {
                show = false;
            }

            if (show && !keyword.isEmpty()) {
                const QString hay =
                    st ? formatStationSearchLabel(*st, &net.stationLevelConfig()).toLower()
                       : QtSessionBridge::toQString(rule.stationId).toLower();
                if (!hay.contains(keyword)) {
                    show = false;
                }
            }
        }
        planTable_->setRowHidden(r, !show);
    }
}

void SchedulingWorkbench::cacheCurrentPlan() {
    if (!currentTrainId_.empty()) {
        planCache_[currentTrainId_] = currentPlan_;
    }
}

}  // namespace topodia::gui
