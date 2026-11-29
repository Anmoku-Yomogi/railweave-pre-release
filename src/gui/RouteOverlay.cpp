#include "gui/RouteOverlay.h"

#include <QBrush>
#include <QFont>
#include <QFontMetricsF>
#include <QGraphicsObject>
#include <QGraphicsScene>
#include <QPainter>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QPen>
#include <QPolygonF>
#include <QStyleOptionGraphicsItem>
#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace railweave::gui {

namespace {

QPointF unitNormal(const QPointF& a, const QPointF& b) {
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double len = std::hypot(dx, dy);
    if (len < 1e-6) {
        return QPointF(0.0, -1.0);
    }
    return QPointF(-dy / len, dx / len);
}

void configureNonInteractive(QGraphicsObject* item, qreal zValue) {
    item->setZValue(zValue);
    item->setAcceptedMouseButtons(Qt::NoButton);
    item->setFlag(QGraphicsItem::ItemIsSelectable, false);
    item->setFlag(QGraphicsItem::ItemIsMovable, false);
    item->setFlag(QGraphicsItem::ItemIsFocusable, false);
    item->setAcceptHoverEvents(false);
}

class OverlayEdgeItem : public QGraphicsObject {
public:
    OverlayEdgeItem(QPainterPath path, QColor color, bool isGlow, bool dashed)
        : path_(std::move(path)),
          color_(std::move(color)),
          isGlow_(isGlow),
          dashed_(dashed) {
        QPainterPathStroker stroker;
        stroker.setWidth(isGlow_ ? 14.0 : 9.0);
        bounds_ = stroker.createStroke(path_).boundingRect().adjusted(-2.0, -2.0, 2.0, 2.0);
        configureNonInteractive(this, isGlow_ ? 50.0 : 51.5);
    }

    QRectF boundingRect() const override { return bounds_; }

    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override {
        (void)option;
        (void)widget;
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setBrush(Qt::NoBrush);

        if (isGlow_) {
            QColor glow = color_;
            glow.setAlpha(60);
            QPen glowPen(glow, 11.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            painter->setPen(glowPen);
            painter->drawPath(path_);
            return;
        }

        // 白色外描边增强在不同底色轨道上的对比度
        QPen casingPen(QColor(255, 255, 255, 220), 6.5,
                       Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter->setPen(casingPen);
        painter->drawPath(path_);

        QPen mainPen(color_, 3.8,
                     dashed_ ? Qt::DashLine : Qt::SolidLine,
                     Qt::RoundCap, Qt::RoundJoin);
        if (dashed_) {
            mainPen.setDashPattern({6.0, 4.0});
        }
        painter->setPen(mainPen);
        painter->drawPath(path_);
    }

private:
    QPainterPath path_;
    QColor color_;
    bool isGlow_ = false;
    bool dashed_ = false;
    QRectF bounds_;
};

class OverlayChevronItem : public QGraphicsObject {
public:
    OverlayChevronItem(QPointF pos, double angleDeg, QColor color)
        : color_(std::move(color)) {
        setPos(pos);
        setRotation(angleDeg);
        polygon_ << QPointF(7.5, 0.0)
                 << QPointF(-4.8, -5.0)
                 << QPointF(-2.2, 0.0)
                 << QPointF(-4.8, 5.0);
        configureNonInteractive(this, 53.0);
    }

    QRectF boundingRect() const override { return QRectF(-8.0, -8.0, 16.0, 16.0); }

    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override {
        (void)option;
        (void)widget;
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setPen(QPen(Qt::white, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(color_);
        painter->drawPolygon(polygon_);
    }

private:
    QColor color_;
    QPolygonF polygon_;
};

}  // namespace

class RouteOverlay::BadgeItem : public QGraphicsObject {
public:
    BadgeItem(QPointF pos,
              int orderNumber,
              QColor color,
              bool isTurnback,
              bool isAutoFilled)
        : label_(QString::number(orderNumber)),
          color_(std::move(color)),
          isTurnback_(isTurnback),
          isAutoFilled_(isAutoFilled) {
        setPos(pos);
        QFont f;
        f.setPointSizeF(8.5);
        f.setBold(true);
        font_ = f;
        const QFontMetricsF fm(font_);
        const double textWidth = fm.horizontalAdvance(label_);
        const double halfW = std::max(10.5, textWidth * 0.5 + 5.5);
        pillRect_ = QRectF(-halfW, -10.5, halfW * 2.0, 21.0);
        configureNonInteractive(this, 55.0);
    }

    void setFocused(bool focused) {
        if (focused_ == focused) {
            return;
        }
        focused_ = focused;
        setZValue(focused_ ? 55.5 : 55.0);
        update();
    }

    QRectF boundingRect() const override {
        return pillRect_.adjusted(-6.0, -6.0, 6.0, 6.0);
    }

    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override {
        (void)option;
        (void)widget;
        painter->setRenderHint(QPainter::Antialiasing, true);

        const double radius = pillRect_.height() * 0.5;
        if (focused_) {
            QColor halo("#38BDF8");
            halo.setAlpha(95);
            painter->setPen(QPen(halo, 4.5));
            painter->setBrush(Qt::NoBrush);
            painter->drawRoundedRect(pillRect_.adjusted(-3.0, -3.0, 3.0, 3.0),
                                     radius + 3.0, radius + 3.0);

            painter->setPen(QPen(QColor("#FACC15"), 2.2));
            painter->drawRoundedRect(pillRect_.adjusted(-1.8, -1.8, 1.8, 1.8),
                                     radius + 1.8, radius + 1.8);
        }

        const QColor fillColor = isTurnback_ ? QColor("#F59E0B") : color_;
        QPen borderPen(Qt::white, 2.0,
                       isAutoFilled_ ? Qt::DashLine : Qt::SolidLine,
                       Qt::RoundCap, Qt::RoundJoin);
        if (isAutoFilled_) {
            borderPen.setDashPattern({3.0, 2.5});
        }

        painter->setPen(borderPen);
        painter->setBrush(fillColor);
        painter->drawRoundedRect(pillRect_, radius, radius);

        painter->setFont(font_);
        painter->setPen(Qt::white);
        painter->drawText(pillRect_, Qt::AlignCenter, label_);
    }

private:
    QString label_;
    QColor color_;
    bool isTurnback_ = false;
    bool isAutoFilled_ = false;
    bool focused_ = false;
    QFont font_;
    QRectF pillRect_;
};

RouteOverlay::RouteOverlay(QGraphicsScene* scene) : scene_(scene) {}

RouteOverlay::~RouteOverlay() {
    clear();
}

void RouteOverlay::clear() {
    if (scene_) {
        for (const auto& itemPtr : items_) {
            if (!itemPtr) {
                continue;
            }
            if (itemPtr->scene() == scene_.data()) {
                scene_->removeItem(itemPtr.data());
            }
            delete itemPtr.data();
        }
    }
    items_.clear();
    badgeByOccurrence_.clear();
    focusedOccurrenceId_.clear();
    hiddenStationCount_ = 0;
    bounds_ = QRectF();
}

bool RouteOverlay::isEmpty() const {
    return std::none_of(items_.begin(), items_.end(),
                        [](const QPointer<QGraphicsObject>& p) { return !p.isNull(); });
}

void RouteOverlay::focusOccurrence(const core::OccurrenceID& occId) {
    if (!focusedOccurrenceId_.empty()) {
        auto oldIt = badgeByOccurrence_.find(focusedOccurrenceId_);
        if (oldIt != badgeByOccurrence_.end() && oldIt->second) {
            oldIt->second->setFocused(false);
        }
    }
    focusedOccurrenceId_ = occId;
    if (!focusedOccurrenceId_.empty()) {
        auto newIt = badgeByOccurrence_.find(focusedOccurrenceId_);
        if (newIt != badgeByOccurrence_.end() && newIt->second) {
            newIt->second->setFocused(true);
        }
    }
}

void RouteOverlay::setRoute(const core::ProjectDocument& doc,
                            const core::NetworkLayout& layout,
                            const core::TrainRoute& route,
                            const QColor& color,
                            const std::vector<bool>* autoFilled,
                            const std::vector<std::size_t>* turnbackIndices) {
    clear();
    if (!scene_ || route.occurrences.empty()) {
        return;
    }

    const QColor drawColor = color.isValid() ? color : QColor("#2563EB");

    auto addOverlayItem = [&](QGraphicsObject* item) {
        scene_->addItem(item);
        items_.emplace_back(item);
        bounds_ = bounds_.united(item->sceneBoundingRect());
    };

    // 1. 绘制路径区间与方向箭头
    const std::size_t hopCount = std::min(route.sectionIds.size(), route.directions.size());
    for (std::size_t i = 0; i < hopCount; ++i) {
        const core::Section* sec = doc.railwayNetwork.getSection(route.sectionIds[i]);
        if (!sec) {
            continue;
        }

        const auto stAIt = layout.stationLayouts.find(sec->startStationId);
        const auto stBIt = layout.stationLayouts.find(sec->endStationId);
        if (stAIt == layout.stationLayouts.end() || stBIt == layout.stationLayouts.end()) {
            continue;
        }
        if (!stAIt->second.visible || !stBIt->second.visible) {
            continue;
        }

        core::SectionLayout scl;
        const auto sclIt = layout.sectionLayouts.find(sec->id);
        if (sclIt != layout.sectionLayouts.end()) {
            if (!sclIt->second.visible) {
                continue;
            }
            scl = sclIt->second;
        }

        const QPointF startPos(stAIt->second.pos.x, stAIt->second.pos.y);
        const QPointF endPos(stBIt->second.pos.x, stBIt->second.pos.y);
        const QPointF nrm = unitNormal(startPos, endPos);
        const QPointF offVec = nrm * scl.parallelOffset;
        const QPointF p0 = startPos + offVec;
        const QPointF p1 = endPos + offVec;

        QPainterPath path;
        path.moveTo(p0);
        if (scl.controlPoints.empty()) {
            path.lineTo(p1);
        } else if (scl.controlPoints.size() == 1) {
            const QPointF mid((p0.x() + p1.x()) * 0.5, (p0.y() + p1.y()) * 0.5);
            const QPointF ctrl(mid.x() + scl.controlPoints[0].x,
                               mid.y() + scl.controlPoints[0].y);
            path.quadTo(ctrl, p1);
        } else {
            const QPointF c1(p0.x() + scl.controlPoints[0].x, p0.y() + scl.controlPoints[0].y);
            const QPointF c2(p1.x() + scl.controlPoints[1].x, p1.y() + scl.controlPoints[1].y);
            path.cubicTo(c1, c2, p1);
        }

        bool edgeDashed = false;
        if (autoFilled) {
            const bool startAuto = (i < autoFilled->size()) && (*autoFilled)[i];
            const bool endAuto = (i + 1 < autoFilled->size()) && (*autoFilled)[i + 1];
            edgeDashed = startAuto || endAuto;
        }

        addOverlayItem(new OverlayEdgeItem(path, drawColor, true, false));
        addOverlayItem(new OverlayEdgeItem(path, drawColor, false, edgeDashed));

        if (path.length() > 24.0) {
            std::vector<double> percents{0.5};
            if (path.length() > 240.0) {
                percents = {0.28, 0.5, 0.72};
            }
            const core::TraversalDirection dir = route.directions[i];
            for (double t : percents) {
                const double baseAngle = -path.angleAtPercent(t);
                const double angle = (dir == core::TraversalDirection::StartToEnd)
                                         ? baseAngle
                                         : (baseAngle + 180.0);
                addOverlayItem(new OverlayChevronItem(path.pointAtPercent(t), angle, drawColor));
            }
        }
    }

    // 2. 统计各可见车站出现次数以便同一车站多次到访时并排错开徽标
    std::unordered_map<core::StationID, std::size_t> totalVisibleAtStation;
    for (const auto& occ : route.occurrences) {
        const auto stIt = layout.stationLayouts.find(occ.stationId);
        if (stIt != layout.stationLayouts.end() && stIt->second.visible) {
            ++totalVisibleAtStation[occ.stationId];
        }
    }

    std::unordered_set<std::size_t> turnbackSet;
    if (turnbackIndices) {
        turnbackSet.insert(turnbackIndices->begin(), turnbackIndices->end());
    }

    std::unordered_map<core::StationID, std::size_t> seenAtStation;
    for (std::size_t i = 0; i < route.occurrences.size(); ++i) {
        const auto& occ = route.occurrences[i];
        const auto stIt = layout.stationLayouts.find(occ.stationId);
        if (stIt == layout.stationLayouts.end() || !stIt->second.visible) {
            ++hiddenStationCount_;
            continue;
        }

        const std::size_t visitIdx = seenAtStation[occ.stationId]++;
        const std::size_t totalVisits = totalVisibleAtStation[occ.stationId];
        const double offsetX =
            (static_cast<double>(visitIdx) - static_cast<double>(totalVisits - 1) * 0.5) * 24.0;
        const QPointF badgePos(stIt->second.pos.x + offsetX, stIt->second.pos.y - 22.0);

        const bool isTurnback = turnbackSet.count(i) > 0;
        const bool isAutoFilled = autoFilled && i < autoFilled->size() && (*autoFilled)[i];

        auto* badge = new BadgeItem(
            badgePos, static_cast<int>(i + 1), drawColor, isTurnback, isAutoFilled);
        addOverlayItem(badge);
        if (!occ.occurrenceId.empty()) {
            badgeByOccurrence_[occ.occurrenceId] = badge;
        }
    }
}

}  // namespace railweave::gui
