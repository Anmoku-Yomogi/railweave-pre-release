#include "gui/NetworkScene.h"
#include "app/ImportCommitProbe.h"

#include "app/Commands.h"
#include "app/AiBridgeService.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/RouteOverlay.h"

#include <QGraphicsView>
#include <QPainter>
#include <QTimer>
#include <QStyleOptionGraphicsItem>
#include <algorithm>
#include <deque>
#include <unordered_set>

namespace topodia::gui {

class CrossingOverpassOverlayItem final : public QGraphicsItem {
public:
    explicit CrossingOverpassOverlayItem(NetworkScene& scene) : owner_(scene) {
        setZValue(2.2);
        setFlag(QGraphicsItem::ItemUsesExtendedStyleOption, true);
        setAcceptedMouseButtons(Qt::NoButton);
        setFlag(ItemIsSelectable, false);
        setAcceptHoverEvents(false);
    }

    void sync(const RenderFilterCache& filter) {
        const auto& patches = filter.crossingOverpasses;
        QRectF bounds;
        patchesBySection_.clear();
        boxes_.clear();
        caches_.clear();
        caches_.resize(patches.size());
        visible_.reserve(patches.size());
        for (std::size_t i = 0; i < patches.size(); ++i) {
            const auto& patch = patches[i];
            bounds |= patch.sceneBounds;
            boxes_.push_back(patch.sceneBounds);
            patchesBySection_[patch.upperSectionId].push_back(i);
            auto meta = filter.sectionRenderMeta.find(patch.upperSectionId);
            if (meta != filter.sectionRenderMeta.end() && !meta->second.mergedMateId.empty())
                patchesBySection_[meta->second.mergedMateId].push_back(i);
        }
        if (bounds != bounds_) prepareGeometryChange();
        bounds_ = bounds;
        patches_ = patches;
        update();
    }

    void updateSection(const core::SectionID& id) {
        const auto it = patchesBySection_.find(id);
        if (it == patchesBySection_.end()) return;
        for (auto i : it->second) update(boxes_[i].adjusted(-16., -16., 16., 16.));
    }

    int pathBuildCount() const { return pathBuildCount_; }
    QRectF boundingRect() const override { return bounds_; }
    QPainterPath shape() const override { return {}; }
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget*) override {
        const QRectF exposed = option ? option->exposedRect : bounds_;
        const bool reuse = owner_.isInteractiveZooming() &&
            QStyleOptionGraphicsItem::levelOfDetailFromTransform(painter->worldTransform()) < 1.0 - 1e-4;
        visible_.clear();
        for (std::size_t i = 0; i < boxes_.size(); ++i) {
            if (reuse && caches_[i].cachedTrimmedPath.isEmpty()) continue;
            if (boxes_[i].intersects(exposed)) visible_.push_back(i);
        }
        // Each snippet saves and restores the painter, including the casing pass.
        for (bool casing : {true, false}) {
            for (auto i : visible_) {
                const auto& patch = patches_[i];
                if (auto* item = owner_.findSectionItem(patch.upperSectionId))
                    pathBuildCount_ += item->paintPathSnippet(painter, option, patch.startFraction,
                                                              patch.endFraction, casing, caches_[i], reuse);
            }
        }
    }

private:
    int pathBuildCount_ = 0;
    std::vector<QRectF> boxes_;
    std::vector<std::size_t> visible_;
    std::vector<SectionGraphicsItem::SnippetCache> caches_;
    std::unordered_map<core::SectionID, std::vector<std::size_t>> patchesBySection_;
    NetworkScene& owner_;
    QRectF bounds_;
    std::vector<CrossingOverpassPatch> patches_;
};

int NetworkScene::crossingOverpassCount() const {
    return static_cast<int>(ensureFilterCache().crossingOverpasses.size());
}


namespace {
// NetworkView also uses itemAt() to start a blank-space drag in overview mode.
// NoButton alone does not exclude an item from those hit tests.
template<class GraphicsItem>
class AiDraftItem : public GraphicsItem {
public:
    using GraphicsItem::GraphicsItem;
    bool contains(const QPointF&) const override { return false; }
    bool collidesWithPath(const QPainterPath&, Qt::ItemSelectionMode) const override { return false; }
};

class AiDraftBadge final : public AiDraftItem<QGraphicsSimpleTextItem> {
public:
    AiDraftBadge(const QString& label, bool focused) : AiDraftItem(label), focused_(focused) {
        auto f = font();
        f.setPixelSize(12);
        f.setBold(true);
        setFont(f);
        setBrush(Qt::white);
    }
    QRectF boundingRect() const override {
        return QGraphicsSimpleTextItem::boundingRect().adjusted(-6, -3, 6, 3);
    }
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(focused_ ? "#9333EA" : "#6D28D9"));
        painter->drawRoundedRect(boundingRect(), 5, 5);
        painter->restore();
        QGraphicsSimpleTextItem::paint(painter, option, widget);
    }
private:
    bool focused_;
};

// 区间事件到达时模型已更新，保留旧端点以便换端、删除时同时刷新原车站。
constexpr int kSectionEndpoints = 1;

void rememberEndpoints(SectionGraphicsItem* item, const core::Section& sec) {
    item->setData(kSectionEndpoints, QStringList{QtSessionBridge::toQString(sec.startStationId),
                                                 QtSessionBridge::toQString(sec.endStationId)});
}

// 反向搜索时交换进出区间，仍按列车实际运行方向校验联锁。
void collectReach(const core::RailwayNetwork& net, const core::StationID& start,
                  int maxHops, bool reverse, std::unordered_map<core::SectionID, int>& hops) {
    struct State {
        const core::Station* node;
        const core::Section* section;
        int depth;
        int consecutive;
    };
    std::deque<State> queue;
    using Cost = std::pair<int, int>;
    std::unordered_map<const core::Station*, std::unordered_map<const core::Section*, Cost>> seen;
    auto other = [](const core::Section& sec, const core::StationID& id) -> const core::StationID& {
        return sec.startStationId == id ? sec.endStationId : sec.startStationId;
    };
    auto advance = [&](const core::StationID& from, const core::Section* sec, int depth, int run) {
        const auto* next = net.getStation(other(*sec, from));
        if (!next) return;
        auto [it, inserted] = hops.emplace(sec->id, depth + 1);
        if (!inserted) it->second = std::min(it->second, depth + 1);
        // 每连续穿过六个信号场后，下一节点按普通跳数计费。
        const bool freePass = next->isSignalBox() && run < 6;
        const Cost cost = freePass ? Cost{depth, run + 1} : Cost{depth + 1, 0};
        if (cost.first >= maxHops) return;
        auto [best, fresh] = seen[next].emplace(sec, cost);
        if (!fresh && best->second <= cost) return;
        best->second = cost;
        queue.push_back({next, sec, cost.first, cost.second});
    };
    for (const auto* sec : net.getConnectedSections(start)) {
        if (reverse ? net.canSectionEnterStation(*sec, start)
                    : net.canSectionLeaveStation(*sec, start)) {
            advance(start, sec, 0, 0);
        }
    }
    while (!queue.empty()) {
        const auto [node, edge, depth, run] = queue.front();
        queue.pop_front();
        if (seen.at(node).at(edge) != Cost{depth, run}) continue;
        const auto& id = node->id;
        for (const auto* sec : net.getConnectedSections(id)) {
            if (other(*sec, id) == other(*edge, id)) continue;
            if (!net.isNodeTransitionAllowed(id, reverse ? sec->id : edge->id,
                                             reverse ? edge->id : sec->id, false)) continue;
            advance(id, sec, depth, run);
        }
    }
}
}  // namespace

void NetworkScene::refreshStationReach() {
    int limit = 0;
    std::unordered_map<core::SectionID, int> hops;
    if (bridge_ && !renderOptions_.highlightedLineId && !renderOptions_.highlightedNetId &&
        renderOptions_.highlightedRouteSections.empty()) {
        const auto ids = selectedStationIds();
        if (ids.size() == 1 && selectedSectionIds().empty()) {
            const auto& net = bridge_->document().railwayNetwork;
            if (const auto* station = net.getStation(ids.front())) {
                limit = stationReachHighlightMaxHops(*station);
                collectReach(net, station->id, limit, false, hops);
                collectReach(net, station->id, limit, true, hops);
            }
        }
    }
    if (!limit && !stationReachMaxHops_) return;
    const auto& meta = ensureFilterCache().sectionRenderMeta;
    std::vector<std::pair<core::SectionID,int>> primaryHops;
    for (const auto& [id, hop] : hops) {
        auto it = meta.find(id);
        if (it != meta.end() && it->second.isMergedSecondary)
            primaryHops.emplace_back(it->second.mergedMateId, hop);
    }
    for (const auto& [id, hop] : primaryHops) {
        auto [it, inserted] = hops.emplace(id, hop);
        if (!inserted) it->second = std::min(it->second, hop);
    }
    // 仅进入或退出单选时需要给全图切换柔化状态。
    if (!limit || !stationReachMaxHops_) {
        for (auto* item : sectionItems_) {
            if (!hops.count(item->sectionId())) item->setReachHighlight(0, limit != 0);
        }
    } else {
        for (const auto& [id, _] : stationReachHops_) {
            if (hops.count(id)) continue;
            if (auto* item = findSectionItem(id)) item->setReachHighlight(0, true);
        }
    }
    for (const auto& [id, hop] : hops) {
        if (auto* item = findSectionItem(id)) {
            item->setReachHighlight(1.0 - 0.65 * (hop - 1) / (limit - 1), false);
        }
    }
    stationReachHops_ = std::move(hops);
    stationReachMaxHops_ = limit;
}

void NetworkScene::updateCrossingOverpassForSection(const core::SectionID& sectionId) {
    if (crossingOverlay_) crossingOverlay_->updateSection(sectionId);
}

int NetworkScene::crossingPathBuildCount() const {
    return crossingOverlay_ ? crossingOverlay_->pathBuildCount() : 0;
}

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
    lodRefreshTimer_->setTimerType(Qt::PreciseTimer);
    connect(lodRefreshTimer_, &QTimer::timeout, this, &NetworkScene::refreshAdaptiveLodNow);

    connect(this, &QGraphicsScene::selectionChanged, this, &NetworkScene::onSceneSelectionChanged);
    if (bridge_) {
        connect(bridge_, &QtSessionBridge::documentReset, this, [this]() {
            previewRoute_.reset();
            highlightedTrainId_.reset();
            renderOptions_.highlightedRouteSections.clear();
            renderOptions_.highlightedRouteStations.clear();
            renderOptions_.highlightedRouteStopStations.clear();
            renderOptions_.highlightedRouteColor = QColor();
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
    clearAiDraftOverlay();
    disconnect(this, nullptr, this, nullptr);
    bridge_ = nullptr;
    if (routeOverlay_) {
        routeOverlay_->clear();
        routeOverlay_.reset();
    }
    clearTransientPreviews();
    stationItems_.clear();
    sectionItems_.clear();
    sectionCasingItems_.clear();
    cpHandles_.clear();
    clear();
}

void NetworkScene::clearAiDraftOverlay() {
    for (auto* item : aiDraftOverlayItems_) delete item;
    aiDraftOverlayItems_.clear();
}

void NetworkScene::setAiDraftOverlayVisible(bool visible) {
    if (visible == aiDraftOverlayVisible_) return;
    aiDraftOverlayVisible_ = visible;
    // itemsBoundingRect() also counts hidden items. Detach them for the export pass.
    for (auto* item : aiDraftOverlayItems_) {
        if (visible) addItem(item);
        else removeItem(item);
    }
}

int NetworkScene::aiDraftOverlayItemCount() const {
    return static_cast<int>(std::count_if(aiDraftOverlayItems_.begin(), aiDraftOverlayItems_.end(),
        [this](const auto* item) { return item->scene() == this && item->isVisible(); }));
}

void NetworkScene::setAiDraftOverlay(const app::AiDraftVisualOverlay& overlay) {
    clearAiDraftOverlay();
    if (!overlay.hasAny) return;
    const QColor violet("#7C3AED");
    auto place = [this](QGraphicsItem* item, double z) {
        item->setZValue(z);
        item->setFlag(QGraphicsItem::ItemIsSelectable, false);
        item->setFlag(QGraphicsItem::ItemIsMovable, false);
        item->setAcceptedMouseButtons(Qt::NoButton);
        aiDraftOverlayItems_.push_back(item);
        if (aiDraftOverlayVisible_) addItem(item);
    };
    auto badge = [&](QPointF anchor, const QString& text, bool focused) {
        auto* item = new AiDraftBadge(text, focused);
        item->setPos(anchor - item->boundingRect().center());
        place(item, 98);
    };
    auto stroke = [&](const QPainterPath& path, QColor color, double width, double z,
                      bool focused, QBrush fill = Qt::NoBrush) {
        if (focused) {
            auto* glow = new AiDraftItem<QGraphicsPathItem>(path);
            glow->setPen(QPen(QColor(168, 85, 247, 95), width + 8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            place(glow, z - 0.1);
        }
        auto* item = new AiDraftItem<QGraphicsPathItem>(path);
        item->setPen(QPen(color, width, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
        item->setBrush(fill);
        place(item, z);
    };
    for (const auto& line : overlay.lines) {
        if (line.polylinePoints.size() < 2) continue;
        QPainterPath path;
        const auto& first = line.polylinePoints.front();
        path.moveTo(first.x, first.y);
        for (size_t i = 1; i < line.polylinePoints.size(); ++i)
            path.lineTo(line.polylinePoints[i].x, line.polylinePoints[i].y);
        stroke(path, QColor(139, 92, 246, 85), line.isFocused ? 18 : 13, 95, line.isFocused);
        const QPointF mid = path.pointAtPercent(path.percentAtLength(path.length() / 2));
        badge(mid + QPointF(0, 24), tr("[AI线路] %1").arg(QString::fromStdString(line.name)), line.isFocused);
    }
    for (const auto& s : overlay.sections) {
        const QPointF a(s.startPos.x, s.startPos.y), b(s.endPos.x, s.endPos.y);
        const auto normal = unitNormal(a, b);
        const auto offset = normal * s.parallelOffset;
        QPainterPath path(a + offset);
        path.lineTo(b + offset);
        stroke(path, violet, s.isFocused ? 3.8 : 2.6, 96, s.isFocused);
        if (s.direction == core::SectionDirection::Bidirectional || a == b) continue;
        const QPointF mid = (a + b) / 2 + offset;
        const QPointF along = QPointF(normal.y(), -normal.x()) *
            (s.direction == core::SectionDirection::ForwardOnly ? 1 : -1);
        auto* arrow = new AiDraftItem<QGraphicsPolygonItem>(
            QPolygonF{mid + along * 7, mid - along * 5 + normal * 4, mid - along * 5 - normal * 4});
        arrow->setPen(Qt::NoPen);
        arrow->setBrush(violet);
        place(arrow, 96.1);
    }
    for (const auto& s : overlay.stations) {
        const QPointF center(s.pos.x, s.pos.y);
        const double radius = (s.isNew ? 9.0 : 16.0) + s.level * 0.6;
        QPainterPath path;
        if (!s.isNew || s.kind == core::StationKind::Station) {
            path.addEllipse(center, radius, radius);
        } else if (s.kind == core::StationKind::SignalBox) {
            path.moveTo(center + QPointF(0, -radius));
            path.lineTo(center + QPointF(radius, 0));
            path.lineTo(center + QPointF(0, radius));
            path.lineTo(center + QPointF(-radius, 0));
            path.closeSubpath();
        } else {
            path.addRect(QRectF(center - QPointF(radius, radius), QSizeF(2 * radius, 2 * radius)));
        }
        stroke(path, violet, s.isFocused ? 3.2 : 2.2, 97, s.isFocused,
               s.isNew ? QBrush(QColor(167, 139, 250, 155)) : QBrush(Qt::NoBrush));
        const auto text = s.isNew ? tr("[AI新增] %1").arg(QString::fromStdString(s.name)) : tr("[AI站场]");
        badge(center + QPointF(0, -radius - 18), text, s.isFocused);
    }
}

const RenderFilterCache& NetworkScene::ensureFilterCache() const {
    if (filterCacheDirty_) {
        if (bridge_) {
            filterCache_ = buildRenderFilterCache(bridge_->document(), renderOptions_, bridge_->activeLayout());
        } else {
            filterCache_ = RenderFilterCache{};
        }
        filterCacheDirty_ = false;
        if (crossingOverlay_) crossingOverlay_->sync(filterCache_);
    }
    return filterCache_;
}

void NetworkScene::invalidateFilterCache() {
    filterCacheDirty_ = true;
}

void NetworkScene::setRenderOptions(const RenderOptions& opts) {
    positionedLineBadgeZoom_.clear();
    if (opts == renderOptions_) {
        return;
    }
    lodFullSyncDirty_ = true;
    const RenderOptions oldOpts = renderOptions_;
    if (opts.adaptiveLod != oldOpts.adaptiveLod || !(opts.lodConfig == oldOpts.lodConfig) ||
        opts.scaleStationByLevel != oldOpts.scaleStationByLevel ||
        opts.showDepots != oldOpts.showDepots || opts.showSignalBoxes != oldOpts.showSignalBoxes || opts.hiddenLines != oldOpts.hiddenLines ||
        opts.hiddenNets != oldOpts.hiddenNets || opts.coloringMode != oldOpts.coloringMode)
        transfersDirty_ = true;
    renderOptions_ = opts;
    invalidateFilterCache();

    if (!bridge_) return;
    const core::NetworkLayout* layout = bridge_->activeLayout();
    if (!layout) return;

    const auto& doc = bridge_->document();
    const RenderFilterCache& filterCache = ensureFilterCache();

    for (auto it = stationItems_.begin(); it != stationItems_.end(); ++it) {
        if (auto* item = it.value()) {
            item->syncFromModel(doc, *layout, renderOptions_, filterCache);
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
            item->syncFromModel(doc, *layout, renderOptions_, filterCache, p0, p1);
        }
    }

    refreshStationReach();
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

void NetworkScene::setKeyStationId(const std::optional<core::StationID>& stationId) {
    if (keyStationId_ == stationId) return;
    const auto prevKey = keyStationId_;
    keyStationId_ = stationId;
    if (prevKey) syncKeyStationVisualsFor(*prevKey);
    if (keyStationId_) syncKeyStationVisualsFor(*keyStationId_);
    emit keyStationChanged();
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
    refreshStationReach();
    blocker.unblock();
    emit entitySelectionChanged();
}

void NetworkScene::rebuildFromActiveLayout() {
    clearAiDraftOverlay();
    positionedLineBadgeZoom_.clear();
    lodFullSyncDirty_ = transfersDirty_ = true;
    ++fullRebuildCount_;
    stationReachHops_.clear();
    stationReachMaxHops_ = 0;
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
    transferOverlays_.clear();
    stationItems_.clear();
    sectionItems_.clear();
    sectionCasingItems_.clear();
    crossingOverlay_ = nullptr;
    clear();
    crossingOverlay_ = new CrossingOverpassOverlayItem(*this);
    addItem(crossingOverlay_);
    lineBadgeItems_.clear();

    if (!bridge_) return;
    invalidateFilterCache();
    const core::NetworkLayout* layout = bridge_->activeLayout();
    if (!layout) return;

    const auto& doc = bridge_->document();
    const RenderFilterCache& filterCache = ensureFilterCache();

    for (const auto& [sid, sl] : layout->stationLayouts) {
        if (!doc.railwayNetwork.getStation(sid)) continue;
        auto* item = new StationGraphicsItem(sid, this);
        addItem(item);
        item->syncFromModel(doc, *layout, renderOptions_, filterCache);
        stationItems_.insert(QtSessionBridge::toQString(sid), item);
    }

    for (const auto& [secId, scl] : layout->sectionLayouts) {
        const core::Section* sec = doc.railwayNetwork.getSection(secId);
        if (!sec) continue;
        auto* item = createSectionItem(secId);
        rememberEndpoints(item, *sec);
        const QPointF p0 = stationCurrentPos(sec->startStationId);
        const QPointF p1 = stationCurrentPos(sec->endStationId);
        item->syncFromModel(doc, *layout, renderOptions_, filterCache, p0, p1);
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
    app::ImportCommitProbe phase;
    if (phase.enabled()) {
        const auto attached = views();
        phase.next(std::any_of(attached.begin(), attached.end(), [](const auto* v) {
            return v->isVisible();
        }) ? "scene.visible" : "scene.hidden");
    }
    const core::LayoutID activeId = bridge_->activeLayoutId();

    lodFullSyncDirty_ = true;
    bool defaultsChanged = false;
    bool layoutModified = false;
    bool overlayDirty = false;
    bool filterCacheInvalid = false;
    std::unordered_set<core::StationID> dirtyStations;
    std::unordered_set<core::SectionID> dirtySections;

    for (const auto& ev : events) {
        switch (ev.entity) {
            case core::DataChangedEvent::EntityType::Station:
                dirtyStations.insert(ev.entityId);
                overlayDirty = true;
                filterCacheInvalid = true;
                break;
            case core::DataChangedEvent::EntityType::Section:
                dirtySections.insert(ev.entityId);
                overlayDirty = true;
                filterCacheInvalid = true;
                break;
            case core::DataChangedEvent::EntityType::Train:
            case core::DataChangedEvent::EntityType::TrainType:
                overlayDirty = true;
                break;
            case core::DataChangedEvent::EntityType::Schedule:
                if (highlightedTrainId_ && ev.entityId == *highlightedTrainId_) {
                    overlayDirty = true;
                }
                break;
            case core::DataChangedEvent::EntityType::Layout:
                filterCacheInvalid = true;
                if (ev.entityId == activeId) {
                    layoutModified = true;
                }
                break;
            case core::DataChangedEvent::EntityType::Line:
            case core::DataChangedEvent::EntityType::SectionNet:
            case core::DataChangedEvent::EntityType::StationLevelConfig:
                filterCacheInvalid = true;
                layoutModified = true;
                break;
            case core::DataChangedEvent::EntityType::ProjectDefaults: {
                defaultsChanged = true;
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

    if (filterCacheInvalid) {
        invalidateFilterCache();
        if (!layoutModified) {
            // 无公共端点的邻线也可能开始或解除避让。只同步路径变化的图元。
            const auto previous = std::move(filterCache_.sectionRenderMeta);
            const auto& current = ensureFilterCache().sectionRenderMeta;
            for (const auto& [id, meta] : current) {
                const auto old = previous.find(id);
                if (old == previous.end() || old->second.avoidedVisualPoints != meta.avoidedVisualPoints)
                    dirtySections.insert(id);
            }
        }
    }

    if (layoutModified || !dirtyStations.empty() || !dirtySections.empty()) {
        transfersDirty_ = true;
        positionedLineBadgeZoom_.clear();
    }
    if (layoutModified) {
        // 布局增删与区间命令会一同到达。原位同步并保留未删除图元及选区。
        const auto* layout = bridge_->activeLayout();
        if (!layout) return;
        // 先移除已消失的图元，再按布局顺序同步，避免复制整张图的 ID 集合。
        for (auto* item : stationItems_) {
            if (!layout->stationLayouts.count(item->stationId())) dirtyStations.insert(item->stationId());
        }
        for (auto* item : sectionItems_) {
            if (!layout->sectionLayouts.count(item->sectionId())) dirtySections.insert(item->sectionId());
        }
        for (const auto& id : dirtySections) {
            if (!layout->sectionLayouts.count(id)) syncSingleSection(id);
        }
        for (const auto& id : dirtyStations) {
            if (!layout->stationLayouts.count(id)) syncSingleStation(id);
        }
        for (const auto& [id, _] : layout->stationLayouts) syncSingleStation(id);
        for (const auto& [id, _] : layout->sectionLayouts) syncSingleSection(id);
        refreshStationReach();
        refreshControlPointHandles();
        rebuildLineBadges();
        syncRouteOverlay();
        updateDynamicSceneRect();
        refreshAdaptiveLodNow();
        update();
        return;
    }

    std::unordered_set<core::StationID> endpoints;
    for (const auto& id : dirtySections) {
        if (auto* item = findSectionItem(id)) {
            for (const auto& sid : item->data(kSectionEndpoints).toStringList()) {
                endpoints.insert(QtSessionBridge::fromQString(sid));
            }
        }
        if (const auto* sec = bridge_->document().railwayNetwork.getSection(id)) {
            endpoints.insert(sec->startStationId);
            endpoints.insert(sec->endStationId);
        }
    }
    for (const auto& sid : endpoints) {
        if (!dirtyStations.count(sid)) {
            syncSingleStation(sid);
            syncConnectedSectionsForStation(sid);
        }
    }
    for (const auto& sid : dirtyStations) {
        syncSingleStation(sid);
        syncConnectedSectionsForStation(sid);
    }
    for (const auto& secId : dirtySections) {
        syncSingleSection(secId);
    }
    if (defaultsChanged || !dirtyStations.empty() || !dirtySections.empty()) refreshStationReach();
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

    std::unordered_set<core::SectionID> nextSections;
    std::unordered_set<core::StationID> nextStations;
    std::unordered_set<core::StationID> nextStopStations;
    QColor nextColor;
    std::optional<core::TrainID> activeTrainId;

    const auto& doc = bridge_->document();
    const core::Train* highlightedTrain = nullptr;

    if (layout) {
        if (previewRoute_ && !previewRoute_->route.occurrences.empty()) {
            const auto& route = previewRoute_->route;
            nextSections.insert(route.sectionIds.begin(), route.sectionIds.end());
            for (const auto& occ : route.occurrences) {
                nextStations.insert(occ.stationId);
            }
            nextStopStations.insert(route.occurrences.front().stationId);
            nextStopStations.insert(route.occurrences.back().stationId);
            nextColor = previewRoute_->color.isValid() ? previewRoute_->color : QColor("#2563EB");
        } else if (highlightedTrainId_) {
            auto it = doc.trains.find(*highlightedTrainId_);
            if (it != doc.trains.end() && !it->second.route.occurrences.empty()) {
                highlightedTrain = &it->second;
                activeTrainId = it->second.id;
                const auto& route = highlightedTrain->route;
                nextSections.insert(route.sectionIds.begin(), route.sectionIds.end());
                for (const auto& occ : route.occurrences) {
                    nextStations.insert(occ.stationId);
                }
                for (const auto& rec : highlightedTrain->schedule.records) {
                    if (rec.stopType == core::StopType::Stop) {
                        nextStopStations.insert(rec.stationId);
                    }
                }
                if (nextStopStations.empty()) {
                    nextStopStations.insert(route.occurrences.front().stationId);
                    nextStopStations.insert(route.occurrences.back().stationId);
                }
                const QColor col(QtSessionBridge::toQString(
                    doc.getEffectiveTrainTypeColor(highlightedTrain->trainTypeId)));
                nextColor = col.isValid() ? col : QColor("#2563EB");
            }
        }
    }

    const bool routeHighlightChanged =
        renderOptions_.highlightedRouteSections != nextSections ||
        renderOptions_.highlightedRouteStations != nextStations ||
        renderOptions_.highlightedRouteStopStations != nextStopStations ||
        renderOptions_.highlightedRouteColor != nextColor;

    if (routeHighlightChanged) {
        renderOptions_.highlightedRouteSections = std::move(nextSections);
        renderOptions_.highlightedRouteStations = std::move(nextStations);
        renderOptions_.highlightedRouteStopStations = std::move(nextStopStations);
        renderOptions_.highlightedRouteColor = nextColor;
        if (layout) {
            const RenderFilterCache& filterCache = ensureFilterCache();
            for (auto it = stationItems_.begin(); it != stationItems_.end(); ++it) {
                if (auto* item = it.value()) {
                    item->syncFromModel(doc, *layout, renderOptions_, filterCache);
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
                    item->syncFromModel(doc, *layout, renderOptions_, filterCache, p0, p1);
                }
            }
            refreshStationReach();
            refreshAdaptiveLodNow();
            update();
        }
    }

    RouteOverlay::SectionPathResolver pathResolver =
        [this](const core::SectionID& secId) -> std::optional<QPainterPath> {
        const auto* item = findSectionItem(secId);
        if (!item) return std::nullopt;
        if ((item->isSecondary() || !item->isVisible()) && !item->mergedMateId().empty()) {
            if (const auto* mate = findSectionItem(item->mergedMateId());
                mate && !mate->renderedPath().isEmpty()) {
                return mate->renderedPath();
            }
        }
        if (!item->renderedPath().isEmpty()) {
            return item->renderedPath();
        }
        return std::nullopt;
    };

    if (!layout) {
        routeOverlay_->clear();
    } else if (previewRoute_) {
        routeOverlay_->setRoute(doc, *layout, previewRoute_->route, previewRoute_->color,
                                &previewRoute_->autoFilled, &previewRoute_->turnbacks,
                                pathResolver, true);
    } else if (highlightedTrain) {
        routeOverlay_->setRoute(doc, *layout, highlightedTrain->route, nextColor,
                                nullptr, nullptr, pathResolver, false);
    } else {
        routeOverlay_->clear();
    }

    if (lastEmittedHighlightedTrainId_ != activeTrainId) {
        lastEmittedHighlightedTrainId_ = activeTrainId;
        emit highlightedTrainRouteChanged(
            activeTrainId ? QtSessionBridge::toQString(*activeTrainId) : QString());
    }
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
    syncRouteOverlay();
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
    existing->syncFromModel(bridge_->document(), *layout, renderOptions_, ensureFilterCache());
    ensureSceneCoversRect(QRectF(existing->pos(), QSizeF(1.0, 1.0)), 1500.0);
}

SectionGraphicsItem* NetworkScene::createSectionItem(const core::SectionID& id) {
    const auto key = QtSessionBridge::toQString(id);
    auto* item = new SectionGraphicsItem(id, this);
    auto* casing = new SectionCasingGraphicsItem(*item);
    item->setCasingItem(casing);
    addItem(casing);
    addItem(item);
    sectionCasingItems_.insert(key, casing);
    sectionItems_.insert(key, item);
    return item;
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
            existing->setCasingItem(nullptr);
            delete sectionCasingItems_.take(key);
            removeItem(existing);
            sectionItems_.remove(key);
            delete existing;
        }
        return;
    }

    if (!existing) {
        existing = createSectionItem(id);
        existing->setReachHighlight(0, stationReachMaxHops_ != 0);
    }
    rememberEndpoints(existing, *sec);
    existing->syncFromModel(bridge_->document(), *layout, renderOptions_, ensureFilterCache(),
                            stationCurrentPos(sec->startStationId),
                            stationCurrentPos(sec->endStationId));
}

void NetworkScene::syncConnectedSectionsForStation(const core::StationID& stationId) {
    if (!bridge_) return;
    const core::NetworkLayout* layout = bridge_->activeLayout();
    if (!layout) return;
    const auto& doc = bridge_->document();
    const RenderFilterCache& filterCache = ensureFilterCache();
    for (const core::Section* sec : doc.railwayNetwork.getConnectedSections(stationId)) {
        if (auto* secItem = findSectionItem(sec->id)) {
            secItem->syncFromModel(doc, *layout, renderOptions_, filterCache,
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

void NetworkScene::onSceneSelectionChanged() {
    lodFullSyncDirty_ = true;
    refreshStationReach();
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

}  // namespace topodia::gui
