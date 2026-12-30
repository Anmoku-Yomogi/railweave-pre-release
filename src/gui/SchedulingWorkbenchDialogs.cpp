#include "gui/SchedulingWorkbench.h"

#include "app/Commands.h"
#include "app/TrainCommands.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/GlobalConflictPanel.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/RoutePanel.h"
#include "gui/StationSearchUtils.h"
#include "gui/TrainPanels.h"
#include "logic/RouteService.h"
#include "logic/TimetableService.h"

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <algorithm>
#include <memory>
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

std::optional<core::ServiceTime> findTrainLastTimedPoint(const core::Train& train) {
    for (auto it = train.schedule.records.rbegin(); it != train.schedule.records.rend(); ++it) {
        if (it->stopType == core::StopType::None) {
            continue;
        }
        if (it->arrivalTime.has_value()) {
            return it->arrivalTime;
        }
        if (it->departureTime.has_value()) {
            return it->departureTime;
        }
    }
    return std::nullopt;
}

}  // namespace

core::TrainID SchedulingWorkbench::duplicateTrain(const core::TrainID& srcId,
                                                   const std::string& newNumber,
                                                   int64_t shiftSeconds,
                                                   bool copySchedule) {
    if (!bridge_ || srcId.empty()) {
        return {};
    }
    const auto& doc = bridge_->document();
    auto srcIt = doc.trains.find(srcId);
    if (srcIt == doc.trains.end()) {
        emit statusHintChanged(QStringLiteral("未找到要复制的源列车。"), true);
        return {};
    }

    const core::TrainID newId = bridge_->session().generateId("tr");
    auto dupRes = app::buildDuplicatedTrain(
        srcIt->second, newId, newNumber, copySchedule ? shiftSeconds : 0);
    if (!dupRes.success) {
        emit statusHintChanged(QtSessionBridge::toQString(dupRes.errorMessage), true);
        QMessageBox::warning(this, QStringLiteral("复制车次失败"),
                             QtSessionBridge::toQString(dupRes.errorMessage));
        return {};
    }

    core::Train newTrain = std::move(dupRes.value);
    if (!copySchedule) {
        const core::ScheduleID schedId = "sched_" + newTrain.id;
        if (newTrain.route.occurrences.size() >= 2) {
            newTrain.schedule = logic::TimetableService::initializeSchedule(
                doc, newTrain.route, newTrain.trainTypeId,
                logic::ScheduleInitMode::Blank, schedId);
        } else {
            newTrain.schedule = core::Schedule{};
            newTrain.schedule.id = schedId;
        }
    }

    newTrain.isTemplateOnly = false;
    newTrain.baseTrainId.reset();
    newTrain.syncWithBase = false;
    newTrain.baseTimeOffsetSeconds = 0;
    newTrain.nimbySource.reset();
    auto cmd = std::make_unique<app::CreateTrainCommand>(std::move(newTrain));
    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        QMessageBox::warning(this, QStringLiteral("复制车次失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return {};
    }

    selectTrainForScheduling(newId);
    emit statusHintChanged(
        QStringLiteral("已复制生成车次 %1").arg(QtSessionBridge::toQString(newNumber)),
        false);
    return newId;
}

void SchedulingWorkbench::onExportPng() {
    const QString path = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("导出运行图 PNG"),
        QStringLiteral("train_diagram.png"),
        GuiFileFilters::kPngImage());
    if (path.isEmpty()) {
        return;
    }
    const QImage img = diagramCanvas_->renderToImage(1800, 1000);
    if (img.isNull() || !img.save(path, "PNG")) {
        emit statusHintChanged(QStringLiteral("导出运行图 PNG 失败。"), true);
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法保存 PNG 图片文件。"));
        return;
    }
    emit statusHintChanged(QStringLiteral("已导出运行图至: %1").arg(path), false);
}

core::DiagramConfig SchedulingWorkbench::buildDiagramConfigSnapshot(const core::DiagramID& id,
                                                                      const std::string& name) const {
    core::DiagramConfig cfg;
    cfg.id = id;
    cfg.name = name;
    if (hasValidAxis_) {
        cfg.diagramRoute.occurrences = currentAxis_.occurrences;
        cfg.diagramRoute.sectionIds = currentAxis_.sectionIds;
    }
    if (diagramCanvas_) {
        cfg.timeStart = diagramCanvas_->timeStart();
        cfg.timeEnd = diagramCanvas_->timeEnd();
        cfg.viewState.zoomX = diagramCanvas_->zoomX();
        cfg.viewState.zoomY = diagramCanvas_->zoomY();
        cfg.viewState.scrollX = diagramCanvas_->horizontalScrollOffset();
        cfg.viewState.scrollY = diagramCanvas_->verticalScrollOffset();
    }
    return cfg;
}

void SchedulingWorkbench::repopulateDiagramConfigCombo() {
    if (!bridge_ || !diagramConfigCombo_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    const auto& doc = bridge_->document();
    {
        QSignalBlocker b(diagramConfigCombo_);
        diagramConfigCombo_->clear();
        diagramConfigCombo_->addItem(QStringLiteral("<未选择已保存视图>"), QString());

        std::vector<const core::DiagramConfig*> configs;
        configs.reserve(doc.diagramConfigs.size());
        for (const auto& [did, dc] : doc.diagramConfigs) {
            (void)did;
            configs.push_back(&dc);
        }
        std::sort(configs.begin(), configs.end(),
                  [](const core::DiagramConfig* a, const core::DiagramConfig* b) {
                      if (a->name != b->name) {
                          return a->name < b->name;
                      }
                      return a->id < b->id;
                  });
        for (const core::DiagramConfig* dc : configs) {
            diagramConfigCombo_->addItem(QtSessionBridge::toQString(dc->name),
                                         QtSessionBridge::toQString(dc->id));
        }

        if (!currentDiagramConfigId_.empty()) {
            const int idx = diagramConfigCombo_->findData(
                QtSessionBridge::toQString(currentDiagramConfigId_));
            if (idx >= 0) {
                diagramConfigCombo_->setCurrentIndex(idx);
            } else {
                currentDiagramConfigId_.clear();
                diagramConfigCombo_->setCurrentIndex(0);
            }
        } else {
            diagramConfigCombo_->setCurrentIndex(0);
        }
    }

    const bool hasActive = !currentDiagramConfigId_.empty() &&
                           doc.diagramConfigs.count(currentDiagramConfigId_) > 0;
    if (renameDiagramConfigBtn_) {
        renameDiagramConfigBtn_->setEnabled(hasActive);
    }
    if (deleteDiagramConfigBtn_) {
        deleteDiagramConfigBtn_->setEnabled(hasActive);
    }
}

void SchedulingWorkbench::clearActiveDiagramConfigSelection(bool keepFocus) {
    if (!keepFocus) leaveTrainFocus(false);
    initialAxisPending_ = false;
    if (currentDiagramConfigId_.empty() &&
        (!diagramConfigCombo_ || diagramConfigCombo_->currentIndex() == 0)) {
        return;
    }
    currentDiagramConfigId_.clear();
    if (diagramConfigCombo_) {
        QSignalBlocker b(diagramConfigCombo_);
        if (diagramConfigCombo_->count() > 0) {
            diagramConfigCombo_->setCurrentIndex(0);
        }
    }
    if (renameDiagramConfigBtn_) {
        renameDiagramConfigBtn_->setEnabled(false);
    }
    if (deleteDiagramConfigBtn_) {
        deleteDiagramConfigBtn_->setEnabled(false);
    }
}

bool SchedulingWorkbench::applyDiagramConfig(const core::DiagramID& diagramId) {
    ensureCurrent();
    if (!bridge_ || diagramId.empty()) {
        return false;
    }
    const auto& doc = bridge_->document();
    auto it = doc.diagramConfigs.find(diagramId);
    if (it == doc.diagramConfigs.end()) {
        return false;
    }
    leaveTrainFocus(false);
    const core::DiagramConfig cfg = it->second;
    const auto& net = doc.railwayNetwork;

    initialAxisPending_ = false;
    currentDiagramConfigId_ = diagramId;
    repopulateDiagramConfigCombo();

    // 1. 恢复运行图纵轴（优先匹配既有 Line 正/倒置，否则切至自定义路径）
    bool appliedLine = false;
    const auto& occs = cfg.diagramRoute.occurrences;
    const auto& secIds = cfg.diagramRoute.sectionIds;
    if (occs.size() >= 2 && secIds.size() + 1 == occs.size()) {
        std::vector<core::LineID> lineIds;
        lineIds.reserve(net.lines().size());
        for (const auto& [lid, _] : net.lines()) {
            lineIds.push_back(lid);
        }
        std::sort(lineIds.begin(), lineIds.end());

        for (const core::LineID& lid : lineIds) {
            const core::Line* line = net.getLine(lid);
            if (!line || line->stationIds.size() != occs.size() ||
                line->sectionIds.size() != secIds.size()) {
                continue;
            }
            bool fwdMatch = (line->sectionIds == secIds);
            if (fwdMatch) {
                for (std::size_t i = 0; i < occs.size(); ++i) {
                    if (line->stationIds[i] != occs[i].stationId) {
                        fwdMatch = false;
                        break;
                    }
                }
            }
            if (fwdMatch) {
                axisInverted_ = false;
                {
                    QSignalBlocker bInv(invertAxisBtn_);
                    invertAxisBtn_->setChecked(false);
                }
                {
                    ScopedBoolGuard guard(populating_);
                    const int modeIdx = axisModeCombo_->findData(
                        static_cast<int>(logic::DiagramAxisMode::ByLine));
                    if (modeIdx >= 0) {
                        QSignalBlocker bMode(axisModeCombo_);
                        axisModeCombo_->setCurrentIndex(modeIdx);
                        modeInputStack_->setCurrentIndex(modeIdx);
                    }
                    const int lIdx = lineCombo_->findData(QtSessionBridge::toQString(lid));
                    if (lIdx >= 0) {
                        QSignalBlocker bLine(lineCombo_);
                        lineCombo_->setCurrentIndex(lIdx);
                    }
                }
                appliedLine = true;
                break;
            }

            auto lineAxisRes = logic::DiagramService::buildAxisFromLine(net, lid);
            if (lineAxisRes.success) {
                const logic::DiagramAxis inv =
                    logic::DiagramService::invertAxis(net, lineAxisRes.value);
                bool invMatch = (inv.sectionIds == secIds && inv.occurrences.size() == occs.size());
                if (invMatch) {
                    for (std::size_t i = 0; i < occs.size(); ++i) {
                        if (inv.occurrences[i].stationId != occs[i].stationId) {
                            invMatch = false;
                            break;
                        }
                    }
                }
                if (invMatch) {
                    axisInverted_ = true;
                    {
                        QSignalBlocker bInv(invertAxisBtn_);
                        invertAxisBtn_->setChecked(true);
                    }
                    {
                        ScopedBoolGuard guard(populating_);
                        const int modeIdx = axisModeCombo_->findData(
                            static_cast<int>(logic::DiagramAxisMode::ByLine));
                        if (modeIdx >= 0) {
                            QSignalBlocker bMode(axisModeCombo_);
                            axisModeCombo_->setCurrentIndex(modeIdx);
                            modeInputStack_->setCurrentIndex(modeIdx);
                        }
                        const int lIdx = lineCombo_->findData(QtSessionBridge::toQString(lid));
                        if (lIdx >= 0) {
                            QSignalBlocker bLine(lineCombo_);
                            lineCombo_->setCurrentIndex(lIdx);
                        }
                    }
                    appliedLine = true;
                    break;
                }
            }
        }
    }

    if (appliedLine) {
        rebuildAxisAndDisplay(false);
    } else if (occs.size() >= 2 && secIds.size() + 1 == occs.size()) {
        axisInverted_ = false;
        {
            QSignalBlocker bInv(invertAxisBtn_);
            invertAxisBtn_->setChecked(false);
        }
        {
            ScopedBoolGuard guard(populating_);
            const int modeIdx = axisModeCombo_->findData(
                static_cast<int>(logic::DiagramAxisMode::CustomOriginDest));
            if (modeIdx >= 0) {
                QSignalBlocker bMode(axisModeCombo_);
                axisModeCombo_->setCurrentIndex(modeIdx);
                modeInputStack_->setCurrentIndex(modeIdx);
            }
            const int oIdx = customOriginCombo_->findData(
                QtSessionBridge::toQString(occs.front().stationId));
            if (oIdx >= 0) {
                QSignalBlocker bO(customOriginCombo_);
                customOriginCombo_->setCurrentIndex(oIdx);
            }
            const int dIdx = customDestCombo_->findData(
                QtSessionBridge::toQString(occs.back().stationId));
            if (dIdx >= 0) {
                QSignalBlocker bD(customDestCombo_);
                customDestCombo_->setCurrentIndex(dIdx);
            }
            if (customViaCombo_->count() > 0) {
                QSignalBlocker bV(customViaCombo_);
                customViaCombo_->setCurrentIndex(0);
            }
        }

        core::Train tempTrain;
        tempTrain.id = cfg.id;
        tempTrain.trainNumber = cfg.name;
        tempTrain.route.occurrences = occs;
        tempTrain.route.sectionIds = secIds;
        auto axisRes = logic::DiagramService::buildAxisFromTrain(net, tempTrain);
        customAxes_.clear();
        {
            QSignalBlocker bCand(customCandidateCombo_);
            customCandidateCombo_->clear();
            if (axisRes.success) {
                axisRes.value.mode = logic::DiagramAxisMode::CustomOriginDest;
                axisRes.value.title = cfg.name;
                customAxes_.push_back(std::move(axisRes.value));
                customCandidateCombo_->addItem(
                    QStringLiteral("视图路径 (%1站)").arg(occs.size()), 0);
                customCandidateCombo_->setCurrentIndex(0);
            }
        }
        rebuildAxisAndDisplay(false);
    }

    // 2. 恢复时间范围与画布视口状态
    {
        ScopedBoolGuard guard(populating_);
        QSignalBlocker bRange(timeRangeCombo_);
        timeRangeCombo_->removeItem(timeRangeCombo_->findData(3));
        if (cfg.timeStart.seconds == 0 && cfg.timeEnd.seconds == 86400) {
            timeRangeCombo_->setCurrentIndex(0);
        } else if (cfg.timeStart.seconds == 5 * 3600 && cfg.timeEnd.seconds == 25 * 3600) {
            timeRangeCombo_->setCurrentIndex(1);
        } else {
            timeRangeCombo_->setCurrentIndex(2);
        }
    }
    diagramCanvas_->setTimeRange(cfg.timeStart, cfg.timeEnd);
    diagramCanvas_->setZoomFactors(cfg.viewState.zoomX, cfg.viewState.zoomY);
    diagramCanvas_->setHorizontalScrollOffset(cfg.viewState.scrollX);
    diagramCanvas_->setVerticalScrollOffset(cfg.viewState.scrollY);

    emit statusHintChanged(
        QStringLiteral("已应用运行图视图: %1").arg(QtSessionBridge::toQString(cfg.name)),
        false);
    return true;
}

core::DiagramID SchedulingWorkbench::saveCurrentAsDiagramConfig(const QString& name) {
    if (!bridge_) {
        return {};
    }
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        emit statusHintChanged(QStringLiteral("视图名称不能为空。"), true);
        return {};
    }
    const core::DiagramID newId = bridge_->session().generateId("diag");
    core::DiagramConfig cfg =
        buildDiagramConfigSnapshot(newId, QtSessionBridge::fromQString(trimmed));
    auto cmd = std::make_unique<app::CreateDiagramConfigCommand>(std::move(cfg));
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return {};
    }
    currentDiagramConfigId_ = newId;
    repopulateDiagramConfigCombo();
    emit statusHintChanged(QStringLiteral("已保存新运行图视图: %1").arg(trimmed), false);
    return newId;
}

bool SchedulingWorkbench::renameDiagramConfig(const core::DiagramID& diagramId,
                                              const QString& newName) {
    if (!bridge_ || diagramId.empty()) {
        return false;
    }
    const QString trimmed = newName.trimmed();
    if (trimmed.isEmpty()) {
        emit statusHintChanged(QStringLiteral("视图名称不能为空。"), true);
        return false;
    }
    const auto& doc = bridge_->document();
    auto it = doc.diagramConfigs.find(diagramId);
    if (it == doc.diagramConfigs.end()) {
        return false;
    }
    core::DiagramConfig updated = it->second;
    updated.name = QtSessionBridge::fromQString(trimmed);
    auto cmd = std::make_unique<app::ModifyDiagramConfigCommand>(std::move(updated));
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return false;
    }
    repopulateDiagramConfigCombo();
    emit statusHintChanged(QStringLiteral("已重命名视图为: %1").arg(trimmed), false);
    return true;
}

bool SchedulingWorkbench::deleteDiagramConfig(const core::DiagramID& diagramId) {
    if (!bridge_ || diagramId.empty()) {
        return false;
    }
    if (bridge_->document().diagramConfigs.count(diagramId) == 0) {
        return false;
    }
    auto cmd = std::make_unique<app::DeleteDiagramConfigCommand>(diagramId);
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return false;
    }
    if (currentDiagramConfigId_ == diagramId) {
        currentDiagramConfigId_.clear();
    }
    repopulateDiagramConfigCombo();
    emit statusHintChanged(QStringLiteral("已删除运行图视图。"), false);
    return true;
}

void SchedulingWorkbench::onDiagramConfigComboChanged(int index) {
    if (populating_ || index < 0 || !diagramConfigCombo_) {
        return;
    }
    const core::DiagramID did = QtSessionBridge::fromQString(
        diagramConfigCombo_->itemData(index).toString());
    if (did.empty()) {
        currentDiagramConfigId_.clear();
        repopulateDiagramConfigCombo();
        return;
    }
    applyDiagramConfig(did);
}

void SchedulingWorkbench::onSaveDiagramConfig() {
    if (!bridge_) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.diagramConfigs.find(currentDiagramConfigId_);
    if (currentDiagramConfigId_.empty() || it == doc.diagramConfigs.end()) {
        onNewDiagramConfig();
        return;
    }
    core::DiagramConfig updated =
        buildDiagramConfigSnapshot(currentDiagramConfigId_, it->second.name);
    auto cmd = std::make_unique<app::ModifyDiagramConfigCommand>(std::move(updated));
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("保存视图失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }
    emit statusHintChanged(
        QStringLiteral("已更新运行图视图: %1")
            .arg(QtSessionBridge::toQString(it->second.name)),
        false);
}

void SchedulingWorkbench::onNewDiagramConfig() {
    if (!bridge_) {
        return;
    }
    const QString defaultName =
        hasValidAxis_ && !currentAxis_.title.empty()
            ? QtSessionBridge::toQString(currentAxis_.title)
            : QStringLiteral("运行图视图 %1").arg(bridge_->document().diagramConfigs.size() + 1);
    bool ok = false;
    const QString name = QInputDialog::getText(
        this,
        QStringLiteral("另存运行图视图"),
        QStringLiteral("视图名称:"),
        QLineEdit::Normal,
        defaultName,
        &ok);
    if (!ok) {
        return;
    }
    if (name.trimmed().isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("校验失败"), QStringLiteral("视图名称不能为空。"));
        return;
    }
    saveCurrentAsDiagramConfig(name);
}

void SchedulingWorkbench::onRenameDiagramConfig() {
    if (!bridge_ || currentDiagramConfigId_.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.diagramConfigs.find(currentDiagramConfigId_);
    if (it == doc.diagramConfigs.end()) {
        return;
    }
    bool ok = false;
    const QString newName = QInputDialog::getText(
        this,
        QStringLiteral("重命名运行图视图"),
        QStringLiteral("新视图名称:"),
        QLineEdit::Normal,
        QtSessionBridge::toQString(it->second.name),
        &ok);
    if (!ok) {
        return;
    }
    if (newName.trimmed().isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("校验失败"), QStringLiteral("视图名称不能为空。"));
        return;
    }
    renameDiagramConfig(currentDiagramConfigId_, newName);
}

void SchedulingWorkbench::onDeleteDiagramConfig() {
    if (currentDiagramConfigId_.empty()) {
        return;
    }
    deleteDiagramConfig(currentDiagramConfigId_);
}

void SchedulingWorkbench::onQuickNewTrain() {
    if (!bridge_) {
        return;
    }
    const auto& doc = bridge_->document();

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("快速新建列车"));
    dlg.setMinimumWidth(390);
    auto* form = new QFormLayout(&dlg);

    auto* useRangeCheck = new QCheckBox(QStringLiteral("从号段自动分配未占用车次号"), &dlg);
    auto* rangeRow = new QHBoxLayout();
    auto* rangeCombo = new QComboBox(&dlg);
    auto* manageRangesBtn = new QPushButton(QStringLiteral("管理号段..."), &dlg);
    rangeRow->addWidget(rangeCombo, 1);
    rangeRow->addWidget(manageRangesBtn);

    auto* numberEdit = new QLineEdit(&dlg);
    numberEdit->setPlaceholderText(QStringLiteral("如 G101 / K12"));
    auto* nameEdit = new QLineEdit(&dlg);
    auto* typeCombo = new QComboBox(&dlg);

    std::vector<const core::TrainType*> types;
    for (const auto& [id, tt] : doc.trainTypes) {
        (void)id;
        types.push_back(&tt);
    }
    std::sort(types.begin(), types.end(),
              [](const core::TrainType* a, const core::TrainType* b) { return a->level > b->level; });
    for (const core::TrainType* tt : types) {
        const QColor c(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tt->id)));
        typeCombo->addItem(makeColorSwatchIcon(c),
                           QtSessionBridge::toQString(tt->name),
                           QtSessionBridge::toQString(tt->id));
    }

    auto refillRanges = [&]() {
        const QString prev = rangeCombo->currentData().toString();
        QSignalBlocker b(rangeCombo);
        rangeCombo->clear();
        const auto& curDoc = bridge_->document();
        const auto ranges = app::sortedNumberRangesHierarchical(curDoc);
        for (const core::TrainNumberRange* r : ranges) {
            rangeCombo->addItem(
                QtSessionBridge::toQString(app::formatTrainNumberRangeTreeLabel(curDoc, *r)),
                QtSessionBridge::toQString(r->id));
        }
        const int idx = rangeCombo->findData(prev);
        if (idx >= 0) {
            rangeCombo->setCurrentIndex(idx);
        }
        const bool hasRanges = rangeCombo->count() > 0;
        useRangeCheck->setEnabled(hasRanges);
        if (!hasRanges) {
            useRangeCheck->setChecked(false);
        }
        rangeCombo->setEnabled(hasRanges && useRangeCheck->isChecked());
    };

    auto applySelectedRange = [&]() {
        if (!useRangeCheck->isChecked()) {
            rangeCombo->setEnabled(false);
            return;
        }
        rangeCombo->setEnabled(rangeCombo->count() > 0);
        const core::NumberRangeID rangeId =
            QtSessionBridge::fromQString(rangeCombo->currentData().toString());
        if (rangeId.empty()) {
            return;
        }
        const auto& curDoc = bridge_->document();
        auto allocRes = app::allocateUnusedTrainNumbers(curDoc, rangeId, 1);
        if (allocRes.success && !allocRes.value.empty()) {
            numberEdit->setText(QtSessionBridge::toQString(allocRes.value.front()));
        } else {
            QMessageBox::warning(&dlg, QStringLiteral("号段分配失败"),
                                 QtSessionBridge::toQString(allocRes.errorMessage));
        }
        if (const auto effTypeId = curDoc.getEffectiveNumberRangeTrainTypeId(rangeId)) {
            const int tIdx = typeCombo->findData(QtSessionBridge::toQString(*effTypeId));
            if (tIdx >= 0) {
                typeCombo->setCurrentIndex(tIdx);
            }
        }
    };

    refillRanges();
    connect(useRangeCheck, &QCheckBox::toggled, &dlg, [&](bool) { applySelectedRange(); });
    connect(rangeCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            &dlg, [&](int) { applySelectedRange(); });
    connect(manageRangesBtn, &QPushButton::clicked, &dlg, [&]() {
        TrainNumberRangeDialog nrDlg(bridge_, &dlg);
        nrDlg.exec();
        refillRanges();
        if (useRangeCheck->isChecked()) {
            applySelectedRange();
        }
    });

    auto* dirCombo = new QComboBox(&dlg);
    dirCombo->setEditable(true);
    dirCombo->addItems({QString(), QStringLiteral("上行"), QStringLiteral("下行"),
                        QStringLiteral("顺向"), QStringLiteral("逆向")});

    auto* openRouteCheck = new QCheckBox(QStringLiteral("创建后立即进入路径构路"), &dlg);
    openRouteCheck->setChecked(true);

    form->addRow(QString(), useRangeCheck);
    form->addRow(QStringLiteral("选择号段:"), rangeRow);
    form->addRow(QStringLiteral("车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("列车名称:"), nameEdit);
    form->addRow(QStringLiteral("列车种别:"), typeCombo);
    form->addRow(QStringLiteral("方向标签:"), dirCombo);
    form->addRow(QString(), openRouteCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("车次号不能为空。"));
            return;
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    core::Train tr;
    tr.id = bridge_->session().generateId("tr");
    tr.trainNumber = QtSessionBridge::fromQString(numberEdit->text().trimmed());
    tr.trainName = QtSessionBridge::fromQString(nameEdit->text().trimmed());
    tr.trainTypeId = QtSessionBridge::fromQString(typeCombo->currentData().toString());
    tr.directionLabel = QtSessionBridge::fromQString(dirCombo->currentText().trimmed());
    tr.schedule.id = "sched_" + tr.id;

    const core::TrainID newId = tr.id;
    auto cmd = std::make_unique<app::CreateTrainCommand>(std::move(tr));
    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("新建列车失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }

    selectTrainForScheduling(newId);
    if (openRouteCheck->isChecked()) {
        showEditorPage(leftTabs_->indexOf(routeTabWidget_));
        routePanel_->loadTrainForEditing(newId);
    }
}

void SchedulingWorkbench::onDuplicateCurrentTrain() {
    if (!bridge_ || currentTrainId_.empty()) {
        emit statusHintChanged(QStringLiteral("请先选择要复制的源列车。"), true);
        return;
    }
    const auto& doc = bridge_->document();
    auto srcIt = doc.trains.find(currentTrainId_);
    if (srcIt == doc.trains.end()) {
        emit statusHintChanged(QStringLiteral("未找到当前列车。"), true);
        return;
    }
    if (!confirmDiscardOrSavePlan(QStringLiteral("复制生成新车次"))) {
        return;
    }

    const core::Train& source = srcIt->second;
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("复制车次 (%1)")
                           .arg(QtSessionBridge::toQString(source.trainNumber)));
    dlg.setMinimumWidth(380);
    auto* form = new QFormLayout(&dlg);

    auto* useRangeCheck = new QCheckBox(QStringLiteral("使用自定义号段自动分配车次号"), &dlg);
    useRangeCheck->setChecked(false);

    auto* rangeRow = new QWidget(&dlg);
    auto* rangeLayout = new QHBoxLayout(rangeRow);
    rangeLayout->setContentsMargins(0, 0, 0, 0);
    auto* rangeCombo = new QComboBox(rangeRow);
    auto* manageRangesBtn = new QPushButton(QStringLiteral("管理号段..."), rangeRow);
    rangeLayout->addWidget(rangeCombo, 1);
    rangeLayout->addWidget(manageRangesBtn);

    auto* numberEdit = new QLineEdit(&dlg);
    auto suggestNext = [](const QString& raw) -> QString {
        const QString s = raw.trimmed();
        if (s.isEmpty()) {
            return QString();
        }
        int pos = s.size();
        while (pos > 0 && s.at(pos - 1).isDigit()) {
            --pos;
        }
        if (pos == s.size()) {
            return s + QStringLiteral("_copy");
        }
        bool ok = false;
        const qlonglong val = s.mid(pos).toLongLong(&ok);
        if (!ok) {
            return s + QStringLiteral("_copy");
        }
        QString nextDigits = QString::number(val + 1);
        const int width = s.size() - pos;
        if (nextDigits.size() < width) {
            nextDigits = nextDigits.rightJustified(width, QLatin1Char('0'));
        }
        return s.left(pos) + nextDigits;
    };
    const QString initialSuggestion = suggestNext(QtSessionBridge::toQString(source.trainNumber));
    numberEdit->setText(initialSuggestion);

    auto refillRanges = [&]() {
        const core::NumberRangeID prevId =
            QtSessionBridge::fromQString(rangeCombo->currentData().toString());
        QSignalBlocker b(rangeCombo);
        rangeCombo->clear();
        const auto& curDoc = bridge_->document();
        const auto ranges = app::sortedNumberRangesHierarchical(curDoc);
        for (const core::TrainNumberRange* r : ranges) {
            rangeCombo->addItem(
                QtSessionBridge::toQString(app::formatTrainNumberRangeTreeLabel(curDoc, *r)),
                QtSessionBridge::toQString(r->id));
        }
        if (!prevId.empty()) {
            const int idx = rangeCombo->findData(QtSessionBridge::toQString(prevId));
            if (idx >= 0) {
                rangeCombo->setCurrentIndex(idx);
            }
        }
        const bool hasRanges = rangeCombo->count() > 0;
        useRangeCheck->setEnabled(hasRanges);
        rangeCombo->setEnabled(hasRanges && useRangeCheck->isChecked());
        if (!hasRanges) {
            useRangeCheck->setChecked(false);
        }
    };

    auto applySelectedRange = [&]() {
        const bool on = useRangeCheck->isChecked() && rangeCombo->count() > 0;
        rangeCombo->setEnabled(on);
        if (!on) {
            return;
        }
        const core::NumberRangeID rid =
            QtSessionBridge::fromQString(rangeCombo->currentData().toString());
        auto allocRes = app::allocateUnusedTrainNumbers(bridge_->document(), rid, 1);
        if (allocRes.success && !allocRes.value.empty()) {
            numberEdit->setText(QtSessionBridge::toQString(allocRes.value.front()));
        } else if (!allocRes.success) {
            QMessageBox::information(&dlg, QStringLiteral("号段提示"),
                                     QtSessionBridge::toQString(allocRes.errorMessage));
        }
    };

    refillRanges();
    connect(useRangeCheck, &QCheckBox::toggled, &dlg, [&](bool) { applySelectedRange(); });
    connect(rangeCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            &dlg, [&](int) { applySelectedRange(); });
    connect(manageRangesBtn, &QPushButton::clicked, &dlg, [&]() {
        TrainNumberRangeDialog nrDlg(bridge_, &dlg);
        nrDlg.exec();
        refillRanges();
        if (useRangeCheck->isChecked()) {
            applySelectedRange();
        }
    });

    auto* shiftMinSpin = new QSpinBox(&dlg);
    shiftMinSpin->setRange(-720, 720);
    shiftMinSpin->setSingleStep(5);
    shiftMinSpin->setValue(0);
    shiftMinSpin->setSuffix(QStringLiteral(" 分钟"));

    auto* copyScheduleCheck = new QCheckBox(QStringLiteral("同时复制原时刻表与停站"), &dlg);
    copyScheduleCheck->setChecked(true);

    form->addRow(QString(), useRangeCheck);
    form->addRow(QStringLiteral("选择号段:"), rangeRow);
    form->addRow(QStringLiteral("新车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("时刻平移:"), shiftMinSpin);
    form->addRow(QString(), copyScheduleCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("新车次号不能为空。"));
            return;
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    duplicateTrain(currentTrainId_,
                   QtSessionBridge::fromQString(numberEdit->text().trimmed()),
                   static_cast<int64_t>(shiftMinSpin->value()) * 60,
                   copyScheduleCheck->isChecked());
}

void SchedulingWorkbench::onNumberRangeManager() {
    if (!bridge_) {
        return;
    }
    TrainNumberRangeDialog dlg(bridge_, this);
    dlg.exec();
}

void SchedulingWorkbench::onBatchScheduleDialog() {
    if (!bridge_) {
        return;
    }
    if (bridge_->document().trains.empty()) {
        emit statusHintChanged(QStringLiteral("请先创建至少一趟基准列车。"), true);
        return;
    }
    BatchGenerateTrainsDialog dlg(bridge_, currentTrainId_, this);
    if (dlg.exec() == QDialog::Accepted) {
        emit statusHintChanged(
            QStringLiteral("已批量生成 %1 趟周期子车次")
                .arg(dlg.generatedTrainIds().size()),
            false);
    }
}

void SchedulingWorkbench::onReverseReturnDialog() {
    if (!bridge_ || currentTrainId_.empty()) {
        emit statusHintChanged(QStringLiteral("请先选择一趟去程列车。"), true);
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end()) {
        return;
    }
    const core::Train& src = it->second;
    if (src.route.occurrences.size() < 2) {
        QMessageBox::information(this, QStringLiteral("生成对向回程"),
                                 QStringLiteral("原列车尚未配置完整运行路径，无法生成对向回程。"));
        return;
    }

    QString defPrefix;
    int defNum = 1;
    int defWidth = 1;
    splitTrainNumberPrefix(QtSessionBridge::toQString(src.trainNumber), defPrefix, defNum, defWidth);

    const std::optional<core::ServiceTime> lastTimed = findTrainLastTimedPoint(src);
    const core::ServiceTime baseReturnRef =
        lastTimed.has_value() ? *lastTimed : currentPlan_.anchorTime;

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("生成对向回程 - %1").arg(QtSessionBridge::toQString(src.trainNumber)));
    dlg.setMinimumWidth(360);
    auto* form = new QFormLayout(&dlg);

    auto* numberEdit = new QLineEdit(formatTrainNumberWithSeq(defPrefix, defNum + 1, defWidth), &dlg);
    auto* turnbackGapSpin = new QSpinBox(&dlg);
    turnbackGapSpin->setRange(0, 360);
    turnbackGapSpin->setValue(15);
    turnbackGapSpin->setSuffix(QStringLiteral(" 分钟"));

    auto* previewDepLabel = new QLabel(&dlg);
    auto updateDepPreview = [&]() {
        const core::ServiceTime retDep{baseReturnRef.seconds +
                                       static_cast<int64_t>(turnbackGapSpin->value()) * 60};
        previewDepLabel->setText(
            QStringLiteral("回程始发时刻: %1").arg(formatCompactTime(retDep)));
    };
    connect(turnbackGapSpin, qOverload<int>(&QSpinBox::valueChanged),
            &dlg, [&](int) { updateDepPreview(); });
    updateDepPreview();

    form->addRow(QStringLiteral("回程车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("折返间隔:"), turnbackGapSpin);
    form->addRow(QStringLiteral("推算预览:"), previewDepLabel);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("回程车次号不能为空。"));
            return;
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    const core::TrainID newTrainId = bridge_->session().generateId("tr");
    const std::string revTrainNumber = QtSessionBridge::fromQString(numberEdit->text().trimmed());

    auto revCmdRes = app::buildReverseDuplicateTrainCommand(
        doc, src, newTrainId, revTrainNumber, /*mirrorClearedSchedule=*/false);
    if (!revCmdRes.success) {
        QMessageBox::warning(this, QStringLiteral("生成对向回程失败"),
                             QtSessionBridge::toQString(revCmdRes.errorMessage));
        return;
    }

    auto revRouteRes = logic::RouteService::reverseRoute(doc.railwayNetwork, src.route);
    if (!revRouteRes.success) {
        QMessageBox::warning(this, QStringLiteral("生成对向回程失败"),
                             QtSessionBridge::toQString(revRouteRes.errorMessage));
        return;
    }

    core::Train tempRevTrain;
    tempRevTrain.id = newTrainId;
    tempRevTrain.trainNumber = revTrainNumber;
    tempRevTrain.trainTypeId = src.trainTypeId;
    tempRevTrain.schedule.id = "sched_" + newTrainId;
    for (std::size_t i = 0; i < revRouteRes.value.occurrences.size(); ++i) {
        revRouteRes.value.occurrences[i].occurrenceId =
            newTrainId + "_occ_" + std::to_string(i + 1);
    }
    tempRevTrain.route = std::move(revRouteRes.value);

    syncCurrentPlanFromUiParams();
    logic::TrainSchedulePlan revPlan = currentPlan_;
    revPlan.anchorByArrival = false;
    revPlan.anchorTime = core::ServiceTime{
        baseReturnRef.seconds + static_cast<int64_t>(turnbackGapSpin->value()) * 60};
    revPlan.stationRules.clear();

    const std::size_t n = tempRevTrain.route.occurrences.size();
    revPlan.stationRules.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t srcIdx = n - 1 - i;
        logic::StationStopRule rule;
        rule.occurrenceId = tempRevTrain.route.occurrences[i].occurrenceId;
        rule.stationId = tempRevTrain.route.occurrences[i].stationId;
        if (srcIdx < currentPlan_.stationRules.size()) {
            const auto& srcRule = currentPlan_.stationRules[srcIdx];
            rule.stopType = srcRule.stopType;
            rule.customDwellSeconds = srcRule.customDwellSeconds;
            rule.platform = srcRule.platform;
        } else if (srcIdx < src.schedule.records.size()) {
            const auto& srcRec = src.schedule.records[srcIdx];
            rule.stopType = (srcRec.stopType == core::StopType::None)
                                ? core::StopType::Stop
                                : srcRec.stopType;
            rule.platform = srcRec.platform;
        } else {
            rule.stopType = core::StopType::Stop;
        }
        if (const core::Station* revSt = doc.railwayNetwork.getStation(rule.stationId);
            revSt && revSt->isSignalBox()) {
            rule.stopType = core::StopType::Pass;
            rule.customDwellSeconds.reset();
        } else if (i == 0 || i + 1 == n) {
            rule.stopType = core::StopType::Stop;
        }
        revPlan.stationRules.push_back(std::move(rule));
    }

    auto schedRes = logic::DiagramService::generateScheduleFromPlan(doc, tempRevTrain, revPlan);
    if (!schedRes.success) {
        QMessageBox::warning(this, QStringLiteral("生成回程时刻失败"),
                             QtSessionBridge::toQString(schedRes.errorMessage));
        return;
    }

    auto macro = std::make_unique<app::MacroCommand>(
        "生成对向回程列车: " + revTrainNumber);
    macro->addCommand(std::move(revCmdRes.value));
    macro->addCommand(std::make_unique<app::ModifyScheduleCommand>(
        newTrainId, std::move(schedRes.value), "生成对向回程时刻表"));

    auto execRes = bridge_->execute(std::move(macro), false);
    if (!execRes.success) {
        QMessageBox::warning(this, QStringLiteral("生成对向回程失败"),
                             QtSessionBridge::toQString(execRes.errorMessage));
        return;
    }

    selectTrainForScheduling(newTrainId);
    emit statusHintChanged(
        QStringLiteral("已生成对向回程车次 %1 并写入时刻表")
            .arg(QtSessionBridge::toQString(revTrainNumber)),
        false);
}

void SchedulingWorkbench::openCustomStationPicker(QComboBox* targetCombo, const QString& title) {
    if (!bridge_ || !targetCombo) {
        return;
    }
    if (!pickStationIntoCombo(bridge_->document().railwayNetwork, targetCombo, title, this, true)) {
        return;
    }
    if (static_cast<logic::DiagramAxisMode>(axisModeCombo_->currentData().toInt()) ==
            logic::DiagramAxisMode::CustomOriginDest &&
        !customOriginCombo_->currentData().toString().isEmpty() &&
        !customDestCombo_->currentData().toString().isEmpty()) {
        onFindCustomAxis();
    }
}

}  // namespace topodia::gui
