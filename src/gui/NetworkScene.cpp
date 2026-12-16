#include "gui/NetworkScene.h"

#include "app/Commands.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/RouteOverlay.h"

#include <QGraphicsView>
#include <QTimer>
#include <algorithm>
#include <unordered_set>

namespace railweave::gui {

namespace {
// 区间事件到达时模型已更新，保留旧端点以便换端、删除时同时刷新原车站。
constexpr int kSectionEndpoints = 1;

void rememberEndpoints(SectionGraphicsItem* item, const core::Section& sec) {
    item->setData(kSectionEndpoints, QStringList{QtSessionBridge::toQString(sec.startStationId),
                                                 QtSessionBridge::toQString(sec.endStationId)});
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

const RenderFilterCache& NetworkScene::ensureFilterCache() const {
    if (filterCacheDirty_) {
        if (bridge_) {
            filterCache_ = buildRenderFilterCache(bridge_->document(), renderOptions_);
        } else {
            filterCache_ = RenderFilterCache{};
        }
        filterCacheDirty_ = false;
    }
    return filterCache_;
}

void NetworkScene::invalidateFilterCache() {
    filterCacheDirty_ = true;
}

void NetworkScene::setRenderOptions(const RenderOptions& opts) {
    if (opts == renderOptions_) {
        return;
    }
    const RenderOptions oldOpts = renderOptions_;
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
        auto* item = new SectionGraphicsItem(secId, this);
        rememberEndpoints(item, *sec);
        addItem(item);
        const QPointF p0 = stationCurrentPos(sec->startStationId);
        const QPointF p1 = stationCurrentPos(sec->endStationId);
        item->syncFromModel(doc, *layout, renderOptions_, filterCache, p0, p1);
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
            case core::DataChangedEvent::EntityType::Layout:
                filterCacheInvalid = true;
                if (ev.entityId == activeId) {
                    layoutModified = true;
                }
                break;
            case core::DataChangedEvent::EntityType::Line:
            case core::DataChangedEvent::EntityType::SectionNet:
                filterCacheInvalid = true;
                fullRebuild = true;
                break;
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

    if (filterCacheInvalid) {
        invalidateFilterCache();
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
                    rememberEndpoints(item, *sec);
                    item->syncFromModel(doc, *layout, renderOptions_, filterCache, p0, p1);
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
        if (!dirtyStations.count(sid)) syncSingleStation(sid);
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
    existing->syncFromModel(bridge_->document(), *layout, renderOptions_, ensureFilterCache());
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

}  // namespace railweave::gui
