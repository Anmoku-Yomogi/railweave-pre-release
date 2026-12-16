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
    const bool netHidden = options.hiddenNets.count(sec->sectionNetId) > 0;
    const bool lineHidden = (filterCache.hiddenSections.count(sectionId_) > 0);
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

        bool applied = false;
        auto primIt = filterCache.primaryLineBySection.find(sectionId_);
        if (primIt != filterCache.primaryLineBySection.end()) {
            applied = tryApplyLineStyle(primIt->second);
        }
        if (!applied) {
            auto slIt = filterCache.sectionLines.find(sectionId_);
            if (slIt != filterCache.sectionLines.end()) {
                for (const auto& lineId : slIt->second) {
                    if (options.hiddenLines.count(lineId) > 0) continue;
                    if (tryApplyLineStyle(lineId)) {
                        break;
                    }
                }
            }
        }
    }

    if (options.highlightedLineId) {
        if (doc.railwayNetwork.getLine(*options.highlightedLineId) != nullptr) {
            auto slIt = filterCache.sectionLines.find(sectionId_);
            const bool inLine =
                slIt != filterCache.sectionLines.end() &&
                std::find(slIt->second.begin(), slIt->second.end(),
                          *options.highlightedLineId) != slIt->second.end();
            if (inLine) {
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

}  // namespace railweave::gui
