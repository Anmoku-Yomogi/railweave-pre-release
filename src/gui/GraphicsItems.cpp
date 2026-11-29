#include "gui/GraphicsItems.h"
#include "gui/NetworkScene.h"
#include "gui/QtSessionBridge.h"

#include <QBrush>
#include <QFont>
#include <QFontMetricsF>
#include <QGraphicsSceneMouseEvent>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPen>
#include <QStyleOptionGraphicsItem>
#include <algorithm>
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

QFont titleFont() {
    QFont f;
    f.setPointSizeF(10.0);
    f.setBold(true);
    return f;
}

QFont subtitleFont() {
    QFont f;
    f.setPointSizeF(7.5);
    f.setBold(false);
    return f;
}

}  // namespace

// ============================================================================
// StationLabelItem
// ============================================================================

StationLabelItem::StationLabelItem(StationGraphicsItem* parentStation)
    : QGraphicsItem(parentStation) {
    setAcceptedMouseButtons(Qt::NoButton);
    setAcceptHoverEvents(false);
    setZValue(12.0);
    recomputeBounds();
}

void StationLabelItem::setLabels(const QString& title, const QString& subtitle) {
    if (title_ == title && subtitle_ == subtitle) return;
    prepareGeometryChange();
    title_ = title;
    subtitle_ = subtitle;
    recomputeBounds();
    update();
}

void StationLabelItem::recomputeBounds() {
    const QFontMetricsF fmTitle(titleFont());
    const QRectF rTitle = fmTitle.boundingRect(title_.isEmpty() ? QStringLiteral(" ") : title_);
    double w = rTitle.width() + 8.0;
    double h = fmTitle.height() + 4.0;
    if (!subtitle_.isEmpty()) {
        const QFontMetricsF fmSub(subtitleFont());
        const QRectF rSub = fmSub.boundingRect(subtitle_);
        w = std::max(w, rSub.width() + 8.0);
        h += fmSub.height() + 1.0;
    }
    bounds_ = QRectF(-2.0, -2.0, w, h);
}

void StationLabelItem::paint(QPainter* painter,
                             const QStyleOptionGraphicsItem* option,
                             QWidget* widget) {
    (void)option;
    (void)widget;
    painter->setRenderHint(QPainter::TextAntialiasing, true);

    const QFont tf = titleFont();
    const QFontMetricsF fmTitle(tf);
    painter->setFont(tf);
    painter->setPen(QColor("#111827"));
    const double yTitle = fmTitle.ascent();
    painter->drawText(QPointF(0.0, yTitle), title_);

    if (!subtitle_.isEmpty()) {
        const QFont sf = subtitleFont();
        const QFontMetricsF fmSub(sf);
        painter->setFont(sf);
        painter->setPen(QColor("#6B7280"));
        const double ySub = fmTitle.height() + fmSub.ascent() - 1.0;
        painter->drawText(QPointF(0.0, ySub), subtitle_);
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
                                        const RenderOptions& options) {
    const core::Station* st = doc.railwayNetwork.getStation(stationId_);
    auto layIt = layout.stationLayouts.find(stationId_);
    if (!st || layIt == layout.stationLayouts.end()) {
        setVisible(false);
        return;
    }

    const core::StationLayout& sl = layIt->second;
    level_ = st->level;
    radius_ = options.scaleStationByLevel ? (5.8 + static_cast<double>(level_) * 0.42) : 7.0;

    highlighted_ = false;
    if (options.highlightedLineId) {
        if (const core::Line* line = doc.railwayNetwork.getLine(*options.highlightedLineId)) {
            highlighted_ =
                std::find(line->stationIds.begin(), line->stationIds.end(), stationId_) !=
                line->stationIds.end();
        }
    }

    updatingFromModel_ = true;
    prepareGeometryChange();
    setVisible(sl.visible);
    setPos(sl.pos.x, sl.pos.y);

    labelItem_->setLabels(QtSessionBridge::toQString(st->name),
                          QtSessionBridge::toQString(st->shortName));
    labelItem_->setPos(sl.labelOffset.x, sl.labelOffset.y);
    updatingFromModel_ = false;
    update();
}

void StationGraphicsItem::setHoverHighlight(bool hover) {
    if (hoverHighlight_ != hover) {
        hoverHighlight_ = hover;
        update();
    }
}

QRectF StationGraphicsItem::boundingRect() const {
    const double pad = radius_ + 7.5;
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
    const qreal lod = option ? option->levelOfDetailFromTransform(painter->worldTransform()) : 1.0;

    const bool showLabel =
        isSelected() || highlighted_ ||
        !((lod < 0.25 && level_ < 7) || (lod < 0.45 && level_ < 4) || (lod < 0.65 && level_ == 0));
    if (labelItem_ && labelItem_->isVisible() != showLabel) {
        labelItem_->setVisible(showLabel);
    }

    painter->setRenderHint(QPainter::Antialiasing, true);

    if (isSelected() || highlighted_ || hoverHighlight_) {
        QColor halo = isSelected() ? QColor("#2563EB")
                                   : (hoverHighlight_ ? QColor("#10B981") : QColor("#F59E0B"));
        halo.setAlpha(65);
        painter->setPen(Qt::NoPen);
        painter->setBrush(halo);
        painter->drawEllipse(QPointF(0, 0), radius_ + 5.0, radius_ + 5.0);
    }

    QPen borderPen(isSelected() ? QColor("#2563EB") : QColor("#1F2937"),
                   level_ >= 7 ? 2.1 : 1.8);
    painter->setPen(borderPen);
    painter->setBrush(QColor("#FFFFFF"));
    painter->drawEllipse(QPointF(0, 0), radius_, radius_);

    // 枢纽站（level >= 7）绘制精致内环以示换乘/重要等级
    if (level_ >= 7) {
        painter->setPen(QPen(isSelected() ? QColor("#2563EB") : QColor("#64748B"), 1.2));
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(QPointF(0, 0), std::max(2.6, radius_ - 3.2),
                             std::max(2.6, radius_ - 3.2));
    }
}

QVariant StationGraphicsItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == ItemPositionChange && !updatingFromModel_ && scene_) {
        return scene_->constrainStationDragPosition(value.toPointF());
    }
    if (change == ItemPositionHasChanged && !updatingFromModel_ && scene_) {
        scene_->onStationPreviewMoved(stationId_);
    }
    return QGraphicsItem::itemChange(change, value);
}

void StationGraphicsItem::mousePressEvent(QGraphicsSceneMouseEvent* event) {
    dragStartPos_ = pos();
    if (scene_ && event->button() == Qt::LeftButton) {
        scene_->beginStationDrag(stationId_);
    }
    QGraphicsItem::mousePressEvent(event);
}

void StationGraphicsItem::mouseReleaseEvent(QGraphicsSceneMouseEvent* event) {
    QGraphicsItem::mouseReleaseEvent(event);
    if (scene_ && event->button() == Qt::LeftButton) {
        scene_->endStationDrag();
    }
}

void StationGraphicsItem::mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) {
    if (scene_ && event->button() == Qt::LeftButton) {
        scene_->requestInlineRenameStation(stationId_);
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
    setZValue(2.0);
}

void SectionGraphicsItem::syncFromModel(
    const core::ProjectDocument& doc,
    const core::NetworkLayout& layout,
    const RenderOptions& options,
    const QPointF& startPos,
    const QPointF& endPos,
    const std::vector<core::Offset2D>* overrideControlPoints) {
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId_);
    auto layIt = layout.sectionLayouts.find(sectionId_);
    if (!sec || layIt == layout.sectionLayouts.end()) {
        setVisible(false);
        return;
    }

    const core::SectionLayout& scl = layIt->second;
    const bool netHidden = options.hiddenNets.count(sec->sectionNetId) > 0;
    const auto stAIt = layout.stationLayouts.find(sec->startStationId);
    const auto stBIt = layout.stationLayouts.find(sec->endStationId);
    const bool endpointsVisible = (stAIt == layout.stationLayouts.end() || stAIt->second.visible) &&
                                  (stBIt == layout.stationLayouts.end() || stBIt->second.visible);

    if (!scl.visible || netHidden || !endpointsVisible) {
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
        for (const auto& [lineId, line] : doc.railwayNetwork.lines()) {
            if (std::find(line.sectionIds.begin(), line.sectionIds.end(), sectionId_) !=
                line.sectionIds.end()) {
                auto llIt = layout.lineLayouts.find(lineId);
                if (llIt != layout.lineLayouts.end() && llIt->second.visible) {
                    QColor c(QtSessionBridge::toQString(llIt->second.color));
                    if (c.isValid()) {
                        color_ = c;
                        lineWidth_ = std::max(4.4, llIt->second.width * 1.5);
                        break;
                    }
                }
            }
        }
    }

    if (options.highlightedLineId) {
        if (const core::Line* hlLine = doc.railwayNetwork.getLine(*options.highlightedLineId)) {
            if (std::find(hlLine->sectionIds.begin(), hlLine->sectionIds.end(), sectionId_) !=
                hlLine->sectionIds.end()) {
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

    prepareGeometryChange();
    path_ = QPainterPath();
    path_.moveTo(p0);
    if (cps.empty()) {
        path_.lineTo(p1);
    } else if (cps.size() == 1) {
        const QPointF mid((p0.x() + p1.x()) * 0.5, (p0.y() + p1.y()) * 0.5);
        const QPointF ctrl(mid.x() + cps[0].x, mid.y() + cps[0].y);
        path_.quadTo(ctrl, p1);
    } else {
        const QPointF c1(p0.x() + cps[0].x, p0.y() + cps[0].y);
        const QPointF c2(p1.x() + cps[1].x, p1.y() + cps[1].y);
        path_.cubicTo(c1, c2, p1);
    }

    arrows_.clear();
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
        }
    }

    QPainterPathStroker stroker;
    stroker.setWidth(10.0);
    hitShape_ = stroker.createStroke(path_);
    update();
}

QRectF SectionGraphicsItem::boundingRect() const {
    return hitShape_.boundingRect().adjusted(-14.0, -14.0, 14.0, 14.0);
}

QPainterPath SectionGraphicsItem::shape() const {
    return hitShape_;
}

void SectionGraphicsItem::paint(QPainter* painter,
                                const QStyleOptionGraphicsItem* option,
                                QWidget* widget) {
    (void)option;
    (void)widget;
    painter->setRenderHint(QPainter::Antialiasing, true);

    QColor drawColor = color_;
    if (dimmed_ && !isSelected()) {
        drawColor.setAlpha(45);
    }

    if (isSelected() || highlighted_) {
        QColor halo = isSelected() ? QColor("#2563EB") : QColor("#F59E0B");
        halo.setAlpha(90);
        QPen haloPen(halo, lineWidth_ + 4.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter->setPen(haloPen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(path_);
    }

    QPen linePen(drawColor, highlighted_ ? lineWidth_ + 1.2 : lineWidth_,
                 Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter->setPen(linePen);
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(path_);

    // 单向区间在线上绘制灰色方向箭头（带白色描边以便在任何颜色轨道上清晰辨识）
    if (!arrows_.empty()) {
        QPolygonF arrow;
        arrow << QPointF(5.2, 0.0) << QPointF(-3.6, -3.2) << QPointF(-1.7, 0.0)
              << QPointF(-3.6, 3.2);

        QColor arrowFill("#6B7280");
        QColor arrowEdge("#FFFFFF");
        if (dimmed_ && !isSelected()) {
            arrowFill.setAlpha(80);
            arrowEdge.setAlpha(80);
        }

        for (const auto& marker : arrows_) {
            painter->save();
            painter->translate(marker.pos);
            painter->rotate(marker.angleDeg);
            painter->setPen(QPen(arrowEdge, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->setBrush(arrowFill);
            painter->drawPolygon(arrow);
            painter->restore();
        }
    }
}

// ============================================================================
// ControlPointHandleItem
// ============================================================================

ControlPointHandleItem::ControlPointHandleItem(core::SectionID sectionId,
                                               std::size_t cpIndex,
                                               NetworkScene* scene)
    : QGraphicsEllipseItem(-5.5, -5.5, 11.0, 11.0),
      sectionId_(std::move(sectionId)),
      cpIndex_(cpIndex),
      scene_(scene) {
    setFlag(ItemIsMovable, true);
    setFlag(ItemSendsGeometryChanges, true);
    setPen(QPen(QColor("#2563EB"), 1.6));
    setBrush(QBrush(QColor("#EFF6FF")));
    setZValue(20.0);
}

QVariant ControlPointHandleItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == ItemPositionHasChanged && !updatingFromModel_ && scene_) {
        scene_->onControlPointPreviewMoved(sectionId_, cpIndex_, value.toPointF());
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
        scene_->commitControlPointMove(sectionId_, cpIndex_, pos());
    }
}

}  // namespace railweave::gui
