#include "gui/SectionGraphicsItem.h"

#include "gui/GuiUtils.h"
#include "gui/NetworkScene.h"
#include "gui/QtSessionBridge.h"

#include <QBrush>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsSceneMouseEvent>
#include <QMenu>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPen>
#include <QPolygonF>
#include <QStyleOptionGraphicsItem>
#include <algorithm>
#include <cmath>

namespace railweave::gui {

// ============================================================================
// SectionGraphicsItem
// ============================================================================

SectionGraphicsItem::SectionGraphicsItem(core::SectionID sectionId, NetworkScene* scene)
    : sectionId_(std::move(sectionId)), scene_(scene) {
    setFlag(ItemIsSelectable, true);
    setAcceptHoverEvents(true);
    setZValue(2.0);
}

SectionCasingGraphicsItem::SectionCasingGraphicsItem(const SectionGraphicsItem& section)
    : section_(section) {
    setZValue(1.5);
    setAcceptedMouseButtons(Qt::NoButton);
    setFlag(ItemIsSelectable, false);
    setAcceptHoverEvents(false);
}

void SectionCasingGraphicsItem::sync() {
    const auto bounds = section_.boundingRect();
    if (bounds_ != bounds) {
        prepareGeometryChange();
        bounds_ = bounds;
    }
    setVisible(!section_.secondary_ && section_.isVisible() && !section_.dimmed_);
    update();
}

void SectionCasingGraphicsItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option,
                                      QWidget*) {
    const auto stroke = section_.strokeGeometry(painter, option);
    QPen pen(QColor(255, 255, 255, 238), stroke.width + 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    pen.setCosmetic(stroke.adaptive);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(pen);
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(stroke.path);
    painter->restore();
}

void SectionGraphicsItem::setCasingItem(SectionCasingGraphicsItem* item) {
    casingItem_ = item;
    if (item) item->sync();
}

void SectionGraphicsItem::syncFromModel(
    const core::ProjectDocument& doc,
    const core::NetworkLayout& layout,
    const RenderOptions& options,
    const RenderFilterCache& filterCache,
    const QPointF& startPos,
    const QPointF& endPos,
    const std::vector<core::Offset2D>* overrideControlPoints,
    const std::vector<core::Point2D>* overrideWaypoints) {
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId_);
    auto layIt = layout.sectionLayouts.find(sectionId_);
    if (!sec || layIt == layout.sectionLayouts.end()) {
        setVisible(false);
        return;
    }

    const core::SectionLayout& scl = layIt->second;
    const auto metaIt = filterCache.sectionRenderMeta.find(sectionId_);
    if (metaIt == filterCache.sectionRenderMeta.end()) {
        setVisible(false);
        return;
    }

    setVisible(true);
    direction_ = sec->direction;

    highlighted_ = false;
    dimmed_ = false;
    prepareGeometryChange();
    const auto& meta = metaIt->second;
    merged_ = meta.visualKind == TrackVisualKind::MergedDoubleTrack;
    mergedMateId_ = meta.mergedMateId;
    secondary_ = meta.isMergedSecondary;
    setZValue(secondary_ ? 2.01 : 2.0);
    canonicalSign_ = sec->startStationId < sec->endStationId ? 1 : -1;
    lineWidth_ = meta.baseWidth();
    color_ = QColor(QtSessionBridge::toQString(scl.color));
    if (!color_.isValid()) color_ = QColor("#E60033");
    bandColors_.clear();
    const auto& ids = meta.visibleLineIds;
    if (options.highlightedLineId && doc.railwayNetwork.getLine(*options.highlightedLineId)) {
        highlighted_ = std::binary_search(ids.begin(), ids.end(), *options.highlightedLineId);
        dimmed_ = !highlighted_;
    }
    if (options.coloringMode == RenderOptions::ColoringMode::BySectionNet) {
        color_ = deterministicNetColor(sec->sectionNetId);
    } else if (options.coloringMode == RenderOptions::ColoringMode::ByLine) {
        QColor focus;
        std::unordered_set<QRgb> seen;
        for (const auto& id : ids) {
            QColor c(QtSessionBridge::toQString(doc.getEffectiveLineColor(layout, id)));
            if (!c.isValid()) continue;
            if (highlighted_ && id == *options.highlightedLineId) focus = c;
            if (seen.insert(c.rgb()).second) bandColors_.push_back(c);
        }
        const double k = bandColors_.size();
        if (k > 0) color_ = bandColors_.front();
        if (k >= 2) {
            lineWidth_ = meta.renderWidth(k);
            if (focus.isValid())
                for (auto& c : bandColors_) c.setAlpha(c.rgb() == focus.rgb() ? 255 : 50);
        }
    }
    if (options.highlightedNetId) {
        if (sec->sectionNetId == *options.highlightedNetId) {
            highlighted_ = true;
        } else {
            dimmed_ = true;
        }
    }

    const auto& geometry = secondary_ ? layout.sectionLayouts.at(meta.mergedMateId) : scl;
    const bool reverse = secondary_ &&
        doc.railwayNetwork.getSection(meta.mergedMateId)->startStationId != sec->startStationId;
    const auto& cps = overrideControlPoints ? *overrideControlPoints : geometry.controlPoints;
    const auto& wps = overrideWaypoints ? *overrideWaypoints : geometry.waypoints;
    adaptiveLod_ = options.adaptiveLod;
    startPos_ = startPos;
    endPos_ = endPos;
    parallelOffset_ = meta.mergedCenterOffset;

    auto atStation = [&](const core::StationID& id, QPointF p) {
        const auto& pos = layout.stationLayouts.at(id).pos;
        return std::hypot(p.x() - pos.x, p.y() - pos.y) < 1e-3;
    };
    if (!meta.avoidedVisualPoints.empty() && !overrideControlPoints && !overrideWaypoints &&
        atStation(sec->startStationId, startPos) && atStation(sec->endStationId, endPos)) {
        centerPoints_ = meta.avoidedVisualPoints;
        parallelOffset_ = 0.0;
        path_ = centerPath_ = buildSmoothPolylinePath(centerPoints_, 16.0);
    } else {
        centerPath_ = buildSectionCenterPath(startPos, endPos, cps, wps, reverse, centerPoints_);
        path_ = offsetPath(parallelOffset_);
    }

    arrows_.clear();
    ++geometryVersion_;
    if (direction_ != core::SectionDirection::Bidirectional && path_.length() > 0)
        arrows_ = path_.length() > 260 ? std::vector<double>{.28,.5,.72} : std::vector<double>{.5};

    QPainterPathStroker stroker;
    stroker.setWidth(std::max(10.0, lineWidth_));
    hitShape_ = stroker.createStroke(path_);
    baseBounds_ = hitShape_.boundingRect().united(centerPath_.boundingRect());
    ensureAdaptiveBoundsForViewZoom();
    if (casingItem_) casingItem_->sync();
    update();
}

QPainterPath SectionGraphicsItem::offsetPath(double distance) const {
    if (distance == 0) return centerPath_;
    if (centerPoints_.empty()) return centerPath_.translated(unitNormal(startPos_, endPos_) * distance);
    return buildSmoothPolylinePath(buildOffsetPolyline(centerPoints_, distance), 18);
}

void SectionGraphicsItem::ensureAdaptiveBoundsForViewZoom() {
    double needed = 0.0;
    if (adaptiveLod_ && scene_) {
        const double z = std::max(0.015, scene_->activeViewZoom());
        if (isAdaptiveZoomActive(adaptiveLod_, z)) {
            const double screenPad =
                14.0 + 2.25 * (std::abs(parallelOffset_) + lineWidth_ * .5);
            needed = screenPad / z;
        }
    }
    if (needed > adaptiveExtraPad_ * 1.02 || (needed < adaptiveExtraPad_ * 0.6 && adaptiveExtraPad_ > 0.0)) {
        prepareGeometryChange();
        adaptiveExtraPad_ = needed;
        if (casingItem_) casingItem_->sync();
    }
}

QRectF SectionGraphicsItem::boundingRect() const {
    const double pad = std::max(14.0, lineWidth_ + 9.0) + adaptiveExtraPad_;
    return baseBounds_.adjusted(-pad, -pad, pad, pad);
}

QPainterPath SectionGraphicsItem::shape() const {
    if (!adaptiveLod_ || !scene_) return hitShape_;
    const double z = std::max(.015, scene_->activeViewZoom());
    if (!isAdaptiveZoomActive(adaptiveLod_, z)) return hitShape_;
    const double width = computeDampedScreenSize(lineWidth_, z, 1.8, lineWidth_);
    QPainterPathStroker stroker;
    stroker.setWidth(std::max(10.0, width / z));
    return stroker.createStroke(offsetPath(parallelOffset_ * width / (lineWidth_ * z)));
}

void SectionGraphicsItem::setReachHighlight(double intensity, bool softDim) {
    if (reachHighlightIntensity_ == intensity && reachHighlightSoftDim_ == softDim) return;
    reachHighlightIntensity_ = intensity;
    reachHighlightSoftDim_ = softDim;
    if (scene_) scene_->updateCrossingOverpassForSection(sectionId_);
    if (casingItem_) casingItem_->update();
    update();
}

SectionGraphicsItem::StrokeGeometry SectionGraphicsItem::strokeGeometry(
    QPainter* painter, const QStyleOptionGraphicsItem* option) const {
    const double z = std::max(0.015, option
                                         ? static_cast<double>(option->levelOfDetailFromTransform(
                                               painter->worldTransform()))
                                         : 1.0);
    const bool useAdaptive = isAdaptiveZoomActive(adaptiveLod_, z);
    const bool normal = !isSelected() && !mouseHovered_ && !highlighted_;
    const bool reach = normal && reachHighlightIntensity_ > 0;
    const double baseW = lineWidth_ + (highlighted_ ? 1.2 :
        (reach && reachHighlightIntensity_ == 1.0 ? 0.8 : 0.0));
    const double drawW =
        useAdaptive ? computeDampedScreenSize(baseW, z, 1.8, std::max(baseW, 6.5)) : baseW;

    const double scale = useAdaptive
        ? computeDampedScreenSize(lineWidth_, z, 1.8, lineWidth_) / (lineWidth_ * z) : 1.0;
    const double offset = parallelOffset_ * scale;
    if (scale == 1.0 || parallelOffset_ == 0.0)
        return {z, baseW, drawW, offset, useAdaptive, path_};
    if (cachedAdaptiveVersion_ != geometryVersion_ ||
        !(std::abs(cachedAdaptiveOffset_ - offset) < 1e-4)) {
        cachedAdaptivePath_ = offsetPath(offset);
        cachedAdaptiveOffset_ = offset;
        cachedAdaptiveVersion_ = geometryVersion_;
        ++adaptivePathBuildCount_;
    }
    return {z, baseW, drawW, offset, useAdaptive, cachedAdaptivePath_};
}

bool SectionGraphicsItem::resolveHaloStyle(QColor& outColor, double& outExtra) const {
    if (isSelected()) {
        outColor = QColor("#2563EB");
        outColor.setAlpha(mouseHovered_ ? 140 : 115);
        outExtra = mouseHovered_ ? 6.0 : 5.2;
    } else if (mouseHovered_) {
        outColor = QColor("#38BDF8");
        outColor.setAlpha(85);
        outExtra = 3.4;
    } else if (highlighted_) {
        outColor = QColor("#F59E0B");
        outColor.setAlpha(90);
        outExtra = 4.5;
    } else if (reachHighlightIntensity_ > 0) {
        outColor = QColor("#06B6D4");
        outColor.setAlpha(qRound(125 * reachHighlightIntensity_));
        outExtra = 1.5 + 4.0 * reachHighlightIntensity_;
    } else {
        return false;
    }
    return true;
}

void SectionGraphicsItem::paintHalo(QPainter* painter, const StrokeGeometry& stroke,
                                    Qt::PenCapStyle cap) const {
    QColor color;
    double extra;
    if (!resolveHaloStyle(color, extra)) return;
    QPen pen(color, stroke.width + extra, Qt::SolidLine, cap, Qt::RoundJoin);
    pen.setCosmetic(stroke.adaptive);
    painter->setPen(pen);
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(stroke.path);
}

bool SectionGraphicsItem::paintPathSnippet(QPainter* painter, const QStyleOptionGraphicsItem* option,
                                           double start, double end, bool casingPass, SnippetCache& cache, bool reuse) const {
    if (secondary_ || !isVisible() || dimmed_) return false;
    auto stroke = strokeGeometry(painter, option);
    const double key = stroke.adaptive ? std::round(stroke.zoom * 1e6) / 1e6 : 1.0;
    const bool rebuild = !reuse && (cache.version != geometryVersion() || cache.adaptive != stroke.adaptive ||
                         cache.zoom != key);
    if (rebuild) {
        cache.version = geometryVersion();
        cache.adaptive = stroke.adaptive;
        cache.zoom = key;
        cache.cachedTrimmedPath = stroke.path.trimmed(start, end);
    }
    // Reach and hover can change band spacing independently of the center path.
    if (!reuse && bandColors_.size() >= 2 && (rebuild || cache.bandWidth != stroke.width)) {
        cache.bandWidth = stroke.width;
        cache.cachedBandPaths.resize(bandColors_.size());
        const double k = bandColors_.size();
        const double width = stroke.width / k;
        for (size_t i = 0; i < bandColors_.size(); ++i) {
            const double delta = canonicalSign_ * (i - (k - 1) * .5) * width;
            cache.cachedBandPaths[i] =
                offsetPath(stroke.offset + delta / (stroke.adaptive ? stroke.zoom : 1)).trimmed(start, end);
        }
    }
    stroke.path = cache.cachedTrimmedPath;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setBrush(Qt::NoBrush);
    if (casingPass) {
        QPen pen(QColor(255, 255, 255, 245), stroke.width + 2.8, Qt::SolidLine,
                 Qt::FlatCap, Qt::RoundJoin);
        pen.setCosmetic(stroke.adaptive);
        painter->setPen(pen);
        painter->drawPath(stroke.path);
    } else {
        paintHalo(painter, stroke, Qt::FlatCap);
        paintTrack(painter, stroke, Qt::FlatCap, &cache.cachedBandPaths);
        // The secondary item normally paints above the primary track.
        if (merged_ && !mergedMateId_.empty() && scene_) {
            const auto* mate = scene_->findSectionItem(mergedMateId_);
            if (mate && (mate->isSelected() || mate->isMouseHovered()))
                mate->paintHalo(painter, stroke, Qt::FlatCap);
        }
    }
    painter->restore();
    return rebuild;
}

void SectionGraphicsItem::paintTrack(QPainter* painter, const StrokeGeometry& geometry,
                                    Qt::PenCapStyle cap, const std::vector<QPainterPath>* bands) const {
    const auto& [z, baseW, drawW, offset, useAdaptive, active] = geometry;
    const bool normal = !isSelected() && !mouseHovered_ && !highlighted_;
    QColor drawColor = color_;
    if (dimmed_ && !isSelected() && !mouseHovered_) {
        drawColor.setAlpha(45);
    } else if (normal && reachHighlightSoftDim_) {
        drawColor.setAlpha(135);
    }

    auto stroke = [&](const QPainterPath& path, QColor c, double width) {
        QPen pen(c, width, Qt::SolidLine, cap, Qt::RoundJoin);
        pen.setCosmetic(useAdaptive);
        painter->setPen(pen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(path);
    };
    if (bandColors_.size() < 2 || (bands && bands->size() != bandColors_.size()) ||
        (!bands && useAdaptive && scene_ && scene_->isInteractiveZooming())) {
        stroke(active, drawColor, drawW);
        return;
    }
    const double k = bandColors_.size();
    const double width = drawW / k;
    if (!bands) {
        const double key = useAdaptive ? std::round(z * 1e4) / 1e4 : 1.0;
        if (cachedBandsVersion_ != geometryVersion_ || cachedBandsAdaptive_ != useAdaptive ||
            cachedBandsZoom_ != key || cachedBandsWidth_ != drawW || cachedBandsOffset_ != offset ||
            cachedBandsPaths_.size() != bandColors_.size()) {
            cachedBandsPaths_.resize(bandColors_.size());
            for (size_t i = 0; i < bandColors_.size(); ++i) {
                const double delta = canonicalSign_ * (i - (k - 1) * .5) * width;
                cachedBandsPaths_[i] = offsetPath(offset + delta / (useAdaptive ? z : 1));
                ++adaptivePathBuildCount_;
            }
            cachedBandsVersion_ = geometryVersion_;
            cachedBandsAdaptive_ = useAdaptive;
            cachedBandsZoom_ = key;
            cachedBandsWidth_ = drawW;
            cachedBandsOffset_ = offset;
        }
        bands = &cachedBandsPaths_;
    }
    for (size_t i = 0; i < bandColors_.size(); ++i) {
        QColor c = bandColors_[i];
        c.setAlpha(std::min(c.alpha(), drawColor.alpha()));
        stroke((*bands)[i], c, width);
    }
}

void SectionGraphicsItem::paint(QPainter* painter,
                                const QStyleOptionGraphicsItem* option,
                                QWidget* widget) {
    (void)widget;

    const auto geometry = strokeGeometry(painter, option);
    const auto& [z, baseW, drawW, offset, useAdaptive, active] = geometry;
    const bool normal = !isSelected() && !mouseHovered_ && !highlighted_;
    if (secondary_ && !mouseHovered_ && !isSelected()) return;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    paintHalo(painter, geometry, Qt::RoundCap);
    if (!secondary_) paintTrack(painter, geometry, Qt::RoundCap);

    if (!arrows_.empty() && !merged_) {
        QPolygonF arrow;
        arrow << QPointF(5.2, 0.0) << QPointF(-3.6, -3.2) << QPointF(-1.7, 0.0)
              << QPointF(-3.6, 3.2);

        QColor arrowFill("#6B7280");
        QColor arrowEdge("#FFFFFF");
        if (dimmed_ && !isSelected()) {
            arrowFill.setAlpha(80);
            arrowEdge.setAlpha(80);
        } else if (normal && reachHighlightSoftDim_) {
            arrowFill.setAlpha(135);
            arrowEdge.setAlpha(135);
        }

        const double arrowScale =
            useAdaptive ? std::clamp(drawW / std::max(1.0, baseW), 0.72, 1.05) / z : 1.0;
        for (double t : arrows_) {
            painter->save();
            painter->translate(active.pointAtPercent(t));
            if (useAdaptive) {
                painter->scale(arrowScale, arrowScale);
            }
            painter->rotate(-active.angleAtPercent(t) + (direction_ == core::SectionDirection::BackwardOnly ? 180 : 0));
            painter->setPen(QPen(arrowEdge, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->setBrush(arrowFill);
            painter->drawPolygon(arrow);
            painter->restore();
        }
    }
    painter->restore();
}

QVariant SectionGraphicsItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == ItemVisibleHasChanged && casingItem_) casingItem_->sync();
    if (change == ItemSelectedHasChanged) {
        ensureAdaptiveBoundsForViewZoom();
        if (casingItem_) casingItem_->update();
        if (scene_) scene_->updateCrossingOverpassForSection(sectionId_);
    }
    return QGraphicsItem::itemChange(change, value);
}

void SectionGraphicsItem::hoverEnterEvent(QGraphicsSceneHoverEvent* event) {
    QGraphicsItem::hoverEnterEvent(event);
    if (!mouseHovered_) {
        mouseHovered_ = true;
        ensureAdaptiveBoundsForViewZoom();
        if (casingItem_) casingItem_->update();
        if (scene_) scene_->updateCrossingOverpassForSection(sectionId_);
        update();
    }
}

void SectionGraphicsItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event) {
    QGraphicsItem::hoverLeaveEvent(event);
    if (mouseHovered_) {
        mouseHovered_ = false;
        ensureAdaptiveBoundsForViewZoom();
        if (casingItem_) casingItem_->update();
        if (scene_) scene_->updateCrossingOverpassForSection(sectionId_);
        update();
    }
}

QPainterPath buildSectionCenterPath(QPointF start, QPointF end,
                                    const std::vector<core::Offset2D>& controls,
                                    const std::vector<core::Point2D>& waypoints,
                                    bool reverse, std::vector<QPointF>& points) {
    points.clear();
    const auto a = reverse ? end : start;
    const auto b = reverse ? start : end;
    if (!waypoints.empty()) {
        points.push_back(a);
        for (const auto& wp : waypoints) points.emplace_back(wp.x, wp.y);
        points.push_back(b);
        if (reverse) std::reverse(points.begin(), points.end());
        return buildSmoothPolylinePath(points, 18.0);
    }
    QPainterPath path(a);
    if (controls.empty()) path.lineTo(b);
    else if (controls.size() == 1)
        path.quadTo((a + b) / 2 + QPointF(controls[0].x, controls[0].y), b);
    else path.cubicTo(a + QPointF(controls[0].x, controls[0].y),
                      b + QPointF(controls[1].x, controls[1].y), b);
    if (reverse) path = path.toReversed();
    if (!controls.empty()) {
        const auto polygon = path.toFillPolygon();
        points.assign(polygon.begin(), polygon.end());
        if (points.size() > 2 && points.back() == start) points.pop_back();
    }
    return path;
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

}  // namespace railweave::gui
