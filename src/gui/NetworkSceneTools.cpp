#include "gui/NetworkScene.h"

#include "app/Commands.h"
#include "app/TrainCommands.h"
#include "gui/Dialogs.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "logic/PathFinder.h"

#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QGraphicsSceneMouseEvent>
#include <QGraphicsView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMessageBox>
#include <QPen>
#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace railweave::gui {

namespace {

bool canTraverse(const core::Section& sec,
                 const core::StationID& fromId,
                 const core::StationID& toId) {
    if (sec.startStationId == fromId && sec.endStationId == toId) {
        return sec.direction == core::SectionDirection::Bidirectional ||
               sec.direction == core::SectionDirection::ForwardOnly;
    }
    if (sec.endStationId == fromId && sec.startStationId == toId) {
        return sec.direction == core::SectionDirection::Bidirectional ||
               sec.direction == core::SectionDirection::BackwardOnly;
    }
    return false;
}

void preferNet(logic::PathFinder::RouteRequest& req, const core::RailwayNetwork& net,
               const std::optional<core::SectionNetID>& preferred,
               const std::vector<core::SectionID>& sections, bool head = false) {
    if (preferred && net.getSectionNet(*preferred)) {
        req.constraints.preferredNets = {*preferred};
    } else if (!sections.empty()) {
        if (const auto* sec = net.getSection(head ? sections.front() : sections.back()))
            req.constraints.preferredNets = {sec->sectionNetId};
    }
}

std::vector<core::StationID> routeStations(const logic::PathFinder::RouteCandidate& candidate) {
    std::vector<core::StationID> ids;
    for (const auto& stop : candidate.route.occurrences) ids.push_back(stop.stationId);
    return ids;
}

std::optional<logic::PathFinder::RouteCandidate> findBuildLineAutoSegment(
    const core::RailwayNetwork& net,
    const std::vector<core::StationID>& committedStations,
    const core::StationID& targetId, const std::optional<core::SectionNetID>& preferredNetId,
    const std::vector<core::SectionID>& committedSections) {
    if (committedStations.empty() || committedStations.back() == targetId) {
        return std::nullopt;
    }
    logic::PathFinder::RouteRequest req;
    preferNet(req, net, preferredNetId, committedSections);
    req.origin = committedStations.back();
    req.destination = targetId;
    req.allowSignalBoxEndpoints = true;
    req.maxCandidates = 1;
    req.maxTotalHops = 500;
    const bool closingLoop = (committedStations.size() >= 3 && targetId == committedStations.front());
    for (std::size_t i = 0; i + 1 < committedStations.size(); ++i) {
        if (closingLoop && i == 0) continue;
        req.constraints.avoidStations.insert(committedStations[i]);
    }
    auto res = logic::PathFinder::findRoutes(net, req);
    if (!res.success || res.value.empty()) {
        return std::nullopt;
    }
    return res.value.front();
}

struct ExtendLineCandidate {
    bool isHead = false;
    logic::PathFinder::RouteCandidate route;
};

std::optional<ExtendLineCandidate> findExtendLineCandidate(const core::RailwayNetwork& net,
                                                           const core::Line& line,
                                                           const core::StationID& targetId,
                                                           LineExtendEnd end,
                                                           const std::optional<core::SectionNetID>& preferredNetId) {
    if (line.stationIds.empty() || targetId.empty()) {
        return std::nullopt;
    }
    const core::StationID& headId = line.stationIds.front();
    const core::StationID& tailId = line.stationIds.back();
    const bool closingHeadToTail = (line.stationIds.size() >= 3 && targetId == headId);
    const bool closingTailToHead = (line.stationIds.size() >= 3 && targetId == tailId);

    auto runSearch = [&](const core::StationID& origin,
                         const core::StationID& dest,
                         bool head,
                         std::size_t skipAvoidBegin,
                         std::size_t skipAvoidEnd,
                         std::optional<std::size_t> extraAllowIdx)
        -> std::optional<logic::PathFinder::RouteCandidate> {
        logic::PathFinder::RouteRequest req;
        preferNet(req, net, preferredNetId, line.sectionIds, head);
        req.origin = origin;
        req.destination = dest;
        req.allowSignalBoxEndpoints = true;
        req.maxCandidates = 1;
        req.maxTotalHops = 500;
        for (std::size_t i = skipAvoidBegin; i < skipAvoidEnd; ++i) {
            if (extraAllowIdx && i == *extraAllowIdx) continue;
            req.constraints.avoidStations.insert(line.stationIds[i]);
        }
        auto res = logic::PathFinder::findRoutes(net, req);
        if (!res.success || res.value.empty() || res.value.front().route.occurrences.size() < 2 ||
            res.value.front().route.sectionIds.empty()) {
            return std::nullopt;
        }
        return res.value.front();
    };

    std::optional<logic::PathFinder::RouteCandidate> tailCand;
    if (end != LineExtendEnd::Head && targetId != tailId) {
        tailCand = runSearch(tailId, targetId, false, 0,
                             line.stationIds.size() > 1 ? line.stationIds.size() - 1 : 0,
                             closingHeadToTail ? std::optional<std::size_t>(0) : std::nullopt);
    }

    std::optional<logic::PathFinder::RouteCandidate> headCand;
    if (end != LineExtendEnd::Tail && targetId != headId) {
        headCand = runSearch(targetId, headId, true, 1, line.stationIds.size(),
                             closingTailToHead
                                 ? std::optional<std::size_t>(line.stationIds.size() - 1)
                                 : std::nullopt);
    }

    if (end == LineExtendEnd::Tail) {
        if (tailCand) return ExtendLineCandidate{false, std::move(*tailCand)};
        return std::nullopt;
    }
    if (end == LineExtendEnd::Head) {
        if (headCand) return ExtendLineCandidate{true, std::move(*headCand)};
        return std::nullopt;
    }
    if (headCand && tailCand) {
        const bool pickHead =
            headCand->route.sectionIds.size() < tailCand->route.sectionIds.size();
        return pickHead ? ExtendLineCandidate{true, std::move(*headCand)}
                        : ExtendLineCandidate{false, std::move(*tailCand)};
    }
    if (tailCand) return ExtendLineCandidate{false, std::move(*tailCand)};
    if (headCand) return ExtendLineCandidate{true, std::move(*headCand)};
    return std::nullopt;
}

}  // namespace

void NetworkScene::setToolMode(EditorTool tool) {
    if (toolMode_ == tool) return;
    clearTransientPreviews();
    toolMode_ = tool;
    emit toolModeChanged(toolMode_);
}

void NetworkScene::setBranchSectionType(QuickSectionType type) {
    if (branchSectionType_ == type) return;
    branchSectionType_ = type;
    emit branchSectionTypeChanged(branchSectionType_);
    if (branchingFromStation_) {
        const QString prefix = branchingContinuous_ ? QStringLiteral("连续新建车站")
                                                    : QStringLiteral("从此站引出新车站");
        emit reachabilityHintChanged(
            QStringLiteral("%1 [%2]：移动自动吸附延长线/对齐线/八向线（Shift 锁45°、Ctrl 自由），点击放置，右键或 Esc 取消")
                .arg(prefix, quickSectionTypeLabel(branchSectionType_)),
            false);
    }
}

void NetworkScene::setDefaultNewStationLevel(int level) {
    const int clamped =
        std::clamp(level, core::StationLevelConfig::kMinLevel, core::StationLevelConfig::kMaxLevel);
    if (defaultNewStationLevel_ == clamped) return;
    defaultNewStationLevel_ = clamped;
    emit defaultNewStationLevelChanged(defaultNewStationLevel_);
}

void NetworkScene::syncEditorDefaultsFromDocument() {
    if (!bridge_) return;
    const auto& ed = bridge_->document().editorDefaults;
    setBranchSectionType(fromCoreBranchSectionType(ed.defaultBranchSectionType));
    setDefaultNewStationLevel(ed.defaultNewStationLevel);
}

void NetworkScene::updateProjectEditorDefaults(QuickSectionType branchType,
                                               int defaultStationLevel,
                                               std::optional<bool> allowSignalBoxTurnback) {
    const int clampedLvl =
        std::clamp(defaultStationLevel, core::StationLevelConfig::kMinLevel,
                   core::StationLevelConfig::kMaxLevel);
    AppSettings::instance().setDefaultBranchSectionType(branchType);
    AppSettings::instance().setDefaultNewStationLevel(clampedLvl);
    setBranchSectionType(branchType);
    setDefaultNewStationLevel(clampedLvl);
    if (!bridge_) return;

    auto nextDefaults = bridge_->document().editorDefaults;
    if (allowSignalBoxTurnback) {
        nextDefaults.allowSignalBoxTurnback = *allowSignalBoxTurnback;
        AppSettings::instance().setDefaultAllowSignalBoxTurnback(*allowSignalBoxTurnback);
    }
    nextDefaults.defaultBranchSectionType = toCoreBranchSectionType(branchType);
    nextDefaults.defaultNewStationLevel = clampedLvl;
    if (bridge_->document().editorDefaults != nextDefaults) {
        bridge_->execute(
            std::make_unique<app::ModifyProjectEditorDefaultsCommand>(nextDefaults), false);
    }
}

void NetworkScene::setQuickSectionType(QuickSectionType type) {
    if (quickSectionType_ == type) return;
    quickSectionType_ = type;
    emit quickSectionConfigChanged();
}

void NetworkScene::setQuickSectionActionMode(QuickSectionActionMode mode) {
    if (quickSectionActionMode_ == mode) return;
    quickSectionActionMode_ = mode;
    if (pendingSectionStart_) {
        pendingSectionStart_.reset();
        if (previewLine_) {
            removeItem(previewLine_);
            delete previewLine_;
            previewLine_ = nullptr;
        }
    }
    emit quickSectionConfigChanged();
}

void NetworkScene::setQuickSectionNetId(const core::SectionNetID& netId) {
    if (quickSectionNetId_ == netId) return;
    quickSectionNetId_ = netId;
    emit quickSectionConfigChanged();
}

void NetworkScene::setQuickSectionRunTime(std::optional<core::Duration> dur) {
    if (quickSectionRunTime_ == dur) return;
    quickSectionRunTime_ = dur;
    emit quickSectionConfigChanged();
}

std::vector<const core::Section*> NetworkScene::traversableSections(
    const core::RailwayNetwork& net, const core::StationID& from, const core::StationID& to) {
    std::vector<const core::Section*> result;
    for (const auto* sec : net.getSectionsBetween(from, to))
        if (canTraverse(*sec, from, to)) result.push_back(sec);
    return result;
}

QPainterPath NetworkScene::buildSectionsPreviewPainterPath(
    const std::vector<core::SectionID>& sectionIds,
    const std::vector<core::StationID>& fallbackStations) const {
    QPainterPath path;
    for (std::size_t i = 0; i < sectionIds.size(); ++i) {
        const auto* item = findSectionItem(sectionIds[i]);
        if (item && !item->renderedPath().isEmpty()) {
            path.addPath(item->renderedPath());
        } else if (i + 1 < fallbackStations.size()) {
            path.moveTo(stationCurrentPos(fallbackStations[i]));
            path.lineTo(stationCurrentPos(fallbackStations[i + 1]));
        }
    }
    return path;
}

void NetworkScene::setBuildLinePreferredNetId(const std::optional<core::SectionNetID>& netId) {
    if (buildLinePreferredNetId_ == netId) return;
    buildLinePreferredNetId_ = netId;
    if (toolMode_ == EditorTool::BuildLine)
        updateBuildLineHoverPreview(hoveredBuildLineTargetId_ ? &*hoveredBuildLineTargetId_ : nullptr);
    emit buildLineStateChanged();
}

void NetworkScene::setExtendLinePreferredNetId(const std::optional<core::SectionNetID>& netId) {
    if (extendLinePreferredNetId_ == netId) return;
    extendLinePreferredNetId_ = netId;
    if (toolMode_ == EditorTool::ExtendLine)
        updateExtendLineHoverPreview(hoveredExtendLineTargetId_ ? &*hoveredExtendLineTargetId_ : nullptr);
    emit extendLineStateChanged();
}

void NetworkScene::setBuildLineMode(BuildLineMode mode) {
    if (buildLineMode_ == mode) return;
    buildLineMode_ = mode;
    updateBuildLineHoverPreview(hoveredBuildLineTargetId_ ? &*hoveredBuildLineTargetId_ : nullptr);
    emit buildLineStateChanged();
}

void NetworkScene::setBuildLineIncludeReverse(bool include) {
    if (buildLineIncludeReverse_ == include) return;
    buildLineIncludeReverse_ = include;
    emit buildLineStateChanged();
}

bool NetworkScene::undoLastBuildLineSegment() {
    if (buildingLineHopCounts_.empty() || buildingLineSections_.empty()) {
        return false;
    }
    const std::size_t hops = buildingLineHopCounts_.back();
    buildingLineHopCounts_.pop_back();
    for (std::size_t i = 0; i < hops; ++i) {
        if (!buildingLineSections_.empty()) buildingLineSections_.pop_back();
        if (buildingLineStations_.size() > 1) buildingLineStations_.pop_back();
    }
    setLinePreview(buildSectionsPreviewPainterPath(buildingLineSections_, buildingLineStations_), false);
    updateBuildLineHoverPreview(hoveredBuildLineTargetId_ ? &*hoveredBuildLineTargetId_ : nullptr);
    emit buildLineStateChanged();
    return true;
}

void NetworkScene::finishBuildLineNow(const std::optional<QString>& overrideName) {
    finishBuildLine(overrideName);
}

void NetworkScene::cancelBuildLine() {
    clearTransientPreviews();
    setToolMode(EditorTool::Select);
}

void NetworkScene::clearLinePreview(bool hover) {
    auto*& line = hover ? previewLineHoverPath_ : previewLinePath_;
    auto*& halo = hover ? previewLineHoverHaloPath_ : previewLineHaloPath_;
    delete line;
    delete halo;
    line = halo = nullptr;
}

void NetworkScene::setLinePreview(const QPainterPath& path, bool hover) {
    auto*& line = hover ? previewLineHoverPath_ : previewLinePath_;
    auto*& halo = hover ? previewLineHoverHaloPath_ : previewLineHaloPath_;
    if (line) {
        line->setPath(path);
        halo->setPath(path);
        return;
    }
    QPen glow(hover ? QColor(16, 185, 129, 78) : QColor(37, 99, 235, 72),
              hover ? 10.5 : 11.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    glow.setCosmetic(true);
    halo = addPath(path, glow);
    halo->setZValue(hover ? 5.9 : 5.8);
    QPen stroke(QColor(hover ? "#059669" : "#2563EB"), hover ? 3.6 : 4.2,
                Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    stroke.setCosmetic(true);
    if (hover) stroke.setDashPattern({6, 4});
    line = addPath(path, stroke);
    line->setZValue(hover ? 6.2 : 6.0);
}

void NetworkScene::updateBuildLineHoverPreview(const core::StationID* hoverTargetId) {
    clearLinePreview(true);
    if (!bridge_ || toolMode_ != EditorTool::BuildLine || buildingLineStations_.empty() ||
        !hoverTargetId || hoverTargetId->empty()) {
        return;
    }
    if (*hoverTargetId == buildingLineStations_.back()) {
        return;
    }

    if (buildLineMode_ == BuildLineMode::AutoRoute) {
        auto seg = findBuildLineAutoSegment(bridge_->document().railwayNetwork,
                                            buildingLineStations_, *hoverTargetId,
                                            buildLinePreferredNetId_, buildingLineSections_);
        if (!seg || seg->route.occurrences.size() < 2) {
            const auto* stTarget = bridge_->document().railwayNetwork.getStation(*hoverTargetId);
            emit reachabilityHintChanged(
                QStringLiteral("无法自动寻路至 %1：请改点途中中转站或切换为逐站手选")
                    .arg(stTarget ? QtSessionBridge::toQString(stTarget->name)
                                  : QtSessionBridge::toQString(*hoverTargetId)),
                true);
            return;
        }
        const auto hp = buildSectionsPreviewPainterPath(seg->route.sectionIds, routeStations(*seg));
        setLinePreview(hp, true);

        const auto* stTarget = bridge_->document().railwayNetwork.getStation(*hoverTargetId);
        emit reachabilityHintChanged(
            QStringLiteral("自动寻路预览 → %1（共 %2 区间），左键确认途径点，双击完成建线")
                .arg(stTarget ? QtSessionBridge::toQString(stTarget->name)
                              : QtSessionBridge::toQString(*hoverTargetId))
                .arg(seg->route.sectionIds.size()),
            false);
    }
}

void NetworkScene::updateExtendLineHoverPreview(const core::StationID* hoverTargetId) {
    clearLinePreview(true);
    if (!bridge_ || toolMode_ != EditorTool::ExtendLine || !extendingLineId_ ||
        !hoverTargetId || hoverTargetId->empty()) {
        return;
    }
    const auto& net = bridge_->document().railwayNetwork;
    const core::Line* line = net.getLine(*extendingLineId_);
    if (!line || line->stationIds.empty()) {
        return;
    }
    auto cand = findExtendLineCandidate(net, *line, *hoverTargetId, extendLineEnd_,
                                        extendLinePreferredNetId_);
    const auto* stTarget = net.getStation(*hoverTargetId);
    const QString targetName =
        stTarget ? QtSessionBridge::toQString(stTarget->name)
                 : QtSessionBridge::toQString(*hoverTargetId);
    if (!cand) {
        emit reachabilityHintChanged(
            QStringLiteral("无法自动寻路延长至 %1：请检查方向连通性或切换延长端点").arg(targetName),
            true);
        return;
    }

    const auto hp = buildSectionsPreviewPainterPath(cand->route.route.sectionIds,
                                                    routeStations(cand->route));
    setLinePreview(hp, true);

    emit reachabilityHintChanged(
        QStringLiteral("延长预览（%1）→ %2（新增 %3 区间），左键确认并入，右键或 Esc 退出")
            .arg(cand->isHead ? QStringLiteral("首端") : QStringLiteral("末端"), targetName)
            .arg(cand->route.route.sectionIds.size()),
        false);
}

void NetworkScene::clearTransientPreviews() {
    clearSlideGuideLines();
    clearSnapGuides();
    const bool wasBranching = branchingFromStation_.has_value();
    const bool hadPendingSection = pendingSectionStart_.has_value();
    const bool hadBuildLine = !buildingLineStations_.empty();
    const bool hadExtendLine = extendingLineId_.has_value();
    pendingSectionStart_.reset();
    branchingFromStation_.reset();
    branchingContinuous_ = false;
    branchingKind_ = core::StationKind::Station;
    sectionProxyDragActive_ = false;
    sectionProxyDragMoved_ = false;
    sectionProxyPressedSectionId_.clear();
    sectionProxyAnchorId_.clear();
    for (auto* ray : branchGuideRays_) {
        if (ray) {
            removeItem(ray);
            delete ray;
        }
    }
    branchGuideRays_.clear();
    if (hoveredStationItem_) {
        hoveredStationItem_->setHoverHighlight(false);
        hoveredStationItem_ = nullptr;
    }
    if (previewLine_) {
        removeItem(previewLine_);
        delete previewLine_;
        previewLine_ = nullptr;
    }
    if (previewStationDot_) {
        removeItem(previewStationDot_);
        delete previewStationDot_;
        previewStationDot_ = nullptr;
    }
    if (previewSignalBoxDot_) {
        removeItem(previewSignalBoxDot_);
        delete previewSignalBoxDot_;
        previewSignalBoxDot_ = nullptr;
    }
    buildingLineStations_.clear();
    buildingLineSections_.clear();
    buildingLineHopCounts_.clear();
    hoveredBuildLineTargetId_.reset();
    extendingLineId_.reset();
    hoveredExtendLineTargetId_.reset();
    clearLinePreview(false);
    clearLinePreview(true);
    if (wasBranching) {
        emit branchingStateChanged(false);
    }
    if (hadPendingSection) {
        emit quickSectionConfigChanged();
    }
    if (hadBuildLine) {
        emit buildLineStateChanged();
    }
    if (hadExtendLine) {
        emit extendLineStateChanged();
    }
}

void NetworkScene::finishQuickSectionRound() {
    const bool hadPending = pendingSectionStart_.has_value();
    const bool hadBranching = branchingFromStation_.has_value();
    if (!hadPending && !hadBranching) {
        return;
    }
    clearTransientPreviews();
    if (!hadPending) {
        emit quickSectionConfigChanged();
    }
    emit reachabilityHintChanged(
        QStringLiteral("已结束本轮连线，可点击新起点继续，或点“退出”返回选择工具"),
        false);
}

void NetworkScene::mousePressEvent(QGraphicsSceneMouseEvent* event) {
    if (!bridge_) {
        QGraphicsScene::mousePressEvent(event);
        return;
    }

    if (branchingFromStation_) {
        if (event->button() == Qt::RightButton) {
            const bool depotMode = isBranchingDepot();
            const bool sbMode = (branchingKind_ == core::StationKind::SignalBox);
            clearTransientPreviews();
            suppressNextContextMenu_ = true;
            emit reachabilityHintChanged(
                depotMode ? tr("已结束新建列车所") : sbMode ? QStringLiteral("已结束新建信号场") : QStringLiteral("已结束新建车站"),
                false);
            event->accept();
            return;
        }
        if (event->button() == Qt::LeftButton) {
            const core::StationID fromId = *branchingFromStation_;
            const bool wasContinuous = branchingContinuous_;
            const core::StationKind kind = branchingKind_;
            const QPointF sp = snapBranchPositionSmart(fromId, event->scenePos(), false);
            clearTransientPreviews();
            emit reachabilityHintChanged(QString(), false);
            const bool shouldPrompt =
                wasContinuous ? AppSettings::instance().promptStationDialogOnContinuousBranch()
                              : true;
            const core::StationID newId =
                branchNewStationFrom(fromId, sp, shouldPrompt, true, kind);
            if (wasContinuous && !newId.empty()) {
                startBranchNewStationFrom(newId, true, kind);
            }
            event->accept();
            return;
        }
    }

    if (event->button() == Qt::RightButton) {
        if (toolMode_ == EditorTool::BuildLine && !buildingLineHopCounts_.empty()) {
            undoLastBuildLineSegment();
            suppressNextContextMenu_ = true;
            event->accept();
            return;
        }
        if (toolMode_ == EditorTool::QuickSection && pendingSectionStart_) {
            clearTransientPreviews();
            suppressNextContextMenu_ = true;
            emit reachabilityHintChanged(
                QStringLiteral("已结束本轮快速区间连接，可点击新起点继续，或按 Esc 退出快速区间"),
                false);
            event->accept();
            return;
        }
        if (toolMode_ == EditorTool::ExtendLine) {
            stopExtendLine();
            suppressNextContextMenu_ = true;
            event->accept();
            return;
        }
        QGraphicsScene::mousePressEvent(event);
        return;
    }

    if (event->button() == Qt::LeftButton && toolMode_ == EditorTool::ExtendLine && bridge_) {
        auto* stItem = stationItemAt(event->scenePos());
        if (stItem && extendingLineId_) {
            QString errMsg;
            if (!extendLineToStation(*extendingLineId_, stItem->stationId(), extendLineEnd_,
                                      &errMsg) &&
                !errMsg.isEmpty()) {
                QMessageBox::warning(nullptr, QStringLiteral("无法延长线路"), errMsg);
            }
        }
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        pendingKeyObjectStationId_.reset();
        preservedKeyPressStations_.clear();
        preservedKeyPressSections_.clear();
        if (toolMode_ == EditorTool::Select &&
            !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier))) {
            if (auto* clickedSt = stationItemAt(event->scenePos())) {
                const auto curSelSt = selectedStationIds();
                if (clickedSt->isSelected() && curSelSt.size() >= 2) {
                    pendingKeyObjectStationId_ = clickedSt->stationId();
                    pendingKeyObjectPressPos_ = event->scenePos();
                    preservedKeyPressStations_ = curSelSt;
                    preservedKeyPressSections_ = selectedSectionIds();
                }
            } else {
                bool onCpHandle = false;
                for (auto* it : items(event->scenePos())) {
                    if (it->type() == ControlPointHandleItem::Type) {
                        onCpHandle = true;
                        break;
                    }
                }
                const auto curSelSt = selectedStationIds();
                if (!onCpHandle && curSelSt.size() >= 2) {
                    std::unordered_set<core::StationID> selSet(curSelSt.begin(), curSelSt.end());
                    SectionGraphicsItem* secItem = nullptr;
                    const core::Section* sec = nullptr;
                    for (auto* it : items(event->scenePos())) {
                        if (it->type() != SectionGraphicsItem::Type) continue;
                        auto* candItem = static_cast<SectionGraphicsItem*>(it);
                        const core::Section* candSec =
                            bridge_->document().railwayNetwork.getSection(candItem->sectionId());
                        const bool touches =
                            candItem->isSelected() ||
                            (candSec && (selSet.count(candSec->startStationId) > 0 ||
                                         selSet.count(candSec->endStationId) > 0));
                        if (touches) {
                            secItem = candItem;
                            sec = candSec;
                            break;
                        }
                    }
                    if (secItem) {
                        {
                            auto isLockedSt = [this](const core::StationID& sid) {
                                if (!bridge_ || !bridge_->activeLayout()) return false;
                                auto it = bridge_->activeLayout()->stationLayouts.find(sid);
                                return it != bridge_->activeLayout()->stationLayouts.end() &&
                                       it->second.locked;
                            };
                            core::StationID anchorId;
                            double bestDist = std::numeric_limits<double>::max();
                            auto considerCandidate = [&](const core::StationID& sid) {
                                if (selSet.count(sid) == 0 || isLockedSt(sid)) return;
                                const QPointF p = stationCurrentPos(sid);
                                const double d = std::hypot(p.x() - event->scenePos().x(),
                                                            p.y() - event->scenePos().y());
                                if (d < bestDist) {
                                    bestDist = d;
                                    anchorId = sid;
                                }
                            };
                            if (sec) {
                                considerCandidate(sec->startStationId);
                                considerCandidate(sec->endStationId);
                            }
                            if (anchorId.empty()) {
                                for (const auto& sid : curSelSt) {
                                    considerCandidate(sid);
                                }
                            }
                            if (!anchorId.empty()) {
                                sectionProxyDragActive_ = true;
                                sectionProxyDragMoved_ = false;
                                sectionProxyPressedSectionId_ = secItem->sectionId();
                                sectionProxyPressScenePos_ = event->scenePos();
                                sectionProxyAnchorId_ = anchorId;
                                sectionProxyAnchorStartPos_ = stationCurrentPos(anchorId);
                                event->accept();
                                return;
                            }
                        }
                    }
                }
            }
        }
        const QPointF sp = constrainStationDragPosition(event->scenePos());

        if (toolMode_ != EditorTool::AddStation && toolMode_ != EditorTool::AddSignalBox && toolMode_ != EditorTool::AddDepot &&
            toolMode_ != EditorTool::Pan && toolMode_ != EditorTool::QuickSection &&
            toolMode_ != EditorTool::SlideAlongSection &&
            !hasInteractiveItemAt(event->scenePos())) {
            setHighlightedTrainRoute(std::nullopt);
            if (toolMode_ != EditorTool::Select) {
                clearTransientPreviews();
                setToolMode(EditorTool::Select);
                clearSelection();
                emit blankCanvasClicked();
                event->accept();
                return;
            }
            emit blankCanvasClicked();
            QGraphicsScene::mousePressEvent(event);
            return;
        }

        if (toolMode_ == EditorTool::SlideAlongSection) {
            if (!hasInteractiveItemAt(event->scenePos())) {
                clearSelection();
                emit blankCanvasClicked();
                event->accept();
                return;
            }
            if (auto* stItem = stationItemAt(event->scenePos())) {
                if (selectedStationIds() != std::vector<core::StationID>{stItem->stationId()}) {
                    selectEntities({stItem->stationId()}, {});
                }
            }
            QGraphicsScene::mousePressEvent(event);
            return;
        }

        if (toolMode_ == EditorTool::QuickSection) {
            if (auto* stItem = stationItemAt(event->scenePos())) {
                const QColor lineCol =
                    (quickSectionActionMode_ == QuickSectionActionMode::Modify)
                        ? QColor("#F59E0B")
                        : QColor("#2563EB");
                if (!pendingSectionStart_) {
                    pendingSectionStart_ = stItem->stationId();
                    previewLine_ = addLine(QLineF(stItem->pos(), event->scenePos()),
                                           QPen(lineCol, 2.2, Qt::DashLine));
                    previewLine_->setZValue(5.0);
                    emit quickSectionConfigChanged();
                    event->accept();
                    return;
                }

                const core::StationID fromId = *pendingSectionStart_;
                const core::StationID toId = stItem->stationId();
                if (fromId == toId) {
                    emit reachabilityHintChanged(
                        QStringLiteral("起点站与终点站不能相同（禁止自环区间）"), true);
                    event->accept();
                    return;
                }

                clearTransientPreviews();
                const bool ok = (quickSectionActionMode_ == QuickSectionActionMode::Create)
                                    ? quickCreateSectionBetween(fromId, toId)
                                    : quickModifySectionsBetween(fromId, toId);
                const core::StationID nextAnchor = ok ? toId : fromId;
                pendingSectionStart_ = nextAnchor;
                previewLine_ = addLine(QLineF(stationCurrentPos(nextAnchor), event->scenePos()),
                                       QPen(lineCol, 2.2, Qt::DashLine));
                previewLine_->setZValue(5.0);
                emit quickSectionConfigChanged();
                if (ok) {
                    const auto* stTo = bridge_->document().railwayNetwork.getStation(toId);
                    const QString toName =
                        stTo ? QtSessionBridge::toQString(stTo->name)
                             : QtSessionBridge::toQString(toId);
                    emit reachabilityHintChanged(
                        QStringLiteral("已%1至 %2，继续点选下一站可连续%1，右键结束本轮")
                            .arg(quickSectionActionMode_ == QuickSectionActionMode::Create
                                     ? QStringLiteral("连接")
                                     : QStringLiteral("修改"),
                                 toName),
                        false);
                }
                event->accept();
                return;
            }

            if (pendingSectionStart_) {
                clearTransientPreviews();
                if (!hasInteractiveItemAt(event->scenePos())) {
                    event->accept();
                    return;
                }
            }
            QGraphicsScene::mousePressEvent(event);
            return;
        }

        if (toolMode_ == EditorTool::AddStation) {
            const std::string newId = bridge_->session().generateId("st");
            core::Station st;
            st.id = newId;
            const std::string stName =
                "新车站 " + std::to_string(bridge_->document().railwayNetwork.stations().size() + 1);
            st.name = stName;
            st.level = defaultNewStationLevel_;
            auto cmd = std::make_unique<app::CreateStationCommand>(
                std::move(st), bridge_->activeLayoutId(), core::Point2D{sp.x(), sp.y()});
            if (bridge_->execute(std::move(cmd), false).success) {
                selectEntities({newId}, {});
                if (AppSettings::instance().promptRenameOnAddStation()) {
                    requestInlineRenameStation(newId);
                } else {
                    emit reachabilityHintChanged(
                        QStringLiteral("已放置 %1（可继续点击连续放站，双击车站或点击上方“批量命名…”改名）")
                            .arg(QtSessionBridge::toQString(stName)),
                        false);
                }
            }
            event->accept();
            return;
        }

        if (toolMode_ == EditorTool::AddSignalBox) {
            createSignalBoxAt(sp, true);
            event->accept();
            return;
        }

        if (toolMode_ == EditorTool::AddDepot) {
            createDepotAt(sp, true);
            event->accept();
            return;
        }

        if (toolMode_ == EditorTool::AddSection) {
            auto* stItem = stationItemAt(event->scenePos());
            if (!stItem) {
                clearTransientPreviews();
                event->accept();
                return;
            }
            if (!pendingSectionStart_) {
                pendingSectionStart_ = stItem->stationId();
                previewLine_ = addLine(QLineF(stItem->pos(), event->scenePos()),
                                       QPen(QColor("#2563EB"), 2.0, Qt::DashLine));
                previewLine_->setZValue(5.0);
                emit quickSectionConfigChanged();
                event->accept();
                return;
            }

            const core::StationID fromId = *pendingSectionStart_;
            const core::StationID toId = stItem->stationId();
            clearTransientPreviews();

            if (fromId == toId) {
                QMessageBox::warning(nullptr, QStringLiteral("无效操作"),
                                     QStringLiteral("起点站与终点站不能相同（禁止自环区间）。"));
                event->accept();
                return;
            }

            CreateSectionDialog dlg(bridge_->document().railwayNetwork, fromId, toId, activeNetId_);
            if (dlg.exec() == QDialog::Accepted) {
                const auto mode = dlg.selectedMode();
                const auto netId = dlg.selectedNetId();
                const auto name = dlg.sectionName();
                const auto runTime = dlg.baseRunTime();

                if (mode == CreateSectionDialog::Mode::DoubleTrack) {
                    const auto id1 = bridge_->session().generateId("sec");
                    const auto id2 = bridge_->session().generateId("sec");
                    auto macro = app::buildCreateDoubleTrackCommand(
                        bridge_->document(), fromId, toId, netId, id1, id2, name, runTime,
                        bridge_->activeLayoutId(),
                        AppSettings::instance().defaultDoubleTrackHandedness());
                    bridge_->execute(std::move(macro), false);
                } else {
                    core::Section sec;
                    sec.id = bridge_->session().generateId("sec");
                    sec.name = name;
                    sec.startStationId = fromId;
                    sec.endStationId = toId;
                    sec.baseRunTime = runTime;
                    sec.sectionNetId = netId;
                    if (mode == CreateSectionDialog::Mode::Bidirectional) {
                        sec.direction = core::SectionDirection::Bidirectional;
                    } else if (mode == CreateSectionDialog::Mode::ForwardOnly) {
                        sec.direction = core::SectionDirection::ForwardOnly;
                    } else {
                        sec.direction = core::SectionDirection::BackwardOnly;
                    }
                    bridge_->execute(
                        std::make_unique<app::CreateSectionCommand>(std::move(sec),
                                                                    bridge_->activeLayoutId()),
                        false);
                }
            }
            event->accept();
            return;
        }

        if (toolMode_ == EditorTool::SplitSection) {
            auto* secItem = sectionItemAt(event->scenePos());
            if (secItem) {
                const std::string stId = bridge_->session().generateId("st");
                const std::string secL = bridge_->session().generateId("sec");
                const std::string secR = bridge_->session().generateId("sec");
                const std::string stName =
                    "新车站 " +
                    std::to_string(bridge_->document().railwayNetwork.stations().size() + 1);
                auto macro = app::buildSplitSectionWithStationCommand(
                    bridge_->document(), secItem->sectionId(), stId, stName,
                    core::Point2D{sp.x(), sp.y()}, secL, secR, bridge_->activeLayoutId(),
                    defaultNewStationLevel_);
                if (bridge_->execute(std::move(macro), false).success) {
                    selectEntities({stId}, {});
                    requestInlineRenameStation(stId);
                }
            }
            event->accept();
            return;
        }

        if (toolMode_ == EditorTool::BuildLine) {
            auto* stItem = stationItemAt(event->scenePos());
            const auto& net = bridge_->document().railwayNetwork;
            core::StationID clickedId;
            const core::Section* hit = nullptr;
            if (stItem) {
                clickedId = stItem->stationId();
            } else if (!buildingLineStations_.empty()) {
                const auto& from = buildingLineStations_.back();
                // 相邻轨道的命中区域可能重叠，按到实际轨迹的距离选择。
                double best = std::numeric_limits<double>::infinity();
                for (auto* item : items(event->scenePos())) {
                    if (item->type() != SectionGraphicsItem::Type) continue;
                    auto* track = static_cast<SectionGraphicsItem*>(item);
                    const auto* sec = net.getSection(track->sectionId());
                    if (!sec || (sec->startStationId != from && sec->endStationId != from)) continue;
                    const auto& to = sec->startStationId == from ? sec->endStationId : sec->startStationId;
                    for (auto* candidate : traversableSections(net, from, to)) {
                        if (candidate->sectionNetId != sec->sectionNetId) continue;
                        const auto pos = track->mapFromScene(event->scenePos());
                        const auto points = track->renderedPath().toSubpathPolygons();
                        for (const auto& poly : points) {
                            for (qsizetype i = 1; i < poly.size(); ++i) {
                                const auto delta = poly[i] - poly[i - 1];
                                const double len2 = QPointF::dotProduct(delta, delta);
                                if (len2 == 0) continue;
                                const double t = QPointF::dotProduct(pos - poly[i - 1], delta) / len2;
                                const auto nearPoint = poly[i - 1] + delta * std::clamp(t, 0., 1.);
                                const double distance = QLineF(pos, nearPoint).length();
                                if (distance >= best) continue;
                                best = distance;
                                hit = candidate;
                                clickedId = to;
                            }
                        }
                    }
                }
            }
            if (clickedId.empty()) {
                event->accept();
                return;
            }
            if (buildingLineStations_.empty()) {
                buildingLineStations_.push_back(clickedId);
                QPainterPath p;
                p.moveTo(stItem->pos());
                setLinePreview(p, false);
                emit buildLineStateChanged();
                event->accept();
                return;
            }

            const core::StationID& prevId = buildingLineStations_.back();
            if (prevId == clickedId) {
                event->accept();
                return;
            }

            if (hit) {
                buildingLineStations_.push_back(clickedId);
                buildingLineSections_.push_back(hit->id);
                buildingLineHopCounts_.push_back(1);
            } else if (buildLineMode_ == BuildLineMode::AutoRoute) {
                auto seg = findBuildLineAutoSegment(bridge_->document().railwayNetwork,
                                                    buildingLineStations_, clickedId,
                                                    buildLinePreferredNetId_, buildingLineSections_);
                if (!seg || seg->route.occurrences.size() < 2 ||
                    seg->route.sectionIds.empty()) {
                    QMessageBox::warning(
                        nullptr, QStringLiteral("无法自动寻路"),
                        QStringLiteral("上一站与所选终点之间没有合法有向路径，可先点选中间途经站或切换为逐站手选模式。"));
                    event->accept();
                    return;
                }
                for (std::size_t i = 1; i < seg->route.occurrences.size(); ++i) {
                    buildingLineStations_.push_back(seg->route.occurrences[i].stationId);
                }
                for (const auto& sid : seg->route.sectionIds) {
                    buildingLineSections_.push_back(sid);
                }
                buildingLineHopCounts_.push_back(seg->route.sectionIds.size());
            } else {
                const auto validSecs = traversableSections(net, prevId, clickedId);

                if (validSecs.empty()) {
                    QMessageBox::warning(nullptr, QStringLiteral("无法连接"),
                                         QStringLiteral("上一站与所选车站之间没有方向合法的区间。"));
                    event->accept();
                    return;
                }

                core::SectionID chosenSecId;
                const auto preferred = std::find_if(validSecs.begin(), validSecs.end(),
                    [this](const auto* s) { return s->sectionNetId == buildLinePreferredNetId_; });
                if (preferred != validSecs.end()) {
                    chosenSecId = (*preferred)->id;
                } else if (validSecs.size() == 1) {
                    chosenSecId = validSecs.front()->id;
                } else {
                    QMenu pickMenu;
                    for (const core::Section* s : validSecs) {
                        const auto* sn = net.getSectionNet(s->sectionNetId);
                        const QString label = QStringLiteral("%1 (%2)")
                                                  .arg(QtSessionBridge::toQString(
                                                           s->name.empty() ? s->id : s->name),
                                                       QtSessionBridge::toQString(sn ? sn->name : s->sectionNetId));
                        QAction* act = pickMenu.addAction(label);
                        act->setData(QtSessionBridge::toQString(s->id));
                    }
                    QAction* chosen = pickMenu.exec(event->screenPos());
                    if (!chosen) {
                        event->accept();
                        return;
                    }
                    chosenSecId = QtSessionBridge::fromQString(chosen->data().toString());
                }

                buildingLineStations_.push_back(clickedId);
                buildingLineSections_.push_back(chosenSecId);
                buildingLineHopCounts_.push_back(1);
            }

            setLinePreview(buildSectionsPreviewPainterPath(buildingLineSections_, buildingLineStations_), false);
            updateBuildLineHoverPreview(nullptr);
            emit buildLineStateChanged();
            event->accept();
            return;
        }

        if (toolMode_ == EditorTool::PickRoute) {
            if (auto* stItem = stationItemAt(event->scenePos())) {
                emit routePickStationClicked(QtSessionBridge::toQString(stItem->stationId()));
                event->accept();
                return;
            }
            if (auto* secItem = sectionItemAt(event->scenePos())) {
                emit routePickSectionClicked(QtSessionBridge::toQString(secItem->sectionId()));
                event->accept();
                return;
            }
            event->accept();
            return;
        }
    }

    QGraphicsScene::mousePressEvent(event);
}

void NetworkScene::mouseMoveEvent(QGraphicsSceneMouseEvent* event) {
    if (sectionProxyDragActive_) {
        const QPointF rawDelta = event->scenePos() - sectionProxyPressScenePos_;
        if (!sectionProxyDragMoved_ && std::hypot(rawDelta.x(), rawDelta.y()) >= 2.0) {
            sectionProxyDragMoved_ = true;
            beginStationDrag(sectionProxyAnchorId_);
        }
        if (sectionProxyDragMoved_ && draggingStations_) {
            const QPointF snappedAnchor = constrainStationDragPosition(
                sectionProxyAnchorId_, sectionProxyAnchorStartPos_ + rawDelta);
            const QPointF delta = snappedAnchor - sectionProxyAnchorStartPos_;
            for (const auto& [sid, startPos] : dragStartPositions_) {
                if (auto* item = findStationItem(sid)) {
                    item->setPreviewPosDirect(startPos + delta);
                    onStationPreviewMoved(sid);
                }
            }
        }
        event->accept();
        return;
    }

    if ((toolMode_ == EditorTool::AddSection || toolMode_ == EditorTool::QuickSection) &&
        pendingSectionStart_) {
        if (previewLine_) {
            previewLine_->setLine(QLineF(stationCurrentPos(*pendingSectionStart_), event->scenePos()));
        }
        auto* stItem = stationItemAt(event->scenePos());
        if (hoveredStationItem_ && hoveredStationItem_ != stItem) {
            hoveredStationItem_->setHoverHighlight(false);
            hoveredStationItem_ = nullptr;
        }
        if (stItem && stItem->stationId() != *pendingSectionStart_) {
            hoveredStationItem_ = stItem;
            hoveredStationItem_->setHoverHighlight(true);
            if (previewLine_) {
                previewLine_->setPen(QPen(QColor("#10B981"), 2.4, Qt::DashLine));
            }
        } else if (previewLine_) {
            const QColor baseCol =
                (toolMode_ == EditorTool::QuickSection &&
                 quickSectionActionMode_ == QuickSectionActionMode::Modify)
                    ? QColor("#F59E0B")
                    : QColor("#2563EB");
            previewLine_->setPen(QPen(baseCol, 2.0, Qt::DashLine));
        }
    } else if (branchingFromStation_) {
        const QPointF origin = stationCurrentPos(*branchingFromStation_);
        double angleDeg = 0.0;
        const QPointF sp =
            snapBranchPositionSmart(*branchingFromStation_, event->scenePos(), true, &angleDeg);
        if (previewLine_) {
            previewLine_->setLine(QLineF(origin, sp));
        }
        if (previewStationDot_) {
            previewStationDot_->setPos(sp);
        }
        if (previewSignalBoxDot_) {
            previewSignalBoxDot_->setPos(sp);
        }
        const double distPx = std::hypot(sp.x() - origin.x(), sp.y() - origin.y());
        const bool isSbBranch = (branchingKind_ == core::StationKind::SignalBox);
        const QString prefix =
            isBranchingDepot() ? tr("引出列车所") : isSbBranch ? (branchingContinuous_ ? QStringLiteral("连续引出信号场")
                                               : QStringLiteral("从此站引出新信号场"))
                       : (branchingContinuous_ ? QStringLiteral("连续新建车站")
                                               : QStringLiteral("从此站引出新车站"));
        emit reachabilityHintChanged(
            QStringLiteral("%1 [%2]：方向 %3° · 距离 %4px（Shift 锁八向 / Ctrl 自由，右键结束）")
                .arg(prefix, quickSectionTypeLabel(branchSectionType_))
                .arg(qRound(angleDeg))
                .arg(qRound(distPx)),
            false);
    } else if (toolMode_ == EditorTool::PickRoute && bridge_) {
        auto* stItem = stationItemAt(event->scenePos());
        if (hoveredStationItem_ && hoveredStationItem_ != stItem) {
            hoveredStationItem_->setHoverHighlight(false);
            hoveredStationItem_ = nullptr;
        }
        if (stItem) {
            hoveredStationItem_ = stItem;
            hoveredStationItem_->setHoverHighlight(true);
            const auto* st = bridge_->document().railwayNetwork.getStation(stItem->stationId());
            const QString targetName =
                st ? QtSessionBridge::toQString(st->name)
                   : QtSessionBridge::toQString(stItem->stationId());
            if (pickAnchorStationId_ && !pickAnchorStationId_->empty() &&
                *pickAnchorStationId_ != stItem->stationId()) {
                const auto reach = logic::PathFinder::checkReachability(
                    bridge_->document().railwayNetwork, *pickAnchorStationId_, stItem->stationId());
                if (reach.reachable) {
                    emit reachabilityHintChanged(
                        QStringLiteral("可达车站: %1").arg(targetName), false);
                } else {
                    emit reachabilityHintChanged(
                        QStringLiteral("不可达 (%1): %2")
                            .arg(targetName, QtSessionBridge::toQString(reach.reasonMessage)),
                        true);
                }
            } else {
                emit reachabilityHintChanged(QStringLiteral("点击加入路径: %1").arg(targetName),
                                             false);
            }
        }
    } else if (toolMode_ == EditorTool::BuildLine && bridge_) {
        auto* stItem = stationItemAt(event->scenePos());
        if (hoveredStationItem_ && hoveredStationItem_ != stItem) {
            hoveredStationItem_->setHoverHighlight(false);
            hoveredStationItem_ = nullptr;
        }
        if (stItem) {
            hoveredStationItem_ = stItem;
            hoveredStationItem_->setHoverHighlight(true);
            const core::StationID tid = stItem->stationId();
            if (!hoveredBuildLineTargetId_ || *hoveredBuildLineTargetId_ != tid) {
                hoveredBuildLineTargetId_ = tid;
                updateBuildLineHoverPreview(&tid);
            }
        } else if (hoveredBuildLineTargetId_) {
            hoveredBuildLineTargetId_.reset();
            updateBuildLineHoverPreview(nullptr);
        }
    } else if (toolMode_ == EditorTool::ExtendLine && bridge_) {
        auto* stItem = stationItemAt(event->scenePos());
        if (hoveredStationItem_ && hoveredStationItem_ != stItem) {
            hoveredStationItem_->setHoverHighlight(false);
            hoveredStationItem_ = nullptr;
        }
        if (stItem) {
            hoveredStationItem_ = stItem;
            hoveredStationItem_->setHoverHighlight(true);
            const core::StationID tid = stItem->stationId();
            if (!hoveredExtendLineTargetId_ || *hoveredExtendLineTargetId_ != tid) {
                hoveredExtendLineTargetId_ = tid;
                updateExtendLineHoverPreview(&tid);
            }
        } else if (hoveredExtendLineTargetId_) {
            hoveredExtendLineTargetId_.reset();
            updateExtendLineHoverPreview(nullptr);
        }
    }
    QGraphicsScene::mouseMoveEvent(event);
}

void NetworkScene::mouseReleaseEvent(QGraphicsSceneMouseEvent* event) {
    if (event->button() == Qt::LeftButton && sectionProxyDragActive_) {
        const bool moved = sectionProxyDragMoved_;
        const core::SectionID clickedSec = sectionProxyPressedSectionId_;
        sectionProxyDragActive_ = false;
        sectionProxyDragMoved_ = false;
        sectionProxyPressedSectionId_.clear();
        sectionProxyAnchorId_.clear();
        if (moved) {
            endStationDrag();
        } else if (!clickedSec.empty()) {
            selectEntities({}, {clickedSec});
        }
        event->accept();
        return;
    }

    QGraphicsScene::mouseReleaseEvent(event);
    if (event->button() == Qt::LeftButton && pendingKeyObjectStationId_) {
        const core::StationID clickedId = *pendingKeyObjectStationId_;
        const double moveDist = std::hypot(event->scenePos().x() - pendingKeyObjectPressPos_.x(),
                                           event->scenePos().y() - pendingKeyObjectPressPos_.y());
        const auto savedSt = preservedKeyPressStations_;
        const auto savedSec = preservedKeyPressSections_;
        pendingKeyObjectStationId_.reset();
        preservedKeyPressStations_.clear();
        preservedKeyPressSections_.clear();

        if (moveDist < 3.0 && savedSt.size() >= 2) {
            selectEntities(savedSt, savedSec);
            setKeyStationId(clickedId);
        }
    }
}

void NetworkScene::mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) {
    if (toolMode_ == EditorTool::BuildLine && buildingLineStations_.size() >= 2) {
        finishBuildLine();
        event->accept();
        return;
    }
    QGraphicsScene::mouseDoubleClickEvent(event);
}

void NetworkScene::finishBuildLine(const std::optional<QString>& overrideName) {
    if (!bridge_ || buildingLineStations_.size() < 2) {
        clearTransientPreviews();
        return;
    }
    bool ok = false;
    QString lineName;
    if (overrideName.has_value()) {
        lineName = overrideName->trimmed();
        ok = !lineName.isEmpty();
    } else {
        lineName = QInputDialog::getText(
            nullptr, QStringLiteral("创建逻辑线路"), QStringLiteral("线路名称:"),
            QLineEdit::Normal,
            QStringLiteral("线路 %1").arg(bridge_->document().railwayNetwork.lines().size() + 1),
            &ok);
    }

    if (ok && !lineName.trimmed().isEmpty()) {
        core::Line line;
        line.id = bridge_->session().generateId("line");
        line.name = QtSessionBridge::fromQString(lineName.trimmed());
        line.stationIds = buildingLineStations_;
        line.sectionIds = buildingLineSections_;
        app::populateLineReverseSections(bridge_->document().railwayNetwork, line,
                                         buildLineIncludeReverse_);
        bridge_->execute(
            std::make_unique<app::CreateLineCommand>(std::move(line), bridge_->activeLayoutId()),
            false);
    }
    clearTransientPreviews();
    setToolMode(EditorTool::Select);
}

void NetworkScene::cycleOverlappingParallelSection() {
    if (!bridge_) return;
    const auto selSecs = selectedSectionIds();
    if (selSecs.size() != 1) return;
    const core::Section* cur = bridge_->document().railwayNetwork.getSection(selSecs.front());
    if (!cur) return;

    const auto peers =
        bridge_->document().railwayNetwork.getSectionsBetween(cur->startStationId, cur->endStationId);
    if (peers.size() <= 1) return;

    std::vector<core::SectionID> sortedIds;
    for (const auto* s : peers) {
        if (findSectionItem(s->id) && findSectionItem(s->id)->isVisible()) {
            sortedIds.push_back(s->id);
        }
    }
    if (sortedIds.size() <= 1) return;
    std::sort(sortedIds.begin(), sortedIds.end());

    auto it = std::find(sortedIds.begin(), sortedIds.end(), cur->id);
    std::size_t nextIdx = (it == sortedIds.end()) ? 0 : (static_cast<std::size_t>(it - sortedIds.begin()) + 1) % sortedIds.size();
    selectEntities({}, {sortedIds[nextIdx]});
}

void NetworkScene::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) {
        const bool wasBranching = branchingFromStation_.has_value();
        if (toolMode_ == EditorTool::BuildLine && buildingLineStations_.size() >= 2) {
            finishBuildLine();
        } else if (toolMode_ == EditorTool::Select && !wasBranching) {
            clearTransientPreviews();
            clearSelection();
            setHighlightedTrainRoute(std::nullopt);
            emit blankCanvasClicked();
        } else {
            clearTransientPreviews();
            setToolMode(EditorTool::Select);
        }
        if (wasBranching) {
            emit reachabilityHintChanged(QString(), false);
        }
        event->accept();
        return;
    }

    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        if (toolMode_ == EditorTool::BuildLine && buildingLineStations_.size() >= 2) {
            finishBuildLine();
            event->accept();
            return;
        }
    }

    if (event->key() == Qt::Key_Tab) {
        cycleOverlappingParallelSection();
        event->accept();
        return;
    }

    if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
        if (toolMode_ == EditorTool::BuildLine && event->key() == Qt::Key_Backspace &&
            undoLastBuildLineSegment()) {
            event->accept();
            return;
        }
        deleteSelectedEntities();
        event->accept();
        return;
    }

    // 方向键微调选中车站位置
    if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right ||
        event->key() == Qt::Key_Up || event->key() == Qt::Key_Down) {
        const auto selSt = selectedStationIds();
        if (!selSt.empty() && bridge_ && bridge_->activeLayout()) {
            const double baseStep =
                bridge_->activeLayout()->layoutConfig.snapToGrid
                    ? bridge_->activeLayout()->layoutConfig.gridSize
                    : 2.0;
            const double step = (event->modifiers() & Qt::ShiftModifier) ? baseStep * 5.0 : baseStep;
            double dx = 0.0, dy = 0.0;
            if (event->key() == Qt::Key_Left) dx = -step;
            if (event->key() == Qt::Key_Right) dx = step;
            if (event->key() == Qt::Key_Up) dy = -step;
            if (event->key() == Qt::Key_Down) dy = step;

            std::unordered_map<core::StationID, core::Point2D> nextPos;
            for (const auto& sid : selSt) {
                const QPointF p = stationCurrentPos(sid);
                nextPos[sid] = core::Point2D{p.x() + dx, p.y() + dy};
            }
            bridge_->execute(
                std::make_unique<app::MoveStationCommand>(bridge_->activeLayoutId(),
                                                          std::move(nextPos), "方向键微调车站"),
                true);
            event->accept();
            return;
        }
    }

    // 快捷键调整选中普通车站等级：+/=（+1）、-（-1）、0~9（直设 0~9 级）、~/反引号（直设 10 级）
    const Qt::KeyboardModifiers km = event->modifiers();
    if (bridge_ && !km.testFlag(Qt::ControlModifier) && !km.testFlag(Qt::AltModifier)) {
        std::optional<int> deltaLvl;
        std::optional<int> absLvl;
        const int key = event->key();
        if (key == Qt::Key_Plus || key == Qt::Key_Equal) {
            deltaLvl = 1;
        } else if (key == Qt::Key_Minus) {
            deltaLvl = -1;
        } else if (key >= Qt::Key_0 && key <= Qt::Key_9) {
            absLvl = key - Qt::Key_0;
        } else if (key == Qt::Key_AsciiTilde || key == Qt::Key_QuoteLeft) {
            absLvl = core::StationLevelConfig::kMaxLevel;
        }

        if (deltaLvl.has_value() || absLvl.has_value()) {
            const auto selSt = selectedStationIds();
            if (!selSt.empty()) {
                const auto& net = bridge_->document().railwayNetwork;
                std::vector<core::Station> changed;
                for (const auto& sid : selSt) {
                    const core::Station* orig = net.getStation(sid);
                    if (!orig || !orig->isPassengerStation()) continue;
                    const int targetLvl = std::clamp(
                        absLvl.has_value() ? *absLvl : (orig->level + *deltaLvl),
                        core::StationLevelConfig::kMinLevel,
                        core::StationLevelConfig::kMaxLevel);
                    if (targetLvl == orig->level) continue;
                    core::Station upd = *orig;
                    upd.level = targetLvl;
                    changed.push_back(std::move(upd));
                }

                if (!changed.empty()) {
                    if (changed.size() == 1) {
                        bridge_->execute(
                            std::make_unique<app::ModifyStationCommand>(std::move(changed.front())),
                            false);
                    } else {
                        auto macro = std::make_unique<app::MacroCommand>("批量调整车站等级");
                        for (auto& upd : changed) {
                            macro->addCommand(
                                std::make_unique<app::ModifyStationCommand>(std::move(upd)));
                        }
                        bridge_->execute(std::move(macro), false);
                    }
                    const auto& lvlCfg = bridge_->document().railwayNetwork.stationLevelConfig();
                    if (absLvl.has_value()) {
                        emit reachabilityHintChanged(
                            QStringLiteral("已将 %1 个选中车站设为 %2 级（%3）")
                                .arg(changed.size())
                                .arg(*absLvl)
                                .arg(QtSessionBridge::toQString(lvlCfg.getName(*absLvl))),
                            false);
                    } else {
                        emit reachabilityHintChanged(
                            QStringLiteral("已将 %1 个选中车站等级 %2")
                                .arg(changed.size())
                                .arg(*deltaLvl > 0 ? QStringLiteral("+1") : QStringLiteral("-1")),
                            false);
                    }
                } else {
                    emit reachabilityHintChanged(
                        QStringLiteral("选中车站等级已达边界或信号场不支持调整等级"), false);
                }
                event->accept();
                return;
            }
        }
    }

    QGraphicsScene::keyPressEvent(event);
}

void NetworkScene::startAddSectionFrom(const core::StationID& stationId) {
    setToolMode(EditorTool::AddSection);
    pendingSectionStart_ = stationId;
    const QPointF p = stationCurrentPos(stationId);
    previewLine_ = addLine(QLineF(p, p), QPen(QColor("#2563EB"), 2.0, Qt::DashLine));
    previewLine_->setZValue(5.0);
    emit quickSectionConfigChanged();
}

void NetworkScene::startQuickSectionFrom(const core::StationID& stationId) {
    if (!bridge_ || !bridge_->document().railwayNetwork.getStation(stationId)) return;
    setToolMode(EditorTool::QuickSection);
    pendingSectionStart_ = stationId;
    const QPointF p = stationCurrentPos(stationId);
    const QColor lineCol =
        (quickSectionActionMode_ == QuickSectionActionMode::Modify)
            ? QColor("#F59E0B")
            : QColor("#2563EB");
    previewLine_ = addLine(QLineF(p, p), QPen(lineCol, 2.2, Qt::DashLine));
    previewLine_->setZValue(5.0);
    emit quickSectionConfigChanged();
}

void NetworkScene::startBranchNewStationFrom(const core::StationID& stationId,
                                             bool continuous,
                                             core::StationKind kind) {
    if (!bridge_ || !bridge_->document().railwayNetwork.getStation(stationId)) return;
    setToolMode(EditorTool::Select);
    clearTransientPreviews();
    branchingFromStation_ = stationId;
    branchingContinuous_ = continuous;
    branchingKind_ = kind;

    const QPointF p = stationCurrentPos(stationId);
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kRayLen = 2400.0;
    QPen rayPen(QColor(148, 163, 184, 110), 1.0, Qt::DotLine);
    rayPen.setCosmetic(true);
    for (int i = 0; i < 8; ++i) {
        const double ang = static_cast<double>(i) * (kPi / 4.0);
        const QPointF endPt(p.x() + kRayLen * std::cos(ang), p.y() + kRayLen * std::sin(ang));
        auto* ray = addLine(QLineF(p, endPt), rayPen);
        ray->setZValue(3.5);
        branchGuideRays_.push_back(ray);
    }

    const QPointF initialTarget(p.x() + 120.0, p.y());
    const bool depot = kind == core::StationKind::Depot;
    const bool isSb = (kind == core::StationKind::SignalBox);
    const QColor lineCol = depot ? QColor("#365B78") : isSb ? QColor("#0F766E") : QColor("#2563EB");
    previewLine_ = addLine(QLineF(p, initialTarget), QPen(lineCol, 2.0, Qt::DashLine));
    previewLine_->setZValue(5.0);

    if (isSb || depot) {
        QPolygonF diamond;
        diamond << QPointF(0.0, -7.0) << QPointF(7.0, 0.0)
                << QPointF(0.0, 7.0) << QPointF(-7.0, 0.0);
        if (depot) diamond = QPolygonF(QRectF(-6, -6, 12, 12));
        previewSignalBoxDot_ = addPolygon(diamond, QPen(lineCol, 2.0),
                                          QBrush(QColor(204, 251, 241, 230)));
        previewSignalBoxDot_->setPos(initialTarget);
        previewSignalBoxDot_->setZValue(6.0);
    } else {
        previewStationDot_ = addEllipse(QRectF(-6.0, -6.0, 12.0, 12.0),
                                        QPen(lineCol, 2.0),
                                        QBrush(QColor(255, 255, 255, 220)));
        previewStationDot_->setPos(initialTarget);
        previewStationDot_->setZValue(6.0);
    }

    emit branchingStateChanged(true);
    const QString prefix =
        depot ? tr("引出列车所") : isSb ? (continuous ? QStringLiteral("连续引出信号场")
                           : QStringLiteral("从此站引出新信号场"))
             : (continuous ? QStringLiteral("连续新建车站")
                           : QStringLiteral("从此站引出新车站"));
    emit reachabilityHintChanged(
        QStringLiteral("%1 [%2]：保留八向/延长线/对齐吸附（Shift 锁八向 / Ctrl 自由），右键结束")
            .arg(prefix, quickSectionTypeLabel(branchSectionType_)),
        false);
}

core::StationID NetworkScene::branchNewStationFrom(const core::StationID& fromStationId,
                                                     const QPointF& targetScenePos,
                                                     bool openInlineRename,
                                                     bool alreadySnapped,
                                                     core::StationKind kind) {
    if (!bridge_) return {};
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;
    if (!net.getStation(fromStationId)) return {};

    const QPointF sp =
        alreadySnapped ? targetScenePos
                       : snapBranchPositionSmart(fromStationId, targetScenePos, false);
    const bool depot = kind == core::StationKind::Depot;
    const bool isSb = (kind == core::StationKind::SignalBox);
    const core::StationID newId =
        bridge_->session().generateId(depot ? "depot" : isSb ? "sb" : "st");

    core::SectionNetID netId = activeNetId_;
    const core::SectionNet* chosenNet = net.getSectionNet(netId);
    if (!chosenNet) {
        netId = core::RailwayNetwork::kDefaultNetId;
        chosenNet = net.getSectionNet(netId);
    }

    QuickSectionType effectiveType = branchSectionType_;
    if (effectiveType == QuickSectionType::DoubleTrack && (!chosenNet || !chosenNet->isDoubleLine)) {
        emit reachabilityHintChanged(
            QStringLiteral("当前区间网为单线网，无法创建对向双线连接"), true);
        return {};
    }

    auto macro = std::make_unique<app::MacroCommand>(
        depot ? "引出列车所" : isSb ? "从此站引出信号场" : "从此站引出新车站");

    core::Station st;
    st.id = newId;
    st.kind = kind;
    if (isSb || depot) {
        int sbCount = 0;
        for (const auto& [_, existing] : net.stations()) {
            if (existing.kind == kind) ++sbCount;
        }
        st.name = std::string(depot ? "列车所 " : "信号场 ") + std::to_string(sbCount + 1);
        st.level = 0;
    } else {
        st.name = "新车站 " + std::to_string(net.stations().size() + 1);
        st.level = defaultNewStationLevel_;
    }
    macro->addCommand(std::make_unique<app::CreateStationCommand>(
        std::move(st), bridge_->activeLayoutId(), core::Point2D{sp.x(), sp.y()}));

    if (effectiveType == QuickSectionType::DoubleTrack) {
        const auto handedness = AppSettings::instance().defaultDoubleTrackHandedness();
        const double fwdOff = app::doubleTrackOffsetForDirection(
            core::SectionDirection::ForwardOnly, handedness, 4.0);
        const double bwdOff = app::doubleTrackOffsetForDirection(
            core::SectionDirection::BackwardOnly, handedness, 4.0);

        core::Section fwd;
        fwd.id = bridge_->session().generateId("sec");
        fwd.name = "正向线";
        fwd.startStationId = fromStationId;
        fwd.endStationId = newId;
        fwd.direction = core::SectionDirection::ForwardOnly;
        fwd.sectionNetId = netId;

        core::Section bwd;
        bwd.id = bridge_->session().generateId("sec");
        bwd.name = "反向线";
        bwd.startStationId = fromStationId;
        bwd.endStationId = newId;
        bwd.direction = core::SectionDirection::BackwardOnly;
        bwd.sectionNetId = netId;

        macro->addCommand(std::make_unique<app::CreateSectionCommand>(
            std::move(fwd), bridge_->activeLayoutId(), fwdOff));
        macro->addCommand(std::make_unique<app::CreateSectionCommand>(
            std::move(bwd), bridge_->activeLayoutId(), bwdOff));
    } else {
        core::Section sec;
        sec.id = bridge_->session().generateId("sec");
        sec.startStationId = fromStationId;
        sec.endStationId = newId;
        if (effectiveType == QuickSectionType::ForwardOnly) {
            sec.direction = core::SectionDirection::ForwardOnly;
        } else if (effectiveType == QuickSectionType::BackwardOnly) {
            sec.direction = core::SectionDirection::BackwardOnly;
        } else {
            sec.direction = core::SectionDirection::Bidirectional;
        }
        sec.sectionNetId = netId;
        macro->addCommand(std::make_unique<app::CreateSectionCommand>(
            std::move(sec), bridge_->activeLayoutId(), 0.0));
    }

    if (bridge_->execute(std::move(macro), false).success) {
        selectEntities({newId}, {});
        if (openInlineRename) {
            requestInlineRenameStation(newId);
        }
        return newId;
    }
    return {};
}

bool NetworkScene::convertStationKind(const core::StationID& stationId,
                                        core::StationKind targetKind,
                                        bool interactive,
                                        bool autoConvertStops) {
    if (!bridge_) return false;
    const auto& doc = bridge_->document();
    const core::Station* st = doc.railwayNetwork.getStation(stationId);
    if (!st || st->kind == targetKind) return false;

    const auto impact = app::inspectStationKindConversionImpact(doc, stationId, targetKind);
    if (!impact.illegalTransitTrainIds.empty()) {
        const QString msg = tr("有 %1 趟列车自动穿行此站。转为列车所前，请先配置连通的通过线或调整车次径路。")
                                .arg(impact.illegalTransitTrainIds.size());
        if (interactive) QMessageBox::warning(views().isEmpty() ? nullptr : views().first()->window(),
                                              tr("无法转为列车所"), msg);
        emit reachabilityHintChanged(msg, true);
        return false;
    }
    if (!impact.endpointTrainIds.empty()) {
        QStringList trainNums;
        const std::size_t limit = std::min<std::size_t>(impact.endpointTrainIds.size(), 6);
        for (std::size_t i = 0; i < limit; ++i) {
            const auto& tid = impact.endpointTrainIds[i];
            auto it = doc.trains.find(tid);
            trainNums.push_back(it != doc.trains.end()
                                    ? QtSessionBridge::toQString(it->second.trainNumber)
                                    : QtSessionBridge::toQString(tid));
        }
        QString msg = QStringLiteral(
                          "无法降级为信号场：以下 %1 趟列车以此站作为始发或终到站（信号场不可作为运行路径首末站）：\n%2%3\n\n请先修改这些列车的径路后再尝试降级。")
                          .arg(impact.endpointTrainIds.size())
                          .arg(trainNums.join(QStringLiteral("、")),
                               impact.endpointTrainIds.size() > limit ? QStringLiteral(" 等")
                                                                      : QString());
        if (interactive) {
            QWidget* parentWidget = views().isEmpty() ? nullptr : views().first()->window();
            QMessageBox::warning(parentWidget, QStringLiteral("无法降级为信号场"), msg);
        }
        emit reachabilityHintChanged(
            QStringLiteral("有 %1 趟列车以此站为始发/终到站，无法降级为信号场")
                .arg(impact.endpointTrainIds.size()),
            true);
        return false;
    }

    bool convertStops = autoConvertStops;
    if (targetKind == core::StationKind::SignalBox &&
        (!impact.stoppingTrainIds.empty() || !impact.trackReferenceTrainIds.empty() || st->hasStationYard())) {
        if (!interactive && !autoConvertStops) return false;
        if (interactive) {
            QWidget* parentWidget = views().isEmpty() ? nullptr : views().first()->window();
            const auto ans = QMessageBox::question(
                parentWidget, tr("转为信号场"),
                tr("将清空站内股道及车次股道引用，并将 %1 趟列车的中途停车改为通过。此操作可单步撤销。继续吗？")
                    .arg(impact.stoppingTrainIds.size()),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (ans != QMessageBox::Yes) return false;
        }
        convertStops = true;
    }

    auto cmdRes = app::buildConvertStationKindCommand(
        doc, stationId, targetKind, targetKind == core::StationKind::Station ? defaultNewStationLevel_ : 0, convertStops);
    if (!cmdRes.success) {
        if (interactive) {
            QWidget* parentWidget = views().isEmpty() ? nullptr : views().first()->window();
            QMessageBox::warning(parentWidget, QStringLiteral("类型转换失败"),
                                 QtSessionBridge::toQString(cmdRes.errorMessage));
        }
        return false;
    }
    return bridge_->execute(std::move(cmdRes.value), false).success;
}

namespace {
core::Section quickCandidate(const core::StationID& from, const core::StationID& to,
                             const core::SectionNetID& id, QuickSectionType type) {
    core::Section sec;
    sec.startStationId = from;
    sec.endStationId = to;
    sec.sectionNetId = id;
    sec.direction = type == QuickSectionType::Bidirectional ? core::SectionDirection::Bidirectional
                  : type == QuickSectionType::BackwardOnly ? core::SectionDirection::BackwardOnly
                                                           : core::SectionDirection::ForwardOnly;
    return sec;
}

bool canQuickConnect(const core::RailwayNetwork& net, const core::SectionNet& target,
                     core::Section candidate, QuickSectionType type) {
    if (!net.validateSectionPlacementInNet(candidate).success) return false;
    if (type != QuickSectionType::DoubleTrack) return true;
    candidate.direction = core::SectionDirection::BackwardOnly;
    return target.isDoubleLine && net.validateSectionPlacementInNet(candidate).success;
}

bool availableNetName(const core::RailwayNetwork& net, const QString& name) {
    return !name.isEmpty() && std::none_of(net.sectionNets().begin(), net.sectionNets().end(),
        [&](const auto& entry) { return QtSessionBridge::toQString(entry.second.name).trimmed() == name; });
}
}  // namespace

std::vector<core::SectionNetID> NetworkScene::findCompatibleSectionNetsForQuickCreate(
    const core::StationID& fromId, const core::StationID& toId, QuickSectionType type) const {
    std::vector<core::SectionNetID> ids;
    if (!bridge_ || fromId == toId) return ids;
    const auto& net = bridge_->document().railwayNetwork;
    if (!net.getStation(fromId) || !net.getStation(toId)) return ids;
    const auto current = net.getSectionNet(quickSectionNetId_) ? quickSectionNetId_
                                                              : core::RailwayNetwork::kDefaultNetId;
    for (const auto& [id, target] : net.sectionNets()) {
        if (id != current && canQuickConnect(net, target, quickCandidate(fromId, toId, id, type), type))
            ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

bool NetworkScene::createSectionNetAndQuickConnect(const core::StationID& fromId,
                                                   const core::StationID& toId,
                                                   const QString& name, bool doubleLine) {
    if (!bridge_ || fromId == toId) return false;
    const auto& net = bridge_->document().railwayNetwork;
    if (!net.getStation(fromId) || !net.getStation(toId)) return false;
    if (!doubleLine && quickSectionType_ == QuickSectionType::DoubleTrack) {
        emit reachabilityHintChanged(QStringLiteral("对向双线需要复线网"), true);
        return false;
    }
    if (!availableNetName(net, name.trimmed())) {
        emit reachabilityHintChanged(QStringLiteral("线网名称不能为空或与已有线网重名"), true);
        return false;
    }
    core::SectionNet target{bridge_->session().generateId("net"),
                            QtSessionBridge::fromQString(name.trimmed()), doubleLine};
    auto res = bridge_->execute(std::make_unique<app::CreateSectionNetCommand>(target), false);
    if (!res.success) {
        emit reachabilityHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return false;
    }
    setQuickSectionNetId(target.id);
    return quickCreateSectionBetween(fromId, toId, false);
}

bool NetworkScene::resolveQuickSectionConflict(const core::StationID& fromId,
                                               const core::StationID& toId,
                                               const core::SectionNet& currentNet) {
    const auto& net = bridge_->document().railwayNetwork;
    const auto ids = findCompatibleSectionNetsForQuickCreate(fromId, toId, quickSectionType_);
    const bool needsDouble = quickSectionType_ == QuickSectionType::DoubleTrack;
    QDialog dlg(views().isEmpty() ? nullptr : views().first()->window());
    dlg.setObjectName("quickSectionNetConflictDialog");
    dlg.setWindowTitle(QStringLiteral("需要独立平行线网"));
    dlg.setMinimumWidth(440);
    auto* form = new QFormLayout(&dlg);
    auto* reason = new QLabel(QStringLiteral("当前线网「%1」在 %2 与 %3 之间无法继续新建%4。"
        "创建复复线或平行轨道需要使用独立的平行线网。")
        .arg(QtSessionBridge::toQString(currentNet.name), QtSessionBridge::toQString(net.getStation(fromId)->name),
             QtSessionBridge::toQString(net.getStation(toId)->name), quickSectionTypeLabel(quickSectionType_)), &dlg);
    reason->setTextFormat(Qt::PlainText);
    reason->setWordWrap(true);
    form->addRow(reason);
    auto* existing = new QRadioButton(QStringLiteral("切换到已有空闲线网并立即连线"), &dlg);
    auto* choices = new QComboBox(&dlg);
    for (const auto& id : ids)
        choices->addItem(QtSessionBridge::toQString(net.getSectionNet(id)->name), QtSessionBridge::toQString(id));
    form->addRow(existing);
    form->addRow(QStringLiteral("已有线网"), choices);
    form->setRowVisible(existing, !ids.empty());
    form->setRowVisible(choices, !ids.empty());
    auto* create = new QRadioButton(QStringLiteral("快捷创建新线网并立即连线"), &dlg);
    form->addRow(create);
    auto* name = new QLineEdit(&dlg);
    const auto pattern = needsDouble ? QStringLiteral("平行复线网 %1") : QStringLiteral("平行单线网 %1");
    int suffix = 2;
    while (!availableNetName(net, pattern.arg(suffix))) ++suffix;
    name->setText(pattern.arg(suffix));
    form->addRow(QStringLiteral("新线网名称"), name);
    auto* type = new QComboBox(&dlg);
    type->addItem(QStringLiteral("复线网（支持对向双线）"), true);
    type->addItem(QStringLiteral("单线网"), false);
    type->setCurrentIndex(needsDouble ? 0 : 1);
    form->addRow(QStringLiteral("线网类型"), type);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    auto* ok = buttons->button(QDialogButtonBox::Ok);
    ok->setText(QStringLiteral("确定并立即连线"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    form->addRow(buttons);
    auto update = [&] {
        const bool adding = create->isChecked();
        choices->setEnabled(!adding);
        name->setEnabled(adding);
        type->setEnabled(adding && !needsDouble);
        const bool valid = !adding || availableNetName(net, name->text().trimmed());
        ok->setEnabled(valid);
        ok->setToolTip(valid ? QString() : QStringLiteral("线网名称不能为空或与已有线网重名"));
    };
    existing->setChecked(!ids.empty());
    create->setChecked(ids.empty());
    connect(create, &QRadioButton::toggled, &dlg, update);
    connect(name, &QLineEdit::textChanged, &dlg, update);
    update();
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return false;
    if (create->isChecked())
        return createSectionNetAndQuickConnect(fromId, toId, name->text(), type->currentData().toBool());
    setQuickSectionNetId(QtSessionBridge::fromQString(choices->currentData().toString()));
    return quickCreateSectionBetween(fromId, toId, false);
}

bool NetworkScene::quickCreateSectionBetween(const core::StationID& fromId,
                                             const core::StationID& toId, bool interactive) {
    if (!bridge_ || fromId == toId) return false;
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;
    const core::Station* stFrom = net.getStation(fromId);
    const core::Station* stTo = net.getStation(toId);
    if (!stFrom || !stTo) return false;

    core::SectionNetID netId = quickSectionNetId_;
    const core::SectionNet* chosenNet = net.getSectionNet(netId);
    if (!chosenNet) {
        netId = core::RailwayNetwork::kDefaultNetId;
        chosenNet = net.getSectionNet(netId);
    }
    if (!chosenNet) return false;

    auto sec = quickCandidate(fromId, toId, netId, quickSectionType_);
    if (!canQuickConnect(net, *chosenNet, sec, quickSectionType_)) {
        if (interactive) return resolveQuickSectionConflict(fromId, toId, *chosenNet);
        emit reachabilityHintChanged(QStringLiteral("当前线网类型或站间容量不允许继续连线，请切换线网"), true);
        return false;
    }

    const std::string baseName = stFrom->name + " - " + stTo->name;
    core::OperationResult<void> res = core::OperationResult<void>::fail("UNKNOWN", "未执行");
    if (quickSectionType_ == QuickSectionType::DoubleTrack) {
        const auto id1 = bridge_->session().generateId("sec");
        const auto id2 = bridge_->session().generateId("sec");
        auto macro = app::buildCreateDoubleTrackCommand(
            doc, fromId, toId, netId, id1, id2, baseName, quickSectionRunTime_,
            bridge_->activeLayoutId(),
            AppSettings::instance().defaultDoubleTrackHandedness());
        res = bridge_->execute(std::move(macro), false);
    } else {
        sec.id = bridge_->session().generateId("sec");
        sec.name = baseName;
        sec.baseRunTime = quickSectionRunTime_;
        res = bridge_->execute(
            std::make_unique<app::CreateSectionCommand>(std::move(sec), bridge_->activeLayoutId()),
            false);
    }

    if (!res.success) {
        emit reachabilityHintChanged(
            QStringLiteral("快速创建区间失败: %1").arg(QtSessionBridge::toQString(res.errorMessage)),
            true);
        return false;
    }

    emit reachabilityHintChanged(
        QStringLiteral("已快速创建%1区间: %2 → %3")
            .arg(quickSectionTypeLabel(quickSectionType_),
                 QtSessionBridge::toQString(stFrom->name),
                 QtSessionBridge::toQString(stTo->name)),
        false);
    return true;
}

bool NetworkScene::quickModifySections(const std::vector<core::SectionID>& sectionIds,
                                       const std::optional<core::StationID>& preferredStart) {
    if (!bridge_) return false;
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;

    core::SectionNetID netId = quickSectionNetId_;
    if (!net.getSectionNet(netId)) {
        netId = core::RailwayNetwork::kDefaultNetId;
    }
    if (!net.getSectionNet(netId)) return false;

    app::TrackConvertMode mode = app::TrackConvertMode::Bidirectional;
    switch (quickSectionType_) {
        case QuickSectionType::Bidirectional: mode = app::TrackConvertMode::Bidirectional; break;
        case QuickSectionType::ForwardOnly: mode = app::TrackConvertMode::ForwardOnly; break;
        case QuickSectionType::BackwardOnly: mode = app::TrackConvertMode::BackwardOnly; break;
        case QuickSectionType::DoubleTrack: mode = app::TrackConvertMode::DoubleTrack; break;
    }

    auto cmdRes = app::buildConvertSectionGroupCommand(
        doc, sectionIds, mode, netId, quickSectionRunTime_, preferredStart,
        bridge_->activeLayoutId(), [this]() { return bridge_->session().generateId("sec"); },
        AppSettings::instance().defaultDoubleTrackHandedness());
    if (!cmdRes.success) {
        emit reachabilityHintChanged(QtSessionBridge::toQString(cmdRes.errorMessage), true);
        return false;
    }

    const auto execRes = bridge_->execute(std::move(cmdRes.value), false);
    if (!execRes.success) {
        emit reachabilityHintChanged(
            QStringLiteral("批量修改区间失败: %1")
                .arg(QtSessionBridge::toQString(execRes.errorMessage)),
            true);
        return false;
    }

    emit reachabilityHintChanged(
        QStringLiteral("已批量修改所选区间为 [%1]")
            .arg(quickSectionTypeLabel(quickSectionType_)),
        false);
    return true;
}

bool NetworkScene::quickModifySectionsBetween(const core::StationID& fromId,
                                              const core::StationID& toId) {
    if (!bridge_ || fromId == toId) return false;
    const auto peers = bridge_->document().railwayNetwork.getSectionsBetween(fromId, toId);
    if (peers.empty()) {
        emit reachabilityHintChanged(
            QStringLiteral("起终点站之间暂无区间，可切换至“快速新增”模式创建"), true);
        return false;
    }
    std::vector<core::SectionID> ids;
    ids.reserve(peers.size());
    for (const auto* s : peers) {
        if (s) ids.push_back(s->id);
    }
    return quickModifySections(ids, fromId);
}

void NetworkScene::startBuildLineWithStation(const core::StationID& stationId) {
    setToolMode(EditorTool::BuildLine);
    buildingLineStations_.push_back(stationId);
    QPainterPath p;
    p.moveTo(stationCurrentPos(stationId));
    setLinePreview(p, false);
    emit buildLineStateChanged();
}

void NetworkScene::startExtendLine(const core::LineID& lineId, LineExtendEnd end) {
    if (!bridge_ || lineId.empty()) return;
    const core::Line* line = bridge_->document().railwayNetwork.getLine(lineId);
    if (!line || line->stationIds.empty()) return;
    if (toolMode_ == EditorTool::ExtendLine) {
        extendingLineId_ = lineId;
        extendLineEnd_ = end;
        hoveredExtendLineTargetId_.reset();
        updateExtendLineHoverPreview(nullptr);
        emit extendLineStateChanged();
        return;
    }
    setToolMode(EditorTool::ExtendLine);
    extendingLineId_ = lineId;
    extendLineEnd_ = end;
    hoveredExtendLineTargetId_.reset();
    emit extendLineStateChanged();
}

void NetworkScene::stopExtendLine() {
    if (toolMode_ != EditorTool::ExtendLine && !extendingLineId_) return;
    extendingLineId_.reset();
    hoveredExtendLineTargetId_.reset();
    updateExtendLineHoverPreview(nullptr);
    emit reachabilityHintChanged(QString(), false);
    if (toolMode_ == EditorTool::ExtendLine) {
        setToolMode(EditorTool::Select);
    } else {
        emit extendLineStateChanged();
    }
}

void NetworkScene::setExtendLineEnd(LineExtendEnd end) {
    if (extendLineEnd_ == end) return;
    extendLineEnd_ = end;
    updateExtendLineHoverPreview(hoveredExtendLineTargetId_ ? &*hoveredExtendLineTargetId_ : nullptr);
    emit extendLineStateChanged();
}

bool NetworkScene::extendLineToStation(const core::LineID& lineId,
                                         const core::StationID& targetId,
                                         LineExtendEnd end,
                                         QString* outError,
                                         bool* outExtendedHead) {
    if (!bridge_) {
        if (outError) *outError = QStringLiteral("会话未初始化。");
        return false;
    }
    const auto& net = bridge_->document().railwayNetwork;
    const core::Line* orig = net.getLine(lineId);
    if (!orig || orig->stationIds.empty()) {
        if (outError) *outError = QStringLiteral("目标逻辑线路不存在或尚无站点。");
        return false;
    }
    if (targetId.empty() || !net.getStation(targetId)) {
        if (outError) *outError = QStringLiteral("所选目标车站不存在。");
        return false;
    }

    auto cand = findExtendLineCandidate(net, *orig, targetId, end, extendLinePreferredNetId_);
    if (!cand) {
        const auto* stTarget = net.getStation(targetId);
        const QString targetName =
            stTarget ? QtSessionBridge::toQString(stTarget->name)
                     : QtSessionBridge::toQString(targetId);
        if (outError) {
            *outError = QStringLiteral("无法从所选端点自动寻路延长至 %1（请检查区间连通方向、信号场联锁规则或避免穿过线路已有中间站）。")
                            .arg(targetName);
        }
        return false;
    }

    core::Line updated = *orig;
    const bool hadRev = updated.hasReverseTracks();
    const auto& occs = cand->route.route.occurrences;
    const auto& secs = cand->route.route.sectionIds;

    if (cand->isHead) {
        std::vector<core::StationID> newSts;
        newSts.reserve((occs.size() - 1) + updated.stationIds.size());
        for (std::size_t i = 0; i + 1 < occs.size(); ++i) {
            newSts.push_back(occs[i].stationId);
        }
        newSts.insert(newSts.end(), updated.stationIds.begin(), updated.stationIds.end());

        std::vector<core::SectionID> newSecs = secs;
        newSecs.insert(newSecs.end(), updated.sectionIds.begin(), updated.sectionIds.end());

        updated.stationIds = std::move(newSts);
        updated.sectionIds = std::move(newSecs);
    } else {
        for (std::size_t i = 1; i < occs.size(); ++i) {
            updated.stationIds.push_back(occs[i].stationId);
        }
        for (const auto& sid : secs) {
            updated.sectionIds.push_back(sid);
        }
    }

    if (hadRev) {
        app::populateLineReverseSections(net, updated, true);
    }

    const auto res = bridge_->execute(std::make_unique<app::EditLineCommand>(std::move(updated)), false);
    if (!res.success) {
        if (outError) *outError = QtSessionBridge::toQString(res.errorMessage);
        return false;
    }

    if (outExtendedHead) {
        *outExtendedHead = cand->isHead;
    }
    hoveredExtendLineTargetId_.reset();
    updateExtendLineHoverPreview(nullptr);
    emit extendLineStateChanged();
    return true;
}

core::StationID NetworkScene::createSignalBoxAt(const QPointF& scenePos, bool openInlineRename) {
    if (!bridge_) return {};
    const QPointF sp = constrainStationDragPosition(scenePos);
    int sbCount = 0;
    for (const auto& [_, st] : bridge_->document().railwayNetwork.stations()) {
        if (st.isSignalBox()) ++sbCount;
    }
    const core::StationID newId = bridge_->session().generateId("sb");
    core::Station sb;
    sb.id = newId;
    sb.kind = core::StationKind::SignalBox;
    sb.name = "信号场 " + std::to_string(sbCount + 1);
    sb.level = 0;
    auto cmd = std::make_unique<app::CreateStationCommand>(
        std::move(sb), bridge_->activeLayoutId(), core::Point2D{sp.x(), sp.y()});
    if (bridge_->execute(std::move(cmd), false).success) {
        selectEntities({newId}, {});
        if (openInlineRename) {
            requestInlineRenameStation(newId);
        }
        return newId;
    }
    return {};
}

core::StationID NetworkScene::createDepotAt(const QPointF& scenePos, bool openInlineRename) {
    if (!bridge_) return {};
    const QPointF sp = constrainStationDragPosition(scenePos);
    int depotCount = 0;
    for (const auto& [_, st] : bridge_->document().railwayNetwork.stations()) {
        if (st.isDepot()) ++depotCount;
    }
    const core::StationID newId = bridge_->session().generateId("depot");
    core::Station depot;
    depot.id = newId;
    depot.kind = core::StationKind::Depot;
    depot.name = "列车所 " + std::to_string(depotCount + 1);
    depot.level = 0;
    auto cmd = std::make_unique<app::CreateStationCommand>(
        std::move(depot), bridge_->activeLayoutId(), core::Point2D{sp.x(), sp.y()});
    if (bridge_->execute(std::move(cmd), false).success) {
        selectEntities({newId}, {});
        if (openInlineRename) {
            requestInlineRenameStation(newId);
        }
        return newId;
    }
    return {};
}

core::StationID NetworkScene::splitSectionsWithSignalBox(
    const std::vector<core::SectionID>& sectionIds,
    const std::optional<QPointF>& explicitPos) {
    if (!bridge_ || sectionIds.empty()) return {};
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;

    std::vector<app::SplitSectionIdsSpec> specs;
    specs.reserve(sectionIds.size());
    std::string endpointSummary;
    if (const core::Section* first = net.getSection(sectionIds.front())) {
        const core::Station* sA = net.getStation(first->startStationId);
        const core::Station* sB = net.getStation(first->endStationId);
        if (sA && sB) {
            endpointSummary = sA->name + "-" + sB->name + "信号场";
        }
    }
    if (endpointSummary.empty()) {
        int sbCount = 0;
        for (const auto& [_, st] : net.stations()) {
            if (st.isSignalBox()) ++sbCount;
        }
        endpointSummary = "信号场 " + std::to_string(sbCount + 1);
    }

    for (const auto& secId : sectionIds) {
        app::SplitSectionIdsSpec spec;
        spec.targetSectionId = secId;
        spec.leftSectionId = bridge_->session().generateId("sec");
        spec.rightSectionId = bridge_->session().generateId("sec");
        specs.push_back(std::move(spec));
    }

    const core::StationID sbId = bridge_->session().generateId("sb");
    std::optional<core::Point2D> posOpt;
    if (explicitPos) {
        const QPointF p = constrainStationDragPosition(*explicitPos);
        posOpt = core::Point2D{p.x(), p.y()};
    }

    auto cmdRes = app::buildSplitSectionsWithSignalBoxCommand(
        doc, specs, sbId, endpointSummary, posOpt, bridge_->activeLayoutId());
    if (!cmdRes.success) {
        emit reachabilityHintChanged(QtSessionBridge::toQString(cmdRes.errorMessage), true);
        return {};
    }

    const auto execRes = bridge_->execute(std::move(cmdRes.value), false);
    if (!execRes.success) {
        emit reachabilityHintChanged(
            QStringLiteral("插入信号场失败: %1")
                .arg(QtSessionBridge::toQString(execRes.errorMessage)),
            true);
        return {};
    }

    selectEntities({sbId}, {});
    emit reachabilityHintChanged(
        QStringLiteral("已将 %1 条区间接入新信号场 [%2]")
            .arg(specs.size())
            .arg(QtSessionBridge::toQString(endpointSummary)),
        false);
    return sbId;
}

}  // namespace railweave::gui
