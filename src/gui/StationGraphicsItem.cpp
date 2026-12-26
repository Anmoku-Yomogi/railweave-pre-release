#include "gui/StationGraphicsItem.h"

#include "gui/NetworkScene.h"
#include "gui/QtSessionBridge.h"

#include <QFont>
#include <QFontMetricsF>
#include <QGraphicsSceneMouseEvent>
#include <QPainter>
#include <QPainterStateGuard>
#include <QPen>
#include <QPolygonF>
#include <QStyleOptionGraphicsItem>
#include <QtMath>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>

namespace railweave::gui {

namespace {

QFont subtitleFont() {
    QFont f;
    f.setPointSizeF(7.5);
    f.setBold(false);
    return f;
}

QFont signalBoxTitleFont() {
    QFont f;
    f.setPointSizeF(7.5);
    f.setBold(false);
    return f;
}

QFont signalBoxSubtitleFont() {
    QFont f;
    f.setPointSizeF(6.5);
    f.setBold(false);
    return f;
}

void drawTextWithHalo(QPainter* painter,
                      const QPointF& pos,
                      const QString& text,
                      const QColor& textColor,
                      bool enableHalo) {
    if (enableHalo) {
        QColor haloCol(255, 255, 255, 238);
        painter->setPen(haloCol);
        static constexpr std::array<std::pair<double, double>, 8> kHaloOffsets = {{
            {-1.4, 0.0}, {1.4, 0.0}, {0.0, -1.4}, {0.0, 1.4},
            {-1.0, -1.0}, {1.0, -1.0}, {-1.0, 1.0}, {1.0, 1.0},
        }};
        for (const auto& [ox, oy] : kHaloOffsets) {
            painter->drawText(QPointF(pos.x() + ox, pos.y() + oy), text);
        }
    }
    painter->setPen(textColor);
    painter->drawText(pos, text);
}

}  // namespace

// ============================================================================
// StationLabelItem
// ============================================================================

StationLabelItem::StationLabelItem(StationGraphicsItem* parentStation)
    : QGraphicsItem(parentStation), parentStation_(parentStation) {
    setAcceptedMouseButtons(Qt::NoButton);
    setAcceptHoverEvents(false);
    setFlag(ItemIgnoresTransformations, false);
    setFlag(ItemSendsGeometryChanges, true);
    setZValue(12.0);
    recomputeBounds();
}

void StationLabelItem::setLabels(const QString& title, const QString& subtitle) {
    if (title_ == title && subtitle_ == subtitle) return;
    prepareGeometryChange();
    title_ = title;
    subtitle_ = subtitle;
    cachedMetricsValid_ = false;
    recomputeBounds();
    update();
}

void StationLabelItem::setSignalBoxStyle(bool isSignalBox) {
    if (isSignalBox_ == isSignalBox) return;
    prepareGeometryChange();
    isSignalBox_ = isSignalBox;
    cachedMetricsValid_ = false;
    recomputeBounds();
    update();
}

bool StationLabelItem::isEffectiveAdaptiveLod() const {
    return isAdaptiveZoomActive(adaptiveLod_, currentZoom_);
}

void StationLabelItem::syncEffectiveAdaptiveState() {
    const bool eff = isEffectiveAdaptiveLod();
    if (flags().testFlag(ItemIgnoresTransformations) != eff) {
        prepareGeometryChange();
        setFlag(ItemIgnoresTransformations, eff);
        recomputeBounds();
    }
}

void StationLabelItem::setAdaptiveLod(bool enabled) {
    if (adaptiveLod_ == enabled) return;
    prepareGeometryChange();
    adaptiveLod_ = enabled;
    syncEffectiveAdaptiveState();
    recomputeBounds();
    update();
}

void StationLabelItem::setVisualTier(StationVisualTier tier) {
    if (visualTier_ == tier) return;
    prepareGeometryChange();
    visualTier_ = tier;
    recomputeBounds();
    update();
}

void StationLabelItem::setMidMaxZoom(double midMaxZoom) {
    const double clamped = std::clamp(midMaxZoom, 0.10, 1.0);
    if (std::abs(midMaxZoom_ - clamped) > 1e-4) {
        const bool oldHubBoost = isEffectiveAdaptiveLod() && currentZoom_ < midMaxZoom_;
        midMaxZoom_ = clamped;
        const bool newHubBoost = isEffectiveAdaptiveLod() && currentZoom_ < midMaxZoom_;
        if (oldHubBoost != newHubBoost && visualTier_ == StationVisualTier::T1_Hub) {
            prepareGeometryChange();
            recomputeBounds();
        }
        update();
    }
}

void StationLabelItem::setCurrentZoom(double zoom) {
    const double z = std::max(0.005, zoom);
    if (std::abs(currentZoom_ - z) > 1e-4) {
        const bool oldAdaptive = isEffectiveAdaptiveLod();
        const bool oldHubBoost = oldAdaptive && currentZoom_ < midMaxZoom_;
        currentZoom_ = z;
        syncEffectiveAdaptiveState();
        const bool newAdaptive = isEffectiveAdaptiveLod();
        const bool newHubBoost = newAdaptive && currentZoom_ < midMaxZoom_;
        if (oldAdaptive || newAdaptive ||
            (oldHubBoost != newHubBoost && visualTier_ == StationVisualTier::T1_Hub)) {
            prepareGeometryChange();
            recomputeBounds();
            update();
        }
    }
}

void StationLabelItem::setLeaderLineEnabled(bool enabled) {
    if (leaderLineEnabled_ == enabled) return;
    prepareGeometryChange();
    leaderLineEnabled_ = enabled;
    recomputeBounds();
    update();
}

QVariant StationLabelItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == ItemPositionHasChanged) {
        prepareGeometryChange();
        recomputeBounds();
    }
    return QGraphicsItem::itemChange(change, value);
}

void StationLabelItem::refreshStationGeometry() {
    prepareGeometryChange();
    recomputeBounds();
    update();
}

QPointF StationLabelItem::labelPush() const {
    if (!parentStation_) return {};
    const bool adaptive = isEffectiveAdaptiveLod();
    const double r = adaptive ? parentStation_->dampedScreenRadius(currentZoom_) : parentStation_->radius();
    QPointF push = adaptive ? computeAdaptiveLabelScreenPush(pos(), currentZoom_, r) : QPointF();
    push += parentStation_->transferVisualOffset() * (adaptive ? currentZoom_ : 1.0);
    if (std::hypot(pos().x(), pos().y()) <= 36)
        push += parentStation_->clusterOutwardDir() * 7;
    const double extension = parentStation_->pillExtension(currentZoom_);
    if (extension <= 0.0 && !parentStation_->isDepot()) return push;

    // 在标签坐标系内沿最短方向移出胶囊外接框，不改动用户保存的标签偏移。
    const double angle = qDegreesToRadians(parentStation_->pillAngleDeg());
    const double x = r + 3.0 + extension * std::abs(std::cos(angle));
    const double y = r + 3.0 + extension * std::abs(std::sin(angle));
    const QRectF box = textBounds_.translated(pos() * (adaptive ? currentZoom_ : 1.0) + push);
    if (box.intersects(QRectF(-x, -y, 2 * x, 2 * y))) {
        const double dx = box.center().x() < 0.0 ? -x - box.right() : x - box.left();
        const double dy = box.center().y() < 0.0 ? -y - box.bottom() : y - box.top();
        push += std::abs(dx) < std::abs(dy) ? QPointF(dx, 0) : QPointF(0, dy);
    }
    return push;
}

StationLabelItem::LeaderLineGeom StationLabelItem::computeLeaderLine(const QPointF& push) const {
    LeaderLineGeom geom;
    if (!leaderLineEnabled_ || !parentStation_) {
        return geom;
    }
    const bool effAdaptive = isEffectiveAdaptiveLod();
    const QPointF anchorLocal =
        (parentStation_->transferVisualOffset() - pos()) * (effAdaptive ? currentZoom_ : 1.0);
    const QRectF box = textBounds_.translated(push);
    const QPointF nearest(std::clamp(anchorLocal.x(), box.left(), box.right()),
                          std::clamp(anchorLocal.y(), box.top(), box.bottom()));
    const QPointF vec = nearest - anchorLocal;
    const double dist = std::hypot(vec.x(), vec.y());
    const double threshold = effAdaptive ? 22.0 : 26.0;
    if (dist <= threshold) return geom;
    const QPointF dir = vec / dist;
    double dotRadius =
        effAdaptive ? parentStation_->dampedScreenRadius(currentZoom_) : parentStation_->radius();
    if (parentStation_->isDepot()) dotRadius /= std::max(std::abs(dir.x()), std::abs(dir.y()));
    const double extension = parentStation_->pillExtension(currentZoom_);
    if (extension > 0.0) {
        const double angle = qDegreesToRadians(parentStation_->pillAngleDeg());
        dotRadius += extension * std::abs(QPointF::dotProduct(dir, QPointF(std::cos(angle), std::sin(angle))));
    }
    if (dist <= dotRadius + 2.5) {
        return geom;
    }
    geom.active = true;
    geom.start = anchorLocal + dir * (dotRadius + 1.5);
    geom.end = nearest;
    return geom;
}

void StationLabelItem::ensureMetricsCache() const {
    const bool effAdaptive = isEffectiveAdaptiveLod();
    const bool targetBold = !isSignalBox_;
    const double targetMainPt =
        isSignalBox_
            ? 7.5
            : ((effAdaptive && visualTier_ == StationVisualTier::T1_Hub &&
                currentZoom_ < midMaxZoom_)
                   ? 10.5
                   : 10.0);

    if (cachedMetricsValid_ && cachedSignalBoxStyle_ == isSignalBox_ &&
        cachedMainBold_ == targetBold && std::abs(targetMainPt - cachedMainFontPt_) <= 0.05) {
        return;
    }

    cachedMainFont_ = QFont();
    cachedMainFont_.setPointSizeF(targetMainPt);
    cachedMainFont_.setBold(targetBold);
    const QFontMetricsF fmTitle(cachedMainFont_);
    cachedMainTextRect_ = fmTitle.boundingRect(title_.isEmpty() ? QStringLiteral(" ") : title_);
    cachedMainAscent_ = fmTitle.ascent();
    cachedMainHeight_ = fmTitle.height();

    if (!subtitle_.isEmpty()) {
        cachedSubFont_ = isSignalBox_ ? signalBoxSubtitleFont() : subtitleFont();
        const QFontMetricsF fmSub(cachedSubFont_);
        cachedSubTextRect_ = fmSub.boundingRect(subtitle_);
        cachedSubAscent_ = fmSub.ascent();
        cachedSubHeight_ = fmSub.height();
    } else {
        cachedSubTextRect_ = QRectF();
        cachedSubAscent_ = 0.0;
        cachedSubHeight_ = 0.0;
    }

    cachedMainFontPt_ = targetMainPt;
    cachedMainBold_ = targetBold;
    cachedSignalBoxStyle_ = isSignalBox_;
    cachedMetricsValid_ = true;
}

void StationLabelItem::recomputeBounds() {
    ensureMetricsCache();
    double w = cachedMainTextRect_.width() + 8.0;
    double h = cachedMainHeight_ + 4.0;
    if (!subtitle_.isEmpty()) {
        w = std::max(w, cachedSubTextRect_.width() + 8.0);
        h += cachedSubHeight_ + 1.0;
    }
    textBounds_ = QRectF(-3.0, -3.0, w + 2.0, h + 2.0);

    const QPointF push = labelPush();
    QRectF total = textBounds_.translated(push);

    const LeaderLineGeom leader = computeLeaderLine(push);
    if (leader.active) {
        const QRectF leaderRect =
            QRectF(leader.start, leader.end).normalized().adjusted(-2.0, -2.0, 2.0, 2.0);
        total = total.united(leaderRect);
    }
    bounds_ = total;
}

void StationLabelItem::paint(QPainter* painter,
                             const QStyleOptionGraphicsItem* option,
                             QWidget* widget) {
    (void)option;
    (void)widget;
    QPainterStateGuard guard(painter);
    painter->setRenderHint(QPainter::TextAntialiasing, true);
    ensureMetricsCache();

    const bool effAdaptive = isEffectiveAdaptiveLod();
    const QPointF push = labelPush();

    const LeaderLineGeom leader = computeLeaderLine(push);
    if (leader.active) {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        QPen leaderPen(QColor(100, 116, 139, 150), 1.0, Qt::DashLine);
        leaderPen.setCapStyle(Qt::RoundCap);
        painter->setPen(leaderPen);
        painter->drawLine(leader.start, leader.end);
        painter->restore();
    }

    const bool parentSelected = parentStation_ && parentStation_->isSelected();
    const bool parentHovered = parentStation_ && parentStation_->isHoverHighlighted();
    const bool parentDimmed = parentStation_ && parentStation_->isDimmed() &&
                              !parentSelected && !parentHovered;
    if (parentDimmed) {
        painter->setOpacity(0.30);
    }
    double contentW = cachedMainTextRect_.width();
    double contentH = cachedMainHeight_;
    if (!subtitle_.isEmpty()) {
        contentW = std::max(contentW, cachedSubTextRect_.width());
        contentH += cachedSubHeight_ + 1.0;
    }

    // 单击确认选中站名：浅蓝圆角高亮底纹 + 深蓝文字，清晰区分悬停预选（天蓝文字无底框）
    if (parentSelected) {
        painter->save();
        painter->setPen(QPen(QColor(37, 99, 235, 95), 1.0));
        painter->setBrush(QColor(37, 99, 235, 28));
        painter->drawRoundedRect(
            QRectF(push.x() - 2.0, push.y() - 1.5, contentW + 5.0, contentH + 2.5), 4.0, 4.0);
        painter->restore();
    }

    painter->setFont(cachedMainFont_);
    QColor titleColor;
    if (parentSelected) {
        titleColor = isSignalBox_ ? QColor("#334155") : QColor("#1D4ED8");
    } else if (parentHovered) {
        titleColor = isSignalBox_ ? QColor("#0284C7") : QColor("#0284C7");
    } else {
        titleColor = isSignalBox_ ? QColor("#94A3B8") : QColor("#111827");
    }
    const double yTitle = cachedMainAscent_;
    drawTextWithHalo(painter, QPointF(push.x(), push.y() + yTitle), title_, titleColor,
                     effAdaptive);

    if (!subtitle_.isEmpty()) {
        painter->setFont(cachedSubFont_);
        QColor subColor;
        if (parentSelected) {
            subColor = isSignalBox_ ? QColor("#475569") : QColor("#2563EB");
        } else if (parentHovered) {
            subColor = QColor("#0369A1");
        } else {
            subColor = isSignalBox_ ? QColor("#CBD5E1") : QColor("#6B7280");
        }
        const double ySub = cachedMainHeight_ + cachedSubAscent_ - 1.0;
        drawTextWithHalo(painter, QPointF(push.x(), push.y() + ySub), subtitle_, subColor,
                         effAdaptive);
    }
}

// ============================================================================
// StationGraphicsItem
// ============================================================================

StationGraphicsItem::StationGraphicsItem(core::StationID stationId, NetworkScene* scene)
    : stationId_(std::move(stationId)), scene_(scene) {
    setFlag(ItemIsSelectable, true);
    setFlag(ItemIsMovable, true);
    setFlag(ItemSendsGeometryChanges, true);
    setAcceptHoverEvents(true);
    setZValue(10.0);
    labelItem_ = new StationLabelItem(this);
}

void StationGraphicsItem::syncFromModel(const core::ProjectDocument& doc,
                                        const core::NetworkLayout& layout,
                                        const RenderOptions& options,
                                        const RenderFilterCache& filterCache) {
    const core::Station* st = doc.railwayNetwork.getStation(stationId_);
    auto layIt = layout.stationLayouts.find(stationId_);
    if (!st || layIt == layout.stationLayouts.end()) {
        modelVisible_ = false;
        setVisible(false);
        if (labelItem_) labelItem_->setVisible(false);
        return;
    }

    prepareGeometryChange();
    const core::StationLayout& sl = layIt->second;
    level_ = st->level;
    isSignalBox_ = st->isSignalBox();
    isDepot_ = st->isDepot();
    hasInterlockingRules_ = st->hasInterlockingRules();
    locked_ = sl.locked;
    adaptiveLod_ = options.adaptiveLod;
    lodConfig_ = options.lodConfig;
    lodConfig_.normalize();
    setFlag(ItemIsMovable, !locked_);
    radius_ = isDepot_ ? 6.0 : isSignalBox_
                  ? 4.6
                  : (options.scaleStationByLevel ? (5.8 + static_cast<double>(level_) * 0.42) : 7.0);

    isPillShape_ = false;
    hasStraightTracks_ = false;
    pillSceneHalfSpan_ = 0.0;
    pillAngleDeg_ = 0.0;
    if (isDepot_) {
        visualTier_ = StationVisualTier::T5_Depot;
    } else if (isSignalBox_) {
        visualTier_ = StationVisualTier::T4_SignalBox;
    } else {
        int lineRefs = 0;
        auto it = filterCache.stationLines.find(stationId_);
        if (it != filterCache.stationLines.end()) {
            lineRefs = static_cast<int>(it->second.size());
        }
        struct Corridor {
            int count = 0;
            std::set<core::SectionNetID> nets;
            double maxAbsOffset = 0.0;
            QPointF tangent;
            bool straight = false;
        };
        std::map<core::StationID, Corridor> corridors;
        for (const auto* s : doc.railwayNetwork.getConnectedSections(stationId_)) {
            if (!s) continue;
            const bool start = s->startStationId == stationId_;
            const auto& nb = start ? s->endStationId : s->startStationId;
            if (nb == stationId_) continue;
            auto& corridor = corridors[nb];  // 分级仍统计所有相邻站。
            const auto other = layout.stationLayouts.find(nb);
            const auto section = layout.sectionLayouts.find(s->id);
            if (other == layout.stationLayouts.end() || !other->second.visible ||
                section == layout.sectionLayouts.end() || !section->second.visible ||
                options.hiddenNets.count(s->sectionNetId) || filterCache.hiddenSections.count(s->id)) {
                continue;
            }
            const auto& scl = section->second;
            ++corridor.count;
            corridor.nets.insert(s->sectionNetId);
            corridor.maxAbsOffset = std::max(corridor.maxAbsOffset, std::abs(scl.parallelOffset));
            corridor.straight |= scl.waypoints.empty();
            const auto& target = scl.waypoints.empty() ? other->second.pos
                                : start ? scl.waypoints.front() : scl.waypoints.back();
            QPointF dir(target.x - sl.pos.x, target.y - sl.pos.y);
            if (dir.manhattanLength() < 1e-6) {
                dir = QPointF(other->second.pos.x - sl.pos.x, other->second.pos.y - sl.pos.y);
            }
            const double length = std::hypot(dir.x(), dir.y());
            if (length > 1e-6) corridor.tangent += dir / length;
        }

        QPointF tangent;
        double maxOffset = 0.0;
        for (const auto& [id, corridor] : corridors) {
            if (corridor.count < 3 &&
                (corridor.nets.size() < 2 || corridor.maxAbsOffset <= radius_ * 0.8)) continue;
            // 每条轨道贡献一个单位切线。翻转对向出射切线，避免中间站两侧相消。
            const auto& dir = corridor.tangent;
            tangent += QPointF::dotProduct(tangent, dir) < 0.0 ? -dir : dir;
            maxOffset = std::max(maxOffset, corridor.maxAbsOffset);
            hasStraightTracks_ |= corridor.straight;
            isPillShape_ = true;
        }
        if (isPillShape_) {
            pillSceneHalfSpan_ = std::clamp(maxOffset + 2.5, radius_ + 3.0, 36.0);
            pillAngleDeg_ = qRadiansToDegrees(std::atan2(tangent.x(), -tangent.y()));
        }
        if (level_ >= lodConfig_.overviewMinLevel ||
            (lodConfig_.autoPromoteJunctions && lineRefs >= 2)) {
            visualTier_ = StationVisualTier::T1_Hub;
        } else if (level_ >= lodConfig_.midMinLevel ||
                   (lodConfig_.autoPromoteJunctions && corridors.size() >= 3)) {
            visualTier_ = StationVisualTier::T2_Backbone;
        } else {
            visualTier_ = StationVisualTier::T3_Regular;
        }
    }

    highlighted_ = false;
    dimmed_ = false;
    routePassed_ = false;
    routeHighlightColor_.reset();
    if (options.highlightedLineId) {
        auto it = filterCache.stationLines.find(stationId_);
        if (it != filterCache.stationLines.end()) {
            highlighted_ =
                std::find(it->second.begin(), it->second.end(), *options.highlightedLineId) !=
                it->second.end();
        }
    }
    if (!options.highlightedRouteStations.empty()) {
        if (options.highlightedRouteStopStations.count(stationId_) > 0) {
            highlighted_ = true;
            routePassed_ = true;
            dimmed_ = false;
            if (options.highlightedRouteColor.isValid()) {
                routeHighlightColor_ = options.highlightedRouteColor;
            }
        } else if (options.highlightedRouteStations.count(stationId_) > 0) {
            routePassed_ = true;
            dimmed_ = false;
        } else {
            highlighted_ = false;
            dimmed_ = true;
        }
    }

    updatingFromModel_ = true;
    const bool lineFilteredOut = (filterCache.hiddenStations.count(stationId_) > 0);
    const bool hiddenBySignalBoxToggle = isSignalBox_ && !options.showSignalBoxes;
    const bool itemVisible = sl.visible && !lineFilteredOut && !hiddenBySignalBoxToggle && (!isDepot_ || options.showDepots);
    const bool labelAllowed = isDepot_ ? options.showDepotNames : isSignalBox_ ? options.showSignalBoxNames : options.showStationNames;
    modelVisible_ = itemVisible;
    setVisible(modelVisible_ && !lodHidden_);
    setZValue(isSignalBox_ ? 8.5 : 10.0);
    setPos(sl.pos.x, sl.pos.y);

    const QString baseName = QtSessionBridge::toQString(st->name);
    QString displayTitle = baseName;
    QString displaySub = QtSessionBridge::toQString(st->shortName);
    if (isSignalBox_) {
        if (options.abbreviateSignalBoxNames) {
            displayTitle = QStringLiteral("[信]");
            displaySub.clear();
        } else {
            displayTitle = QStringLiteral("[信] %1").arg(baseName);
        }
    }
    if (isDepot_) {
        if (options.abbreviateDepotNames) {
            displayTitle = QStringLiteral("[库]");
            displaySub.clear();
        } else {
            displayTitle = QStringLiteral("[库] %1").arg(baseName);
        }
    }
    labelItem_->setSignalBoxStyle(isSignalBox_ || isDepot_);
    labelItem_->setVisualTier(visualTier_);
    labelItem_->setMidMaxZoom(lodConfig_.midMaxZoom);
    labelItem_->setAdaptiveLod(adaptiveLod_);
    labelItem_->setLeaderLineEnabled(options.showLabelLeaderLines);
    labelItem_->setLabels(displayTitle, displaySub);

    QPointF labelPos(sl.labelOffset.x, sl.labelOffset.y);
    const bool abbreviated =
        (isSignalBox_ && options.abbreviateSignalBoxNames) ||
        (isDepot_ && options.abbreviateDepotNames);
    if (abbreviated && sl.labelOffset.x < 0.0) {
        const QString tag = isDepot_ ? QStringLiteral("[库]") : QStringLiteral("[信]");
        const QFontMetricsF fmTitle(signalBoxTitleFont());
        double fullW = fmTitle.boundingRect(QStringLiteral("%1 %2").arg(tag, baseName)).width();
        if (!st->shortName.empty()) {
            const QFontMetricsF fmSub(signalBoxSubtitleFont());
            fullW = std::max(
                fullW,
                fmSub.boundingRect(QtSessionBridge::toQString(st->shortName)).width());
        }
        const double shortW = fmTitle.boundingRect(tag).width();
        if (fullW > shortW + 1.0) {
            if (sl.labelOffset.x + fullW <= 4.0) {
                const double targetRight =
                    std::clamp(sl.labelOffset.x + fullW, -(radius_ + 8.0), -(radius_ + 4.0));
                labelPos.setX(targetRight - shortW);
            } else if (sl.labelOffset.x < -shortW * 0.5) {
                labelPos.setX(sl.labelOffset.x + (fullW - shortW) * 0.5);
            }
        }
    }
    labelItem_->setPos(labelPos);
    labelItem_->refreshStationGeometry();
    if (!modelVisible_ || !labelAllowed) {
        labelItem_->setVisible(false);
    }
    updatingFromModel_ = false;
    ensureAdaptiveBoundsForViewZoom();
    update();
}

double StationGraphicsItem::dampedScreenRadius(double zoom) const {
    if (!isAdaptiveZoomActive(adaptiveLod_, zoom)) return radius_ * std::max(0.005, zoom);
    switch (visualTier_) {
        case StationVisualTier::T1_Hub:
            return computeDampedScreenSize(radius_, zoom, 4.5, std::max(radius_, 11.0));
        case StationVisualTier::T2_Backbone:
            if (zoom < lodConfig_.overviewMaxZoom) return 2.6;
            return computeDampedScreenSize(radius_, zoom, 3.0, std::max(radius_, 9.5));
        case StationVisualTier::T3_Regular:
            if (zoom < lodConfig_.midMaxZoom) return 2.2;
            return computeDampedScreenSize(radius_, zoom, 2.5, std::max(radius_, 8.5));
        case StationVisualTier::T4_SignalBox:
        case StationVisualTier::T5_Depot:
            return computeDampedScreenSize(radius_, zoom, 3.2, std::max(radius_, 6.0));
    }
    return radius_;
}

// 胶囊两端圆心距中心的距离。自适应态用屏幕像素，原生态用场景坐标。
double StationGraphicsItem::pillExtension(double zoom) const {
    if (!isPillShape_) return 0.0;
    const bool adaptive = isAdaptiveZoomActive(adaptiveLod_, zoom);
    if (adaptive && zoom < lodConfig_.overviewMaxZoom) return 0.0;
    const double r = adaptive ? dampedScreenRadius(zoom) : radius_;
    double halfSpan = std::max(r + 2.0, pillSceneHalfSpan_);
    if (adaptive) {
        const double tracks = hasStraightTracks_ && zoom < lodConfig_.midMaxZoom
            ? computeDampedScreenSize(pillSceneHalfSpan_, zoom, 4.0, pillSceneHalfSpan_)
            : pillSceneHalfSpan_ * zoom;
        halfSpan = std::clamp(tracks + r * 0.35, r + 2.0, 48.0);
    }
    return halfSpan - r * 0.45;
}

double StationGraphicsItem::pillSceneExtension(double zoom) const {
    if (!isPillShape_) return 0.0;
    return pillExtension(zoom) / (isAdaptiveZoomActive(adaptiveLod_, zoom) ? zoom : 1.0);
}

void StationGraphicsItem::ensureAdaptiveBoundsForViewZoom() {
    double needed = 0.0;
    if (adaptiveLod_ && scene_) {
        const double z = std::max(0.015, scene_->activeViewZoom());
        if (isAdaptiveZoomActive(adaptiveLod_, z)) {
            const double screenPad =
                pillExtension(z) + dampedScreenRadius(z) +
                ((isDepot_ || isSignalBox_ || hasInterlockingRules_ || locked_ || keyObject_) ? 13.0 : 8.5);
            needed = screenPad / z;
        }
    }
    // 即使标签被隐藏、缩放不触发模型同步，也预留胶囊在中景最低倍率的绘制范围。
    if (isPillShape_ && adaptiveLod_ && lodConfig_.overviewMaxZoom < 1.0) {
        const double z = lodConfig_.overviewMaxZoom;
        needed = std::max(needed, (pillExtension(z) + dampedScreenRadius(z) + 13.0) / z);
    }
    if (needed > adaptiveBoundPad_ || needed < adaptiveBoundPad_ * 0.6) {
        prepareGeometryChange();
        adaptiveBoundPad_ = needed;
    }
}

void StationGraphicsItem::setHoverHighlight(bool hover) {
    if (hoverHighlight_ != hover) {
        hoverHighlight_ = hover;
        if (hover && modelVisible_) setLodHidden(false);
        if (scene_) scene_->scheduleAdaptiveLodRefresh();
        ensureAdaptiveBoundsForViewZoom();
        update();
    }
}

void StationGraphicsItem::setKeyObject(bool key) {
    if (keyObject_ != key) {
        prepareGeometryChange();
        keyObject_ = key;
        ensureAdaptiveBoundsForViewZoom();
        update();
    }
}

void StationGraphicsItem::setPreviewPosDirect(const QPointF& p) {
    updatingFromModel_ = true;
    setPos(p);
    updatingFromModel_ = false;
}

double StationGraphicsItem::outerRadius(double zoom) const {
    const bool adaptive = isAdaptiveZoomActive(adaptiveLod_, zoom);
    const double border = visualTier_ == StationVisualTier::T1_Hub ? 1.05 : .9;
    return adaptive ? (dampedScreenRadius(zoom) + border) / zoom : radius_ + border;
}

void StationGraphicsItem::setTransferVisualOffset(const QPointF& offset, const QPointF& dir) {
    if (offset == transferVisualOffset_ && dir == clusterOutwardDir_) return;
    prepareGeometryChange();
    transferVisualOffset_ = offset;
    clusterOutwardDir_ = dir;
    ensureAdaptiveBoundsForViewZoom();
    if (labelItem_) labelItem_->refreshStationGeometry();
    update();
}

QRectF StationGraphicsItem::boundingRect() const {
    const double basePad = (isDepot_ || isSignalBox_ || hasInterlockingRules_ || locked_ || keyObject_)
                               ? (radius_ + 13.0)
                               : (radius_ + 8.5);
    const double pad = std::max(basePad + pillExtension(1.0), adaptiveBoundPad_);
    return QRectF(-pad, -pad, pad * 2.0, pad * 2.0).translated(transferVisualOffset_);
}

QPainterPath StationGraphicsItem::shape() const {
    QPainterPath p;
    const double z = isPillShape_ && scene_ ? std::max(0.015, scene_->activeViewZoom()) : 1.0;
    const double extension = pillExtension(z);
    if (extension > 0.0) {
        const bool adaptive = isAdaptiveZoomActive(adaptiveLod_, z);
        const double scale = adaptive ? 1.0 / z : 1.0;
        const double r = (adaptive ? dampedScreenRadius(z) : radius_) + 5.0;
        p.addRoundedRect(QRectF(-extension - r, -r, 2 * (extension + r), 2 * r), r, r);
        return QTransform().rotate(pillAngleDeg_).scale(scale, scale).map(p);
    }
    const double hitR = clusterOutwardDir_.isNull() ? std::max(radius_ + 5.0, 12.0)
        : outerRadius(scene_ ? scene_->activeViewZoom() : 1.0);
    if (isDepot_) {
        const double r = std::max(hitR, outerRadius(scene_ ? scene_->activeViewZoom() : 1.0));
        p.addRect(QRectF(-r, -r, 2*r, 2*r));
    } else {
        p.addEllipse(transferVisualOffset_, hitR, hitR);
    }
    return p;
}

void StationGraphicsItem::paint(QPainter* painter,
                                const QStyleOptionGraphicsItem* option,
                                QWidget* widget) {
    (void)widget;
    const double z = std::max(0.015, option
                                         ? static_cast<double>(option->levelOfDetailFromTransform(
                                               painter->worldTransform()))
                                         : 1.0);
    const bool useAdaptive = isAdaptiveZoomActive(adaptiveLod_, z);
    const bool hoverAny = hoverHighlight_ || mouseHovered_;
    const bool important = isSelected() || highlighted_ || hoverAny;
    if (useAdaptive && !important && !routePassed_) {
        if (!isPillShape_ && visualTier_ == StationVisualTier::T3_Regular && z < lodConfig_.midMaxZoom - 1e-4) {
            return;
        }
        if (!isPillShape_ && visualTier_ == StationVisualTier::T4_SignalBox &&
            z < std::min(lodConfig_.midMaxZoom, lodConfig_.signalBoxMinZoom) - 1e-4) {
            return;
        }
        if (!isPillShape_ && visualTier_ == StationVisualTier::T5_Depot &&
            z < std::min(lodConfig_.midMaxZoom, lodConfig_.depotMinZoom) - 1e-4) {
            return;
        }
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    if (dimmed_ && !isSelected() && !hoverAny) {
        painter->setOpacity(0.28);
    }

    const double drawR = useAdaptive ? dampedScreenRadius(z) : radius_;
    const double drawScale = useAdaptive ? (1.0 / z) : 1.0;

    painter->translate(transferVisualOffset_);
    if (useAdaptive) {
        painter->scale(drawScale, drawScale);
    }

    const double extension = pillExtension(z);
    if (extension > 0.0) painter->rotate(pillAngleDeg_);
    auto drawOutline = [&](double r) {
        if (isDepot_) {
            painter->drawRect(QRectF(-r, -r, 2*r, 2*r));
        } else if (extension > 0.0) {
            painter->drawRoundedRect(QRectF(-extension - r, -r, 2 * (extension + r), 2 * r), r, r);
        } else {
            painter->drawEllipse(QPointF(), r, r);
        }
    };

    if (isSignalBox_) {
        const double r = drawR + 0.8;
        auto makeDiamond = [](double rad) {
            QPolygonF poly;
            poly << QPointF(0.0, -rad) << QPointF(rad, 0.0)
                 << QPointF(0.0, rad) << QPointF(-rad, 0.0);
            return poly;
        };

        if (important) {
            QColor halo = isSelected()
                              ? QColor(37, 99, 235, 85)
                              : (hoverHighlight_
                                     ? QColor(16, 185, 129, 65)
                                     : (mouseHovered_ ? QColor(56, 189, 248, 65)
                                                      : QColor(245, 158, 11, 60)));
            painter->setPen(Qt::NoPen);
            painter->setBrush(halo);
            painter->drawPolygon(makeDiamond(r + (isSelected() ? 4.2 : 3.4)));
        }

        const QColor borderColor = isSelected()
                                       ? QColor("#2563EB")
                                       : (mouseHovered_ ? QColor("#0284C7") : QColor("#94A3B8"));
        painter->setPen(QPen(borderColor, (isSelected() || mouseHovered_) ? 1.8 : 1.3,
                             Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(QColor("#F8FAFC"));
        painter->drawPolygon(makeDiamond(r));

        painter->setPen(QPen(isSelected() ? QColor("#2563EB")
                                          : (mouseHovered_ ? QColor("#38BDF8") : QColor("#CBD5E1")),
                             0.9));
        painter->setBrush(QColor("#F1F5F9"));
        painter->drawPolygon(makeDiamond(std::max(2.0, r * 0.45)));
    } else {
        if (important) {
            QColor routeHalo = routeHighlightColor_.value_or(QColor(245, 158, 11));
            routeHalo.setAlpha(routeHighlightColor_.has_value() ? 85 : 65);
            QColor halo = isSelected()
                              ? QColor(37, 99, 235, 85)
                              : (hoverHighlight_
                                     ? QColor(16, 185, 129, 70)
                                     : (mouseHovered_ ? QColor(56, 189, 248, 65) : routeHalo));
            painter->setPen(Qt::NoPen);
            painter->setBrush(halo);
            const double haloExpand = isSelected() ? 5.6 : 4.2;
            drawOutline(drawR + haloExpand);
        }

        const QColor borderColor = isSelected()
                                       ? QColor("#2563EB")
                                       : (mouseHovered_ ? QColor("#0284C7") : QColor(isDepot_ ? "#365B78" : "#1F2937"));
        QPen borderPen(borderColor,
                       isSelected() ? (visualTier_ == StationVisualTier::T1_Hub ? 2.5 : 2.2)
                                    : (visualTier_ == StationVisualTier::T1_Hub ? 2.1 : 1.8));
        painter->setPen(borderPen);
        painter->setBrush(QColor(isDepot_ ? "#E4EFF7" : "#FFFFFF"));
        drawOutline(drawR);

        // 枢纽站（T1）在中等及以上视图绘制精致内环以示换乘/重要等级
        if (visualTier_ == StationVisualTier::T1_Hub && drawR >= 4.2) {
            painter->setPen(QPen(
                isSelected() ? QColor("#2563EB")
                             : (mouseHovered_ ? QColor("#0284C7") : QColor("#64748B")),
                1.2));
            painter->setBrush(Qt::NoBrush);
            drawOutline(std::max(2.0, drawR - 2.8));
        }
    }

    if (keyObject_) {
        QPen keyPen(QColor("#D97706"), 2.2, Qt::SolidLine);
        painter->setPen(keyPen);
        painter->setBrush(Qt::NoBrush);
        drawOutline(drawR + 4.8);
    }

    // 图标随端点定位，但自身保持直立。
    QTransform iconTransform;
    if (extension > 0.0) {
        painter->rotate(-pillAngleDeg_);
        iconTransform.rotate(pillAngleDeg_);
    }
    const double offset = extension > 0.0 ? drawR + 3.0 : drawR * (isSignalBox_ ? 0.92 : 0.78);
    if (hasInterlockingRules_ && (!useAdaptive || z >= lodConfig_.midMaxZoom || important)) {
        const double badgeR = isSignalBox_ ? 2.8 : 3.6;
        const QPointF badgeCenter = iconTransform.map(QPointF(extension + offset, -offset));
        painter->setPen(QPen(QColor("#FFFFFF"), 1.1));
        painter->setBrush(QColor("#F59E0B"));
        painter->drawEllipse(badgeCenter, badgeR, badgeR);
        painter->setPen(QPen(QColor("#78350F"), 1.1, Qt::SolidLine, Qt::RoundCap));
        const double tick = badgeR * 0.42;
        painter->drawLine(QPointF(badgeCenter.x() - tick, badgeCenter.y() - tick),
                          QPointF(badgeCenter.x() + tick, badgeCenter.y() + tick));
    }

    if (locked_ && (!useAdaptive || z >= lodConfig_.midMaxZoom || important)) {
        const QPointF lockCenter = iconTransform.map(QPointF(extension + offset, offset));
        painter->setPen(QPen(QColor("#FFFFFF"), 1.0));
        painter->setBrush(QColor("#475569"));
        painter->drawRoundedRect(QRectF(lockCenter.x() - 3.0, lockCenter.y() - 2.0, 6.0, 5.2),
                                 1.2, 1.2);
        painter->setPen(QPen(QColor("#475569"), 1.2));
        painter->setBrush(Qt::NoBrush);
        painter->drawArc(QRectF(lockCenter.x() - 2.0, lockCenter.y() - 4.4, 4.0, 3.6),
                         0, 180 * 16);
    }

    painter->restore();
}

void StationGraphicsItem::setLodHidden(bool hidden) {
    if (lodHidden_ == hidden) return;
    lodHidden_ = hidden;
    if (scene_) scene_->transfersDirty_ = true;
    const bool vis = modelVisible_ && !lodHidden_;
    if (isVisible() != vis) setVisible(vis);
}

void StationGraphicsItem::setSelected(bool selected) {
    // Qt rejects selection of invisible items before notifying itemChange.
    if (selected && modelVisible_) setLodHidden(false);
    QGraphicsItem::setSelected(selected);
}

QVariant StationGraphicsItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == ItemPositionChange && !updatingFromModel_ && scene_) {
        return scene_->constrainStationDragPosition(stationId_, value.toPointF());
    }
    if (change == ItemPositionHasChanged && !updatingFromModel_ && scene_) {
        scene_->onStationPreviewMoved(stationId_);
    }
    if (change == ItemSelectedHasChanged) {
        if (isSelected() && lodHidden_) setLodHidden(false);
        // selectEntities blocks scene selection signals during batch changes.
        if (scene_) scene_->scheduleAdaptiveLodRefresh();
        ensureAdaptiveBoundsForViewZoom();
        if (labelItem_) {
            labelItem_->update();
        }
    }
    return QGraphicsItem::itemChange(change, value);
}

void StationGraphicsItem::hoverEnterEvent(QGraphicsSceneHoverEvent* event) {
    QGraphicsItem::hoverEnterEvent(event);
    if (!mouseHovered_) {
        mouseHovered_ = true;
        ensureAdaptiveBoundsForViewZoom();
        update();
        if (labelItem_) labelItem_->update();
        if (scene_) scene_->scheduleAdaptiveLodRefresh();
    }
}

void StationGraphicsItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event) {
    QGraphicsItem::hoverLeaveEvent(event);
    if (mouseHovered_) {
        mouseHovered_ = false;
        ensureAdaptiveBoundsForViewZoom();
        update();
        if (labelItem_) labelItem_->update();
        if (scene_) scene_->scheduleAdaptiveLodRefresh();
    }
}

void StationGraphicsItem::mousePressEvent(QGraphicsSceneMouseEvent* event) {
    dragStartPos_ = pos();
    // 先交由 Qt 更新选中状态，再启动拖动捕捉（否则直接拖动未选中站时会误纳入旧选中站）
    QGraphicsItem::mousePressEvent(event);
    if (scene_ && event->button() == Qt::LeftButton) {
        scene_->beginStationDrag(stationId_);
    }
}

void StationGraphicsItem::mouseReleaseEvent(QGraphicsSceneMouseEvent* event) {
    QGraphicsItem::mouseReleaseEvent(event);
    if (scene_ && event->button() == Qt::LeftButton) {
        scene_->endStationDrag();
    }
}

void StationGraphicsItem::mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) {
    if (scene_ && event->button() == Qt::LeftButton) {
        if (isSignalBox_) {
            scene_->requestOpenSignalBoxEditor(stationId_);
        } else {
            scene_->requestInlineRenameStation(stationId_);
        }
        event->accept();
        return;
    }
    QGraphicsItem::mouseDoubleClickEvent(event);
}

}  // namespace railweave::gui
