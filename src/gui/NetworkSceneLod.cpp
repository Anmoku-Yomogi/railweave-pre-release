#include "gui/NetworkScene.h"

#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"

#include <QColor>
#include <QGraphicsView>
#include <QPainter>
#include <QPen>
#include <QtMath>
#include <QTimer>
#include <QScopeGuard>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>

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

QPointF closestOnSpine(const QLineF& spine, QPointF p) {
    const auto v = spine.p2() - spine.p1();
    const double len2 = QPointF::dotProduct(v, v);
    if (len2 == 0) return spine.p1();
    return spine.pointAt(std::clamp(QPointF::dotProduct(p - spine.p1(), v) / len2, 0., 1.));
}

QLineF closestPair(const QLineF& a, const QLineF& b) {
    if (a.isNull()) return {a.p1(), closestOnSpine(b, a.p1())};
    if (b.isNull()) return {closestOnSpine(a, b.p1()), b.p1()};
    QPointF cross;
    if (a.intersects(b, &cross) == QLineF::BoundedIntersection) return {cross, cross};
    // 不相交时，最近点对至少包含一个端点。
    QLineF best(a.p1(), closestOnSpine(b, a.p1()));
    for (const auto& candidate : {QLineF(a.p2(), closestOnSpine(b, a.p2())),
                                  QLineF(closestOnSpine(a, b.p1()), b.p1()),
                                  QLineF(closestOnSpine(a, b.p2()), b.p2())}) {
        if (candidate.length() < best.length()) best = candidate;
    }
    return best;
}

struct TransferNode {
    StationGraphicsItem* item;
    QPointF origin, center;
    double radius;
    QPointF halfAxis;
    bool anchored;
    double maxAdjPillRadius = 0;

    QLineF spine(QPointF at) const { return {at - halfAxis, at + halfAxis}; }
    QLineF connection(const TransferNode& b) const {
        return closestPair(spine(center), b.spine(b.center));
    }
    bool adjacent(const TransferNode& b) const {
        return closestPair(spine(origin), b.spine(b.origin)).length() < (radius + b.radius) * 1.15;
    }
};

class TransferClusterOverlayItem final : public QGraphicsItem {
    struct Member { QLineF spine; double radius; };
    std::vector<Member> members_;
    std::vector<QLineF> edges_;
    QRectF bounds_;
    double maxRadius_ = 0;
    double scale_;
    bool adaptive_;
public:
    TransferClusterOverlayItem(const std::vector<TransferNode>& nodes, double z, bool adaptive)
        : scale_(adaptive ? z : 1), adaptive_(adaptive) {
        setAcceptedMouseButtons(Qt::NoButton);
        setZValue(9.2);
        for (size_t i = 0; i < nodes.size(); ++i) {
            const auto& n = nodes[i];
            members_.push_back({n.spine(n.center), n.radius});
            maxRadius_ = std::max(maxRadius_, n.radius);
            for (size_t j = 0; j < i; ++j)
                if (n.adjacent(nodes[j])) edges_.push_back(n.connection(nodes[j]));
        }
        const double r = maxRadius_ + 4.4 / scale_;
        for (const auto& m : members_)
            bounds_ |= QRectF(m.spine.p1(), m.spine.p2()).normalized().adjusted(-r, -r, r, r);
    }
    QRectF boundingRect() const override { return bounds_; }
    void paint(QPainter* p, const QStyleOptionGraphicsItem*, QWidget*) override {
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        auto layer = [&](QColor color, double pad) {
            QPen pen(color, 2 * (maxRadius_ * scale_ + pad), Qt::SolidLine, Qt::RoundCap);
            pen.setCosmetic(adaptive_);
            p->setPen(pen);
            for (auto& edge : edges_) p->drawLine(edge);
            p->setBrush(color);
            for (const auto& m : members_) {
                const double r = m.radius + pad / scale_;
                if (!m.spine.isNull()) {
                    pen.setWidthF(2 * (m.radius * scale_ + pad));
                    p->setPen(pen);
                    p->drawLine(m.spine);
                }
                p->setPen(Qt::NoPen);
                p->drawEllipse(m.spine.p1(), r, r);
                if (!m.spine.isNull()) p->drawEllipse(m.spine.p2(), r, r);
            }
        };
        layer(QColor(148,163,184,185), 4.4);
        layer(QColor(248,250,252,242), 3.2);
        p->restore();
    }
};

void relaxTransfers(std::vector<TransferNode>& nodes) {
    std::sort(nodes.begin(), nodes.end(), [](const auto& a, const auto& b) {
        return a.item->stationId() < b.item->stationId();
    });
    for (auto& n : nodes) {
        if (n.anchored) continue;
        for (const auto& other : nodes)
            if (other.anchored && n.adjacent(other))
                n.maxAdjPillRadius = std::max(n.maxAdjPillRadius, other.radius);
    }
    for (int round = 0; round < 16; ++round) {
        for (size_t i = 0; i < nodes.size(); ++i) {
            auto& a = nodes[i];
            for (size_t j = i + 1; j < nodes.size(); ++j) {
                auto& b = nodes[j];
                if (a.anchored && b.anchored) continue;
                const double target = a.radius + b.radius;
                const auto pair = a.connection(b);
                const double dist = pair.length();
                if (dist >= target && !a.adjacent(b)) continue;
                QPointF dir;
                if (dist > 1e-8) {
                    dir = (pair.p2() - pair.p1()) / dist;
                } else if (a.anchored || b.anchored) {
                    const auto axis = a.anchored ? a.halfAxis : b.halfAxis;
                    const double len = std::hypot(axis.x(), axis.y());
                    dir = len > 0 ? QPointF(-axis.y(), axis.x()) / len : QPointF(1, 0);
                } else {
                    const double angle = (i + j) * 2.399963;
                    dir = QPointF(std::cos(angle), std::sin(angle));
                }
                const auto delta = dir * (target - dist);
                if (a.anchored) b.center += delta;
                else if (b.anchored) a.center -= delta;
                else {
                    const auto step = delta * (dist < target || nodes.size() == 2 ? .5 : .1);
                    a.center -= step;
                    b.center += step;
                }
            }
        }
        for (auto& n : nodes) {
            const double shift = QLineF(n.origin, n.center).length();
            const double limit = 1.5 * n.radius + n.maxAdjPillRadius;
            if (shift > limit)
                n.center = n.origin + (n.center - n.origin) * (limit / shift);
        }
    }
    QPointF centroid;
    for (auto& n : nodes) centroid += n.center;
    centroid /= nodes.size();
    for (auto& n : nodes) {
        const auto dir = n.center - centroid;
        n.item->setTransferVisualOffset(n.center - n.origin, dir / std::max(1e-8, std::hypot(dir.x(),dir.y())));
    }
}
}  // namespace

QPointF NetworkScene::stationTransferVisualOffset(const core::StationID& id) const {
    const auto* item = findStationItem(id);
    return item ? item->transferVisualOffset() : QPointF();
}

void NetworkScene::refreshTransfers(double z, bool adaptive, bool enabled) {
    if (draggingStations_) return;
    const bool zoomDependent = adaptive && enabled;
    const bool zoomUnchanged = !zoomDependent || std::abs(z - lastTransferZoom_) < 1e-3;
    if (!transfersDirty_ && adaptive == lastTransferAdaptive_ &&
        enabled == lastTransferEnabled_ && zoomUnchanged) return;
    transfersDirty_ = false;
    lastTransferZoom_ = z;
    lastTransferAdaptive_ = adaptive;
    lastTransferEnabled_ = enabled;
    ++transferRebuildCount_;
    for (auto* overlay : transferOverlays_) delete overlay;
    transferOverlays_.clear();
    std::vector<TransferNode> nodes;
    ScreenSpatialGrid grid(32);
    const double scale = adaptive ? z : 1;
    auto box = [scale](const TransferNode& n) {
        const auto line = n.spine(n.origin);
        const double r = n.radius * 1.15 * scale;
        return QRectF(line.p1() * scale, line.p2() * scale).normalized().adjusted(-r, -r, r, r);
    };
    for (auto* item : stationItems_) {
        if (!enabled || !item->isVisible() || item->isSignalBox() || item->isDepot()) {
            item->setTransferVisualOffset({});
            continue;
        }
        const double angle = qDegreesToRadians(item->pillAngleDeg());
        const auto axis = QPointF(std::cos(angle), std::sin(angle)) * item->pillSceneExtension(z);
        nodes.push_back({item, item->pos(), item->pos(), item->outerRadius(z), axis, item->isPillShape()});
        grid.insertRect(nodes.size()-1, box(nodes.back()));
    }
    std::vector<std::uint32_t> stamps(nodes.size());
    std::vector<bool> seen(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (seen[i]) continue;
        seen[i] = true;
        std::vector<size_t> queue{i};
        for (size_t k = 0; k < queue.size(); ++k) {
            const auto idx = queue[k];
            grid.queryRect(box(nodes[idx]), stamps, idx+1, [&](size_t j) {
                if (!seen[j] && nodes[idx].adjacent(nodes[j])) {
                    seen[j] = true;
                    queue.push_back(j);
                }
                return true;
            });
        }
        if (queue.size() < 2 || queue.size() > 8) {
            for (auto j : queue) nodes[j].item->setTransferVisualOffset({});
            continue;
        }
        std::vector<TransferNode> cluster;
        for (auto j : queue) cluster.push_back(nodes[j]);
        relaxTransfers(cluster);
        auto* overlay = new TransferClusterOverlayItem(cluster, z, adaptive);
        addItem(overlay);
        transferOverlays_.push_back(overlay);
    }
}

void NetworkScene::scheduleAdaptiveLodRefresh(bool interactiveZoom) {
    if (interactiveZoom) {
        interactiveZooming_ = true;
        lodRefreshTimer_->start(100);
    } else if (!interactiveZooming_ && !lodRefreshTimer_->isActive()) {
        lodRefreshTimer_->start(32);
    }
}

void NetworkScene::rebuildLineBadges() {
    positionedLineBadgeZoom_.clear();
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
        std::vector<core::Point2D> wps;
        if (auto sclIt = layout->sectionLayouts.find(anchorSec->id);
            sclIt != layout->sectionLayouts.end()) {
            const auto& metadata = ensureFilterCache().sectionRenderMeta;
            auto visual = metadata.find(anchorSec->id);
            if (visual == metadata.end()) continue;
            parallelOffset = visual->second.mergedCenterOffset;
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
    const bool wasInteractiveZooming = interactiveZooming_;
    interactiveZooming_ = false;
    if (lodRefreshTimer_) {
        lodRefreshTimer_->stop();
    }
    const double zoom = activeViewZoom();
    const QRectF vpScene = activeViewportSceneRect();

    const auto repaintAfterZoom = qScopeGuard([&] {
        if (wasInteractiveZooming) update(vpScene);
    });

    LodDisplayConfig lodCfg = renderOptions_.lodConfig;
    lodCfg.normalize();

    const bool geomAdaptive = isAdaptiveZoomActive(renderOptions_.adaptiveLod, zoom);
    if (lodFullSyncDirty_ || ((geomAdaptive || lastLodGeomAdaptive_) &&
                              std::abs(zoom - lastSectionBoundsZoom_) > 1e-3)) {
        lastSectionBoundsZoom_ = zoom;
        for (auto* section : sectionItems_) section->ensureAdaptiveBoundsForViewZoom();
    }
    if (geomAdaptive || lastLodGeomAdaptive_ || lodFullSyncDirty_) {
        const double signalThreshold = std::min(lodCfg.midMaxZoom, lodCfg.signalBoxMinZoom);
        for (auto* stItem : std::as_const(stationItems_)) {
            if (!stItem->isModelVisible()) continue;
            const bool keepImportant = stItem->isSelected() || stItem->isHighlighted() ||
                                       stItem->isHoverHighlighted() || stItem->isPillShape() ||
                                       (stItem->isDepot() && stItem->isRoutePassed());
            const auto tier = stItem->visualTier();
            stItem->setLodHidden(geomAdaptive && !keepImportant &&
                ((tier == StationVisualTier::T3_Regular && zoom < lodCfg.midMaxZoom - 1e-4) ||
                 (tier == StationVisualTier::T5_Depot && zoom < std::min(lodCfg.midMaxZoom, lodCfg.depotMinZoom) - 1e-4) ||
                 (tier == StationVisualTier::T4_SignalBox && zoom < signalThreshold - 1e-4)));
        }
    }
    refreshTransfers(zoom, geomAdaptive, !geomAdaptive || zoom >= lodCfg.overviewMaxZoom);
    const bool labelLodActive =
        renderOptions_.adaptiveLod &&
        ((zoom < lodCfg.nearMaxZoom - 1e-4) || (zoom < lodCfg.depotMinZoom - 1e-4) || (zoom < lodCfg.signalBoxMinZoom - 1e-4));

    auto isLabelAllowed = [&](const StationGraphicsItem* stItem) {
        if (stItem->isDepot()) return renderOptions_.showDepots && renderOptions_.showDepotNames;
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

        const double targetZoomKey = geomAdaptive ? zoom : 1.0;
        std::vector<LineBadgeGraphicsItem*> positioned;
        std::vector<LineBadgeGraphicsItem*> badges;
        badges.reserve(static_cast<std::size_t>(lineBadgeItems_.size()));
        for (auto it = lineBadgeItems_.begin(); it != lineBadgeItems_.end(); ++it) {
            LineBadgeGraphicsItem* badge = it.value();
            if (!badge) continue;
            if (!vpCullScene.isNull() && !vpCullScene.contains(badge->anchorPos())) {
                continue;
            }
            const auto cached = positionedLineBadgeZoom_.find(badge->lineId());
            if (cached != positionedLineBadgeZoom_.end() &&
                std::abs(cached->second - targetZoomKey) < 1e-3) {
                positioned.push_back(badge);
                continue;
            }
            badges.push_back(badge);
        }
        if (badges.empty()) return;
        ++lineBadgeLayoutCount_;
        const double pad = 260.0 / std::max(0.05, zoom);
        QRectF obsCullScene;
        for (auto* badge : badges) {
            const auto p = badge->anchorPos();
            obsCullScene |= QRectF(p, p).adjusted(-pad, -pad, pad, pad);
        }
        if (!vpCullScene.isNull()) obsCullScene &= vpCullScene;

        std::sort(badges.begin(), badges.end(),
                  [](const LineBadgeGraphicsItem* a, const LineBadgeGraphicsItem* b) {
                      return a->lineId() < b->lineId();
                  });

        const QRectF vpCullScreen =
            obsCullScene.isNull()
                ? QRectF()
                : QRectF(obsCullScene.left() * zoom - 160.0, obsCullScene.top() * zoom - 160.0,
                         obsCullScene.width() * zoom + 320.0, obsCullScene.height() * zoom + 320.0);

        ScreenSpatialGrid obstacleGrid(64.0);
        std::vector<QRectF> allObstacles;
        allObstacles.reserve(occupiedScreenRects.size() + 64);
        for (auto* badge : positioned) {
            const double scale = badge->isEffectiveAdaptiveLod() ? 1.0 : zoom;
            const QRectF rect = QTransform::fromScale(scale, scale).mapRect(badge->badgeRect())
                                    .translated(badge->pos() * zoom).adjusted(-3, -3, 3, 3);
            obstacleGrid.insertRect(allObstacles.size(), rect);
            allObstacles.push_back(rect);
        }
        for (const QRectF& occ : occupiedScreenRects) {
            if (!vpCullScreen.intersects(occ)) continue;
            const std::size_t idx = allObstacles.size();
            allObstacles.push_back(occ);
            obstacleGrid.insertRect(idx, occ);
        }

        const bool gatherVisibleLabels = occupiedScreenRects.empty();
        for (auto it = stationItems_.cbegin(); it != stationItems_.cend(); ++it) {
            const StationGraphicsItem* stItem = it.value();
            if (!stItem || !stItem->isModelVisible() || stItem->isLodHidden()) continue;
            if (!obsCullScene.isNull() && !obsCullScene.contains(stItem->pos())) continue;
            const QPointF stScreen = (stItem->pos() + stItem->transferVisualOffset()) * zoom;
            const qreal rDot =
                (geomAdaptive ? stItem->dampedScreenRadius(zoom) : (8.0 * zoom)) * (stItem->isDepot() ? std::sqrt(2.0) : 1.0) + 7.0;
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
            const auto& metadata = ensureFilterCache().sectionRenderMeta;
            screenTrackSegs.reserve(128);
            for (auto it = sectionItems_.cbegin(); it != sectionItems_.cend(); ++it) {
                const SectionGraphicsItem* secItem = it.value();
                if (!secItem || !secItem->isVisible()) continue;
                auto visual = metadata.find(secItem->sectionId());
                if (visual == metadata.end() || visual->second.isMergedSecondary) continue;
                const core::Section* sec = net.getSection(secItem->sectionId());
                if (!sec) continue;
                const QPointF a = stationCurrentPos(sec->startStationId);
                const QPointF b = stationCurrentPos(sec->endStationId);
                if (!obsCullScene.isNull()) {
                    const QRectF segSceneBox(std::min(a.x(), b.x()), std::min(a.y(), b.y()),
                                             std::abs(b.x() - a.x()), std::abs(b.y() - a.y()));
                    if (!obsCullScene.intersects(segSceneBox.adjusted(-24.0, -24.0, 24.0, 24.0))) {
                        continue;
                    }
                }
                QPointF segA = a;
                QPointF segB = b;
                const double len = std::hypot(b.x() - a.x(), b.y() - a.y());
                if (len > 1e-4) {
                    const double off = visual->second.mergedCenterOffset;
                    const QPointF nrm(-(b.y() - a.y()) / len, (b.x() - a.x()) / len);
                    segA += nrm * off;
                    segB += nrm * off;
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
            positionedLineBadgeZoom_[badge->lineId()] = targetZoomKey;
            const std::size_t bIdx = placedBadges.size();
            placedBadges.push_back(bestRect);
            placedBadgeGrid.insertRect(bIdx, bestRect);
        }
    };

    if (!geomAdaptive && !labelLodActive && !lodFullSyncDirty_ &&
        !lastLodGeomAdaptive_ && !lastLodLabelActive_) {
        if (!lineBadgeItems_.isEmpty()) positionLineBadges({}, paddedVp);
        return;
    }
    lodFullSyncDirty_ = false;
    lastLodGeomAdaptive_ = geomAdaptive;
    lastLodLabelActive_ = labelLodActive;
    if (!geomAdaptive && !labelLodActive) {
        for (auto it = stationItems_.cbegin(); it != stationItems_.cend(); ++it) {
            StationGraphicsItem* stItem = it.value();
            if (!stItem || !stItem->labelItem()) continue;
            StationLabelItem* lbl = stItem->labelItem();
            const bool wantVis = stItem->isModelVisible() && isLabelAllowed(stItem);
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

        if (stItem->isLodHidden()) continue;
        if (!stItem->isModelVisible() || !isLabelAllowed(stItem)) {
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
                : ((selected || stItem->isHighlighted() || (stItem->isDepot() && stItem->isRoutePassed())) ? 2 : 1);
        const auto tier = stItem->visualTier();

        bool lodEligible = (prioGroup >= 2);
        if (!lodEligible) {
            if (stItem->isDepot()) {
                lodEligible = zoom >= lodCfg.depotMinZoom;
            } else if (stItem->isSignalBox() || tier == StationVisualTier::T4_SignalBox) {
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
        const QPointF topLeft = stScreen + offScreen;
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
    painter->save();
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
    painter->restore();
}

}  // namespace railweave::gui
