#include "gui/NetworkScene.h"
#include "app/Commands.h"
#include "app/LayoutFormatter.h"
#include "app/TrainCommands.h"
#include "gui/Dialogs.h"
#include "gui/IconFactory.h"
#include "gui/QtSessionBridge.h"
#include "gui/RouteOverlay.h"
#include "logic/PathFinder.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsSceneMouseEvent>
#include <QGraphicsView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPushButton>
#include <QTimer>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_set>

namespace railweave::gui {

namespace {

struct ScreenSpatialGrid {
    double cellSize = 64.0;
    std::unordered_map<std::int64_t, std::vector<std::size_t>> cells;

    explicit ScreenSpatialGrid(double cell = 64.0) : cellSize(std::max(8.0, cell)) {}

    static std::int64_t packKey(int cx, int cy) {
        return (static_cast<std::int64_t>(cx) << 32) |
               static_cast<std::uint64_t>(static_cast<std::uint32_t>(cy));
    }

    void insertRect(std::size_t idx, const QRectF& r) {
        const int x0 = static_cast<int>(std::floor(r.left() / cellSize));
        const int x1 = static_cast<int>(std::floor(r.right() / cellSize));
        const int y0 = static_cast<int>(std::floor(r.top() / cellSize));
        const int y1 = static_cast<int>(std::floor(r.bottom() / cellSize));
        for (int cx = x0; cx <= x1; ++cx) {
            for (int cy = y0; cy <= y1; ++cy) {
                cells[packKey(cx, cy)].push_back(idx);
            }
        }
    }

    template <typename Fn>
    void queryRect(const QRectF& r, std::vector<std::uint32_t>& stamps, std::uint32_t stamp,
                   Fn&& fn) const {
        if (cells.empty()) return;
        const int x0 = static_cast<int>(std::floor(r.left() / cellSize));
        const int x1 = static_cast<int>(std::floor(r.right() / cellSize));
        const int y0 = static_cast<int>(std::floor(r.top() / cellSize));
        const int y1 = static_cast<int>(std::floor(r.bottom() / cellSize));
        for (int cx = x0; cx <= x1; ++cx) {
            for (int cy = y0; cy <= y1; ++cy) {
                auto it = cells.find(packKey(cx, cy));
                if (it == cells.end()) continue;
                for (std::size_t idx : it->second) {
                    if (stamps[idx] == stamp) continue;
                    stamps[idx] = stamp;
                    if (!fn(idx)) return;
                }
            }
        }
    }
};

class StayOpenContextMenu final : public QMenu {
public:
    using QMenu::QMenu;

protected:
    void mouseReleaseEvent(QMouseEvent* event) override {
        QAction* act = activeAction();
        if (act && act->isEnabled() && !act->menu() && act->property("stayOpen").toBool()) {
            act->trigger();
            event->accept();
            return;
        }
        QMenu::mouseReleaseEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
            event->key() == Qt::Key_Space) {
            QAction* act = activeAction();
            if (act && act->isEnabled() && !act->menu() && act->property("stayOpen").toBool()) {
                act->trigger();
                event->accept();
                return;
            }
        }
        QMenu::keyPressEvent(event);
    }
};

QPointF unitNormalVec(const QPointF& a, const QPointF& b) {
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double len = std::hypot(dx, dy);
    if (len < 1e-6) return QPointF(0.0, -1.0);
    return QPointF(-dy / len, dx / len);
}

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

constexpr double kSnapDegToRad = 3.14159265358979323846 / 180.0;

QPointF projectPointOntoLine(const QPointF& pt, const QPointF& lineOrigin, const QPointF& unitDir) {
    const QPointF d = pt - lineOrigin;
    const double t = d.x() * unitDir.x() + d.y() * unitDir.y();
    return lineOrigin + unitDir * t;
}

double distPointToLine(const QPointF& pt, const QPointF& lineOrigin, const QPointF& unitDir) {
    const QPointF proj = projectPointOntoLine(pt, lineOrigin, unitDir);
    return std::hypot(pt.x() - proj.x(), pt.y() - proj.y());
}

std::optional<QPointF> intersectLinesWithMinAngle(const QPointF& p1,
                                                  const QPointF& d1,
                                                  const QPointF& p2,
                                                  const QPointF& d2,
                                                  double minAngleDeg = 10.0) {
    const double det = d1.x() * d2.y() - d1.y() * d2.x();
    const double minSin = std::sin(minAngleDeg * kSnapDegToRad);
    if (std::abs(det) < minSin) {
        return std::nullopt;
    }
    const QPointF diff = p2 - p1;
    const double t = (diff.x() * d2.y() - diff.y() * d2.x()) / det;
    return p1 + d1 * t;
}

std::optional<logic::PathFinder::RouteCandidate> findBuildLineAutoSegment(
    const core::RailwayNetwork& net,
    const std::vector<core::StationID>& committedStations,
    const core::StationID& targetId) {
    if (committedStations.empty() || committedStations.back() == targetId) {
        return std::nullopt;
    }
    logic::PathFinder::RouteRequest req;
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
                                                           LineExtendEnd end) {
    if (line.stationIds.empty() || targetId.empty()) {
        return std::nullopt;
    }
    const core::StationID& headId = line.stationIds.front();
    const core::StationID& tailId = line.stationIds.back();
    const bool closingHeadToTail = (line.stationIds.size() >= 3 && targetId == headId);
    const bool closingTailToHead = (line.stationIds.size() >= 3 && targetId == tailId);

    auto runSearch = [&](const core::StationID& origin,
                         const core::StationID& dest,
                         std::size_t skipAvoidBegin,
                         std::size_t skipAvoidEnd,
                         std::optional<std::size_t> extraAllowIdx)
        -> std::optional<logic::PathFinder::RouteCandidate> {
        logic::PathFinder::RouteRequest req;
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
        tailCand = runSearch(tailId, targetId, 0,
                             line.stationIds.size() > 1 ? line.stationIds.size() - 1 : 0,
                             closingHeadToTail ? std::optional<std::size_t>(0) : std::nullopt);
    }

    std::optional<logic::PathFinder::RouteCandidate> headCand;
    if (end != LineExtendEnd::Tail && targetId != headId) {
        headCand = runSearch(targetId, headId, 1, line.stationIds.size(),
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

NetworkScene::NetworkScene(QtSessionBridge* bridge, QObject* parent)
    : QGraphicsScene(parent),
      bridge_(bridge),
      branchSectionType_(AppSettings::instance().defaultBranchSectionType()),
      defaultNewStationLevel_(AppSettings::instance().defaultNewStationLevel()),
      smartSnapDragEnabled_(AppSettings::instance().defaultSmartSnapDrag()),
      routeOverlay_(std::make_unique<RouteOverlay>(this)) {
    setSceneRect(-2500, -2500, 5000, 5000);
    renderOptions_.lodConfig = AppSettings::instance().lodDisplayConfig();
    renderOptions_.lodConfig.normalize();
    lodRefreshTimer_ = new QTimer(this);
    lodRefreshTimer_->setSingleShot(true);
    lodRefreshTimer_->setInterval(16);
    connect(lodRefreshTimer_, &QTimer::timeout, this, &NetworkScene::refreshAdaptiveLodNow);

    connect(this, &QGraphicsScene::selectionChanged, this, &NetworkScene::onSceneSelectionChanged);
    if (bridge_) {
        connect(bridge_, &QtSessionBridge::documentReset, this, [this]() {
            previewRoute_.reset();
            highlightedTrainId_.reset();
            pickAnchorStationId_.reset();
            keyStationId_.reset();
            extendingLineId_.reset();
            hoveredExtendLineTargetId_.reset();
            syncEditorDefaultsFromDocument();
            rebuildFromActiveLayout();
        });
        connect(bridge_, &QtSessionBridge::dataChanged, this, &NetworkScene::applyEvents);
        syncEditorDefaultsFromDocument();
    }
    rebuildFromActiveLayout();
}

NetworkScene::~NetworkScene() {
    QSignalBlocker blocker(this);
    disconnect(this, nullptr, this, nullptr);
    bridge_ = nullptr;
    if (routeOverlay_) {
        routeOverlay_->clear();
        routeOverlay_.reset();
    }
    clearTransientPreviews();
    stationItems_.clear();
    sectionItems_.clear();
    cpHandles_.clear();
    clear();
}

void NetworkScene::setToolMode(EditorTool tool) {
    if (toolMode_ == tool) return;
    clearTransientPreviews();
    toolMode_ = tool;
    emit toolModeChanged(toolMode_);
}

void NetworkScene::setRenderOptions(const RenderOptions& opts) {
    if (opts == renderOptions_) {
        return;
    }
    const RenderOptions oldOpts = renderOptions_;
    renderOptions_ = opts;

    if (!bridge_) return;
    const core::NetworkLayout* layout = bridge_->activeLayout();
    if (!layout) return;

    const auto& doc = bridge_->document();
    const RenderFilterCache filterCache = buildRenderFilterCache(doc, renderOptions_);

    for (auto it = stationItems_.begin(); it != stationItems_.end(); ++it) {
        if (auto* item = it.value()) {
            item->syncFromModel(doc, *layout, renderOptions_, &filterCache);
        }
    }

    for (auto it = sectionItems_.begin(); it != sectionItems_.end(); ++it) {
        if (auto* item = it.value()) {
            const core::Section* sec = doc.railwayNetwork.getSection(item->sectionId());
            if (!sec) {
                item->setVisible(false);
                continue;
            }
            const QPointF p0 = stationCurrentPos(sec->startStationId);
            const QPointF p1 = stationCurrentPos(sec->endStationId);
            item->syncFromModel(doc, *layout, renderOptions_, p0, p1, nullptr, nullptr, &filterCache);
        }
    }

    const bool badgesNeedRebuild =
        oldOpts.showLineNames != renderOptions_.showLineNames ||
        oldOpts.coloringMode != renderOptions_.coloringMode ||
        oldOpts.hiddenLines != renderOptions_.hiddenLines ||
        oldOpts.hiddenNets != renderOptions_.hiddenNets ||
        oldOpts.highlightedLineId != renderOptions_.highlightedLineId ||
        oldOpts.highlightedNetId != renderOptions_.highlightedNetId ||
        oldOpts.adaptiveLod != renderOptions_.adaptiveLod;
    if (badgesNeedRebuild) {
        rebuildLineBadges();
    }

    refreshAdaptiveLodNow();
    update();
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
    const auto& doc = bridge_->document();
    if (!doc.hasSavedEditorDefaults) {
        core::ProjectEditorDefaults initial;
        initial.defaultBranchSectionType =
            toCoreBranchSectionType(AppSettings::instance().defaultBranchSectionType());
        initial.defaultNewStationLevel = AppSettings::instance().defaultNewStationLevel();
        bridge_->session().initEditorDefaultsIfUnset(initial);
    }
    const auto& ed = bridge_->document().editorDefaults;
    setBranchSectionType(fromCoreBranchSectionType(ed.defaultBranchSectionType));
    setDefaultNewStationLevel(ed.defaultNewStationLevel);
}

void NetworkScene::updateProjectEditorDefaults(QuickSectionType branchType,
                                               int defaultStationLevel) {
    const int clampedLvl =
        std::clamp(defaultStationLevel, core::StationLevelConfig::kMinLevel,
                   core::StationLevelConfig::kMaxLevel);
    AppSettings::instance().setDefaultBranchSectionType(branchType);
    AppSettings::instance().setDefaultNewStationLevel(clampedLvl);
    setBranchSectionType(branchType);
    setDefaultNewStationLevel(clampedLvl);
    if (!bridge_) return;

    core::ProjectEditorDefaults nextDefaults;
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
    if (previewLinePath_) {
        QPainterPath path;
        if (!buildingLineStations_.empty()) {
            path.moveTo(stationCurrentPos(buildingLineStations_.front()));
            for (std::size_t i = 1; i < buildingLineStations_.size(); ++i) {
                path.lineTo(stationCurrentPos(buildingLineStations_[i]));
            }
        }
        previewLinePath_->setPath(path);
    }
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

void NetworkScene::setSmartSnapDragEnabled(bool enabled) {
    if (smartSnapDragEnabled_ == enabled) return;
    smartSnapDragEnabled_ = enabled;
}

void NetworkScene::setKeyStationId(const std::optional<core::StationID>& stationId) {
    if (keyStationId_ == stationId) return;
    const auto prevKey = keyStationId_;
    keyStationId_ = stationId;
    if (prevKey) syncKeyStationVisualsFor(*prevKey);
    if (keyStationId_) syncKeyStationVisualsFor(*keyStationId_);
    emit keyStationChanged();
}

int NetworkScene::visibleSnapGuideCount() const {
    int count = 0;
    if (snapGuideLine1_ && snapGuideLine1_->isVisible()) ++count;
    if (snapGuideLine2_ && snapGuideLine2_->isVisible()) ++count;
    return count;
}

void NetworkScene::syncKeyStationVisualsFor(const core::StationID& sid) {
    if (auto* item = findStationItem(sid)) {
        item->setKeyObject(keyStationId_.has_value() && *keyStationId_ == sid);
    }
}

void NetworkScene::syncKeyStationVisuals() {
    for (auto it = stationItems_.begin(); it != stationItems_.end(); ++it) {
        if (it.value()) {
            it.value()->setKeyObject(keyStationId_ && it.value()->stationId() == *keyStationId_);
        }
    }
}

double NetworkScene::activeViewZoom() const {
    if (!views().isEmpty()) {
        const double z = views().front()->transform().m11();
        if (z > 1e-4) return z;
    }
    return 1.0;
}

QRectF NetworkScene::activeViewportSceneRect() const {
    if (!views().isEmpty()) {
        QGraphicsView* v = views().front();
        if (v && v->viewport() && v->viewport()->width() > 16 && v->viewport()->height() > 16) {
            return v->mapToScene(v->viewport()->rect()).boundingRect();
        }
    }
    return QRectF();
}

StationGraphicsItem* NetworkScene::findStationItem(const core::StationID& id) const {
    return stationItems_.value(QtSessionBridge::toQString(id), nullptr);
}

SectionGraphicsItem* NetworkScene::findSectionItem(const core::SectionID& id) const {
    return sectionItems_.value(QtSessionBridge::toQString(id), nullptr);
}

std::vector<core::StationID> NetworkScene::selectedStationIds() const {
    std::vector<core::StationID> out;
    for (const auto* item : selectedItems()) {
        if (item->type() == StationGraphicsItem::Type) {
            out.push_back(static_cast<const StationGraphicsItem*>(item)->stationId());
        }
    }
    return out;
}

std::vector<core::SectionID> NetworkScene::selectedSectionIds() const {
    std::vector<core::SectionID> out;
    for (const auto* item : selectedItems()) {
        if (item->type() == SectionGraphicsItem::Type) {
            out.push_back(static_cast<const SectionGraphicsItem*>(item)->sectionId());
        }
    }
    return out;
}

void NetworkScene::selectEntities(const std::vector<core::StationID>& stationIds,
                                  const std::vector<core::SectionID>& sectionIds) {
    QSignalBlocker blocker(this);
    clearSelection();
    for (const auto& sid : stationIds) {
        if (auto* item = findStationItem(sid)) {
            item->setSelected(true);
        }
    }
    for (const auto& secId : sectionIds) {
        if (auto* item = findSectionItem(secId)) {
            item->setSelected(true);
        }
    }
    lastSelectedStationIds_.clear();
    for (const auto& sid : stationIds) {
        if (findStationItem(sid)) {
            lastSelectedStationIds_.insert(sid);
        }
    }
    refreshControlPointHandles();
    blocker.unblock();
    emit entitySelectionChanged();
}

void NetworkScene::rebuildFromActiveLayout() {
    ++fullRebuildCount_;
    lastSelectedStationIds_.clear();
    clearTransientPreviews();
    if (routeOverlay_) {
        routeOverlay_->clear();
    }
    for (auto* cp : cpHandles_) {
        removeItem(cp);
        delete cp;
    }
    cpHandles_.clear();

    QSignalBlocker blocker(this);
    clear();
    stationItems_.clear();
    sectionItems_.clear();
    lineBadgeItems_.clear();

    if (!bridge_) return;
    const core::NetworkLayout* layout = bridge_->activeLayout();
    if (!layout) return;

    const auto& doc = bridge_->document();
    const RenderFilterCache filterCache = buildRenderFilterCache(doc, renderOptions_);

    for (const auto& [sid, sl] : layout->stationLayouts) {
        if (!doc.railwayNetwork.getStation(sid)) continue;
        auto* item = new StationGraphicsItem(sid, this);
        addItem(item);
        item->syncFromModel(doc, *layout, renderOptions_, &filterCache);
        stationItems_.insert(QtSessionBridge::toQString(sid), item);
    }

    for (const auto& [secId, scl] : layout->sectionLayouts) {
        const core::Section* sec = doc.railwayNetwork.getSection(secId);
        if (!sec) continue;
        auto* item = new SectionGraphicsItem(secId, this);
        addItem(item);
        const QPointF p0 = stationCurrentPos(sec->startStationId);
        const QPointF p1 = stationCurrentPos(sec->endStationId);
        item->syncFromModel(doc, *layout, renderOptions_, p0, p1, nullptr, nullptr, &filterCache);
        sectionItems_.insert(QtSessionBridge::toQString(secId), item);
    }

    rebuildLineBadges();
    syncRouteOverlay();
    updateDynamicSceneRect();
    blocker.unblock();
    refreshAdaptiveLodNow();
    update();
    emit entitySelectionChanged();
}

void NetworkScene::applyEvents(const std::vector<core::DataChangedEvent>& events) {
    if (!bridge_) return;
    const core::LayoutID activeId = bridge_->activeLayoutId();

    bool fullRebuild = false;
    bool layoutModified = false;
    bool overlayDirty = false;
    std::unordered_set<core::StationID> dirtyStations;
    std::unordered_set<core::SectionID> dirtySections;

    for (const auto& ev : events) {
        switch (ev.entity) {
            case core::DataChangedEvent::EntityType::Station:
                dirtyStations.insert(ev.entityId);
                overlayDirty = true;
                break;
            case core::DataChangedEvent::EntityType::Section:
                dirtySections.insert(ev.entityId);
                overlayDirty = true;
                break;
            case core::DataChangedEvent::EntityType::Train:
            case core::DataChangedEvent::EntityType::TrainType:
                overlayDirty = true;
                break;
            case core::DataChangedEvent::EntityType::Layout:
                if (ev.entityId == activeId) {
                    layoutModified = true;
                }
                break;
            case core::DataChangedEvent::EntityType::Line:
            case core::DataChangedEvent::EntityType::SectionNet:
            case core::DataChangedEvent::EntityType::StationLevelConfig:
                fullRebuild = true;
                break;
            case core::DataChangedEvent::EntityType::ProjectDefaults: {
                const auto& ed = bridge_->document().editorDefaults;
                setBranchSectionType(fromCoreBranchSectionType(ed.defaultBranchSectionType));
                setDefaultNewStationLevel(ed.defaultNewStationLevel);
                break;
            }
            case core::DataChangedEvent::EntityType::NimbySyncBinding:
                break;
            default:
                break;
        }
    }

    if (layoutModified && !fullRebuild) {
        bool canSyncInPlace = false;
        const core::NetworkLayout* layout = bridge_->activeLayout();
        if (layout) {
            const auto& doc = bridge_->document();
            int validStations = 0;
            bool stationsMatch = true;
            for (const auto& [sid, sl] : layout->stationLayouts) {
                (void)sl;
                if (!doc.railwayNetwork.getStation(sid)) continue;
                ++validStations;
                if (!stationItems_.contains(QtSessionBridge::toQString(sid))) {
                    stationsMatch = false;
                    break;
                }
            }
            if (stationsMatch && validStations == stationItems_.size()) {
                int validSections = 0;
                bool sectionsMatch = true;
                for (const auto& [secId, scl] : layout->sectionLayouts) {
                    (void)scl;
                    if (!doc.railwayNetwork.getSection(secId)) continue;
                    ++validSections;
                    if (!sectionItems_.contains(QtSessionBridge::toQString(secId))) {
                        sectionsMatch = false;
                        break;
                    }
                }
                if (sectionsMatch && validSections == sectionItems_.size()) {
                    canSyncInPlace = true;
                }
            }
        }

        if (canSyncInPlace) {
            const auto& doc = bridge_->document();
            const RenderFilterCache filterCache = buildRenderFilterCache(doc, renderOptions_);
            for (auto it = stationItems_.begin(); it != stationItems_.end(); ++it) {
                if (auto* item = it.value()) {
                    item->syncFromModel(doc, *layout, renderOptions_, &filterCache);
                }
            }
            for (auto it = sectionItems_.begin(); it != sectionItems_.end(); ++it) {
                if (auto* item = it.value()) {
                    const core::Section* sec = doc.railwayNetwork.getSection(item->sectionId());
                    if (!sec) {
                        item->setVisible(false);
                        continue;
                    }
                    const QPointF p0 = stationCurrentPos(sec->startStationId);
                    const QPointF p1 = stationCurrentPos(sec->endStationId);
                    item->syncFromModel(doc, *layout, renderOptions_, p0, p1, nullptr, nullptr,
                                        &filterCache);
                }
            }
            refreshControlPointHandles();
            rebuildLineBadges();
            syncRouteOverlay();
            updateDynamicSceneRect();
            refreshAdaptiveLodNow();
            update();
            return;
        }
        fullRebuild = true;
    }

    if (fullRebuild) {
        // 尽量保留当前选中集合
        const auto selSt = selectedStationIds();
        const auto selSec = selectedSectionIds();
        rebuildFromActiveLayout();
        selectEntities(selSt, selSec);
        return;
    }

    for (const auto& sid : dirtyStations) {
        syncSingleStation(sid);
        syncConnectedSectionsForStation(sid);
    }
    for (const auto& secId : dirtySections) {
        syncSingleSection(secId);
    }
    if (!dirtyStations.empty() || !dirtySections.empty()) {
        rebuildLineBadges();
    }
    refreshControlPointHandles();
    if (overlayDirty) {
        syncRouteOverlay();
    }
    refreshAdaptiveLodNow();
}

void NetworkScene::syncRouteOverlay() {
    if (!routeOverlay_ || !bridge_) return;
    const auto* layout = bridge_->activeLayout();
    if (!layout) {
        routeOverlay_->clear();
        return;
    }
    const auto& doc = bridge_->document();
    if (previewRoute_) {
        routeOverlay_->setRoute(doc, *layout, previewRoute_->route, previewRoute_->color,
                                &previewRoute_->autoFilled, &previewRoute_->turnbacks);
        return;
    }
    if (highlightedTrainId_) {
        auto it = doc.trains.find(*highlightedTrainId_);
        if (it != doc.trains.end() && !it->second.route.occurrences.empty()) {
            const QColor col(QtSessionBridge::toQString(
                doc.getEffectiveTrainTypeColor(it->second.trainTypeId)));
            routeOverlay_->setRoute(doc, *layout, it->second.route,
                                    col.isValid() ? col : QColor("#2563EB"));
            return;
        }
    }
    routeOverlay_->clear();
}

void NetworkScene::setHighlightedTrainRoute(const std::optional<core::TrainID>& trainId) {
    highlightedTrainId_ = trainId;
    previewRoute_.reset();
    syncRouteOverlay();
}

void NetworkScene::setPreviewRoute(const core::TrainRoute& route,
                                   const QColor& color,
                                   const std::vector<bool>& autoFilled,
                                   const std::vector<std::size_t>& turnbacks) {
    previewRoute_ = PreviewOverlayState{route, color, autoFilled, turnbacks};
    syncRouteOverlay();
}

void NetworkScene::clearRouteOverlay() {
    previewRoute_.reset();
    highlightedTrainId_.reset();
    if (routeOverlay_) {
        routeOverlay_->clear();
    }
}

void NetworkScene::setPickAnchorStation(const std::optional<core::StationID>& stationId) {
    pickAnchorStationId_ = stationId;
}

void NetworkScene::syncSingleStation(const core::StationID& id) {
    if (!bridge_) return;
    const core::NetworkLayout* layout = bridge_->activeLayout();
    const QString key = QtSessionBridge::toQString(id);
    auto* existing = stationItems_.value(key, nullptr);

    const bool shouldExist =
        layout && bridge_->document().railwayNetwork.getStation(id) != nullptr &&
        layout->stationLayouts.find(id) != layout->stationLayouts.end();

    if (!shouldExist) {
        if (existing) {
            removeItem(existing);
            stationItems_.remove(key);
            delete existing;
        }
        return;
    }

    if (!existing) {
        existing = new StationGraphicsItem(id, this);
        addItem(existing);
        stationItems_.insert(key, existing);
    }
    existing->syncFromModel(bridge_->document(), *layout, renderOptions_);
    ensureSceneCoversRect(QRectF(existing->pos(), QSizeF(1.0, 1.0)), 1500.0);
}

void NetworkScene::syncSingleSection(const core::SectionID& id) {
    if (!bridge_) return;
    const core::NetworkLayout* layout = bridge_->activeLayout();
    const QString key = QtSessionBridge::toQString(id);
    auto* existing = sectionItems_.value(key, nullptr);
    const core::Section* sec = bridge_->document().railwayNetwork.getSection(id);

    const bool shouldExist =
        layout && sec != nullptr &&
        layout->sectionLayouts.find(id) != layout->sectionLayouts.end();

    if (!shouldExist) {
        if (existing) {
            removeItem(existing);
            sectionItems_.remove(key);
            delete existing;
        }
        return;
    }

    if (!existing) {
        existing = new SectionGraphicsItem(id, this);
        addItem(existing);
        sectionItems_.insert(key, existing);
    }
    existing->syncFromModel(bridge_->document(), *layout, renderOptions_,
                            stationCurrentPos(sec->startStationId),
                            stationCurrentPos(sec->endStationId));
}

void NetworkScene::syncConnectedSectionsForStation(const core::StationID& stationId) {
    if (!bridge_) return;
    const core::NetworkLayout* layout = bridge_->activeLayout();
    if (!layout) return;
    const auto& doc = bridge_->document();
    for (const core::Section* sec : doc.railwayNetwork.getConnectedSections(stationId)) {
        if (auto* secItem = findSectionItem(sec->id)) {
            secItem->syncFromModel(doc, *layout, renderOptions_,
                                   stationCurrentPos(sec->startStationId),
                                   stationCurrentPos(sec->endStationId));
        }
    }
}

QPointF NetworkScene::stationCurrentPos(const core::StationID& id) const {
    if (auto* item = findStationItem(id)) {
        return item->pos();
    }
    if (bridge_ && bridge_->activeLayout()) {
        auto it = bridge_->activeLayout()->stationLayouts.find(id);
        if (it != bridge_->activeLayout()->stationLayouts.end()) {
            return QPointF(it->second.pos.x, it->second.pos.y);
        }
    }
    return QPointF(0.0, 0.0);
}

QPointF NetworkScene::constrainStationDragPosition(const QPointF& candidate) const {
    if (!bridge_ || !bridge_->activeLayout()) return candidate;
    const auto& cfg = bridge_->activeLayout()->layoutConfig;
    if (!cfg.snapToGrid || cfg.gridSize <= 1.0) return candidate;
    return QPointF(std::round(candidate.x() / cfg.gridSize) * cfg.gridSize,
                   std::round(candidate.y() / cfg.gridSize) * cfg.gridSize);
}

QPointF NetworkScene::constrainStationDragPosition(const core::StationID& stationId,
                                                   const QPointF& candidate) const {
    if (bridge_ && bridge_->activeLayout()) {
        auto sit = bridge_->activeLayout()->stationLayouts.find(stationId);
        if (sit != bridge_->activeLayout()->stationLayouts.end() && sit->second.locked) {
            return QPointF(sit->second.pos.x, sit->second.pos.y);
        }
    }

    const Qt::KeyboardModifiers mods =
        testDragModifiersOverride_.has_value()
            ? *testDragModifiersOverride_
            : QApplication::keyboardModifiers();

    const bool slideModeActive =
        (toolMode_ == EditorTool::SlideAlongSection) ||
        (mods.testFlag(Qt::AltModifier) && draggingStations_);

    if (slideModeActive && draggingStations_ && slideAnchorStationId_ &&
        stationId == *slideAnchorStationId_) {
        clearSnapGuides();
        if (slideAxes_.empty()) {
            return slideOriginPos_;
        }
        const QPointF anchorPt = hasSlideLinePair_ ? slidePairLineAnchor_ : slideOriginPos_;
        const QPointF delta = candidate - anchorPt;
        double bestOrthDist = std::numeric_limits<double>::infinity();
        QPointF bestAxis = slideAxes_.front();
        double bestT = 0.0;
        for (const QPointF& u : slideAxes_) {
            const double t = delta.x() * u.x() + delta.y() * u.y();
            const QPointF proj = anchorPt + u * t;
            const double orth = std::hypot(candidate.x() - proj.x(), candidate.y() - proj.y());
            if (orth < bestOrthDist) {
                bestOrthDist = orth;
                bestAxis = u;
                bestT = t;
            }
        }
        if (bridge_ && bridge_->activeLayout()) {
            const auto& cfg = bridge_->activeLayout()->layoutConfig;
            if (cfg.snapToGrid && cfg.gridSize > 1.0) {
                bestT = std::round(bestT / cfg.gridSize) * cfg.gridSize;
            }
        }
        if (!activeSlideGuideLine_) {
            QPen activePen(QColor("#0284C7"), 2.0, Qt::DashLine);
            activePen.setCosmetic(true);
            activeSlideGuideLine_ = const_cast<NetworkScene*>(this)->addLine(
                QLineF(anchorPt - bestAxis * 4000.0, anchorPt + bestAxis * 4000.0), activePen);
            activeSlideGuideLine_->setZValue(4.5);
        } else {
            activeSlideGuideLine_->setLine(
                QLineF(anchorPt - bestAxis * 4000.0, anchorPt + bestAxis * 4000.0));
        }
        return anchorPt + bestAxis * bestT;
    }

    const bool isSingleStationDrag =
        draggingStations_ && dragStartPositions_.size() == 1 && dragAnchorStationId_ &&
        *dragAnchorStationId_ == stationId;

    if (!isSingleStationDrag) {
        return constrainStationDragPosition(candidate);
    }

    // Ctrl / Cmd 临时禁用全部吸附，纯自由移动
    if (mods.testFlag(Qt::ControlModifier)) {
        clearSnapGuides();
        return candidate;
    }

    const double zoom = activeViewZoom();
    const double pointSnapRadiusScene = 10.0 / zoom;
    const double lineSnapRadiusScene = 6.0 / zoom;
    const QRectF vpScene = activeViewportSceneRect();
    auto isInsideViewport = [&](const QPointF& pt) {
        return vpScene.isNull() || vpScene.contains(pt);
    };

    // Shift 八方向极坐标约束（0°/45°/90°/135° 来自相邻站点的射线与两两交点）
    if (mods.testFlag(Qt::ShiftModifier) && !dragNeighborPositions_.empty()) {
        static constexpr std::array<double, 4> kAnglesDeg = {0.0, 45.0, 90.0, 135.0};
        struct Ray {
            std::size_t nbIdx;
            QPointF origin;
            QPointF dir;
        };
        std::vector<Ray> rays;
        rays.reserve(dragNeighborPositions_.size() * 4);
        for (std::size_t ni = 0; ni < dragNeighborPositions_.size(); ++ni) {
            for (double deg : kAnglesDeg) {
                const double rad = deg * kSnapDegToRad;
                rays.push_back({ni, dragNeighborPositions_[ni],
                                QPointF(std::cos(rad), std::sin(rad))});
            }
        }

        double bestInterDist = pointSnapRadiusScene;
        bool hasInterHit = false;
        QPointF bestHitPt;
        Ray hitR1{}, hitR2{};
        for (std::size_t i = 0; i < rays.size(); ++i) {
            for (std::size_t j = i + 1; j < rays.size(); ++j) {
                if (rays[i].nbIdx == rays[j].nbIdx) continue;
                auto hit = intersectLinesWithMinAngle(rays[i].origin, rays[i].dir,
                                                      rays[j].origin, rays[j].dir, 10.0);
                if (!hit || !isInsideViewport(*hit)) continue;
                const double d = std::hypot(hit->x() - candidate.x(), hit->y() - candidate.y());
                if (d < bestInterDist) {
                    bestInterDist = d;
                    bestHitPt = *hit;
                    hitR1 = rays[i];
                    hitR2 = rays[j];
                    hasInterHit = true;
                }
            }
        }
        if (hasInterHit) {
            showIntersectionSnapGuides(hitR1.origin - hitR1.dir * 4000.0,
                                       hitR1.origin + hitR1.dir * 4000.0,
                                       hitR2.origin - hitR2.dir * 4000.0,
                                       hitR2.origin + hitR2.dir * 4000.0,
                                       bestHitPt);
            return bestHitPt;
        }

        double bestRayDist = std::numeric_limits<double>::infinity();
        QPointF bestProj = candidate;
        Ray bestRay{};
        for (const auto& r : rays) {
            const double d = distPointToLine(candidate, r.origin, r.dir);
            if (d < bestRayDist) {
                bestRayDist = d;
                bestProj = projectPointOntoLine(candidate, r.origin, r.dir);
                bestRay = r;
            }
        }
        if (std::isfinite(bestRayDist)) {
            showSingleSnapGuide(bestRay.origin - bestRay.dir * 4000.0,
                                bestRay.origin + bestRay.dir * 4000.0);
            return bestProj;
        }
    }

    if (!smartSnapDragEnabled_) {
        clearSnapGuides();
        return constrainStationDragPosition(candidate);
    }

    // 默认开启：多线延长线交点吸附（最多取距离最近的 4 条延长线两两求交）
    if (dragExtensionLines_.size() >= 2) {
        std::vector<std::pair<double, std::size_t>> ranked;
        ranked.reserve(dragExtensionLines_.size());
        for (std::size_t i = 0; i < dragExtensionLines_.size(); ++i) {
            const double d = distPointToLine(candidate, dragExtensionLines_[i].p,
                                             dragExtensionLines_[i].dir);
            ranked.emplace_back(d, i);
        }
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        const std::size_t lim = std::min<std::size_t>(4, ranked.size());

        double bestInterDist = pointSnapRadiusScene;
        bool hasInterHit = false;
        QPointF bestHitPt;
        SnapLine hitL1{}, hitL2{};
        for (std::size_t i = 0; i < lim; ++i) {
            for (std::size_t j = i + 1; j < lim; ++j) {
                const auto& l1 = dragExtensionLines_[ranked[i].second];
                const auto& l2 = dragExtensionLines_[ranked[j].second];
                auto hit = intersectLinesWithMinAngle(l1.p, l1.dir, l2.p, l2.dir, 10.0);
                if (!hit || !isInsideViewport(*hit)) continue;
                const double d = std::hypot(hit->x() - candidate.x(), hit->y() - candidate.y());
                if (d < bestInterDist) {
                    bestInterDist = d;
                    bestHitPt = *hit;
                    hitL1 = l1;
                    hitL2 = l2;
                    hasInterHit = true;
                }
            }
        }
        if (hasInterHit) {
            showIntersectionSnapGuides(hitL1.p - hitL1.dir * 4000.0,
                                       hitL1.p + hitL1.dir * 4000.0,
                                       hitL2.p - hitL2.dir * 4000.0,
                                       hitL2.p + hitL2.dir * 4000.0,
                                       bestHitPt);
            return bestHitPt;
        }
    }

    // 线吸附（1 自由度）：单条延长线 或 邻接站水平/垂直对齐线（屏幕空间 6px）
    double bestLineDist = lineSnapRadiusScene;
    bool hasLineHit = false;
    QPointF bestLineProj = candidate;
    QPointF bestGuideA;
    QPointF bestGuideB;

    for (const auto& ext : dragExtensionLines_) {
        const double d = distPointToLine(candidate, ext.p, ext.dir);
        if (d < bestLineDist) {
            bestLineDist = d;
            bestLineProj = projectPointOntoLine(candidate, ext.p, ext.dir);
            bestGuideA = ext.p - ext.dir * 4000.0;
            bestGuideB = ext.p + ext.dir * 4000.0;
            hasLineHit = true;
        }
    }
    for (const QPointF& nb : dragNeighborPositions_) {
        const double dH = std::abs(candidate.y() - nb.y());
        if (dH < bestLineDist) {
            bestLineDist = dH;
            bestLineProj = QPointF(candidate.x(), nb.y());
            bestGuideA = QPointF(nb.x() - 4000.0, nb.y());
            bestGuideB = QPointF(nb.x() + 4000.0, nb.y());
            hasLineHit = true;
        }
        const double dV = std::abs(candidate.x() - nb.x());
        if (dV < bestLineDist) {
            bestLineDist = dV;
            bestLineProj = QPointF(nb.x(), candidate.y());
            bestGuideA = QPointF(nb.x(), nb.y() - 4000.0);
            bestGuideB = QPointF(nb.x(), nb.y() + 4000.0);
            hasLineHit = true;
        }
    }

    if (hasLineHit) {
        showSingleSnapGuide(bestGuideA, bestGuideB);
        return bestLineProj;
    }

    clearSnapGuides();
    return constrainStationDragPosition(candidate);
}

void NetworkScene::beginStationDrag(const core::StationID& anchorStationId) {
    clearSlideGuideLines();
    clearSnapGuides();
    dragAnchorStationId_.reset();
    dragNeighborPositions_.clear();
    dragExtensionLines_.clear();
    hasSlideLinePair_ = false;

    if (bridge_ && bridge_->activeLayout()) {
        auto sit = bridge_->activeLayout()->stationLayouts.find(anchorStationId);
        if (sit != bridge_->activeLayout()->stationLayouts.end() && sit->second.locked) {
            draggingStations_ = false;
            dragStartPositions_.clear();
            emit reachabilityHintChanged(QStringLiteral("该车站坐标已锁定，无法拖动"), true);
            return;
        }
    }

    draggingStations_ = true;
    dragStartPositions_.clear();
    if (auto* item = findStationItem(anchorStationId)) {
        dragStartPositions_[anchorStationId] = item->pos();
        dragAnchorOriginPos_ = item->pos();
    } else {
        dragAnchorOriginPos_ = stationCurrentPos(anchorStationId);
    }
    dragAnchorStationId_ = anchorStationId;

    for (const auto& sid : selectedStationIds()) {
        if (bridge_ && bridge_->activeLayout()) {
            auto sit = bridge_->activeLayout()->stationLayouts.find(sid);
            if (sit != bridge_->activeLayout()->stationLayouts.end() && sit->second.locked) {
                continue;
            }
        }
        if (auto* item = findStationItem(sid)) {
            dragStartPositions_[sid] = item->pos();
        }
    }

    // 收集去重直接邻接站与各相邻方向的延长参考线（覆盖单线/复线及多线枢纽）
    if (bridge_) {
        const auto& net = bridge_->document().railwayNetwork;
        std::vector<core::StationID> uniqueNeighbors;
        for (const core::Section* sec : net.getConnectedSections(anchorStationId)) {
            if (!sec) continue;
            const core::StationID nbId =
                (sec->startStationId == anchorStationId) ? sec->endStationId : sec->startStationId;
            if (nbId == anchorStationId) continue;
            if (std::find(uniqueNeighbors.begin(), uniqueNeighbors.end(), nbId) ==
                uniqueNeighbors.end()) {
                uniqueNeighbors.push_back(nbId);
            }
        }

        for (const core::StationID& nbId : uniqueNeighbors) {
            const QPointF nbPos = stationCurrentPos(nbId);
            dragNeighborPositions_.push_back(nbPos);

            std::vector<core::StationID> outerNbs;
            for (const core::Section* nSec : net.getConnectedSections(nbId)) {
                if (!nSec) continue;
                const core::StationID n2Id =
                    (nSec->startStationId == nbId) ? nSec->endStationId : nSec->startStationId;
                if (n2Id == nbId || n2Id == anchorStationId) continue;
                if (std::find(outerNbs.begin(), outerNbs.end(), n2Id) == outerNbs.end()) {
                    outerNbs.push_back(n2Id);
                }
            }
            if (!outerNbs.empty()) {
                QPointF curVec = dragAnchorOriginPos_ - nbPos;
                double curLen = std::hypot(curVec.x(), curVec.y());
                QPointF curDir = (curLen > 1e-4) ? (curVec / curLen) : QPointF(1.0, 0.0);

                // 取最接近当前进站延伸方向的外侧邻接线段作为延长线基准
                double bestAlign = -2.0;
                QPointF bestDir;
                bool foundOuter = false;
                for (const core::StationID& n2Id : outerNbs) {
                    const QPointF n2Pos = stationCurrentPos(n2Id);
                    const QPointF extVec = nbPos - n2Pos;
                    const double extLen = std::hypot(extVec.x(), extVec.y());
                    if (extLen < 1e-4) continue;
                    const QPointF extDir = extVec / extLen;
                    const double dot = extDir.x() * curDir.x() + extDir.y() * curDir.y();
                    if (outerNbs.size() == 1 || dot > bestAlign) {
                        bestAlign = dot;
                        bestDir = extDir;
                        foundOuter = true;
                    }
                }
                if (foundOuter) {
                    dragExtensionLines_.push_back({nbPos, bestDir});
                }
            }
        }

        slideAnchorStationId_ = anchorStationId;
        slideOriginPos_ = dragAnchorOriginPos_;
        slideAxes_.clear();
        if (uniqueNeighbors.size() == 2) {
            const QPointF p0 = dragNeighborPositions_[0];
            const QPointF p1 = dragNeighborPositions_[1];
            const double len = std::hypot(p1.x() - p0.x(), p1.y() - p0.y());
            if (len > 1e-4) {
                hasSlideLinePair_ = true;
                slidePairLineAnchor_ = p0;
                slideAxes_.push_back(QPointF((p1.x() - p0.x()) / len, (p1.y() - p0.y()) / len));
            }
        }
        if (slideAxes_.empty()) {
            for (const QPointF& nbPos : dragNeighborPositions_) {
                const double dx = nbPos.x() - slideOriginPos_.x();
                const double dy = nbPos.y() - slideOriginPos_.y();
                const double len = std::hypot(dx, dy);
                if (len < 1e-4) continue;
                const QPointF u(dx / len, dy / len);
                bool dup = false;
                for (const QPointF& existing : slideAxes_) {
                    if (std::abs(u.x() * existing.y() - u.y() * existing.x()) < 1e-3) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    slideAxes_.push_back(u);
                }
            }
        }

        if (toolMode_ == EditorTool::SlideAlongSection) {
            if (slideAxes_.empty()) {
                emit reachabilityHintChanged(
                    QStringLiteral("该节点未连接任何区间，沿区间滑动已将其位置锁定"), true);
            } else {
                const QPointF anchorPt = hasSlideLinePair_ ? slidePairLineAnchor_ : slideOriginPos_;
                QPen rayPen(QColor(148, 163, 184, 120), 1.2, Qt::DashLine);
                rayPen.setCosmetic(true);
                for (const QPointF& u : slideAxes_) {
                    auto* ray = addLine(
                        QLineF(anchorPt - u * 4000.0, anchorPt + u * 4000.0), rayPen);
                    ray->setZValue(3.5);
                    slideGuideLines_.push_back(ray);
                }
                QPen activePen(QColor("#0284C7"), 2.0, Qt::DashLine);
                activePen.setCosmetic(true);
                activeSlideGuideLine_ = addLine(
                    QLineF(anchorPt - slideAxes_.front() * 4000.0,
                           anchorPt + slideAxes_.front() * 4000.0),
                    activePen);
                activeSlideGuideLine_->setZValue(4.5);
            }
        }
    }
}

void NetworkScene::onStationPreviewMoved(const core::StationID& stationId) {
    if (auto* st = findStationItem(stationId)) {
        ensureSceneCoversRect(QRectF(st->pos(), QSizeF(1.0, 1.0)), 1500.0);
    }
    syncConnectedSectionsForStation(stationId);
    refreshControlPointHandles();
}

void NetworkScene::updateDynamicSceneRect() {
    QRectF bounds = itemsBoundingRect();
    QRectF base(-1500.0, -1000.0, 3000.0, 2000.0);
    if (!bounds.isNull()) {
        bounds.adjust(-2500.0, -2500.0, 2500.0, 2500.0);
        base = base.united(bounds);
    }
    setSceneRect(base);
}

void NetworkScene::ensureSceneCoversRect(const QRectF& target, double margin) {
    QRectF padded = target.adjusted(-margin, -margin, margin, margin);
    QRectF cur = sceneRect();
    if (!cur.contains(padded)) {
        setSceneRect(cur.united(padded));
    }
}

void NetworkScene::endStationDrag() {
    clearSlideGuideLines();
    clearSnapGuides();
    dragAnchorStationId_.reset();
    dragNeighborPositions_.clear();
    dragExtensionLines_.clear();
    hasSlideLinePair_ = false;
    if (!draggingStations_ || !bridge_) return;
    draggingStations_ = false;

    std::unordered_map<core::StationID, core::Point2D> moved;
    for (const auto& [sid, startPos] : dragStartPositions_) {
        if (auto* item = findStationItem(sid)) {
            const QPointF endPos = item->pos();
            if (std::hypot(endPos.x() - startPos.x(), endPos.y() - startPos.y()) > 0.5) {
                moved[sid] = core::Point2D{endPos.x(), endPos.y()};
            }
        }
    }
    dragStartPositions_.clear();

    if (!moved.empty()) {
        auto cmd = std::make_unique<app::MoveStationCommand>(bridge_->activeLayoutId(),
                                                            std::move(moved));
        bridge_->execute(std::move(cmd), true);
    }
}

void NetworkScene::requestInlineRenameStation(const core::StationID& stationId) {
    if (!bridge_) return;
    const core::Station* st = bridge_->document().railwayNetwork.getStation(stationId);
    if (!st) return;

    QWidget* parentWidget = views().isEmpty() ? nullptr : views().first()->window();
    QDialog dlg(parentWidget);
    const bool isSb = st->isSignalBox();
    dlg.setWindowTitle(isSb ? QStringLiteral("编辑信号场") : QStringLiteral("编辑车站"));
    dlg.setMinimumWidth(340);

    auto* form = new QFormLayout(&dlg);
    form->setContentsMargins(14, 14, 14, 12);
    form->setSpacing(10);

    auto* nameEdit = new QLineEdit(QtSessionBridge::toQString(st->name), &dlg);
    nameEdit->selectAll();

    auto* shortNameEdit = new QLineEdit(QtSessionBridge::toQString(st->shortName), &dlg);
    shortNameEdit->setPlaceholderText(QStringLiteral("可选（副站名 / 站码）"));

    QComboBox* levelCombo = nullptr;
    if (!isSb) {
        levelCombo = new QComboBox(&dlg);
        const auto& lvlCfg = bridge_->document().railwayNetwork.stationLevelConfig();
        for (int lvl = core::StationLevelConfig::kMinLevel;
             lvl <= core::StationLevelConfig::kMaxLevel; ++lvl) {
            levelCombo->addItem(
                QStringLiteral("Lv.%1 - %2")
                    .arg(lvl)
                    .arg(QString::fromStdString(lvlCfg.getName(lvl))),
                lvl);
        }
        const int curIdx = levelCombo->findData(st->level);
        if (curIdx >= 0) {
            levelCombo->setCurrentIndex(curIdx);
        }
    }

    form->addRow(isSb ? QStringLiteral("信号场名称:") : QStringLiteral("车站名称:"), nameEdit);
    form->addRow(QStringLiteral("副站名:"), shortNameEdit);
    if (levelCombo) {
        form->addRow(QStringLiteral("车站等级:"), levelCombo);
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    if (auto* okBtn = buttons->button(QDialogButtonBox::Ok)) {
        okBtn->setText(QStringLiteral("确定"));
        okBtn->setDefault(true);
    }
    if (auto* cancelBtn = buttons->button(QDialogButtonBox::Cancel)) {
        cancelBtn->setText(QStringLiteral("取消"));
    }
    form->addRow(buttons);

    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (nameEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("名称无效"),
                                 QStringLiteral("车站名称不能为空。"));
            nameEdit->setFocus();
            return;
        }
        dlg.accept();
    });

    nameEdit->setFocus();
    if (dlg.exec() != QDialog::Accepted) return;

    const std::string nextName = QtSessionBridge::fromQString(nameEdit->text().trimmed());
    const std::string nextShortName = QtSessionBridge::fromQString(shortNameEdit->text().trimmed());
    const int nextLevel = levelCombo ? levelCombo->currentData().toInt() : st->level;
    if (nextName == st->name && nextShortName == st->shortName && nextLevel == st->level) {
        return;
    }

    core::Station updated = *st;
    updated.name = nextName;
    updated.shortName = nextShortName;
    updated.level = nextLevel;
    bridge_->execute(std::make_unique<app::ModifyStationCommand>(std::move(updated)), false);
}

void NetworkScene::requestOpenSignalBoxEditor(const core::StationID& stationId) {
    if (!bridge_) return;
    if (!bridge_->document().railwayNetwork.getStation(stationId)) return;
    emit signalBoxEditorRequested(QtSessionBridge::toQString(stationId));
}

void NetworkScene::onControlPointPreviewMoved(const core::SectionID& sectionId,
                                              std::size_t cpIndex,
                                              const QPointF& scenePos) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    auto* secItem = findSectionItem(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end() || !secItem) return;

    const QPointF startPos = stationCurrentPos(sec->startStationId);
    const QPointF endPos = stationCurrentPos(sec->endStationId);
    const QPointF offVec = unitNormalVec(startPos, endPos) * sclIt->second.parallelOffset;
    const QPointF p0 = startPos + offVec;
    const QPointF p1 = endPos + offVec;

    std::vector<core::Offset2D> cps = sclIt->second.controlPoints;
    if (cpIndex >= cps.size()) return;

    if (cps.size() == 1) {
        const QPointF mid((p0.x() + p1.x()) * 0.5, (p0.y() + p1.y()) * 0.5);
        cps[0] = core::Offset2D{scenePos.x() - mid.x(), scenePos.y() - mid.y()};
    } else {
        const QPointF anchor = (cpIndex == 0) ? p0 : p1;
        cps[cpIndex] = core::Offset2D{scenePos.x() - anchor.x(), scenePos.y() - anchor.y()};
    }

    secItem->syncFromModel(doc, layout, renderOptions_, startPos, endPos, &cps);
}

void NetworkScene::commitControlPointMove(const core::SectionID& sectionId,
                                          std::size_t cpIndex,
                                          const QPointF& scenePos) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;

    const QPointF startPos = stationCurrentPos(sec->startStationId);
    const QPointF endPos = stationCurrentPos(sec->endStationId);
    const QPointF offVec = unitNormalVec(startPos, endPos) * sclIt->second.parallelOffset;
    const QPointF p0 = startPos + offVec;
    const QPointF p1 = endPos + offVec;

    core::SectionLayout updated = sclIt->second;
    if (cpIndex >= updated.controlPoints.size()) return;

    if (updated.controlPoints.size() == 1) {
        const QPointF mid((p0.x() + p1.x()) * 0.5, (p0.y() + p1.y()) * 0.5);
        updated.controlPoints[0] = core::Offset2D{scenePos.x() - mid.x(), scenePos.y() - mid.y()};
    } else {
        const QPointF anchor = (cpIndex == 0) ? p0 : p1;
        updated.controlPoints[cpIndex] =
            core::Offset2D{scenePos.x() - anchor.x(), scenePos.y() - anchor.y()};
    }

    bridge_->execute(
        std::make_unique<app::ModifySectionLayoutCommand>(
            bridge_->activeLayoutId(), sectionId, std::move(updated), "调整区间曲线控制点"),
        true);
}

void NetworkScene::onWaypointPreviewMoved(const core::SectionID& sectionId,
                                          std::size_t wpIndex,
                                          const QPointF& scenePos) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;
    if (wpIndex >= sclIt->second.waypoints.size()) return;

    std::vector<core::Point2D> wps = sclIt->second.waypoints;
    wps[wpIndex] = core::Point2D{scenePos.x(), scenePos.y()};

    const std::size_t origSize = sclIt->second.waypoints.size();
    for (const core::Section* peer :
         doc.railwayNetwork.getSectionsBetween(sec->startStationId, sec->endStationId)) {
        if (!peer) continue;
        auto* peerItem = findSectionItem(peer->id);
        auto peerSclIt = layout.sectionLayouts.find(peer->id);
        if (!peerItem || peerSclIt == layout.sectionLayouts.end()) continue;
        if (peer->id != sectionId && peerSclIt->second.waypoints.size() != origSize) continue;

        const QPointF pA = stationCurrentPos(peer->startStationId);
        const QPointF pB = stationCurrentPos(peer->endStationId);
        if (peer->startStationId == sec->startStationId) {
            peerItem->syncFromModel(doc, layout, renderOptions_, pA, pB, nullptr, &wps);
        } else {
            std::vector<core::Point2D> rev(wps.rbegin(), wps.rend());
            peerItem->syncFromModel(doc, layout, renderOptions_, pA, pB, nullptr, &rev);
        }
    }
}

void NetworkScene::commitWaypointMove(const core::SectionID& sectionId,
                                      std::size_t wpIndex,
                                      const QPointF& scenePos) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;
    if (wpIndex >= sclIt->second.waypoints.size()) return;

    const std::size_t origSize = sclIt->second.waypoints.size();
    std::vector<core::Point2D> updatedWps = sclIt->second.waypoints;
    updatedWps[wpIndex] = core::Point2D{scenePos.x(), scenePos.y()};

    std::vector<const core::Section*> peers;
    for (const core::Section* peer :
         doc.railwayNetwork.getSectionsBetween(sec->startStationId, sec->endStationId)) {
        if (!peer) continue;
        auto peerSclIt = layout.sectionLayouts.find(peer->id);
        if (peerSclIt == layout.sectionLayouts.end()) continue;
        if (peer->id == sectionId || peerSclIt->second.waypoints.size() == origSize) {
            peers.push_back(peer);
        }
    }

    if (peers.size() <= 1) {
        core::SectionLayout updated = sclIt->second;
        updated.waypoints = std::move(updatedWps);
        bridge_->execute(
            std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), sectionId, std::move(updated), "调整区间路径点"),
            true);
        return;
    }

    auto macro = std::make_unique<app::MacroCommand>("调整平行区间路径点");
    for (const core::Section* peer : peers) {
        core::SectionLayout peerUpdated = layout.sectionLayouts.at(peer->id);
        if (peer->startStationId == sec->startStationId) {
            peerUpdated.waypoints = updatedWps;
        } else {
            peerUpdated.waypoints.assign(updatedWps.rbegin(), updatedWps.rend());
        }
        macro->addCommand(std::make_unique<app::ModifySectionLayoutCommand>(
            bridge_->activeLayoutId(), peer->id, std::move(peerUpdated), "调整区间路径点"));
    }
    bridge_->execute(std::move(macro), false);
}

void NetworkScene::refreshControlPointHandles() {
    for (auto* cp : cpHandles_) {
        removeItem(cp);
        delete cp;
    }
    cpHandles_.clear();

    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto selSecs = selectedSectionIds();
    if (selSecs.size() != 1 || !selectedStationIds().empty()) {
        return;
    }

    const core::SectionID& secId = selSecs.front();
    const core::Section* sec = bridge_->document().railwayNetwork.getSection(secId);
    const auto& layout = *bridge_->activeLayout();
    auto sclIt = layout.sectionLayouts.find(secId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;

    const auto& wps = sclIt->second.waypoints;
    if (!wps.empty()) {
        for (std::size_t i = 0; i < wps.size(); ++i) {
            auto* handle = new ControlPointHandleItem(
                secId, i, this, ControlPointHandleItem::HandleKind::Waypoint);
            handle->setUpdatingFromModel(true);
            addItem(handle);
            handle->setPos(wps[i].x, wps[i].y);
            handle->setUpdatingFromModel(false);
            cpHandles_.push_back(handle);
        }
        return;
    }

    const auto& cps = sclIt->second.controlPoints;
    if (cps.empty()) return;

    const QPointF startPos = stationCurrentPos(sec->startStationId);
    const QPointF endPos = stationCurrentPos(sec->endStationId);
    const QPointF offVec = unitNormalVec(startPos, endPos) * sclIt->second.parallelOffset;
    const QPointF p0 = startPos + offVec;
    const QPointF p1 = endPos + offVec;

    for (std::size_t i = 0; i < cps.size(); ++i) {
        QPointF anchor;
        if (cps.size() == 1) {
            anchor = QPointF((p0.x() + p1.x()) * 0.5, (p0.y() + p1.y()) * 0.5);
        } else {
            anchor = (i == 0) ? p0 : p1;
        }
        auto* handle = new ControlPointHandleItem(secId, i, this);
        handle->setUpdatingFromModel(true);
        addItem(handle);
        handle->setPos(anchor.x() + cps[i].x, anchor.y() + cps[i].y);
        handle->setUpdatingFromModel(false);
        cpHandles_.push_back(handle);
    }
}

void NetworkScene::onSceneSelectionChanged() {
    refreshControlPointHandles();
    const auto selSt = selectedStationIds();
    std::unordered_set<core::StationID> currentSelected(selSt.begin(), selSt.end());
    const std::optional<core::StationID> prevKey = keyStationId_;
    if (keyStationId_) {
        if (selSt.size() < 2 || currentSelected.count(*keyStationId_) == 0) {
            keyStationId_.reset();
            emit keyStationChanged();
        }
    }
    if (prevKey) {
        syncKeyStationVisualsFor(*prevKey);
    }
    for (const auto& sid : lastSelectedStationIds_) {
        syncKeyStationVisualsFor(sid);
    }
    for (const auto& sid : currentSelected) {
        if (lastSelectedStationIds_.count(sid) == 0) {
            syncKeyStationVisualsFor(sid);
        }
    }
    lastSelectedStationIds_ = std::move(currentSelected);
    scheduleAdaptiveLodRefresh();
    emit entitySelectionChanged();
}

void NetworkScene::scheduleAdaptiveLodRefresh() {
    if (lodRefreshTimer_ && !lodRefreshTimer_->isActive()) {
        lodRefreshTimer_->start();
    }
}

void NetworkScene::rebuildLineBadges() {
    for (auto it = lineBadgeItems_.begin(); it != lineBadgeItems_.end(); ++it) {
        if (it.value()) {
            removeItem(it.value());
            delete it.value();
        }
    }
    lineBadgeItems_.clear();

    if (!bridge_ || !renderOptions_.showLineNames ||
        renderOptions_.coloringMode != RenderOptions::ColoringMode::ByLine) {
        return;
    }
    const core::NetworkLayout* layout = bridge_->activeLayout();
    if (!layout) return;
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;

    // 统计每条物理区间被多少可见线路使用，优先把线路标志放在独享区间上避免多线牌叠加在共线主干
    std::unordered_map<core::SectionID, int> secUseCount;
    for (const auto& [lid, ln] : net.lines()) {
        if (renderOptions_.hiddenLines.count(lid) > 0) continue;
        auto llIt = layout->lineLayouts.find(lid);
        if (llIt != layout->lineLayouts.end() && !llIt->second.visible) continue;
        for (const auto& sid : ln.sectionIds) {
            ++secUseCount[sid];
        }
    }

    std::vector<const core::Line*> lines;
    lines.reserve(net.lines().size());
    for (const auto& [lid, ln] : net.lines()) {
        (void)lid;
        lines.push_back(&ln);
    }
    std::sort(lines.begin(), lines.end(), [](const core::Line* a, const core::Line* b) {
        if (a->name != b->name) return a->name < b->name;
        return a->id < b->id;
    });

    for (const core::Line* line : lines) {
        if (!line || line->name.empty() || line->sectionIds.empty()) continue;
        if (renderOptions_.hiddenLines.count(line->id) > 0) continue;
        auto llIt = layout->lineLayouts.find(line->id);
        if (llIt != layout->lineLayouts.end() && !llIt->second.visible) continue;

        auto pickBestAnchor = [&](bool exclusiveOnly) -> const core::Section* {
            const core::Section* best = nullptr;
            double bestLen = -1.0;
            for (const auto& secId : line->sectionIds) {
                SectionGraphicsItem* secItem = findSectionItem(secId);
                if (!secItem || !secItem->isVisible()) continue;
                if (exclusiveOnly && secUseCount[secId] > 1) continue;
                const core::Section* sec = net.getSection(secId);
                if (!sec) continue;
                const QPointF a = stationCurrentPos(sec->startStationId);
                const QPointF b = stationCurrentPos(sec->endStationId);
                const double len = std::hypot(b.x() - a.x(), b.y() - a.y());
                if (len > bestLen) {
                    bestLen = len;
                    best = sec;
                }
            }
            return best;
        };

        const core::Section* anchorSec = pickBestAnchor(true);
        if (!anchorSec) {
            anchorSec = pickBestAnchor(false);
        }
        if (!anchorSec) continue;

        const QPointF rawA = stationCurrentPos(anchorSec->startStationId);
        const QPointF rawB = stationCurrentPos(anchorSec->endStationId);
        double dx = rawB.x() - rawA.x();
        double dy = rawB.y() - rawA.y();
        const double len = std::hypot(dx, dy);
        QPointF nrm(0.0, -1.0);
        if (len > 1e-4) {
            dx /= len;
            dy /= len;
            nrm = QPointF(dy, -dx);
            if (nrm.y() > 0.35) {
                nrm = -nrm;  // 优先向线上方偏移
            }
        }

        double parallelOffset = 0.0;
        std::vector<core::Offset2D> cps;
        std::vector<core::Point2D> wps;
        if (auto sclIt = layout->sectionLayouts.find(anchorSec->id);
            sclIt != layout->sectionLayouts.end()) {
            parallelOffset = sclIt->second.parallelOffset;
            cps = sclIt->second.controlPoints;
            wps = sclIt->second.waypoints;
        }
        const QPointF unitNormRaw = (len > 1e-4) ? QPointF(-dy, dx) : QPointF(0.0, 1.0);
        const QPointF p0 = rawA + unitNormRaw * parallelOffset;
        const QPointF p1 = rawB + unitNormRaw * parallelOffset;
        QPointF midPt = 0.5 * (p0 + p1);
        if (!wps.empty()) {
            std::vector<QPointF> centerPts;
            centerPts.reserve(wps.size() + 2);
            centerPts.push_back(rawA);
            for (const auto& wp : wps) {
                centerPts.emplace_back(wp.x, wp.y);
            }
            centerPts.push_back(rawB);
            const QPainterPath smooth =
                buildSmoothPolylinePath(buildOffsetPolyline(centerPts, parallelOffset), 18.0);
            if (smooth.length() > 1e-4) {
                midPt = smooth.pointAtPercent(0.5);
                const double rad = -smooth.angleAtPercent(0.5) * 3.14159265358979323846 / 180.0;
                nrm = QPointF(std::sin(rad), -std::cos(rad));
                if (nrm.y() > 0.35) {
                    nrm = -nrm;
                }
            }
        } else if (cps.size() == 1) {
            const QPointF ctrl = midPt + QPointF(cps[0].x, cps[0].y);
            midPt = 0.25 * p0 + 0.5 * ctrl + 0.25 * p1;
        } else if (cps.size() >= 2) {
            const QPointF c1 = p0 + (p1 - p0) / 3.0 + QPointF(cps[0].x, cps[0].y);
            const QPointF c2 = p0 + 2.0 * (p1 - p0) / 3.0 + QPointF(cps[1].x, cps[1].y);
            midPt = 0.125 * p0 + 0.375 * c1 + 0.375 * c2 + 0.125 * p1;
        }

        const QColor effCol(
            QtSessionBridge::toQString(doc.getEffectiveLineColor(*layout, line->id)));
        const bool hl =
            renderOptions_.highlightedLineId && *renderOptions_.highlightedLineId == line->id;
        const bool dim =
            (renderOptions_.highlightedLineId && *renderOptions_.highlightedLineId != line->id) ||
            renderOptions_.highlightedNetId.has_value();

        QString parentLineName;
        if (line->parentLineId && !line->parentLineId->empty()) {
            if (const core::Line* parentLine = net.getLine(*line->parentLineId)) {
                parentLineName = QtSessionBridge::toQString(parentLine->name);
            }
        }

        auto* badge = new LineBadgeGraphicsItem(line->id);
        badge->syncBadge(QtSessionBridge::toQString(line->name), effCol, midPt, nrm, hl, dim,
                         renderOptions_.adaptiveLod, parentLineName);
        addItem(badge);
        lineBadgeItems_.insert(QtSessionBridge::toQString(line->id), badge);
    }
}

void NetworkScene::refreshAdaptiveLodNow() {
    if (lodRefreshTimer_) {
        lodRefreshTimer_->stop();
    }
    const double zoom = activeViewZoom();
    const QRectF vpScene = activeViewportSceneRect();

    LodDisplayConfig lodCfg = renderOptions_.lodConfig;
    lodCfg.normalize();

    const bool geomAdaptive = isAdaptiveZoomActive(renderOptions_.adaptiveLod, zoom);
    const bool labelLodActive =
        renderOptions_.adaptiveLod &&
        ((zoom < lodCfg.nearMaxZoom - 1e-4) || (zoom < lodCfg.signalBoxMinZoom - 1e-4));

    auto isLabelAllowed = [&](const StationGraphicsItem* stItem) {
        return stItem->isSignalBox()
                   ? (renderOptions_.showSignalBoxes && renderOptions_.showSignalBoxNames)
                   : renderOptions_.showStationNames;
    };

    auto segmentIntersectsRect = [](const QPointF& a, const QPointF& b, const QRectF& r) {
        if (std::max(a.x(), b.x()) < r.left() || std::min(a.x(), b.x()) > r.right() ||
            std::max(a.y(), b.y()) < r.top() || std::min(a.y(), b.y()) > r.bottom()) {
            return false;
        }
        double t0 = 0.0;
        double t1 = 1.0;
        const double dx = b.x() - a.x();
        const double dy = b.y() - a.y();
        auto clip = [&](double p, double q) {
            if (std::abs(p) < 1e-9) {
                return q >= 0.0;
            }
            const double t = q / p;
            if (p < 0.0) {
                if (t > t1) return false;
                if (t > t0) t0 = t;
            } else {
                if (t < t0) return false;
                if (t < t1) t1 = t;
            }
            return true;
        };
        return clip(-dx, a.x() - r.left()) && clip(dx, r.right() - a.x()) &&
               clip(-dy, a.y() - r.top()) && clip(dy, r.bottom() - a.y());
    };

    const QRectF paddedVp =
        vpScene.isNull()
            ? QRectF()
            : vpScene.adjusted(-220.0 / zoom, -220.0 / zoom, 220.0 / zoom, 220.0 / zoom);

    auto positionLineBadges = [&](const std::vector<QRectF>& occupiedScreenRects,
                                  const QRectF& vpCullScene) {
        if (lineBadgeItems_.isEmpty()) return;

        std::vector<LineBadgeGraphicsItem*> badges;
        badges.reserve(static_cast<std::size_t>(lineBadgeItems_.size()));
        for (auto it = lineBadgeItems_.begin(); it != lineBadgeItems_.end(); ++it) {
            LineBadgeGraphicsItem* badge = it.value();
            if (!badge) continue;
            if (!vpCullScene.isNull() && !vpCullScene.contains(badge->anchorPos())) {
                continue;
            }
            badges.push_back(badge);
        }
        if (badges.empty()) return;

        std::sort(badges.begin(), badges.end(),
                  [](const LineBadgeGraphicsItem* a, const LineBadgeGraphicsItem* b) {
                      return a->lineId() < b->lineId();
                  });

        const QRectF vpCullScreen =
            vpCullScene.isNull()
                ? QRectF()
                : QRectF(vpCullScene.left() * zoom - 160.0, vpCullScene.top() * zoom - 160.0,
                         vpCullScene.width() * zoom + 320.0, vpCullScene.height() * zoom + 320.0);

        ScreenSpatialGrid obstacleGrid(64.0);
        std::vector<QRectF> allObstacles;
        allObstacles.reserve(occupiedScreenRects.size() + 64);
        for (const QRectF& occ : occupiedScreenRects) {
            const std::size_t idx = allObstacles.size();
            allObstacles.push_back(occ);
            obstacleGrid.insertRect(idx, occ);
        }

        const bool gatherVisibleLabels = occupiedScreenRects.empty();
        for (auto it = stationItems_.cbegin(); it != stationItems_.cend(); ++it) {
            const StationGraphicsItem* stItem = it.value();
            if (!stItem || !stItem->isVisible()) continue;
            if (!vpCullScene.isNull() && !vpCullScene.contains(stItem->pos())) continue;
            const QPointF stScreen = stItem->pos() * zoom;
            const qreal rDot =
                (geomAdaptive ? stItem->dampedScreenRadius(zoom) : (8.0 * zoom)) + 7.0;
            const QRectF dotRect(stScreen.x() - rDot, stScreen.y() - rDot,
                                 rDot * 2.0, rDot * 2.0);
            obstacleGrid.insertRect(allObstacles.size(), dotRect);
            allObstacles.push_back(dotRect);

            if (gatherVisibleLabels && stItem->labelItem() && stItem->labelItem()->isVisible()) {
                const StationLabelItem* lbl = stItem->labelItem();
                const QRectF br = lbl->boundingRect();
                const QPointF lblScreen = (stItem->pos() + lbl->pos()) * zoom;
                const QRectF lblRect =
                    lbl->isEffectiveAdaptiveLod()
                        ? QRectF(lblScreen.x() + br.x() - 3.0, lblScreen.y() + br.y() - 3.0,
                                 br.width() + 6.0, br.height() + 6.0)
                        : QRectF(lblScreen.x() + br.x() * zoom - 3.0,
                                 lblScreen.y() + br.y() * zoom - 3.0,
                                 br.width() * zoom + 6.0, br.height() * zoom + 6.0);
                obstacleGrid.insertRect(allObstacles.size(), lblRect);
                allObstacles.push_back(lblRect);
            }
        }

        ScreenSpatialGrid segGrid(64.0);
        std::vector<std::pair<QPointF, QPointF>> screenTrackSegs;
        if (bridge_ && bridge_->activeLayout()) {
            const auto& net = bridge_->document().railwayNetwork;
            const auto& layout = *bridge_->activeLayout();
            screenTrackSegs.reserve(128);
            for (auto it = sectionItems_.cbegin(); it != sectionItems_.cend(); ++it) {
                const SectionGraphicsItem* secItem = it.value();
                if (!secItem || !secItem->isVisible()) continue;
                const core::Section* sec = net.getSection(secItem->sectionId());
                if (!sec) continue;
                const QPointF a = stationCurrentPos(sec->startStationId);
                const QPointF b = stationCurrentPos(sec->endStationId);
                if (!vpCullScene.isNull()) {
                    const QRectF segSceneBox(std::min(a.x(), b.x()), std::min(a.y(), b.y()),
                                             std::abs(b.x() - a.x()), std::abs(b.y() - a.y()));
                    if (!vpCullScene.intersects(segSceneBox.adjusted(-24.0, -24.0, 24.0, 24.0))) {
                        continue;
                    }
                }
                QPointF segA = a;
                QPointF segB = b;
                const double len = std::hypot(b.x() - a.x(), b.y() - a.y());
                if (len > 1e-4) {
                    if (auto sclIt = layout.sectionLayouts.find(sec->id);
                        sclIt != layout.sectionLayouts.end()) {
                        const double off = sclIt->second.parallelOffset;
                        const QPointF nrm(-(b.y() - a.y()) / len, (b.x() - a.x()) / len);
                        segA += nrm * off;
                        segB += nrm * off;
                    }
                }
                const QPointF sA = segA * zoom;
                const QPointF sB = segB * zoom;
                QRectF segBox(std::min(sA.x(), sB.x()), std::min(sA.y(), sB.y()),
                              std::abs(sB.x() - sA.x()), std::abs(sB.y() - sA.y()));
                if (!vpCullScreen.isNull()) {
                    segBox = segBox.intersected(vpCullScreen);
                    if (segBox.isEmpty() && !vpCullScreen.contains(sA) &&
                        !vpCullScreen.contains(sB)) {
                        continue;
                    }
                }
                const std::size_t idx = screenTrackSegs.size();
                screenTrackSegs.emplace_back(sA, sB);
                segGrid.insertRect(idx, segBox);
            }
        }

        ScreenSpatialGrid placedBadgeGrid(64.0);
        std::vector<QRectF> placedBadges;
        placedBadges.reserve(badges.size());

        std::vector<std::uint32_t> obsStamps(allObstacles.size(), 0);
        std::vector<std::uint32_t> segStamps(screenTrackSegs.size(), 0);
        std::vector<std::uint32_t> badgeStamps(badges.size(), 0);
        std::uint32_t queryStamp = 0;

        for (LineBadgeGraphicsItem* badge : badges) {
            badge->setCurrentZoom(zoom);
            const QRectF br = badge->badgeRect();
            const bool ignoreTx = badge->isEffectiveAdaptiveLod();
            const QPointF n = badge->unitNormal();
            const QPointF t(-n.y(), n.x());

            // 根据线路走向与标志牌宽高计算沿法线方向的最小完全脱离距离
            const qreal halfExtent =
                std::abs(n.x()) * (br.width() * 0.5) + std::abs(n.y()) * (br.height() * 0.5);
            const qreal clearPx = halfExtent + 18.0;
            const qreal distScene = ignoreTx ? (clearPx / zoom) : clearPx;
            const qreal tangScene =
                ignoreTx ? ((br.width() * 0.35) / zoom) : (br.width() * 0.35);

            auto makeScreenRect = [&](const QPointF& sceneCenter) {
                const QPointF sc = sceneCenter * zoom;
                if (ignoreTx) {
                    return QRectF(sc.x() + br.x() - 3.0, sc.y() + br.y() - 3.0,
                                  br.width() + 6.0, br.height() + 6.0);
                }
                return QRectF(sc.x() + br.x() * zoom - 3.0, sc.y() + br.y() * zoom - 3.0,
                              br.width() * zoom + 6.0, br.height() * zoom + 6.0);
            };
            auto hitScore = [&](const QRectF& r) {
                ++queryStamp;
                if (queryStamp == 0) {
                    std::fill(obsStamps.begin(), obsStamps.end(), 0);
                    std::fill(segStamps.begin(), segStamps.end(), 0);
                    std::fill(badgeStamps.begin(), badgeStamps.end(), 0);
                    queryStamp = 1;
                }
                int score = 0;
                obstacleGrid.queryRect(r, obsStamps, queryStamp, [&](std::size_t idx) {
                    if (allObstacles[idx].intersects(r)) score += 2;
                    return true;
                });
                placedBadgeGrid.queryRect(r, badgeStamps, queryStamp, [&](std::size_t idx) {
                    if (placedBadges[idx].intersects(r)) score += 4;
                    return true;
                });
                segGrid.queryRect(r, segStamps, queryStamp, [&](std::size_t idx) {
                    const auto& seg = screenTrackSegs[idx];
                    if (segmentIntersectsRect(seg.first, seg.second, r)) {
                        score += 3;
                    }
                    return true;
                });
                return score;
            };

            const std::array<qreal, 6> normalMults = {1.0, -1.0, 1.45, -1.45, 2.0, -2.0};
            const std::array<qreal, 3> tangentMults = {0.0, 1.0, -1.0};

            QPointF bestPos = badge->anchorPos() + n * distScene;
            QRectF bestRect = makeScreenRect(bestPos);
            int bestScore = std::numeric_limits<int>::max();

            bool foundClean = false;
            for (qreal nm : normalMults) {
                for (qreal tm : tangentMults) {
                    const QPointF cand =
                        badge->anchorPos() + n * (distScene * nm) + t * (tangScene * tm);
                    const QRectF candRect = makeScreenRect(cand);
                    const int sc = hitScore(candRect);
                    if (sc < bestScore) {
                        bestScore = sc;
                        bestPos = cand;
                        bestRect = candRect;
                        if (sc == 0) {
                            foundClean = true;
                            break;
                        }
                    }
                }
                if (foundClean) break;
            }
            badge->setPos(bestPos);
            const std::size_t bIdx = placedBadges.size();
            placedBadges.push_back(bestRect);
            placedBadgeGrid.insertRect(bIdx, bestRect);
        }
    };

    if (!geomAdaptive && !labelLodActive) {
        for (auto it = stationItems_.cbegin(); it != stationItems_.cend(); ++it) {
            StationGraphicsItem* stItem = it.value();
            if (!stItem || !stItem->labelItem()) continue;
            StationLabelItem* lbl = stItem->labelItem();
            const bool wantVis = stItem->isVisible() && isLabelAllowed(stItem);
            if (!wantVis) {
                if (lbl->isVisible()) lbl->setVisible(false);
                continue;
            }
            lbl->setCurrentZoom(zoom);
            if (!lbl->isVisible()) lbl->setVisible(true);
        }
        positionLineBadges({}, paddedVp);
        return;
    }

    int selectedStationCount = 0;
    for (auto it = stationItems_.cbegin(); it != stationItems_.cend(); ++it) {
        const StationGraphicsItem* stItem = it.value();
        if (stItem && stItem->isSelected()) {
            ++selectedStationCount;
            if (selectedStationCount > 6) break;
        }
    }
    const bool forceSelectedNoCull = (selectedStationCount <= 6);

    struct LabelCand {
        StationGraphicsItem* item = nullptr;
        int prioGroup = 1;  // 3=hovered/small-selection, 2=bulk-selected/line-highlighted, 1=normal
        int tierOrder = 3;  // lower numeric StationVisualTier = higher priority
        int level = 0;
        core::StationID id;
    };

    std::vector<LabelCand> candidates;
    candidates.reserve(256);

    for (auto it = stationItems_.cbegin(); it != stationItems_.cend(); ++it) {
        StationGraphicsItem* stItem = it.value();
        if (!stItem || !stItem->labelItem()) continue;
        StationLabelItem* lbl = stItem->labelItem();

        if (!stItem->isVisible() || !isLabelAllowed(stItem)) {
            if (lbl->isVisible()) lbl->setVisible(false);
            continue;
        }

        // 先做视口裁剪，视口外标签直接隐藏，避免无谓的 setCurrentZoom / 字体度量计算
        if (geomAdaptive && !paddedVp.isNull() && !paddedVp.contains(stItem->pos())) {
            if (lbl->isVisible()) lbl->setVisible(false);
            continue;
        }

        const bool hoverHl = stItem->isHoverHighlighted();
        const bool selected = stItem->isSelected();
        const int prioGroup =
            (hoverHl || (selected && forceSelectedNoCull))
                ? 3
                : ((selected || stItem->isHighlighted()) ? 2 : 1);
        const auto tier = stItem->visualTier();

        bool lodEligible = (prioGroup >= 2);
        if (!lodEligible) {
            if (stItem->isSignalBox() || tier == StationVisualTier::T4_SignalBox) {
                lodEligible = (zoom >= lodCfg.signalBoxMinZoom);
            } else if (zoom >= lodCfg.nearMaxZoom - 1e-4) {
                lodEligible = true;
            } else if (zoom < lodCfg.overviewMaxZoom) {
                lodEligible = (tier == StationVisualTier::T1_Hub);
            } else if (zoom < lodCfg.midMaxZoom) {
                lodEligible = (tier == StationVisualTier::T1_Hub ||
                               tier == StationVisualTier::T2_Backbone);
            } else {
                lodEligible = (tier == StationVisualTier::T1_Hub ||
                               tier == StationVisualTier::T2_Backbone ||
                               stItem->stationLevel() >= lodCfg.nearMinLevel);
            }
        }

        // zoom >= 1.0 时保持原生矢量比例，不做视口裁剪或碰撞隐藏，仅按用户配置的近景/信号场等级过滤站名
        if (!geomAdaptive) {
            if (!lodEligible) {
                if (lbl->isVisible()) lbl->setVisible(false);
            } else {
                lbl->setCurrentZoom(zoom);
                if (!lbl->isVisible()) lbl->setVisible(true);
            }
            continue;
        }

        if (!lodEligible) {
            if (lbl->isVisible()) lbl->setVisible(false);
            continue;
        }

        // 仅对真正进入视口且通过 LOD 等级筛选的候选站名更新缩放与几何缓存
        lbl->setCurrentZoom(zoom);
        candidates.push_back(LabelCand{stItem, prioGroup, static_cast<int>(tier),
                                       stItem->stationLevel(), stItem->stationId()});
    }

    if (!geomAdaptive) {
        positionLineBadges({}, paddedVp);
        return;
    }

    std::sort(candidates.begin(), candidates.end(), [](const LabelCand& a, const LabelCand& b) {
        if (a.prioGroup != b.prioGroup) return a.prioGroup > b.prioGroup;
        if (a.tierOrder != b.tierOrder) return a.tierOrder < b.tierOrder;
        if (a.level != b.level) return a.level > b.level;
        return a.id < b.id;
    });

    ScreenSpatialGrid placedLabelGrid(48.0);
    std::vector<QRectF> placedScreenRects;
    placedScreenRects.reserve(candidates.size());
    std::vector<std::uint32_t> labelStamps;
    labelStamps.reserve(candidates.size());
    std::uint32_t labelStamp = 0;

    for (const auto& c : candidates) {
        StationLabelItem* lbl = c.item->labelItem();
        const QPointF stScreen = c.item->pos() * zoom;
        const QPointF offScreen = lbl->pos() * zoom;
        const QPointF push = computeAdaptiveLabelScreenPush(
            lbl->pos(), zoom, c.item->dampedScreenRadius(zoom));
        const QPointF topLeft = stScreen + offScreen + push;
        const QRectF br = lbl->boundingRect();
        // 每侧留 2px（双向间距即至少 4px），既防压盖又不误伤静态 6px 防重叠排版
        const QRectF testRect(topLeft.x() + br.x() - 2.0, topLeft.y() + br.y() - 2.0,
                              br.width() + 4.0, br.height() + 4.0);

        bool collides = false;
        if (c.prioGroup < 3 && !placedScreenRects.empty()) {
            ++labelStamp;
            if (labelStamp == 0) {
                std::fill(labelStamps.begin(), labelStamps.end(), 0);
                labelStamp = 1;
            }
            placedLabelGrid.queryRect(testRect, labelStamps, labelStamp, [&](std::size_t idx) {
                if (placedScreenRects[idx].intersects(testRect)) {
                    collides = true;
                    return false;
                }
                return true;
            });
        }
        if (collides) {
            if (lbl->isVisible()) lbl->setVisible(false);
        } else {
            if (!lbl->isVisible()) lbl->setVisible(true);
            const std::size_t idx = placedScreenRects.size();
            placedScreenRects.push_back(testRect);
            labelStamps.push_back(0);
            placedLabelGrid.insertRect(idx, testRect);
        }
    }
    positionLineBadges(placedScreenRects, paddedVp);
}

void NetworkScene::drawBackground(QPainter* painter, const QRectF& rect) {
    QGraphicsScene::drawBackground(painter, rect);
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& cfg = bridge_->activeLayout()->layoutConfig;
    if (!cfg.showGrid || cfg.gridSize < 4.0) return;

    double step = cfg.gridSize;
    const double scale = std::max(0.001, std::hypot(painter->worldTransform().m11(),
                                                    painter->worldTransform().m12()));
    while (step * scale < 14.0) {
        step *= 2.0;
    }
    const double left = std::floor(rect.left() / step) * step;
    const double top = std::floor(rect.top() / step) * step;

    QPen minorPen(QColor("#F1F5F9"), 1.0);
    minorPen.setCosmetic(true);
    painter->setPen(minorPen);
    for (double x = left; x <= rect.right(); x += step) {
        painter->drawLine(QPointF(x, rect.top()), QPointF(x, rect.bottom()));
    }
    for (double y = top; y <= rect.bottom(); y += step) {
        painter->drawLine(QPointF(rect.left(), y), QPointF(rect.right(), y));
    }

    // 极淡原点十字参考线
    QPen axisPen(QColor("#E2E8F0"), 1.0);
    axisPen.setCosmetic(true);
    painter->setPen(axisPen);
    if (rect.left() <= 0 && rect.right() >= 0) {
        painter->drawLine(QPointF(0.0, rect.top()), QPointF(0.0, rect.bottom()));
    }
    if (rect.top() <= 0 && rect.bottom() >= 0) {
        painter->drawLine(QPointF(rect.left(), 0.0), QPointF(rect.right(), 0.0));
    }
}

void NetworkScene::clearSlideGuideLines() {
    slideAnchorStationId_.reset();
    slideAxes_.clear();
    hasSlideLinePair_ = false;
    for (auto* ray : slideGuideLines_) {
        if (ray) {
            removeItem(ray);
            delete ray;
        }
    }
    slideGuideLines_.clear();
    if (activeSlideGuideLine_) {
        removeItem(activeSlideGuideLine_);
        delete activeSlideGuideLine_;
        activeSlideGuideLine_ = nullptr;
    }
}

void NetworkScene::clearSnapGuides() const {
    auto* self = const_cast<NetworkScene*>(this);
    auto rmLine = [&](QGraphicsLineItem*& item) {
        if (item) {
            self->removeItem(item);
            delete item;
            item = nullptr;
        }
    };
    rmLine(snapGuideLine1_);
    rmLine(snapGuideLine2_);
    rmLine(snapCrosshairH_);
    rmLine(snapCrosshairV_);
    if (snapCrosshairRing_) {
        self->removeItem(snapCrosshairRing_);
        delete snapCrosshairRing_;
        snapCrosshairRing_ = nullptr;
    }
}

void NetworkScene::showSingleSnapGuide(const QPointF& p0, const QPointF& p1) const {
    clearSnapGuides();
    auto* self = const_cast<NetworkScene*>(this);
    QPen pen(QColor("#0284C7"), 1.5, Qt::DashLine);
    pen.setCosmetic(true);
    snapGuideLine1_ = self->addLine(QLineF(p0, p1), pen);
    snapGuideLine1_->setZValue(4.2);
}

void NetworkScene::showIntersectionSnapGuides(const QPointF& a0,
                                              const QPointF& a1,
                                              const QPointF& b0,
                                              const QPointF& b1,
                                              const QPointF& hit) const {
    clearSnapGuides();
    auto* self = const_cast<NetworkScene*>(this);
    QPen pen(QColor("#7C3AED"), 1.6, Qt::DashLine);
    pen.setCosmetic(true);
    snapGuideLine1_ = self->addLine(QLineF(a0, a1), pen);
    snapGuideLine1_->setZValue(4.2);
    snapGuideLine2_ = self->addLine(QLineF(b0, b1), pen);
    snapGuideLine2_->setZValue(4.2);

    const double z = activeViewZoom();
    const double r = 8.0 / z;
    const double arm = 12.0 / z;
    QPen hitPen(QColor("#7C3AED"), 1.8);
    hitPen.setCosmetic(true);
    snapCrosshairRing_ = self->addEllipse(
        QRectF(hit.x() - r, hit.y() - r, r * 2.0, r * 2.0), hitPen);
    snapCrosshairRing_->setZValue(15.0);
    snapCrosshairH_ = self->addLine(QLineF(hit.x() - arm, hit.y(), hit.x() + arm, hit.y()), hitPen);
    snapCrosshairH_->setZValue(15.0);
    snapCrosshairV_ = self->addLine(QLineF(hit.x(), hit.y() - arm, hit.x(), hit.y() + arm), hitPen);
    snapCrosshairV_->setZValue(15.0);
}

void NetworkScene::updateBuildLineHoverPreview(const core::StationID* hoverTargetId) {
    if (previewLineHoverPath_) {
        removeItem(previewLineHoverPath_);
        delete previewLineHoverPath_;
        previewLineHoverPath_ = nullptr;
    }
    if (!bridge_ || toolMode_ != EditorTool::BuildLine || buildingLineStations_.empty() ||
        !hoverTargetId || hoverTargetId->empty()) {
        return;
    }
    if (*hoverTargetId == buildingLineStations_.back()) {
        return;
    }

    if (buildLineMode_ == BuildLineMode::AutoRoute) {
        auto seg = findBuildLineAutoSegment(bridge_->document().railwayNetwork,
                                            buildingLineStations_, *hoverTargetId);
        if (!seg || seg->route.occurrences.size() < 2) {
            const auto* stTarget = bridge_->document().railwayNetwork.getStation(*hoverTargetId);
            emit reachabilityHintChanged(
                QStringLiteral("无法自动寻路至 %1：请改点途中中转站或切换为逐站手选")
                    .arg(stTarget ? QtSessionBridge::toQString(stTarget->name)
                                  : QtSessionBridge::toQString(*hoverTargetId)),
                true);
            return;
        }
        QPainterPath hp;
        hp.moveTo(stationCurrentPos(buildingLineStations_.back()));
        for (std::size_t i = 1; i < seg->route.occurrences.size(); ++i) {
            hp.lineTo(stationCurrentPos(seg->route.occurrences[i].stationId));
        }
        QPen hPen(QColor("#10B981"), 3.5, Qt::DotLine);
        hPen.setCosmetic(true);
        previewLineHoverPath_ = addPath(hp, hPen);
        previewLineHoverPath_->setZValue(6.2);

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
    if (previewLineHoverPath_) {
        removeItem(previewLineHoverPath_);
        delete previewLineHoverPath_;
        previewLineHoverPath_ = nullptr;
    }
    if (!bridge_ || toolMode_ != EditorTool::ExtendLine || !extendingLineId_ ||
        !hoverTargetId || hoverTargetId->empty()) {
        return;
    }
    const auto& net = bridge_->document().railwayNetwork;
    const core::Line* line = net.getLine(*extendingLineId_);
    if (!line || line->stationIds.empty()) {
        return;
    }
    auto cand = findExtendLineCandidate(net, *line, *hoverTargetId, extendLineEnd_);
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

    QPainterPath hp;
    hp.moveTo(stationCurrentPos(cand->route.route.occurrences.front().stationId));
    for (std::size_t i = 1; i < cand->route.route.occurrences.size(); ++i) {
        hp.lineTo(stationCurrentPos(cand->route.route.occurrences[i].stationId));
    }
    QPen hPen(QColor("#10B981"), 3.5, Qt::DotLine);
    hPen.setCosmetic(true);
    previewLineHoverPath_ = addPath(hp, hPen);
    previewLineHoverPath_->setZValue(6.2);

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
    if (previewLinePath_) {
        removeItem(previewLinePath_);
        delete previewLinePath_;
        previewLinePath_ = nullptr;
    }
    if (previewLineHoverPath_) {
        removeItem(previewLineHoverPath_);
        delete previewLineHoverPath_;
        previewLineHoverPath_ = nullptr;
    }
    if (wasBranching) {
        emit branchingStateChanged(false);
    }
    if (hadBuildLine) {
        emit buildLineStateChanged();
    }
    if (hadExtendLine) {
        emit extendLineStateChanged();
    }
}

StationGraphicsItem* NetworkScene::stationItemAt(const QPointF& pos) const {
    for (auto* item : items(pos)) {
        if (item->type() == StationGraphicsItem::Type) {
            return static_cast<StationGraphicsItem*>(item);
        }
    }
    return nullptr;
}

SectionGraphicsItem* NetworkScene::sectionItemAt(const QPointF& pos) const {
    for (auto* item : items(pos)) {
        if (item->type() == SectionGraphicsItem::Type) {
            return static_cast<SectionGraphicsItem*>(item);
        }
    }
    return nullptr;
}

bool NetworkScene::hasInteractiveItemAt(const QPointF& pos) const {
    for (auto* item : items(pos)) {
        const int t = item->type();
        if (t == StationGraphicsItem::Type || t == SectionGraphicsItem::Type ||
            t == ControlPointHandleItem::Type ||
            item->flags().testFlag(QGraphicsItem::ItemIsSelectable) ||
            item->flags().testFlag(QGraphicsItem::ItemIsMovable)) {
            return true;
        }
    }
    return false;
}

void NetworkScene::mousePressEvent(QGraphicsSceneMouseEvent* event) {
    if (!bridge_) {
        QGraphicsScene::mousePressEvent(event);
        return;
    }

    if (branchingFromStation_) {
        if (event->button() == Qt::RightButton) {
            const bool sbMode = (branchingKind_ == core::StationKind::SignalBox);
            clearTransientPreviews();
            suppressNextContextMenu_ = true;
            emit reachabilityHintChanged(
                sbMode ? QStringLiteral("已结束新建信号场") : QStringLiteral("已结束新建车站"),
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
                    if (auto* secItem = sectionItemAt(event->scenePos())) {
                        const core::Section* sec =
                            bridge_->document().railwayNetwork.getSection(secItem->sectionId());
                        std::unordered_set<core::StationID> selSet(curSelSt.begin(), curSelSt.end());
                        const bool touchesSelection =
                            secItem->isSelected() ||
                            (sec && (selSet.count(sec->startStationId) > 0 ||
                                     selSet.count(sec->endStationId) > 0));
                        if (touchesSelection) {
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

        if (toolMode_ != EditorTool::AddStation && toolMode_ != EditorTool::AddSignalBox &&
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
            st.name = "新车站 " + std::to_string(bridge_->document().railwayNetwork.stations().size() + 1);
            st.level = defaultNewStationLevel_;
            auto cmd = std::make_unique<app::CreateStationCommand>(
                std::move(st), bridge_->activeLayoutId(), core::Point2D{sp.x(), sp.y()});
            if (bridge_->execute(std::move(cmd), false).success) {
                selectEntities({newId}, {});
                requestInlineRenameStation(newId);
            }
            event->accept();
            return;
        }

        if (toolMode_ == EditorTool::AddSignalBox) {
            createSignalBoxAt(sp, true);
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
            if (quickDoubleTrack_) {
                // 工具栏开启快速复线时仍弹窗确认或可直接创建；使用对话框更清晰且预选对应类型
            }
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
            if (!stItem) {
                event->accept();
                return;
            }
            const core::StationID clickedId = stItem->stationId();
            if (buildingLineStations_.empty()) {
                buildingLineStations_.push_back(clickedId);
                QPainterPath p;
                p.moveTo(stItem->pos());
                previewLinePath_ = addPath(p, QPen(QColor("#F59E0B"), 4.0, Qt::DashLine));
                previewLinePath_->setZValue(6.0);
                emit buildLineStateChanged();
                event->accept();
                return;
            }

            const core::StationID& prevId = buildingLineStations_.back();
            if (prevId == clickedId) {
                event->accept();
                return;
            }

            if (buildLineMode_ == BuildLineMode::AutoRoute) {
                auto seg = findBuildLineAutoSegment(bridge_->document().railwayNetwork,
                                                    buildingLineStations_, clickedId);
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
                // 查找所有合法方向连接的区间
                std::vector<const core::Section*> validSecs;
                for (const core::Section* s :
                     bridge_->document().railwayNetwork.getSectionsBetween(prevId, clickedId)) {
                    if (canTraverse(*s, prevId, clickedId)) {
                        validSecs.push_back(s);
                    }
                }

                if (validSecs.empty()) {
                    QMessageBox::warning(nullptr, QStringLiteral("无法连接"),
                                         QStringLiteral("上一站与所选车站之间没有方向合法的区间。"));
                    event->accept();
                    return;
                }

                core::SectionID chosenSecId;
                if (validSecs.size() == 1) {
                    chosenSecId = validSecs.front()->id;
                } else {
                    QMenu pickMenu;
                    for (const core::Section* s : validSecs) {
                        const QString label = QStringLiteral("%1 (%2)")
                                                  .arg(QtSessionBridge::toQString(
                                                           s->name.empty() ? s->id : s->name),
                                                       QtSessionBridge::toQString(s->sectionNetId));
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

            if (previewLinePath_) {
                QPainterPath path;
                path.moveTo(stationCurrentPos(buildingLineStations_.front()));
                for (std::size_t i = 1; i < buildingLineStations_.size(); ++i) {
                    path.lineTo(stationCurrentPos(buildingLineStations_[i]));
                }
                previewLinePath_->setPath(path);
            }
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
            isSbBranch ? (branchingContinuous_ ? QStringLiteral("连续引出信号场")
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
                    if (!orig || orig->isSignalBox()) continue;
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

void NetworkScene::contextMenuEvent(QGraphicsSceneContextMenuEvent* event) {
    if (!bridge_) return;
    if (suppressNextContextMenu_) {
        suppressNextContextMenu_ = false;
        event->accept();
        return;
    }

    if (auto* stItem = stationItemAt(event->scenePos())) {
        if (!stItem->isSelected()) {
            selectEntities({stItem->stationId()}, {});
        }
        const core::StationID sid = stItem->stationId();
        const core::Station* st = bridge_->document().railwayNetwork.getStation(sid);
        const bool isSb = (st && st->isSignalBox());
        const bool canEditInterlocking =
            st && (st->isSignalBox() ||
                   bridge_->document().railwayNetwork.getConnectedSections(sid).size() >= 2 ||
                   st->hasInterlockingRules());
        StayOpenContextMenu menu;

        // 1. 最上方：车站与信号场新建与引出
        QAction* actChainStation = menu.addAction(
            IconFactory::make(IconId::BranchStationChain),
            QStringLiteral("连续新建车站 (%1)").arg(quickSectionTypeLabel(branchSectionType_)),
            [this, sid]() {
                startBranchNewStationFrom(sid, true, core::StationKind::Station);
            });
        QAction* actBranchStation = menu.addAction(
            IconFactory::make(IconId::BranchStation),
            (isSb ? QStringLiteral("从此信号场引出新车站 (%1)")
                  : QStringLiteral("从此站引出新车站 (%1)"))
                .arg(quickSectionTypeLabel(branchSectionType_)),
            [this, sid]() {
                startBranchNewStationFrom(sid, false, core::StationKind::Station);
            });
        QAction* actBranchSignalBox = menu.addAction(
            IconFactory::make(IconId::AddSignalBox),
            (isSb ? QStringLiteral("从此信号场引出信号场 (%1)")
                  : QStringLiteral("从此站引出信号场 (%1)"))
                .arg(quickSectionTypeLabel(branchSectionType_)),
            [this, sid]() {
                startBranchNewStationFrom(sid, false, core::StationKind::SignalBox);
            });

        auto* branchTypeMenu = new StayOpenContextMenu(
            QStringLiteral("引出新车站默认区间类型"), &menu);
        branchTypeMenu->setIcon(IconFactory::make(IconId::QuickSection));
        menu.addMenu(branchTypeMenu);
        auto* branchTypeGroup = new QActionGroup(branchTypeMenu);
        branchTypeGroup->setExclusive(true);
        const QuickSectionType allTypes[] = {
            QuickSectionType::Bidirectional,
            QuickSectionType::DoubleTrack,
            QuickSectionType::ForwardOnly,
            QuickSectionType::BackwardOnly,
        };
        for (QuickSectionType t : allTypes) {
            QAction* act = branchTypeMenu->addAction(quickSectionTypeLabel(t));
            act->setCheckable(true);
            act->setChecked(branchSectionType_ == t);
            act->setProperty("stayOpen", true);
            branchTypeGroup->addAction(act);
            connect(act, &QAction::triggered, this,
                    [this, t, isSb, actChainStation, actBranchStation, actBranchSignalBox]() {
                        updateProjectEditorDefaults(t, defaultNewStationLevel_);
                        const QString typeLabel = quickSectionTypeLabel(t);
                        actChainStation->setText(
                            QStringLiteral("连续新建车站 (%1)").arg(typeLabel));
                        actBranchStation->setText(
                            (isSb ? QStringLiteral("从此信号场引出新车站 (%1)")
                                  : QStringLiteral("从此站引出新车站 (%1)"))
                                .arg(typeLabel));
                        actBranchSignalBox->setText(
                            (isSb ? QStringLiteral("从此信号场引出信号场 (%1)")
                                  : QStringLiteral("从此站引出信号场 (%1)"))
                                .arg(typeLabel));
                    });
        }
        auto* defaultLvlMenu = new StayOpenContextMenu(
            QStringLiteral("新建车站默认等级 (Lv.%1)").arg(defaultNewStationLevel_), &menu);
        menu.addMenu(defaultLvlMenu);
        auto* defaultLvlGroup = new QActionGroup(defaultLvlMenu);
        defaultLvlGroup->setExclusive(true);
        const auto& lvlCfg = bridge_->document().railwayNetwork.stationLevelConfig();
        for (int lvl = core::StationLevelConfig::kMinLevel;
             lvl <= core::StationLevelConfig::kMaxLevel; ++lvl) {
            QAction* act = defaultLvlMenu->addAction(
                QStringLiteral("Lv.%1 - %2")
                    .arg(lvl)
                    .arg(QString::fromStdString(lvlCfg.getName(lvl))));
            act->setCheckable(true);
            act->setChecked(defaultNewStationLevel_ == lvl);
            act->setProperty("stayOpen", true);
            defaultLvlGroup->addAction(act);
            connect(act, &QAction::triggered, this, [this, lvl, defaultLvlMenu]() {
                updateProjectEditorDefaults(branchSectionType_, lvl);
                defaultLvlMenu->setTitle(
                    QStringLiteral("新建车站默认等级 (Lv.%1)").arg(lvl));
            });
        }

        // 2. 紧接车站下方：区间与线路构建
        menu.addSeparator();
        menu.addAction(
            IconFactory::make(IconId::QuickSection),
            isSb ? QStringLiteral("从此信号场快速连接区间") : QStringLiteral("从此站快速连接区间"),
            [this, sid]() { startQuickSectionFrom(sid); });
        menu.addAction(
            IconFactory::make(IconId::AddSection),
            isSb ? QStringLiteral("从此信号场创建区间") : QStringLiteral("从此站创建区间"),
            [this, sid]() { startAddSectionFrom(sid); });
        menu.addAction(
            IconFactory::make(IconId::BuildLine),
            isSb ? QStringLiteral("从此信号场构建线路") : QStringLiteral("从此站构建线路"),
            [this, sid]() { startBuildLineWithStation(sid); });

        // 3. 编辑、联锁、转换、排版与时刻表
        menu.addSeparator();
        menu.addAction(
            IconFactory::make(IconId::Rename),
            isSb ? QStringLiteral("重命名信号场...") : QStringLiteral("编辑名称与等级..."),
            [this, sid]() { requestInlineRenameStation(sid); });
        if (!isSb) {
            menu.addAction(
                IconFactory::make(IconId::DrawerStationTimetable),
                QStringLiteral("查看车站时刻表"), [this, sid]() {
                    emit stationTimetableRequested(QtSessionBridge::toQString(sid));
                });
        }
        menu.addAction(
            IconFactory::make(isSb ? IconId::AddStation : IconId::AddSignalBox),
            isSb ? QStringLiteral("升级为普通车站") : QStringLiteral("降级为信号场..."),
            [this, sid, isSb]() {
                convertStationKind(
                    sid, isSb ? core::StationKind::Station : core::StationKind::SignalBox, true);
            });
        QAction* actInterlock = menu.addAction(
            IconFactory::make(IconId::AddSignalBox),
            isSb ? QStringLiteral("编辑信号场进路…") : QStringLiteral("编辑站内信号场…"),
            [this, sid]() { requestOpenSignalBoxEditor(sid); });
        actInterlock->setEnabled(canEditInterlocking);
        menu.addAction(
            IconFactory::make(IconId::SlideAlongSection),
            QStringLiteral("沿连接区间滑动移动 (M / Alt+拖)"), [this, sid]() {
                selectEntities({sid}, {});
                setToolMode(EditorTool::SlideAlongSection);
            });
        if (app::LayoutFormatter::buildSnapStationToNeighborsLineCommand(
                bridge_->document(), bridge_->activeLayoutId(), sid)) {
            menu.addAction(
                IconFactory::make(IconId::Straighten),
                QStringLiteral("归位至前后站连线 (G)"), [this, sid]() {
                    if (auto cmd = app::LayoutFormatter::buildSnapStationToNeighborsLineCommand(
                            bridge_->document(), bridge_->activeLayoutId(), sid)) {
                        bridge_->execute(std::move(cmd), false);
                    }
                });
        }
        const bool isLockedNow =
            bridge_->activeLayout() &&
            bridge_->activeLayout()->stationLayouts.count(sid) > 0 &&
            bridge_->activeLayout()->stationLayouts.at(sid).locked;
        QAction* actLock = menu.addAction(
            IconFactory::make(isLockedNow ? IconId::Unlock : IconId::Lock),
            isLockedNow ? QStringLiteral("解锁车站坐标") : QStringLiteral("锁定车站坐标"));
        actLock->setCheckable(true);
        actLock->setChecked(isLockedNow);
        actLock->setProperty("stayOpen", true);
        connect(actLock, &QAction::triggered, this, [this, sid, actLock]() {
            const bool curLocked =
                bridge_ && bridge_->activeLayout() &&
                bridge_->activeLayout()->stationLayouts.count(sid) > 0 &&
                bridge_->activeLayout()->stationLayouts.at(sid).locked;
            const bool nextLocked = !curLocked;
            if (bridge_ && bridge_->execute(std::make_unique<app::SetStationLockedCommand>(
                                                bridge_->activeLayoutId(), sid, nextLocked),
                                            false)
                               .success) {
                actLock->setChecked(nextLocked);
                actLock->setIcon(IconFactory::make(nextLocked ? IconId::Unlock : IconId::Lock));
                actLock->setText(
                    nextLocked ? QStringLiteral("解锁车站坐标") : QStringLiteral("锁定车站坐标"));
            }
        });
        if (selectedStationIds().size() >= 2) {
            const bool isKeyNow = (keyStationId_ == sid);
            QAction* actKey = menu.addAction(
                IconFactory::make(IconId::KeyAnchor),
                QStringLiteral("设为对齐基准站 (关键对象)"));
            actKey->setCheckable(true);
            actKey->setChecked(isKeyNow);
            actKey->setProperty("stayOpen", true);
            connect(actKey, &QAction::triggered, this, [this, sid, actKey]() {
                if (keyStationId_ == sid) {
                    setKeyStationId(std::nullopt);
                    actKey->setChecked(false);
                } else {
                    setKeyStationId(sid);
                    actKey->setChecked(keyStationId_ == sid);
                }
            });
        }
        menu.addAction(
            IconFactory::make(IconId::AutoLayoutLabels),
            QStringLiteral("重置标签位置"), [this, sid]() {
                bridge_->execute(std::make_unique<app::MoveStationLabelCommand>(
                                     bridge_->activeLayoutId(), sid, core::Offset2D{10.0, -28.0}),
                                 false);
            });

        // 4. 最底部：危险操作（删除）
        menu.addSeparator();
        menu.addAction(
            IconFactory::make(IconId::Delete, QColor("#DC2626")),
            isSb ? QStringLiteral("删除信号场...") : QStringLiteral("删除车站..."),
            [this]() { deleteSelectedEntities(); });
        menu.exec(event->screenPos());
        event->accept();
        return;
    }

    if (auto* secItem = sectionItemAt(event->scenePos())) {
        if (!secItem->isSelected()) {
            selectEntities({}, {secItem->sectionId()});
        }
        const core::SectionID secId = secItem->sectionId();
        const core::Section* sec = bridge_->document().railwayNetwork.getSection(secId);
        const QPointF clickScenePos = event->scenePos();
        bool hasWps = false;
        if (const auto* lay = bridge_->activeLayout()) {
            if (auto sclIt = lay->sectionLayouts.find(secId);
                sclIt != lay->sectionLayouts.end()) {
                hasWps = !sclIt->second.waypoints.empty();
            }
        }

        QMenu menu;
        menu.addAction(QStringLiteral("在此处添加路径点"),
                       [this, secId, clickScenePos]() { insertSectionWaypoint(secId, clickScenePos); });
        menu.addAction(QStringLiteral("切换曲线控制点 (0/1/2 点)"),
                       [this, secId]() { addOrCycleControlPoints(secId); });
        menu.addAction(hasWps ? QStringLiteral("清空路径点（重置为直线）")
                              : QStringLiteral("重置为直线"),
                       [this, secId]() { resetSectionCurve(secId); });
        if (sec && sec->direction != core::SectionDirection::Bidirectional) {
            menu.addAction(QStringLiteral("反转区间方向"), [this, secId]() {
                bridge_->execute(std::make_unique<app::FlipSectionDirectionCommand>(secId), false);
            });
        }
        menu.addAction(QStringLiteral("在区间中间插入车站并拆分"), [this, secId, event]() {
            const std::string stId = bridge_->session().generateId("st");
            const std::string secL = bridge_->session().generateId("sec");
            const std::string secR = bridge_->session().generateId("sec");
            const std::string stName =
                "新车站 " +
                std::to_string(bridge_->document().railwayNetwork.stations().size() + 1);
            const QPointF p = constrainStationDragPosition(event->scenePos());
            auto macro = app::buildSplitSectionWithStationCommand(
                bridge_->document(), secId, stId, stName, core::Point2D{p.x(), p.y()}, secL, secR,
                bridge_->activeLayoutId(), defaultNewStationLevel_);
            if (bridge_->execute(std::move(macro), false).success) {
                selectEntities({stId}, {});
                requestInlineRenameStation(stId);
            }
        });
        menu.addAction(QStringLiteral("在此区间插入信号场"), [this, secId, event]() {
            const QPointF p = constrainStationDragPosition(event->scenePos());
            splitSectionsWithSignalBox({secId}, p);
        });
        menu.addSeparator();
        menu.addAction(QStringLiteral("删除区间..."), [this]() { deleteSelectedEntities(); });
        menu.exec(event->screenPos());
        event->accept();
        return;
    }

    // 空白处右键菜单
    QMenu menu;
    const QPointF sp = constrainStationDragPosition(event->scenePos());
    menu.addAction(QStringLiteral("在此处添加车站"), [this, sp]() {
        const std::string newId = bridge_->session().generateId("st");
        core::Station st;
        st.id = newId;
        st.name = "新车站 " + std::to_string(bridge_->document().railwayNetwork.stations().size() + 1);
        st.level = defaultNewStationLevel_;
        auto cmd = std::make_unique<app::CreateStationCommand>(
            std::move(st), bridge_->activeLayoutId(), core::Point2D{sp.x(), sp.y()});
        if (bridge_->execute(std::move(cmd), false).success) {
            selectEntities({newId}, {});
            requestInlineRenameStation(newId);
        }
    });
    menu.addAction(QStringLiteral("在此处添加信号场"), [this, sp]() { createSignalBoxAt(sp, true); });
    if (!clipboardStationIds_.empty()) {
        menu.addAction(QStringLiteral("粘贴副本"), [this]() { duplicatePasteFromClipboard(); });
    }
    menu.addAction(QStringLiteral("全选"), [this]() {
        for (auto* item : items()) {
            if (item->flags().testFlag(QGraphicsItem::ItemIsSelectable) && item->isVisible()) {
                item->setSelected(true);
            }
        }
    });
    menu.exec(event->screenPos());
    event->accept();
}

void NetworkScene::deleteSelectedEntities() {
    if (!bridge_) return;
    const auto stIds = selectedStationIds();
    const auto secIds = selectedSectionIds();
    if (stIds.empty() && secIds.empty()) return;

    const auto& doc = bridge_->document();
    std::unordered_set<core::SectionID> impactedSections(secIds.begin(), secIds.end());
    std::unordered_set<core::LineID> impactedLines;
    std::unordered_set<core::TrainID> impactedTrains;

    for (const auto& sid : stIds) {
        const auto imp = app::inspectStationDeletionImpact(doc, sid);
        impactedSections.insert(imp.affectedSectionIds.begin(), imp.affectedSectionIds.end());
        impactedLines.insert(imp.affectedLineIds.begin(), imp.affectedLineIds.end());
        impactedTrains.insert(imp.affectedTrainIds.begin(), imp.affectedTrainIds.end());
    }
    for (const auto& secId : secIds) {
        const auto imp = app::inspectSectionDeletionImpact(doc, secId);
        impactedLines.insert(imp.affectedLineIds.begin(), imp.affectedLineIds.end());
        impactedTrains.insert(imp.affectedTrainIds.begin(), imp.affectedTrainIds.end());
    }

    const QString summary = QStringLiteral("已选中 %1 个车站、%2 个区间")
                                .arg(stIds.size())
                                .arg(secIds.size());
    const QString details = QStringLiteral(
                                "若彻底删除，将级联移除 %1 条相关区间、清理 %2 条受影响逻辑线路，\n"
                                "并清空 %3 趟受影响列车的路径与时刻表（支持一步撤销恢复）；\n"
                                "若仅从当前布局隐藏，铁路网络数据与其它布局均保持不变。")
                                .arg(impactedSections.size())
                                .arg(impactedLines.size())
                                .arg(impactedTrains.size());

    DeleteConfirmDialog dlg(QStringLiteral("确认删除或隐藏"), summary, details,
                            !impactedLines.empty() && stIds.empty());
    if (dlg.exec() != QDialog::Accepted) return;

    const auto action = dlg.chosenAction();
    auto addUniquePair = [](std::vector<std::pair<core::StationID, core::StationID>>& pairs,
                            const core::StationID& a,
                            const core::StationID& b) {
        const auto pk = (a <= b) ? std::make_pair(a, b) : std::make_pair(b, a);
        if (std::find(pairs.begin(), pairs.end(), pk) == pairs.end()) {
            pairs.push_back(pk);
        }
    };

    if (action == DeleteConfirmDialog::Action::HideFromLayout) {
        auto macro = std::make_unique<app::MacroCommand>("从当前布局隐藏元素");
        std::vector<std::pair<core::StationID, core::StationID>> rebalancePairs;
        for (const auto& sid : stIds) {
            macro->addCommand(std::make_unique<app::SetStationVisibleCommand>(
                bridge_->activeLayoutId(), sid, false));
        }
        if (const auto* layout = bridge_->activeLayout()) {
            for (const auto& secId : secIds) {
                auto it = layout->sectionLayouts.find(secId);
                if (it != layout->sectionLayouts.end()) {
                    core::SectionLayout next = it->second;
                    next.visible = false;
                    macro->addCommand(std::make_unique<app::ModifySectionLayoutCommand>(
                        bridge_->activeLayoutId(), secId, std::move(next), "隐藏区间"));
                    if (const core::Section* sec = doc.railwayNetwork.getSection(secId)) {
                        addUniquePair(rebalancePairs, sec->startStationId, sec->endStationId);
                    }
                }
            }
        }
        for (const auto& [stA, stB] : rebalancePairs) {
            macro->addCommand(std::make_unique<app::RebalanceParallelSectionsCommand>(
                stA, stB, 8.0, true, true));
        }
        bridge_->execute(std::move(macro), false);
    } else if (action == DeleteConfirmDialog::Action::DeleteEntity) {
        auto macro = std::make_unique<app::MacroCommand>("彻底删除选中元素");
        // 单独选中的区间先处理（未包含在选中车站的级联区间中）
        std::unordered_set<core::StationID> stSet(stIds.begin(), stIds.end());
        if (stIds.size() <= 1) {
            for (const auto& secId : secIds) {
                const core::Section* sec = doc.railwayNetwork.getSection(secId);
                if (!sec) continue;
                if (stSet.count(sec->startStationId) == 0 && stSet.count(sec->endStationId) == 0) {
                    auto sub = app::buildCascadeDeleteSectionCommand(doc, secId,
                                                                     dlg.deleteAffectedLines());
                    macro->addCommand(std::move(sub));
                }
            }
            if (stIds.size() == 1) {
                macro->addCommand(app::buildCascadeDeleteStationCommand(doc, stIds.front()));
            }
        } else {
            for (const auto& trainId : impactedTrains) {
                macro->addCommand(std::make_unique<app::ClearTrainRouteCommand>(trainId));
            }
            for (const auto& secId : secIds) {
                const core::Section* sec = doc.railwayNetwork.getSection(secId);
                if (!sec) continue;
                if (stSet.count(sec->startStationId) == 0 && stSet.count(sec->endStationId) == 0) {
                    auto sub = app::buildCascadeDeleteSectionCommand(
                        doc, secId, dlg.deleteAffectedLines(), false);
                    macro->addCommand(std::move(sub));
                }
            }
            // 多站批量删除：先统一清理去重后的线路与区间，再依次删除车站，确保一步 Undo 完整恢复
            std::unordered_set<core::SectionID> allSecs(secIds.begin(), secIds.end());
            for (const auto& sid : stIds) {
                for (const auto* s : doc.railwayNetwork.getConnectedSections(sid)) {
                    allSecs.insert(s->id);
                }
            }
            for (const auto& lineId : impactedLines) {
                const core::Line* orig = doc.railwayNetwork.getLine(lineId);
                if (!orig) continue;
                core::Line cleaned = *orig;
                const bool hasRev = !orig->reverseSectionIds.empty() &&
                                    orig->reverseSectionIds.size() == orig->sectionIds.size();
                std::vector<std::vector<core::StationID>> segSt;
                std::vector<std::vector<core::SectionID>> segSec;
                std::vector<std::vector<std::optional<core::SectionID>>> segRev;
                std::vector<core::StationID> curSt;
                std::vector<core::SectionID> curSec;
                std::vector<std::optional<core::SectionID>> curRev;
                for (std::size_t i = 0; i < orig->sectionIds.size(); ++i) {
                    const auto& u = orig->stationIds[i];
                    const auto& v = orig->stationIds[i + 1];
                    const auto& s = orig->sectionIds[i];
                    if (stSet.count(u) == 0 && stSet.count(v) == 0 && allSecs.count(s) == 0) {
                        if (curSt.empty()) curSt.push_back(u);
                        curSt.push_back(v);
                        curSec.push_back(s);
                        if (hasRev) {
                            std::optional<core::SectionID> rs = orig->reverseSectionIds[i];
                            if (rs && allSecs.count(*rs) > 0) rs = std::nullopt;
                            curRev.push_back(std::move(rs));
                        }
                    } else if (!curSt.empty()) {
                        segSt.push_back(std::move(curSt));
                        segSec.push_back(std::move(curSec));
                        segRev.push_back(std::move(curRev));
                        curSt.clear();
                        curSec.clear();
                        curRev.clear();
                    }
                }
                if (!curSt.empty()) {
                    segSt.push_back(std::move(curSt));
                    segSec.push_back(std::move(curSec));
                    segRev.push_back(std::move(curRev));
                }
                if (segSt.empty()) {
                    macro->addCommand(std::make_unique<app::DeleteLineCommand>(lineId));
                } else {
                    std::size_t best = 0;
                    for (std::size_t k = 1; k < segSt.size(); ++k) {
                        if (segSt[k].size() > segSt[best].size()) best = k;
                    }
                    cleaned.stationIds = std::move(segSt[best]);
                    cleaned.sectionIds = std::move(segSec[best]);
                    if (hasRev) {
                        cleaned.reverseSectionIds = std::move(segRev[best]);
                        const bool anyRev = std::any_of(
                            cleaned.reverseSectionIds.begin(), cleaned.reverseSectionIds.end(),
                            [](const auto& opt) { return opt.has_value(); });
                        if (!anyRev) cleaned.reverseSectionIds.clear();
                    } else {
                        cleaned.reverseSectionIds.clear();
                    }
                    macro->addCommand(std::make_unique<app::EditLineCommand>(std::move(cleaned)));
                }
            }
            std::vector<std::pair<core::StationID, core::StationID>> rebalancePairs;
            for (const auto& secId : allSecs) {
                if (const core::Section* sec = doc.railwayNetwork.getSection(secId)) {
                    if (stSet.count(sec->startStationId) == 0 &&
                        stSet.count(sec->endStationId) == 0) {
                        addUniquePair(rebalancePairs, sec->startStationId, sec->endStationId);
                    }
                }
                macro->addCommand(std::make_unique<app::DeleteSectionRawCommand>(secId));
            }
            for (const auto& [stA, stB] : rebalancePairs) {
                macro->addCommand(std::make_unique<app::RebalanceParallelSectionsCommand>(
                    stA, stB, 8.0, true, true));
            }
            for (const auto& sid : stIds) {
                macro->addCommand(app::buildCascadeDeleteStationCommand(doc, sid, false));
            }
        }
        clearSelection();
        bridge_->execute(std::move(macro), false);
    }
}

void NetworkScene::copySelectedToClipboard() {
    clipboardStationIds_ = selectedStationIds();
}

void NetworkScene::duplicatePasteFromClipboard() {
    if (!bridge_ || clipboardStationIds_.empty()) return;
    const auto& doc = bridge_->document();
    std::unordered_set<core::StationID> stSet(clipboardStationIds_.begin(),
                                              clipboardStationIds_.end());

    std::unordered_map<core::StationID, core::StationID> newStMap;
    for (const auto& sid : clipboardStationIds_) {
        newStMap[sid] = bridge_->session().generateId("st");
    }

    std::unordered_map<core::SectionID, core::SectionID> newSecMap;
    for (const auto& [secId, sec] : doc.railwayNetwork.sections()) {
        if (stSet.count(sec.startStationId) > 0 && stSet.count(sec.endStationId) > 0) {
            newSecMap[secId] = bridge_->session().generateId("sec");
        }
    }

    auto macro = app::buildPasteSelectionCommand(doc, bridge_->activeLayoutId(),
                                                 clipboardStationIds_, newStMap, newSecMap);
    if (bridge_->execute(std::move(macro), false).success) {
        std::vector<core::StationID> pastedIds;
        for (const auto& [_, nid] : newStMap) {
            pastedIds.push_back(nid);
        }
        selectEntities(pastedIds, {});
    }
}

void NetworkScene::addOrCycleControlPoints(const core::SectionID& sectionId) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = bridge_->document().railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;

    const QPointF p0 = stationCurrentPos(sec->startStationId);
    const QPointF p1 = stationCurrentPos(sec->endStationId);
    const QPointF delta = p1 - p0;
    const QPointF nrm = unitNormalVec(p0, p1);

    core::SectionLayout next = sclIt->second;
    next.waypoints.clear();
    if (next.controlPoints.empty()) {
        // 0 -> 1 个控制点（默认垂直偏移 35 像素）
        next.controlPoints = {core::Offset2D{nrm.x() * 35.0, nrm.y() * 35.0}};
    } else if (next.controlPoints.size() == 1) {
        // 1 -> 2 个控制点（三次贝塞尔 S 型或平滑弧）
        next.controlPoints = {
            core::Offset2D{delta.x() * 0.25 + nrm.x() * 35.0,
                           delta.y() * 0.25 + nrm.y() * 35.0},
            core::Offset2D{-delta.x() * 0.25 - nrm.x() * 35.0,
                           -delta.y() * 0.25 - nrm.y() * 35.0},
        };
    } else {
        // 2 -> 0 重置直线
        next.controlPoints.clear();
    }

    bridge_->execute(
        std::make_unique<app::ModifySectionLayoutCommand>(
            bridge_->activeLayoutId(), sectionId, std::move(next), "切换区间曲线控制点"),
        false);
}

void NetworkScene::insertSectionWaypoint(const core::SectionID& sectionId, const QPointF& scenePos) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;

    const QPointF pA = stationCurrentPos(sec->startStationId);
    const QPointF pB = stationCurrentPos(sec->endStationId);
    const std::size_t origSize = sclIt->second.waypoints.size();

    std::vector<QPointF> chain;
    chain.reserve(origSize + 2);
    chain.push_back(pA);
    for (const auto& wp : sclIt->second.waypoints) {
        chain.emplace_back(wp.x, wp.y);
    }
    chain.push_back(pB);

    std::size_t bestSeg = 0;
    double bestD2 = std::numeric_limits<double>::max();
    for (std::size_t i = 0; i + 1 < chain.size(); ++i) {
        const double dx = chain[i + 1].x() - chain[i].x();
        const double dy = chain[i + 1].y() - chain[i].y();
        const double l2 = dx * dx + dy * dy;
        double t = 0.0;
        if (l2 > 1e-9) {
            t = std::clamp(
                ((scenePos.x() - chain[i].x()) * dx + (scenePos.y() - chain[i].y()) * dy) / l2,
                0.0, 1.0);
        }
        const double px = chain[i].x() + t * dx - scenePos.x();
        const double py = chain[i].y() + t * dy - scenePos.y();
        const double d2 = px * px + py * py;
        if (d2 < bestD2) {
            bestD2 = d2;
            bestSeg = i;
        }
    }

    std::vector<core::Point2D> newWps = sclIt->second.waypoints;
    newWps.insert(newWps.begin() + static_cast<std::ptrdiff_t>(bestSeg),
                  core::Point2D{scenePos.x(), scenePos.y()});

    std::vector<const core::Section*> peers;
    for (const core::Section* peer :
         doc.railwayNetwork.getSectionsBetween(sec->startStationId, sec->endStationId)) {
        if (!peer) continue;
        auto peerSclIt = layout.sectionLayouts.find(peer->id);
        if (peerSclIt == layout.sectionLayouts.end()) continue;
        if (peer->id == sectionId ||
            (peerSclIt->second.waypoints.size() == origSize &&
             peerSclIt->second.controlPoints.empty())) {
            peers.push_back(peer);
        }
    }

    if (peers.size() <= 1) {
        core::SectionLayout next = sclIt->second;
        next.controlPoints.clear();
        next.waypoints = std::move(newWps);
        bridge_->execute(
            std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), sectionId, std::move(next), "添加区间路径点"),
            false);
    } else {
        auto macro = std::make_unique<app::MacroCommand>("为平行区间添加路径点");
        for (const core::Section* peer : peers) {
            core::SectionLayout next = layout.sectionLayouts.at(peer->id);
            next.controlPoints.clear();
            if (peer->startStationId == sec->startStationId) {
                next.waypoints = newWps;
            } else {
                next.waypoints.assign(newWps.rbegin(), newWps.rend());
            }
            macro->addCommand(std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), peer->id, std::move(next), "添加区间路径点"));
        }
        bridge_->execute(std::move(macro), false);
    }
    selectEntities({}, {sectionId});
}

void NetworkScene::removeSectionWaypoint(const core::SectionID& sectionId, std::size_t wpIndex) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;
    if (wpIndex >= sclIt->second.waypoints.size()) return;

    const std::size_t origSize = sclIt->second.waypoints.size();
    std::vector<core::Point2D> newWps = sclIt->second.waypoints;
    newWps.erase(newWps.begin() + static_cast<std::ptrdiff_t>(wpIndex));

    std::vector<const core::Section*> peers;
    for (const core::Section* peer :
         doc.railwayNetwork.getSectionsBetween(sec->startStationId, sec->endStationId)) {
        if (!peer) continue;
        auto peerSclIt = layout.sectionLayouts.find(peer->id);
        if (peerSclIt == layout.sectionLayouts.end()) continue;
        if (peer->id == sectionId || peerSclIt->second.waypoints.size() == origSize) {
            peers.push_back(peer);
        }
    }

    if (peers.size() <= 1) {
        core::SectionLayout next = sclIt->second;
        next.waypoints = std::move(newWps);
        bridge_->execute(
            std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), sectionId, std::move(next), "删除区间路径点"),
            false);
    } else {
        auto macro = std::make_unique<app::MacroCommand>("删除平行区间路径点");
        for (const core::Section* peer : peers) {
            core::SectionLayout next = layout.sectionLayouts.at(peer->id);
            if (peer->startStationId == sec->startStationId) {
                next.waypoints = newWps;
            } else {
                next.waypoints.assign(newWps.rbegin(), newWps.rend());
            }
            macro->addCommand(std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), peer->id, std::move(next), "删除区间路径点"));
        }
        bridge_->execute(std::move(macro), false);
    }
}

void NetworkScene::resetSectionCurve(const core::SectionID& sectionId) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;

    const std::size_t origWps = sclIt->second.waypoints.size();
    std::vector<const core::Section*> peers;
    if (origWps > 0) {
        for (const core::Section* peer :
             doc.railwayNetwork.getSectionsBetween(sec->startStationId, sec->endStationId)) {
            if (!peer) continue;
            auto peerSclIt = layout.sectionLayouts.find(peer->id);
            if (peerSclIt != layout.sectionLayouts.end() &&
                (peer->id == sectionId || peerSclIt->second.waypoints.size() == origWps)) {
                peers.push_back(peer);
            }
        }
    }

    if (peers.size() <= 1) {
        core::SectionLayout next = sclIt->second;
        next.controlPoints.clear();
        next.waypoints.clear();
        bridge_->execute(
            std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), sectionId, std::move(next), "重置区间为直线"),
            false);
    } else {
        auto macro = std::make_unique<app::MacroCommand>("清空平行区间路径点");
        for (const core::Section* peer : peers) {
            core::SectionLayout next = layout.sectionLayouts.at(peer->id);
            next.controlPoints.clear();
            next.waypoints.clear();
            macro->addCommand(std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), peer->id, std::move(next), "重置区间为直线"));
        }
        bridge_->execute(std::move(macro), false);
    }
}

void NetworkScene::startAddSectionFrom(const core::StationID& stationId) {
    setToolMode(EditorTool::AddSection);
    pendingSectionStart_ = stationId;
    const QPointF p = stationCurrentPos(stationId);
    previewLine_ = addLine(QLineF(p, p), QPen(QColor("#2563EB"), 2.0, Qt::DashLine));
    previewLine_->setZValue(5.0);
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
}

QPointF NetworkScene::snapBranchPositionToFixedAngle(const QPointF& origin,
                                                      const QPointF& rawScenePos,
                                                      double* outAngleDeg) const {
    const double dx = rawScenePos.x() - origin.x();
    const double dy = rawScenePos.y() - origin.y();
    double dist = std::hypot(dx, dy);

    constexpr double kPi = 3.14159265358979323846;
    constexpr double kStep = kPi / 4.0;
    int sector = 0;
    if (dist < 1e-3) {
        dist = 120.0;
    } else {
        sector = static_cast<int>(std::llround(std::atan2(dy, dx) / kStep));
        dist = std::max(dist, 60.0);
    }

    if (bridge_ && bridge_->activeLayout()) {
        const auto& cfg = bridge_->activeLayout()->layoutConfig;
        if (cfg.snapToGrid && cfg.gridSize > 1.0) {
            dist = std::max(cfg.gridSize, std::round(dist / cfg.gridSize) * cfg.gridSize);
        }
    }

    const double snappedRad = static_cast<double>(sector) * kStep;
    double deg = static_cast<double>(sector) * 45.0;
    while (deg < 0.0) deg += 360.0;
    while (deg >= 360.0) deg -= 360.0;
    if (outAngleDeg) {
        *outAngleDeg = deg;
    }
    return QPointF(origin.x() + dist * std::cos(snappedRad),
                   origin.y() + dist * std::sin(snappedRad));
}

QPointF NetworkScene::snapBranchPositionSmart(const core::StationID& fromStationId,
                                              const QPointF& rawScenePos,
                                              bool showGuides,
                                              double* outAngleDeg) const {
    const QPointF origin = stationCurrentPos(fromStationId);
    auto finishWithAngle = [&](const QPointF& pt) {
        if (outAngleDeg) {
            double deg = std::atan2(pt.y() - origin.y(), pt.x() - origin.x()) / kSnapDegToRad;
            while (deg < 0.0) deg += 360.0;
            while (deg >= 360.0) deg -= 360.0;
            *outAngleDeg = deg;
        }
        return pt;
    };

    const Qt::KeyboardModifiers mods =
        testDragModifiersOverride_.has_value()
            ? *testDragModifiersOverride_
            : QApplication::keyboardModifiers();

    if (mods.testFlag(Qt::ControlModifier)) {
        if (showGuides) clearSnapGuides();
        return finishWithAngle(rawScenePos);
    }

    const double zoom = activeViewZoom();
    const double pointSnapRadiusScene = 10.0 / zoom;
    const double lineSnapRadiusScene = 7.0 / zoom;
    const QRectF vpScene = activeViewportSceneRect();
    const QRectF paddedVp =
        vpScene.isNull()
            ? QRectF()
            : vpScene.adjusted(-400.0 / zoom, -400.0 / zoom, 400.0 / zoom, 400.0 / zoom);
    auto isInsideViewport = [&](const QPointF& pt) {
        return vpScene.isNull() || vpScene.contains(pt);
    };

    struct BranchSnapLine {
        int groupId = 0;
        bool isOriginRay = false;
        QPointF origin;
        QPointF dir;
    };
    std::vector<BranchSnapLine> lines;
    lines.reserve(64);

    // 组 0：起点基础八方向射线（0/45/90/135° 对称直线）
    static constexpr std::array<double, 4> kBaseAnglesDeg = {0.0, 45.0, 90.0, 135.0};
    for (double deg : kBaseAnglesDeg) {
        const double rad = deg * kSnapDegToRad;
        lines.push_back({0, true, origin, QPointF(std::cos(rad), std::sin(rad))});
    }

    // 组 0：起点已连接区间的自然延长线（自动去重共线方向）
    if (bridge_) {
        const auto& net = bridge_->document().railwayNetwork;
        std::vector<core::StationID> uniqueNeighbors;
        for (const core::Section* sec : net.getConnectedSections(fromStationId)) {
            if (!sec) continue;
            const core::StationID nbId =
                (sec->startStationId == fromStationId) ? sec->endStationId : sec->startStationId;
            if (nbId != fromStationId &&
                std::find(uniqueNeighbors.begin(), uniqueNeighbors.end(), nbId) ==
                    uniqueNeighbors.end()) {
                uniqueNeighbors.push_back(nbId);
            }
        }
        for (const auto& nbId : uniqueNeighbors) {
            const QPointF vec = origin - stationCurrentPos(nbId);
            const double len = std::hypot(vec.x(), vec.y());
            if (len < 1e-4) continue;
            const QPointF u = vec / len;
            bool dup = false;
            for (const auto& existing : lines) {
                if (existing.groupId == 0 &&
                    std::abs(u.x() * existing.dir.y() - u.y() * existing.dir.x()) < 1e-3) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                lines.push_back({0, true, origin, u});
            }
        }

        // 组 1..N：视口内其他可见车站的水平/垂直对齐基准线（与移动车站同步）
        if (const core::NetworkLayout* lay = bridge_->activeLayout()) {
            int grp = 1;
            for (const auto& [sid, sl] : lay->stationLayouts) {
                if (sid == fromStationId || !sl.visible || !net.getStation(sid)) continue;
                const QPointF p(sl.pos.x, sl.pos.y);
                if (!paddedVp.isNull() && !paddedVp.contains(p)) continue;
                lines.push_back({grp, false, p, QPointF(1.0, 0.0)});
                lines.push_back({grp, false, p, QPointF(0.0, 1.0)});
                ++grp;
            }
        }
    }

    // Shift：强制锁定在基础八方向射线（仍可与他站水平/垂直线求交精确对齐）
    if (mods.testFlag(Qt::ShiftModifier)) {
        double bestInterDist = pointSnapRadiusScene;
        bool hasInterHit = false;
        QPointF bestHitPt;
        BranchSnapLine hitL1{}, hitL2{};
        for (std::size_t i = 0; i < 4 && i < lines.size(); ++i) {
            for (std::size_t j = 0; j < lines.size(); ++j) {
                if (lines[j].groupId == 0) continue;
                auto hit = intersectLinesWithMinAngle(lines[i].origin, lines[i].dir,
                                                      lines[j].origin, lines[j].dir, 10.0);
                if (!hit || !isInsideViewport(*hit)) continue;
                const double d = std::hypot(hit->x() - rawScenePos.x(), hit->y() - rawScenePos.y());
                if (d < bestInterDist) {
                    bestInterDist = d;
                    bestHitPt = *hit;
                    hitL1 = lines[i];
                    hitL2 = lines[j];
                    hasInterHit = true;
                }
            }
        }
        if (hasInterHit) {
            if (showGuides) {
                showIntersectionSnapGuides(hitL1.origin - hitL1.dir * 4000.0,
                                           hitL1.origin + hitL1.dir * 4000.0,
                                           hitL2.origin - hitL2.dir * 4000.0,
                                           hitL2.origin + hitL2.dir * 4000.0,
                                           bestHitPt);
            }
            return finishWithAngle(bestHitPt);
        }

        double bestDist = std::numeric_limits<double>::infinity();
        QPointF bestProj = rawScenePos;
        BranchSnapLine bestRay{};
        for (std::size_t i = 0; i < 4 && i < lines.size(); ++i) {
            const double d = distPointToLine(rawScenePos, lines[i].origin, lines[i].dir);
            if (d < bestDist) {
                bestDist = d;
                bestProj = projectPointOntoLine(rawScenePos, lines[i].origin, lines[i].dir);
                bestRay = lines[i];
            }
        }
        if (std::isfinite(bestDist)) {
            if (showGuides) {
                showSingleSnapGuide(bestRay.origin - bestRay.dir * 4000.0,
                                    bestRay.origin + bestRay.dir * 4000.0);
            }
            return finishWithAngle(bestProj);
        }
    }

    if (!smartSnapDragEnabled_) {
        if (showGuides) clearSnapGuides();
        return finishWithAngle(constrainStationDragPosition(rawScenePos));
    }

    // 默认（方案 A）：点吸附交点 -> 线吸附（基础八向 + 延长线 + 他站水平/垂直对齐线） -> 网格/自由放置
    std::vector<std::pair<double, std::size_t>> nearLines;
    const double candThresh = pointSnapRadiusScene * 2.5;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const double d = distPointToLine(rawScenePos, lines[i].origin, lines[i].dir);
        if (d <= candThresh) {
            nearLines.emplace_back(d, i);
        }
    }
    std::sort(nearLines.begin(), nearLines.end(), [](const auto& a, const auto& b) {
        return a.first < b.first;
    });
    const std::size_t lim = std::min<std::size_t>(12, nearLines.size());

    double bestInterDist = pointSnapRadiusScene;
    bool hasInterHit = false;
    bool bestHasOriginRay = false;
    QPointF bestHitPt;
    BranchSnapLine hitL1{}, hitL2{};
    for (std::size_t i = 0; i < lim; ++i) {
        for (std::size_t j = i + 1; j < lim; ++j) {
            const auto& l1 = lines[nearLines[i].second];
            const auto& l2 = lines[nearLines[j].second];
            if (l1.groupId == l2.groupId) continue;
            auto hit = intersectLinesWithMinAngle(l1.origin, l1.dir, l2.origin, l2.dir, 10.0);
            if (!hit || !isInsideViewport(*hit)) continue;
            const double d = std::hypot(hit->x() - rawScenePos.x(), hit->y() - rawScenePos.y());
            const bool involvesOrigin = l1.isOriginRay || l2.isOriginRay;
            if (d < bestInterDist - 1e-4 ||
                (involvesOrigin && !bestHasOriginRay && d <= pointSnapRadiusScene &&
                 d <= bestInterDist + 2.0 / zoom)) {
                bestInterDist = d;
                bestHasOriginRay = involvesOrigin;
                bestHitPt = *hit;
                hitL1 = l1;
                hitL2 = l2;
                hasInterHit = true;
            }
        }
    }
    if (hasInterHit) {
        if (showGuides) {
            showIntersectionSnapGuides(hitL1.origin - hitL1.dir * 4000.0,
                                       hitL1.origin + hitL1.dir * 4000.0,
                                       hitL2.origin - hitL2.dir * 4000.0,
                                       hitL2.origin + hitL2.dir * 4000.0,
                                       bestHitPt);
        }
        return finishWithAngle(bestHitPt);
    }

    double bestLineScore = lineSnapRadiusScene;
    bool hasLineHit = false;
    QPointF bestLineProj = rawScenePos;
    BranchSnapLine bestLine{};
    for (const auto& [rawDist, idx] : nearLines) {
        if (rawDist >= lineSnapRadiusScene) continue;
        const auto& l = lines[idx];
        const double score = rawDist - (l.isOriginRay ? (0.6 / zoom) : 0.0);
        if (!hasLineHit || score < bestLineScore) {
            bestLineScore = score;
            bestLineProj = projectPointOntoLine(rawScenePos, l.origin, l.dir);
            bestLine = l;
            hasLineHit = true;
        }
    }
    if (hasLineHit) {
        if (showGuides) {
            showSingleSnapGuide(bestLine.origin - bestLine.dir * 4000.0,
                                bestLine.origin + bestLine.dir * 4000.0);
        }
        return finishWithAngle(bestLineProj);
    }

    if (showGuides) clearSnapGuides();
    return finishWithAngle(constrainStationDragPosition(rawScenePos));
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
    const bool isSb = (kind == core::StationKind::SignalBox);
    const QColor lineCol = isSb ? QColor("#0F766E") : QColor("#2563EB");
    previewLine_ = addLine(QLineF(p, initialTarget), QPen(lineCol, 2.0, Qt::DashLine));
    previewLine_->setZValue(5.0);

    if (isSb) {
        QPolygonF diamond;
        diamond << QPointF(0.0, -7.0) << QPointF(7.0, 0.0)
                << QPointF(0.0, 7.0) << QPointF(-7.0, 0.0);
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
        isSb ? (continuous ? QStringLiteral("连续引出信号场")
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
    const bool isSb = (kind == core::StationKind::SignalBox);
    const core::StationID newId =
        bridge_->session().generateId(isSb ? "sb" : "st");

    core::SectionNetID netId = activeNetId_;
    const core::SectionNet* chosenNet = net.getSectionNet(netId);
    if (!chosenNet) {
        netId = core::RailwayNetwork::kDefaultNetId;
        chosenNet = net.getSectionNet(netId);
    }

    QuickSectionType effectiveType = branchSectionType_;
    if (quickDoubleTrack_ && effectiveType == QuickSectionType::Bidirectional) {
        effectiveType = QuickSectionType::DoubleTrack;
    }
    if (effectiveType == QuickSectionType::DoubleTrack && (!chosenNet || !chosenNet->isDoubleLine)) {
        emit reachabilityHintChanged(
            QStringLiteral("当前区间网为单线网，无法创建对向双线连接"), true);
        return {};
    }

    auto macro = std::make_unique<app::MacroCommand>(
        isSb ? "从此站引出信号场" : "从此站引出新车站");

    core::Station st;
    st.id = newId;
    st.kind = kind;
    if (isSb) {
        int sbCount = 0;
        for (const auto& [_, existing] : net.stations()) {
            if (existing.isSignalBox()) ++sbCount;
        }
        st.name = "信号场 " + std::to_string(sbCount + 1);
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

    if (targetKind == core::StationKind::Station) {
        auto cmdRes = app::buildConvertStationKindCommand(
            doc, stationId, core::StationKind::Station, defaultNewStationLevel_, false);
        if (!cmdRes.success) return false;
        return bridge_->execute(std::move(cmdRes.value), false).success;
    }

    const app::StationDowngradeImpact impact =
        app::inspectStationDowngradeImpact(doc, stationId);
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
    if (!impact.stoppingTrainIds.empty() && !convertStops) {
        if (!interactive) return false;
        QWidget* parentWidget = views().isEmpty() ? nullptr : views().first()->window();
        const auto ans = QMessageBox::question(
            parentWidget, QStringLiteral("降级为信号场"),
            QStringLiteral("有 %1 趟列车在该站办理客运/技术停靠（Stop）。\n信号场不允许安排停站，是否将这些车次在此站的记录自动转为「通过 (Pass)」并完成降级？")
                .arg(impact.stoppingTrainIds.size()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (ans != QMessageBox::Yes) return false;
        convertStops = true;
    }

    auto cmdRes = app::buildConvertStationKindCommand(
        doc, stationId, core::StationKind::SignalBox, 0, convertStops);
    if (!cmdRes.success) {
        if (interactive) {
            QWidget* parentWidget = views().isEmpty() ? nullptr : views().first()->window();
            QMessageBox::warning(parentWidget, QStringLiteral("降级失败"),
                                 QtSessionBridge::toQString(cmdRes.errorMessage));
        }
        return false;
    }
    return bridge_->execute(std::move(cmdRes.value), false).success;
}

bool NetworkScene::quickCreateSectionBetween(const core::StationID& fromId,
                                             const core::StationID& toId) {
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

    if (quickSectionType_ == QuickSectionType::DoubleTrack && !chosenNet->isDoubleLine) {
        emit reachabilityHintChanged(
            QStringLiteral("所选 SectionNet 为单线网，无法快速新建对向双线区间"), true);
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
        core::Section sec;
        sec.id = bridge_->session().generateId("sec");
        sec.name = baseName;
        sec.startStationId = fromId;
        sec.endStationId = toId;
        sec.baseRunTime = quickSectionRunTime_;
        sec.sectionNetId = netId;
        if (quickSectionType_ == QuickSectionType::ForwardOnly) {
            sec.direction = core::SectionDirection::ForwardOnly;
        } else if (quickSectionType_ == QuickSectionType::BackwardOnly) {
            sec.direction = core::SectionDirection::BackwardOnly;
        } else {
            sec.direction = core::SectionDirection::Bidirectional;
        }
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
    previewLinePath_ = addPath(p, QPen(QColor("#F59E0B"), 4.0, Qt::DashLine));
    previewLinePath_->setZValue(6.0);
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

    auto cand = findExtendLineCandidate(net, *orig, targetId, end);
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
