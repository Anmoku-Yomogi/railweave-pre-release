#include "gui/GraphicsItems.h"
#include "gui/NetworkScene.h"
#include "gui/QtSessionBridge.h"

#include <QBrush>
#include <QFont>
#include <QFontMetricsF>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsSceneMouseEvent>
#include <QMenu>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPen>
#include <QStyleOptionGraphicsItem>
#include <algorithm>
#include <array>
#include <cmath>

namespace railweave::gui {

namespace {

QColor deterministicNetColor(const std::string& netId) {
    static const char* kPalette[] = {
        "#E60033", "#0072CE", "#009A44", "#F59E0B",
        "#7C3AED", "#0891B2", "#EA580C", "#475569"
    };
    if (netId == core::RailwayNetwork::kDefaultNetId) {
        return QColor("#E60033");
    }
    std::size_t hash = 2166136261u;
    for (unsigned char c : netId) {
        hash ^= c;
        hash *= 16777619u;
    }
    return QColor(kPalette[hash % (sizeof(kPalette) / sizeof(kPalette[0]))]);
}

QPointF unitNormal(const QPointF& a, const QPointF& b) {
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double len = std::hypot(dx, dy);
    if (len < 1e-6) {
        return QPointF(0.0, -1.0);
    }
    return QPointF(-dy / len, dx / len);
}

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

bool isSectionHiddenByLineFilter(const core::RailwayNetwork& net,
                                 const core::SectionID& sectionId,
                                 const std::unordered_set<core::LineID>& hiddenLines) {
    if (hiddenLines.empty()) {
        return false;
    }
    int totalLines = 0;
    int visibleLines = 0;
    for (const auto& [lineId, line] : net.lines()) {
        if (line.containsSection(sectionId)) {
            ++totalLines;
            if (hiddenLines.count(lineId) == 0) {
                ++visibleLines;
            }
        }
    }
    return totalLines > 0 && visibleLines == 0;
}

bool isStationHiddenByLineFilter(const core::RailwayNetwork& net,
                                 const core::StationID& stationId,
                                 const std::unordered_set<core::LineID>& hiddenLines) {
    if (hiddenLines.empty()) {
        return false;
    }
    int totalLines = 0;
    int visibleLines = 0;
    for (const auto& [lineId, line] : net.lines()) {
        if (std::find(line.stationIds.begin(), line.stationIds.end(), stationId) !=
            line.stationIds.end()) {
            ++totalLines;
            if (hiddenLines.count(lineId) == 0) {
                ++visibleLines;
            }
        }
    }
    if (totalLines == 0 || visibleLines > 0) {
        return false;
    }
    for (const auto* sec : net.getConnectedSections(stationId)) {
        if (sec && !isSectionHiddenByLineFilter(net, sec->id, hiddenLines)) {
            return false;
        }
    }
    return true;
}

RenderFilterCache buildRenderFilterCache(const core::ProjectDocument& doc,
                                         const RenderOptions& opts) {
    RenderFilterCache cache;
    const auto& net = doc.railwayNetwork;

    for (const auto& [lineId, line] : net.lines()) {
        const bool lineVisible = (opts.hiddenLines.count(lineId) == 0);

        std::unordered_set<core::StationID> seenStations;
        seenStations.reserve(line.stationIds.size());
        for (const auto& sid : line.stationIds) {
            if (seenStations.insert(sid).second) {
                cache.stationLines[sid].push_back(lineId);
            }
        }

        std::unordered_set<core::SectionID> seenSections;
        seenSections.reserve(line.sectionIds.size());
        for (const auto& secId : line.sectionIds) {
            if (seenSections.insert(secId).second) {
                cache.sectionLines[secId].push_back(lineId);
                if (lineVisible) {
                    cache.primaryLineBySection.try_emplace(secId, lineId);
                }
            }
        }
    }

    if (!opts.hiddenLines.empty()) {
        for (const auto& [secId, lineIds] : cache.sectionLines) {
            if (lineIds.empty()) continue;
            bool anyVisible = false;
            for (const auto& lid : lineIds) {
                if (opts.hiddenLines.count(lid) == 0) {
                    anyVisible = true;
                    break;
                }
            }
            if (!anyVisible) {
                cache.hiddenSections.insert(secId);
            }
        }

        for (const auto& [sid, lineIds] : cache.stationLines) {
            if (lineIds.empty()) continue;
            bool anyVisible = false;
            for (const auto& lid : lineIds) {
                if (opts.hiddenLines.count(lid) == 0) {
                    anyVisible = true;
                    break;
                }
            }
            if (anyVisible) continue;

            bool hasVisibleConnectedSection = false;
            for (const auto* sec : net.getConnectedSections(sid)) {
                if (sec && cache.hiddenSections.count(sec->id) == 0) {
                    hasVisibleConnectedSection = true;
                    break;
                }
            }
            if (!hasVisibleConnectedSection) {
                cache.hiddenStations.insert(sid);
            }
        }
    }

    return cache;
}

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

StationLabelItem::LeaderLineGeom StationLabelItem::computeLeaderLine(const QPointF& push) const {
    LeaderLineGeom geom;
    if (!leaderLineEnabled_ || !parentStation_) {
        return geom;
    }
    const bool effAdaptive = isEffectiveAdaptiveLod();
    const QPointF anchorLocal =
        effAdaptive ? QPointF(-pos().x() * currentZoom_, -pos().y() * currentZoom_) : -pos();
    const QRectF box = effAdaptive ? textBounds_.translated(push) : textBounds_;
    const QPointF nearest(std::clamp(anchorLocal.x(), box.left(), box.right()),
                          std::clamp(anchorLocal.y(), box.top(), box.bottom()));
    const QPointF vec = nearest - anchorLocal;
    const double dist = std::hypot(vec.x(), vec.y());
    const double threshold = effAdaptive ? 22.0 : 26.0;
    const double dotRadius =
        effAdaptive ? parentStation_->dampedScreenRadius(currentZoom_) : parentStation_->radius();
    if (dist <= threshold || dist <= dotRadius + 2.5) {
        return geom;
    }
    const QPointF dir = vec / dist;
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
    const bool effAdaptive = isEffectiveAdaptiveLod();
    double w = cachedMainTextRect_.width() + 8.0;
    double h = cachedMainHeight_ + 4.0;
    if (!subtitle_.isEmpty()) {
        w = std::max(w, cachedSubTextRect_.width() + 8.0);
        h += cachedSubHeight_ + 1.0;
    }
    textBounds_ = QRectF(-3.0, -3.0, w + 2.0, h + 2.0);

    QPointF push(0.0, 0.0);
    if (effAdaptive && parentStation_) {
        push = computeAdaptiveLabelScreenPush(
            pos(), currentZoom_, parentStation_->dampedScreenRadius(currentZoom_));
    }
    QRectF total = effAdaptive ? textBounds_.translated(push) : textBounds_;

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
    painter->setRenderHint(QPainter::TextAntialiasing, true);
    ensureMetricsCache();

    const bool effAdaptive = isEffectiveAdaptiveLod();
    QPointF push(0.0, 0.0);
    if (effAdaptive && parentStation_) {
        push = computeAdaptiveLabelScreenPush(
            pos(), currentZoom_, parentStation_->dampedScreenRadius(currentZoom_));
    }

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
                                        const RenderFilterCache* filterCache) {
    const core::Station* st = doc.railwayNetwork.getStation(stationId_);
    auto layIt = layout.stationLayouts.find(stationId_);
    if (!st || layIt == layout.stationLayouts.end()) {
        setVisible(false);
        return;
    }

    const core::StationLayout& sl = layIt->second;
    level_ = st->level;
    isSignalBox_ = st->isSignalBox();
    hasInterlockingRules_ = st->hasInterlockingRules();
    locked_ = sl.locked;
    adaptiveLod_ = options.adaptiveLod;
    lodConfig_ = options.lodConfig;
    lodConfig_.normalize();
    setFlag(ItemIsMovable, !locked_);
    radius_ = isSignalBox_
                  ? 4.6
                  : (options.scaleStationByLevel ? (5.8 + static_cast<double>(level_) * 0.42) : 7.0);

    if (isSignalBox_) {
        visualTier_ = StationVisualTier::T4_SignalBox;
    } else {
        int lineRefs = 0;
        if (filterCache) {
            auto it = filterCache->stationLines.find(stationId_);
            if (it != filterCache->stationLines.end()) {
                lineRefs = static_cast<int>(it->second.size());
            }
        } else {
            for (const auto& [_, ln] : doc.railwayNetwork.lines()) {
                if (std::find(ln.stationIds.begin(), ln.stationIds.end(), stationId_) !=
                    ln.stationIds.end()) {
                    ++lineRefs;
                    if (lineRefs >= 2) break;
                }
            }
        }
        std::vector<core::StationID> uniqueNbs;
        for (const auto* s : doc.railwayNetwork.getConnectedSections(stationId_)) {
            if (!s) continue;
            const auto& nb = (s->startStationId == stationId_) ? s->endStationId : s->startStationId;
            if (nb != stationId_ &&
                std::find(uniqueNbs.begin(), uniqueNbs.end(), nb) == uniqueNbs.end()) {
                uniqueNbs.push_back(nb);
            }
        }
        if (level_ >= lodConfig_.overviewMinLevel ||
            (lodConfig_.autoPromoteJunctions && lineRefs >= 2)) {
            visualTier_ = StationVisualTier::T1_Hub;
        } else if (level_ >= lodConfig_.midMinLevel ||
                   (lodConfig_.autoPromoteJunctions && uniqueNbs.size() >= 3)) {
            visualTier_ = StationVisualTier::T2_Backbone;
        } else {
            visualTier_ = StationVisualTier::T3_Regular;
        }
    }

    highlighted_ = false;
    if (options.highlightedLineId) {
        if (filterCache) {
            auto it = filterCache->stationLines.find(stationId_);
            if (it != filterCache->stationLines.end()) {
                highlighted_ =
                    std::find(it->second.begin(), it->second.end(), *options.highlightedLineId) !=
                    it->second.end();
            }
        } else if (const core::Line* line = doc.railwayNetwork.getLine(*options.highlightedLineId)) {
            highlighted_ =
                std::find(line->stationIds.begin(), line->stationIds.end(), stationId_) !=
                line->stationIds.end();
        }
    }

    updatingFromModel_ = true;
    prepareGeometryChange();
    const bool lineFilteredOut =
        filterCache
            ? (filterCache->hiddenStations.count(stationId_) > 0)
            : isStationHiddenByLineFilter(doc.railwayNetwork, stationId_, options.hiddenLines);
    const bool hiddenBySignalBoxToggle = isSignalBox_ && !options.showSignalBoxes;
    const bool itemVisible = sl.visible && !lineFilteredOut && !hiddenBySignalBoxToggle;
    const bool labelAllowed = isSignalBox_ ? options.showSignalBoxNames : options.showStationNames;
    setVisible(itemVisible);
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
    labelItem_->setSignalBoxStyle(isSignalBox_);
    labelItem_->setVisualTier(visualTier_);
    labelItem_->setMidMaxZoom(lodConfig_.midMaxZoom);
    labelItem_->setAdaptiveLod(adaptiveLod_);
    labelItem_->setLeaderLineEnabled(options.showLabelLeaderLines);
    labelItem_->setLabels(displayTitle, displaySub);

    QPointF labelPos(sl.labelOffset.x, sl.labelOffset.y);
    if (isSignalBox_ && options.abbreviateSignalBoxNames && sl.labelOffset.x < 0.0) {
        const QFontMetricsF fmTitle(signalBoxTitleFont());
        double fullW = fmTitle.boundingRect(QStringLiteral("[信] %1").arg(baseName)).width();
        if (!st->shortName.empty()) {
            const QFontMetricsF fmSub(signalBoxSubtitleFont());
            fullW = std::max(
                fullW,
                fmSub.boundingRect(QtSessionBridge::toQString(st->shortName)).width());
        }
        const double shortW = fmTitle.boundingRect(QStringLiteral("[信]")).width();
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
    if (!itemVisible || !labelAllowed) {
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
            return computeDampedScreenSize(radius_, zoom, 3.2, std::max(radius_, 6.0));
    }
    return radius_;
}

void StationGraphicsItem::ensureAdaptiveBoundsForViewZoom() {
    double needed = 0.0;
    if (adaptiveLod_ && scene_) {
        const double z = std::max(0.015, scene_->activeViewZoom());
        if (isAdaptiveZoomActive(adaptiveLod_, z)) {
            const double screenPad =
                dampedScreenRadius(z) +
                ((isSignalBox_ || hasInterlockingRules_ || locked_ || keyObject_) ? 13.0 : 8.5);
            needed = screenPad / z;
        }
    }
    if (needed > adaptiveBoundPad_ * 1.02 || (needed < adaptiveBoundPad_ * 0.6 && adaptiveBoundPad_ > 0.0)) {
        prepareGeometryChange();
        adaptiveBoundPad_ = needed;
    }
}

void StationGraphicsItem::setHoverHighlight(bool hover) {
    if (hoverHighlight_ != hover) {
        hoverHighlight_ = hover;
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

QRectF StationGraphicsItem::boundingRect() const {
    const double basePad = (isSignalBox_ || hasInterlockingRules_ || locked_ || keyObject_)
                               ? (radius_ + 13.0)
                               : (radius_ + 8.5);
    const double pad = std::max(basePad, adaptiveBoundPad_);
    return QRectF(-pad, -pad, pad * 2.0, pad * 2.0);
}

QPainterPath StationGraphicsItem::shape() const {
    QPainterPath p;
    const double hitR = std::max(radius_ + 5.0, 12.0);
    p.addEllipse(QPointF(0.0, 0.0), hitR, hitR);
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
    if (useAdaptive && !important) {
        if (visualTier_ == StationVisualTier::T3_Regular && z < lodConfig_.overviewMaxZoom) {
            return;
        }
        if (visualTier_ == StationVisualTier::T4_SignalBox &&
            z < std::min(lodConfig_.midMaxZoom, lodConfig_.signalBoxMinZoom)) {
            return;
        }
    }

    painter->setRenderHint(QPainter::Antialiasing, true);

    const double drawR = useAdaptive ? dampedScreenRadius(z) : radius_;
    const double drawScale = useAdaptive ? (1.0 / z) : 1.0;

    painter->save();
    if (useAdaptive) {
        painter->scale(drawScale, drawScale);
    }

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
            QColor halo = isSelected()
                              ? QColor(37, 99, 235, 85)
                              : (hoverHighlight_
                                     ? QColor(16, 185, 129, 70)
                                     : (mouseHovered_ ? QColor(56, 189, 248, 65)
                                                      : QColor(245, 158, 11, 65)));
            painter->setPen(Qt::NoPen);
            painter->setBrush(halo);
            const double haloExpand = isSelected() ? 5.6 : 4.2;
            painter->drawEllipse(QPointF(0, 0), drawR + haloExpand, drawR + haloExpand);
        }

        const QColor borderColor = isSelected()
                                       ? QColor("#2563EB")
                                       : (mouseHovered_ ? QColor("#0284C7") : QColor("#1F2937"));
        QPen borderPen(borderColor,
                       isSelected() ? (visualTier_ == StationVisualTier::T1_Hub ? 2.5 : 2.2)
                                    : (visualTier_ == StationVisualTier::T1_Hub ? 2.1 : 1.8));
        painter->setPen(borderPen);
        painter->setBrush(QColor("#FFFFFF"));
        painter->drawEllipse(QPointF(0, 0), drawR, drawR);

        // 枢纽站（T1）在中等及以上视图绘制精致内环以示换乘/重要等级
        if (visualTier_ == StationVisualTier::T1_Hub && drawR >= 4.2) {
            painter->setPen(QPen(
                isSelected() ? QColor("#2563EB")
                             : (mouseHovered_ ? QColor("#0284C7") : QColor("#64748B")),
                1.2));
            painter->setBrush(Qt::NoBrush);
            painter->drawEllipse(QPointF(0, 0), std::max(2.0, drawR - 2.8),
                                 std::max(2.0, drawR - 2.8));
        }
    }

    if (hasInterlockingRules_ && (!useAdaptive || z >= lodConfig_.midMaxZoom || important)) {
        const double offset = (isSignalBox_ ? drawR * 0.92 : drawR * 0.78);
        const double badgeR = isSignalBox_ ? 2.8 : 3.6;
        const QPointF badgeCenter(offset, -offset);
        painter->setPen(QPen(QColor("#FFFFFF"), 1.1));
        painter->setBrush(QColor("#F59E0B"));
        painter->drawEllipse(badgeCenter, badgeR, badgeR);
        painter->setPen(QPen(QColor("#78350F"), 1.1, Qt::SolidLine, Qt::RoundCap));
        const double tick = badgeR * 0.42;
        painter->drawLine(QPointF(badgeCenter.x() - tick, badgeCenter.y() - tick),
                          QPointF(badgeCenter.x() + tick, badgeCenter.y() + tick));
    }

    if (keyObject_) {
        QPen keyPen(QColor("#D97706"), 2.2, Qt::SolidLine);
        painter->setPen(keyPen);
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(QPointF(0.0, 0.0), drawR + 4.8, drawR + 4.8);
    }

    if (locked_ && (!useAdaptive || z >= lodConfig_.midMaxZoom || important)) {
        const double offset = (isSignalBox_ ? drawR * 0.92 : drawR * 0.78);
        const QPointF lockCenter(offset, offset);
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

QVariant StationGraphicsItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == ItemPositionChange && !updatingFromModel_ && scene_) {
        return scene_->constrainStationDragPosition(stationId_, value.toPointF());
    }
    if (change == ItemPositionHasChanged && !updatingFromModel_ && scene_) {
        scene_->onStationPreviewMoved(stationId_);
    }
    if (change == ItemSelectedHasChanged) {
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

// ============================================================================
// SectionGraphicsItem
// ============================================================================

SectionGraphicsItem::SectionGraphicsItem(core::SectionID sectionId, NetworkScene* scene)
    : sectionId_(std::move(sectionId)), scene_(scene) {
    setFlag(ItemIsSelectable, true);
    setAcceptHoverEvents(true);
    setZValue(2.0);
}

void SectionGraphicsItem::syncFromModel(
    const core::ProjectDocument& doc,
    const core::NetworkLayout& layout,
    const RenderOptions& options,
    const QPointF& startPos,
    const QPointF& endPos,
    const std::vector<core::Offset2D>* overrideControlPoints,
    const std::vector<core::Point2D>* overrideWaypoints,
    const RenderFilterCache* filterCache) {
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId_);
    auto layIt = layout.sectionLayouts.find(sectionId_);
    if (!sec || layIt == layout.sectionLayouts.end()) {
        setVisible(false);
        return;
    }

    const core::SectionLayout& scl = layIt->second;
    const bool netHidden = options.hiddenNets.count(sec->sectionNetId) > 0;
    const bool lineHidden =
        filterCache
            ? (filterCache->hiddenSections.count(sectionId_) > 0)
            : isSectionHiddenByLineFilter(doc.railwayNetwork, sectionId_, options.hiddenLines);
    const auto stAIt = layout.stationLayouts.find(sec->startStationId);
    const auto stBIt = layout.stationLayouts.find(sec->endStationId);
    const bool endpointsVisible = (stAIt == layout.stationLayouts.end() || stAIt->second.visible) &&
                                  (stBIt == layout.stationLayouts.end() || stBIt->second.visible);

    if (!scl.visible || netHidden || lineHidden || !endpointsVisible) {
        setVisible(false);
        return;
    }

    setVisible(true);
    direction_ = sec->direction;

    highlighted_ = false;
    dimmed_ = false;
    lineWidth_ = 4.5;
    color_ = QColor(QtSessionBridge::toQString(scl.color));
    if (!color_.isValid()) color_ = QColor("#E60033");

    if (options.coloringMode == RenderOptions::ColoringMode::BySectionNet) {
        color_ = deterministicNetColor(sec->sectionNetId);
    } else if (options.coloringMode == RenderOptions::ColoringMode::ByLine) {
        auto tryApplyLineStyle = [&](const core::LineID& lineId) -> bool {
            auto llIt = layout.lineLayouts.find(lineId);
            if (llIt != layout.lineLayouts.end() && llIt->second.visible) {
                const QColor c(QtSessionBridge::toQString(
                    doc.getEffectiveLineColor(layout, lineId)));
                if (c.isValid()) {
                    color_ = c;
                    lineWidth_ = std::max(4.4, llIt->second.width * 1.5);
                    return true;
                }
            }
            return false;
        };

        if (filterCache) {
            bool applied = false;
            auto primIt = filterCache->primaryLineBySection.find(sectionId_);
            if (primIt != filterCache->primaryLineBySection.end()) {
                applied = tryApplyLineStyle(primIt->second);
            }
            if (!applied) {
                auto slIt = filterCache->sectionLines.find(sectionId_);
                if (slIt != filterCache->sectionLines.end()) {
                    for (const auto& lineId : slIt->second) {
                        if (options.hiddenLines.count(lineId) > 0) continue;
                        if (tryApplyLineStyle(lineId)) {
                            break;
                        }
                    }
                }
            }
        } else {
            for (const auto& [lineId, line] : doc.railwayNetwork.lines()) {
                if (options.hiddenLines.count(lineId) > 0) continue;
                if (line.containsSection(sectionId_)) {
                    if (tryApplyLineStyle(lineId)) {
                        break;
                    }
                }
            }
        }
    }

    if (options.highlightedLineId) {
        if (filterCache) {
            if (doc.railwayNetwork.getLine(*options.highlightedLineId) != nullptr) {
                auto slIt = filterCache->sectionLines.find(sectionId_);
                const bool inLine =
                    slIt != filterCache->sectionLines.end() &&
                    std::find(slIt->second.begin(), slIt->second.end(),
                              *options.highlightedLineId) != slIt->second.end();
                if (inLine) {
                    highlighted_ = true;
                } else {
                    dimmed_ = true;
                }
            }
        } else if (const core::Line* hlLine = doc.railwayNetwork.getLine(*options.highlightedLineId)) {
            if (hlLine->containsSection(sectionId_)) {
                highlighted_ = true;
            } else {
                dimmed_ = true;
            }
        }
    }
    if (options.highlightedNetId) {
        if (sec->sectionNetId == *options.highlightedNetId) {
            highlighted_ = true;
        } else {
            dimmed_ = true;
        }
    }

    const QPointF nrm = unitNormal(startPos, endPos);
    const QPointF offVec = nrm * scl.parallelOffset;
    const QPointF p0 = startPos + offVec;
    const QPointF p1 = endPos + offVec;

    const auto& cps = overrideControlPoints ? *overrideControlPoints : scl.controlPoints;
    const auto& wps = overrideWaypoints ? *overrideWaypoints : scl.waypoints;
    adaptiveLod_ = options.adaptiveLod;
    lodConfig_ = options.lodConfig;
    lodConfig_.normalize();
    startPos_ = startPos;
    endPos_ = endPos;
    parallelOffset_ = scl.parallelOffset;
    hasWaypoints_ = !wps.empty();
    hasControlPoints_ = !cps.empty() || hasWaypoints_;

    prepareGeometryChange();
    if (hasWaypoints_) {
        std::vector<QPointF> centerPts;
        centerPts.reserve(wps.size() + 2);
        centerPts.push_back(startPos);
        for (const auto& wp : wps) {
            centerPts.emplace_back(wp.x, wp.y);
        }
        centerPts.push_back(endPos);
        centerPath_ = buildSmoothPolylinePath(centerPts, 18.0);
        path_ = buildSmoothPolylinePath(buildOffsetPolyline(centerPts, scl.parallelOffset), 18.0);
    } else {
        auto buildCurve = [&](const QPointF& a, const QPointF& b) {
            QPainterPath out;
            out.moveTo(a);
            if (cps.empty()) {
                out.lineTo(b);
            } else if (cps.size() == 1) {
                const QPointF mid((a.x() + b.x()) * 0.5, (a.y() + b.y()) * 0.5);
                const QPointF ctrl(mid.x() + cps[0].x, mid.y() + cps[0].y);
                out.quadTo(ctrl, b);
            } else {
                const QPointF c1(a.x() + cps[0].x, a.y() + cps[0].y);
                const QPointF c2(b.x() + cps[1].x, b.y() + cps[1].y);
                out.cubicTo(c1, c2, b);
            }
            return out;
        };
        path_ = buildCurve(p0, p1);
        centerPath_ = buildCurve(startPos, endPos);
    }

    arrows_.clear();
    centerArrows_.clear();
    if (direction_ != core::SectionDirection::Bidirectional && path_.length() > 24.0) {
        std::vector<double> percents{0.5};
        if (path_.length() > 260.0) {
            percents = {0.28, 0.5, 0.72};
        }
        for (double t : percents) {
            const double baseAngle = -path_.angleAtPercent(t);
            const double angle = (direction_ == core::SectionDirection::ForwardOnly)
                                     ? baseAngle
                                     : (baseAngle + 180.0);
            arrows_.push_back(ArrowMarker{path_.pointAtPercent(t), angle});
            const double cBase = -centerPath_.angleAtPercent(t);
            const double cAngle = (direction_ == core::SectionDirection::ForwardOnly)
                                      ? cBase
                                      : (cBase + 180.0);
            centerArrows_.push_back(ArrowMarker{centerPath_.pointAtPercent(t), cAngle});
        }
    }

    QPainterPathStroker stroker;
    stroker.setWidth(10.0);
    hitShape_ = stroker.createStroke(path_);
    baseBounds_ = hitShape_.boundingRect().united(centerPath_.boundingRect());
    ensureAdaptiveBoundsForViewZoom();
    update();
}

void SectionGraphicsItem::ensureAdaptiveBoundsForViewZoom() {
    double needed = 0.0;
    if (adaptiveLod_ && scene_) {
        const double z = std::max(0.015, scene_->activeViewZoom());
        if (isAdaptiveZoomActive(adaptiveLod_, z)) {
            const double screenPad =
                14.0 + (std::abs(parallelOffset_) > 0.1 ? (std::abs(parallelOffset_) + 8.0) : 0.0);
            needed = screenPad / z;
        }
    }
    if (needed > adaptiveExtraPad_ * 1.02 || (needed < adaptiveExtraPad_ * 0.6 && adaptiveExtraPad_ > 0.0)) {
        prepareGeometryChange();
        adaptiveExtraPad_ = needed;
    }
}

QRectF SectionGraphicsItem::boundingRect() const {
    const double pad = std::max(14.0, lineWidth_ + 9.0) + adaptiveExtraPad_;
    return baseBounds_.adjusted(-pad, -pad, pad, pad);
}

QPainterPath SectionGraphicsItem::shape() const {
    return hitShape_;
}

void SectionGraphicsItem::paint(QPainter* painter,
                                const QStyleOptionGraphicsItem* option,
                                QWidget* widget) {
    (void)widget;
    painter->setRenderHint(QPainter::Antialiasing, true);

    const double z = std::max(0.015, option
                                         ? static_cast<double>(option->levelOfDetailFromTransform(
                                               painter->worldTransform()))
                                         : 1.0);
    const bool useAdaptive = isAdaptiveZoomActive(adaptiveLod_, z);
    const double baseW = highlighted_ ? (lineWidth_ + 1.2) : lineWidth_;
    const double drawW =
        useAdaptive ? computeDampedScreenSize(baseW, z, 1.8, std::max(baseW, 6.5)) : baseW;

    QColor drawColor = color_;
    if (dimmed_ && !isSelected() && !mouseHovered_) {
        drawColor.setAlpha(45);
    }

    const QPainterPath* activePath = &path_;
    QPointF midOffsetShift(0.0, 0.0);
    if (useAdaptive && std::abs(parallelOffset_) > 0.1) {
        if (z < lodConfig_.overviewMaxZoom) {
            // 极小俯瞰态：平行复线收敛为中心干线骨架，避免短区间交叉粘连
            activePath = &centerPath_;
        } else if (z < lodConfig_.midMaxZoom && !hasControlPoints_) {
            // 中景态：平行间距与线宽同步阻尼缩放，并保证最小可见间隙
            const double dScreen = std::max(
                computeDampedScreenSize(std::abs(parallelOffset_), z, 2.0, std::abs(parallelOffset_)),
                drawW * 0.65 + 0.8);
            const double sign = (parallelOffset_ >= 0.0) ? 1.0 : -1.0;
            midOffsetShift = unitNormal(startPos_, endPos_) * (sign * dScreen / z);
            activePath = &centerPath_;
        }
    }

    painter->save();
    if (!midOffsetShift.isNull()) {
        painter->translate(midOffsetShift);
    }

    if (isSelected() || mouseHovered_ || highlighted_) {
        QColor halo;
        double haloExtra = 4.5;
        if (isSelected()) {
            halo = QColor("#2563EB");
            halo.setAlpha(mouseHovered_ ? 140 : 115);
            haloExtra = mouseHovered_ ? 6.0 : 5.2;
        } else if (mouseHovered_) {
            halo = QColor("#38BDF8");
            halo.setAlpha(85);
            haloExtra = 3.4;
        } else {
            halo = QColor("#F59E0B");
            halo.setAlpha(90);
            haloExtra = 4.5;
        }
        QPen haloPen(halo, drawW + haloExtra, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        if (useAdaptive) haloPen.setCosmetic(true);
        painter->setPen(haloPen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(*activePath);
    }

    QPen linePen(drawColor, drawW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    if (useAdaptive) linePen.setCosmetic(true);
    painter->setPen(linePen);
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(*activePath);
    painter->restore();

    // 单向区间在中景及以上视图（或原比例预览）绘制灰色方向箭头
    if (!arrows_.empty() && (!useAdaptive || z >= LodThresholds::kArrowMinZoom || isSelected())) {
        QPolygonF arrow;
        arrow << QPointF(5.2, 0.0) << QPointF(-3.6, -3.2) << QPointF(-1.7, 0.0)
              << QPointF(-3.6, 3.2);

        QColor arrowFill("#6B7280");
        QColor arrowEdge("#FFFFFF");
        if (dimmed_ && !isSelected()) {
            arrowFill.setAlpha(80);
            arrowEdge.setAlpha(80);
        }

        const bool convergedCenter =
            (activePath == &centerPath_ && midOffsetShift.isNull() && !centerArrows_.empty());
        const auto& activeArrows = convergedCenter ? centerArrows_ : arrows_;
        const double arrowScale =
            useAdaptive ? std::clamp(drawW / std::max(1.0, baseW), 0.72, 1.05) / z : 1.0;
        for (const auto& marker : activeArrows) {
            painter->save();
            const QPointF arrowPos =
                midOffsetShift.isNull()
                    ? marker.pos
                    : (marker.pos - unitNormal(startPos_, endPos_) * parallelOffset_ + midOffsetShift);
            painter->translate(arrowPos);
            if (useAdaptive) {
                painter->scale(arrowScale, arrowScale);
            }
            painter->rotate(marker.angleDeg);
            painter->setPen(QPen(arrowEdge, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->setBrush(arrowFill);
            painter->drawPolygon(arrow);
            painter->restore();
        }
    }
}

QVariant SectionGraphicsItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == ItemSelectedHasChanged) {
        ensureAdaptiveBoundsForViewZoom();
    }
    return QGraphicsItem::itemChange(change, value);
}

void SectionGraphicsItem::hoverEnterEvent(QGraphicsSceneHoverEvent* event) {
    QGraphicsItem::hoverEnterEvent(event);
    if (!mouseHovered_) {
        mouseHovered_ = true;
        ensureAdaptiveBoundsForViewZoom();
        update();
    }
}

void SectionGraphicsItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event) {
    QGraphicsItem::hoverLeaveEvent(event);
    if (mouseHovered_) {
        mouseHovered_ = false;
        ensureAdaptiveBoundsForViewZoom();
        update();
    }
}

std::vector<QPointF> buildOffsetPolyline(const std::vector<QPointF>& centerPts,
                                         double parallelOffset) {
    std::vector<QPointF> clean;
    clean.reserve(centerPts.size());
    for (const QPointF& pt : centerPts) {
        if (clean.empty() ||
            std::hypot(pt.x() - clean.back().x(), pt.y() - clean.back().y()) > 1e-4) {
            clean.push_back(pt);
        }
    }
    if (clean.size() < 2 || std::abs(parallelOffset) < 1e-6) {
        return clean;
    }

    const std::size_t nSeg = clean.size() - 1;
    std::vector<QPointF> segNormals(nSeg, QPointF(0.0, -1.0));
    for (std::size_t i = 0; i < nSeg; ++i) {
        segNormals[i] = unitNormal(clean[i], clean[i + 1]);
    }

    std::vector<QPointF> out;
    out.reserve(clean.size());
    out.push_back(clean.front() + segNormals.front() * parallelOffset);
    for (std::size_t i = 1; i + 1 < clean.size(); ++i) {
        const QPointF& nPrev = segNormals[i - 1];
        const QPointF& nNext = segNormals[i];
        const QPointF sum = nPrev + nNext;
        const double sumLen = std::hypot(sum.x(), sum.y());
        if (sumLen < 1e-4) {
            out.push_back(clean[i] + nNext * parallelOffset);
            continue;
        }
        const QPointF bisector(sum.x() / sumLen, sum.y() / sumLen);
        const double proj = bisector.x() * nNext.x() + bisector.y() * nNext.y();
        const double scale = parallelOffset / std::max(0.45, proj);
        out.push_back(clean[i] + bisector * scale);
    }
    out.push_back(clean.back() + segNormals.back() * parallelOffset);
    return out;
}

QPainterPath buildSmoothPolylinePath(const std::vector<QPointF>& pts, double cornerRadius) {
    QPainterPath out;
    if (pts.empty()) {
        return out;
    }
    if (pts.size() == 1) {
        out.moveTo(pts.front());
        out.lineTo(pts.front());
        return out;
    }
    out.moveTo(pts.front());
    if (pts.size() == 2) {
        out.lineTo(pts[1]);
        return out;
    }

    const double radius = std::max(0.0, cornerRadius);
    for (std::size_t i = 1; i + 1 < pts.size(); ++i) {
        const QPointF& prev = pts[i - 1];
        const QPointF& curr = pts[i];
        const QPointF& next = pts[i + 1];
        const QPointF vIn = curr - prev;
        const QPointF vOut = next - curr;
        const double lenIn = std::hypot(vIn.x(), vIn.y());
        const double lenOut = std::hypot(vOut.x(), vOut.y());
        const double d = std::min({radius, lenIn * 0.42, lenOut * 0.42});
        if (d < 0.5 || lenIn < 1e-4 || lenOut < 1e-4) {
            out.lineTo(curr);
            continue;
        }
        const QPointF uIn(vIn.x() / lenIn, vIn.y() / lenIn);
        const QPointF uOut(vOut.x() / lenOut, vOut.y() / lenOut);
        const double cross = std::abs(uIn.x() * uOut.y() - uIn.y() * uOut.x());
        if (cross < 1e-3) {
            out.lineTo(curr);
            continue;
        }
        const QPointF entry = curr - uIn * d;
        const QPointF exit = curr + uOut * d;
        out.lineTo(entry);
        out.quadTo(curr, exit);
    }
    out.lineTo(pts.back());
    return out;
}

// ============================================================================
// ControlPointHandleItem
// ============================================================================

ControlPointHandleItem::ControlPointHandleItem(core::SectionID sectionId,
                                               std::size_t cpIndex,
                                               NetworkScene* scene,
                                               HandleKind kind)
    : QGraphicsEllipseItem(kind == HandleKind::Waypoint ? -5.0 : -5.5,
                           kind == HandleKind::Waypoint ? -5.0 : -5.5,
                           kind == HandleKind::Waypoint ? 10.0 : 11.0,
                           kind == HandleKind::Waypoint ? 10.0 : 11.0),
      sectionId_(std::move(sectionId)),
      cpIndex_(cpIndex),
      scene_(scene),
      kind_(kind) {
    setFlag(ItemIsMovable, true);
    setFlag(ItemSendsGeometryChanges, true);
    if (kind_ == HandleKind::Waypoint) {
        setPen(QPen(QColor("#0D9488"), 1.8));
        setBrush(QBrush(QColor("#F0FDFA")));
        setToolTip(QStringLiteral("路径点：拖动调整区间走势，右键可删除"));
        setZValue(21.0);
    } else {
        setPen(QPen(QColor("#2563EB"), 1.6));
        setBrush(QBrush(QColor("#EFF6FF")));
        setToolTip(QStringLiteral("贝塞尔控制点：拖动调整弯曲度"));
        setZValue(20.0);
    }
}

QVariant ControlPointHandleItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == ItemPositionHasChanged && !updatingFromModel_ && scene_) {
        if (kind_ == HandleKind::Waypoint) {
            scene_->onWaypointPreviewMoved(sectionId_, cpIndex_, value.toPointF());
        } else {
            scene_->onControlPointPreviewMoved(sectionId_, cpIndex_, value.toPointF());
        }
    }
    return QGraphicsEllipseItem::itemChange(change, value);
}

void ControlPointHandleItem::mousePressEvent(QGraphicsSceneMouseEvent* event) {
    dragStartPos_ = pos();
    QGraphicsEllipseItem::mousePressEvent(event);
}

void ControlPointHandleItem::mouseReleaseEvent(QGraphicsSceneMouseEvent* event) {
    QGraphicsEllipseItem::mouseReleaseEvent(event);
    if (!updatingFromModel_ && scene_ && pos() != dragStartPos_) {
        if (kind_ == HandleKind::Waypoint) {
            scene_->commitWaypointMove(sectionId_, cpIndex_, pos());
        } else {
            scene_->commitControlPointMove(sectionId_, cpIndex_, pos());
        }
    }
}

void ControlPointHandleItem::contextMenuEvent(QGraphicsSceneContextMenuEvent* event) {
    if (kind_ != HandleKind::Waypoint || !scene_) {
        QGraphicsEllipseItem::contextMenuEvent(event);
        return;
    }
    QMenu menu;
    menu.addAction(QStringLiteral("删除此路径点"),
                   [this]() { scene_->removeSectionWaypoint(sectionId_, cpIndex_); });
    menu.addAction(QStringLiteral("清空全部路径点"),
                   [this]() { scene_->resetSectionCurve(sectionId_); });
    menu.exec(event->screenPos());
    event->accept();
}

// ============================================================================
// LineBadgeGraphicsItem
// ============================================================================

LineBadgeGraphicsItem::LineBadgeGraphicsItem(core::LineID lineId, QGraphicsItem* parent)
    : QGraphicsItem(parent), lineId_(std::move(lineId)) {
    setAcceptedMouseButtons(Qt::NoButton);
    setZValue(28.0);
}

void LineBadgeGraphicsItem::syncBadge(const QString& name,
                                      const QColor& lineColor,
                                      const QPointF& anchorPos,
                                      const QPointF& unitNormal,
                                      bool highlighted,
                                      bool dimmed,
                                      bool adaptiveLod,
                                      const QString& parentLineName) {
    text_ = name;
    parentLineName_ = parentLineName.trimmed();
    borderColor_ = lineColor.isValid() ? lineColor : QColor("#E60033");
    anchorPos_ = anchorPos;
    unitNormal_ = unitNormal;
    highlighted_ = highlighted;
    dimmed_ = dimmed;
    adaptiveLod_ = adaptiveLod;
    syncEffectiveAdaptiveState();
    updateGeometry();
    update();
}

void LineBadgeGraphicsItem::setCurrentZoom(double zoom) {
    const double clamped = std::max(0.005, zoom);
    if (std::abs(currentZoom_ - clamped) < 1e-4) return;
    currentZoom_ = clamped;
    syncEffectiveAdaptiveState();
}

bool LineBadgeGraphicsItem::isEffectiveAdaptiveLod() const {
    return isAdaptiveZoomActive(adaptiveLod_, currentZoom_);
}

void LineBadgeGraphicsItem::syncEffectiveAdaptiveState() {
    const bool eff = isEffectiveAdaptiveLod();
    if (flags().testFlag(ItemIgnoresTransformations) != eff) {
        prepareGeometryChange();
        setFlag(ItemIgnoresTransformations, eff);
    }
}

void LineBadgeGraphicsItem::updateGeometry() {
    prepareGeometryChange();
    if (isBranchBadge()) {
        QFont fParent;
        fParent.setPointSizeF(7.2);
        QFont fChild;
        fChild.setPointSizeF(8.0);
        fChild.setWeight(QFont::DemiBold);
        const QFontMetricsF fmParent(fParent);
        const QFontMetricsF fmChild(fChild);
        const QString sep = QStringLiteral(" · ");
        const qreal textW = fmParent.horizontalAdvance(parentLineName_) +
                            fmParent.horizontalAdvance(sep) + fmChild.horizontalAdvance(text_);
        const qreal padX = 6.5;
        const qreal padY = 2.2;
        const qreal dotGap = 6.0;
        const qreal w = std::max<qreal>(30.0, textW) + padX * 2.0 + dotGap;
        const qreal h = std::max(fmChild.height(), fmParent.height()) + padY * 2.0;
        badgeRect_ = QRectF(-w * 0.5, -h * 0.5, w, h);
        return;
    }

    QFont font;
    font.setPointSizeF(9.5);
    font.setWeight(QFont::Bold);
    const QFontMetricsF fm(font);
    const qreal padX = 9.0;
    const qreal padY = 4.0;
    const qreal textW = std::max<qreal>(22.0, fm.horizontalAdvance(text_));
    const qreal w = textW + padX * 2.0 + 4.0;
    const qreal h = fm.height() + padY * 2.0;
    badgeRect_ = QRectF(-w * 0.5, -h * 0.5, w, h);
}

QRectF LineBadgeGraphicsItem::boundingRect() const {
    return badgeRect_.adjusted(-4.0, -4.0, 4.0, 4.0);
}

void LineBadgeGraphicsItem::paint(QPainter* painter,
                                  const QStyleOptionGraphicsItem*,
                                  QWidget*) {
    if (text_.isEmpty()) return;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::TextAntialiasing, true);

    if (dimmed_) {
        painter->setOpacity(0.28);
    }

    const QRectF& localBox = badgeRect_;

    if (isBranchBadge()) {
        // 支线次级路旁标牌：更紧凑圆角方框 + 虚线边缘线色 + 左侧小圆点 + 主线名前缀标识
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(15, 23, 42, 16));
        painter->drawRoundedRect(localBox.translated(0.6, 0.9), 4.0, 4.0);

        painter->setBrush(QColor("#FFFFFF"));
        painter->drawRoundedRect(localBox, 4.0, 4.0);
        painter->setBrush(QColor(borderColor_.red(), borderColor_.green(), borderColor_.blue(), 16));
        QPen dashPen(borderColor_, highlighted_ ? 2.0 : 1.5, Qt::CustomDashLine, Qt::RoundCap,
                     Qt::RoundJoin);
        dashPen.setDashPattern({3.6, 2.0});
        painter->setPen(dashPen);
        painter->drawRoundedRect(localBox, 4.0, 4.0);

        const QPointF dotCenter(localBox.left() + 6.5, localBox.center().y());
        painter->setPen(Qt::NoPen);
        painter->setBrush(borderColor_);
        painter->drawEllipse(dotCenter, 2.2, 2.2);

        QFont fParent;
        fParent.setPointSizeF(7.2);
        QFont fChild;
        fChild.setPointSizeF(8.0);
        fChild.setWeight(QFont::DemiBold);
        const QFontMetricsF fmParent(fParent);
        const QFontMetricsF fmChild(fChild);
        const QString sep = QStringLiteral(" · ");
        const qreal wParent = fmParent.horizontalAdvance(parentLineName_);
        const qreal wSep = fmParent.horizontalAdvance(sep);
        const qreal wChild = fmChild.horizontalAdvance(text_);
        const qreal totalW = wParent + wSep + wChild;

        const QRectF textBox = localBox.adjusted(9.5, 0.0, -3.5, 0.0);
        const qreal startX = textBox.left() + std::max<qreal>(0.0, (textBox.width() - totalW) * 0.5);
        const qreal baseY = textBox.center().y() + (fmChild.ascent() - fmChild.descent()) * 0.5;

        painter->setFont(fParent);
        painter->setPen(QColor("#64748B"));
        painter->drawText(QPointF(startX, baseY), parentLineName_);
        painter->setPen(QColor("#94A3B8"));
        painter->drawText(QPointF(startX + wParent, baseY), sep);

        painter->setFont(fChild);
        painter->setPen(QColor("#0F172A"));
        painter->drawText(QPointF(startX + wParent + wSep, baseY), text_);

        painter->restore();
        return;
    }

    // 主线标志牌：轻量柔和阴影 + 纯白圆角方框 + 边缘实线标志色描边 + 左侧粗色条
    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor(15, 23, 42, 24));
    painter->drawRoundedRect(localBox.translated(0.8, 1.2), 5.0, 5.0);

    painter->setBrush(QColor("#FFFFFF"));
    painter->setPen(QPen(borderColor_, highlighted_ ? 2.6 : 2.1, Qt::SolidLine, Qt::RoundCap,
                         Qt::RoundJoin));
    painter->drawRoundedRect(localBox, 5.0, 5.0);

    const qreal stripW = 3.2;
    const QRectF leftStrip(localBox.left() + 2.4, localBox.top() + 3.0,
                           stripW, std::max<qreal>(4.0, localBox.height() - 6.0));
    painter->setPen(Qt::NoPen);
    painter->setBrush(borderColor_);
    painter->drawRoundedRect(leftStrip, 1.5, 1.5);

    QFont font;
    font.setPointSizeF(9.5);
    font.setWeight(QFont::Bold);
    painter->setFont(font);
    painter->setPen(QColor("#0F172A"));
    const QRectF textBox = localBox.adjusted(5.5, 0.0, -2.0, 0.0);
    painter->drawText(textBox, Qt::AlignCenter, text_);

    painter->restore();
}

}  // namespace railweave::gui
