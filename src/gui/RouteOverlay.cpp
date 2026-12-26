#include "gui/RouteOverlay.h"

#include "gui/GuiUtils.h"
#include "gui/RenderOptions.h"
#include "gui/SectionGraphicsItem.h"

#include <QBrush>
#include <QFont>
#include <QFontMetricsF>
#include <QGraphicsObject>
#include <QGraphicsScene>
#include <QPainter>
#include <QPainterStateGuard>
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
    OverlayEdgeItem(QPainterPath path, QColor color, bool draftPreview, bool dashed)
        : path_(std::move(path)),
          color_(std::move(color)),
          draftPreview_(draftPreview),
          dashed_(dashed) {
        QPainterPathStroker stroker;
        stroker.setWidth(draftPreview_ ? 8.0 : 6.0);
        bounds_ = stroker.createStroke(path_).boundingRect().adjusted(-2.0, -2.0, 2.0, 2.0);
        // 置于既有轨道(2.0)与过桥(2.2)之上、车站圆点(10.0)与站名(12.0)之下，避免遮挡站名。
        configureNonInteractive(this, draftPreview_ ? 6.0 : 5.5);
    }

    QRectF boundingRect() const override { return bounds_; }

    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override {
        (void)widget;
        QPainterStateGuard guard(painter);
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setBrush(Qt::NoBrush);

        const double z = std::max(0.015, option
                                             ? static_cast<double>(option->levelOfDetailFromTransform(
                                                   painter->worldTransform()))
                                             : 1.0);
        const bool cosmetic = z < 1.0 - 1e-4;
        const double strokeW =
            cosmetic ? computeDampedScreenSize(2.8, z, 1.6, 2.8) : 2.8;

        if (draftPreview_) {
            // 构路草稿预览保留克制浅白细边，确保自动补全虚线在任意底色轨道上可辨识
            QPen casingPen(QColor(255, 255, 255, 190), strokeW + 1.8,
                           Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            casingPen.setCosmetic(cosmetic);
            painter->setPen(casingPen);
            painter->drawPath(path_);

            QPen mainPen(color_, strokeW,
                         dashed_ ? Qt::DashLine : Qt::SolidLine,
                         Qt::RoundCap, Qt::RoundJoin);
            if (dashed_) {
                mainPen.setDashPattern({6.0, 4.0});
            }
            mainPen.setCosmetic(cosmetic);
            painter->setPen(mainPen);
            painter->drawPath(path_);
            return;
        }

        // 查看已有车次模式：无厚白壳，沿真实轨道叠加一层克制纤细的种别色强调描边
        QColor accent = color_;
        accent.setAlpha(215);
        QPen accentPen(accent, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        accentPen.setCosmetic(cosmetic);
        painter->setPen(accentPen);
        painter->drawPath(path_);
    }

private:
    QPainterPath path_;
    QColor color_;
    bool draftPreview_ = false;
    bool dashed_ = false;
    QRectF bounds_;
};

class OverlayChevronItem : public QGraphicsObject {
public:
    OverlayChevronItem(QPointF pos, double angleDeg, QColor color)
        : color_(std::move(color)) {
        setPos(pos);
        setRotation(angleDeg);
        polygon_ << QPointF(5.5, 0.0)
                 << QPointF(-3.6, -3.8)
                 << QPointF(-1.6, 0.0)
                 << QPointF(-3.6, 3.8);
        configureNonInteractive(this, 6.5);
    }

    QRectF boundingRect() const override { return QRectF(-7.0, -7.0, 14.0, 14.0); }

    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override {
        (void)option;
        (void)widget;
        QPainterStateGuard guard(painter);
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setPen(QPen(Qt::white, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(color_);
        painter->drawPolygon(polygon_);
    }

private:
    QColor color_;
    QPolygonF polygon_;
};

QPainterPath buildFallbackSectionPath(const core::SectionLayout& scl,
                                      const QPointF& startPos,
                                      const QPointF& endPos) {
    std::vector<QPointF> centerPts;
    QPainterPath centerPath = buildSectionCenterPath(
        startPos, endPos, scl.waypoints, false, centerPts);
    if (std::abs(scl.parallelOffset) < 1e-6) {
        return centerPath;
    }
    if (centerPts.empty()) {
        return centerPath.translated(unitNormal(startPos, endPos) * scl.parallelOffset);
    }
    return buildSmoothPolylinePath(buildOffsetPolyline(centerPts, scl.parallelOffset), 18.0);
}

}  // namespace

class RouteOverlay::BadgeItem : public QGraphicsObject {
public:
    BadgeItem(QPointF pos,
              QString label,
              QColor color,
              bool isTurnback,
              bool isAutoFilled)
        : label_(std::move(label)),
          color_(std::move(color)),
          isTurnback_(isTurnback),
          isAutoFilled_(isAutoFilled) {
        setPos(pos);
        QFont f;
        f.setPointSizeF(8.0);
        f.setBold(true);
        font_ = f;
        const QFontMetricsF fm(font_);
        const double textWidth = fm.horizontalAdvance(label_);
        const double halfW = std::max(9.5, textWidth * 0.5 + 5.0);
        pillRect_ = QRectF(-halfW, -9.0, halfW * 2.0, 18.0);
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
        return pillRect_.adjusted(-5.0, -5.0, 5.0, 5.0);
    }

    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override {
        (void)option;
        (void)widget;
        QPainterStateGuard guard(painter);
        painter->setRenderHint(QPainter::Antialiasing, true);

        const double radius = pillRect_.height() * 0.5;
        if (focused_) {
            QColor halo("#38BDF8");
            halo.setAlpha(95);
            painter->setPen(QPen(halo, 4.0));
            painter->setBrush(Qt::NoBrush);
            painter->drawRoundedRect(pillRect_.adjusted(-2.8, -2.8, 2.8, 2.8),
                                     radius + 2.8, radius + 2.8);

            painter->setPen(QPen(QColor("#FACC15"), 2.0));
            painter->drawRoundedRect(pillRect_.adjusted(-1.6, -1.6, 1.6, 1.6),
                                     radius + 1.6, radius + 1.6);
        }

        const QColor fillColor = isTurnback_ ? QColor("#D97706") : color_;
        QPen borderPen(Qt::white, 1.5,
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
        if (focusedTempBadge_) {
            if (focusedTempBadge_->scene() == scene_.data()) {
                scene_->removeItem(focusedTempBadge_.data());
            }
            delete focusedTempBadge_.data();
        }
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
    focusedTempBadge_.clear();
    items_.clear();
    badgeByOccurrence_.clear();
    occurrenceMetaById_.clear();
    focusedOccurrenceId_.clear();
    hiddenStationCount_ = 0;
    badgeCount_ = 0;
    badgeLabels_.clear();
    bounds_ = QRectF();
}

bool RouteOverlay::isEmpty() const {
    return std::none_of(items_.begin(), items_.end(),
                        [](const QPointer<QGraphicsObject>& p) { return !p.isNull(); });
}

void RouteOverlay::focusOccurrence(const core::OccurrenceID& occId) {
    if (focusedTempBadge_) {
        if (scene_ && focusedTempBadge_->scene() == scene_.data()) {
            scene_->removeItem(focusedTempBadge_.data());
        }
        delete focusedTempBadge_.data();
        focusedTempBadge_.clear();
    }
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
        } else if (scene_) {
            auto metaIt = occurrenceMetaById_.find(focusedOccurrenceId_);
            if (metaIt != occurrenceMetaById_.end()) {
                const auto& m = metaIt->second;
                auto* temp = new BadgeItem(
                    m.pos, QString::number(m.orderNumber), currentColor_,
                    m.isTurnback, m.isAutoFilled);
                temp->setFocused(true);
                scene_->addItem(temp);
                focusedTempBadge_ = temp;
            }
        }
    }
}

void RouteOverlay::setRoute(const core::ProjectDocument& doc,
                            const core::NetworkLayout& layout,
                            const core::TrainRoute& route,
                            const QColor& color,
                            const std::vector<bool>* autoFilled,
                            const std::vector<std::size_t>* turnbackIndices,
                            SectionPathResolver pathResolver,
                            bool draftPreviewMode) {
    clear();
    if (!scene_ || route.occurrences.empty()) {
        return;
    }

    const QColor drawColor = color.isValid() ? color : QColor("#2563EB");
    currentColor_ = drawColor;

    auto addOverlayItem = [&](QGraphicsObject* item) {
        scene_->addItem(item);
        items_.emplace_back(item);
        bounds_ = bounds_.united(item->sceneBoundingRect());
    };

    // 1. 沿既有真实轨道 QPainterPath 绘制路径区间
    const std::size_t hopCount = std::min(route.sectionIds.size(), route.directions.size());
    const bool showDraftChevrons = draftPreviewMode && hopCount <= 24;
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

        QPainterPath path;
        if (pathResolver) {
            if (auto resolved = pathResolver(sec->id); resolved.has_value() && !resolved->isEmpty()) {
                path = std::move(*resolved);
            }
        }
        if (path.isEmpty()) {
            path = buildFallbackSectionPath(scl, startPos, endPos);
        }

        bool edgeDashed = false;
        if (draftPreviewMode && autoFilled) {
            const bool startAuto = (i < autoFilled->size()) && (*autoFilled)[i];
            const bool endAuto = (i + 1 < autoFilled->size()) && (*autoFilled)[i + 1];
            edgeDashed = startAuto || endAuto;
        }

        addOverlayItem(new OverlayEdgeItem(path, drawColor, draftPreviewMode, edgeDashed));

        if (showDraftChevrons && path.length() > 36.0) {
            const QPointF pStart = path.pointAtPercent(0.0);
            const QPointF pEnd = path.pointAtPercent(1.0);
            const QPointF travelFrom =
                (route.directions[i] == core::TraversalDirection::StartToEnd) ? startPos : endPos;
            const double dist0 = std::hypot(pStart.x() - travelFrom.x(), pStart.y() - travelFrom.y());
            const double dist1 = std::hypot(pEnd.x() - travelFrom.x(), pEnd.y() - travelFrom.y());
            const bool pathReversedVsTravel = (dist1 < dist0);

            const double baseAngle = -path.angleAtPercent(0.5);
            const double angle = pathReversedVsTravel ? (baseAngle + 180.0) : baseAngle;
            addOverlayItem(new OverlayChevronItem(path.pointAtPercent(0.5), angle, drawColor));
        }
    }

    // 2. 识别折返站与可见起终点索引
    std::unordered_set<std::size_t> turnbackSet;
    if (turnbackIndices) {
        turnbackSet.insert(turnbackIndices->begin(), turnbackIndices->end());
    } else if (route.occurrences.size() >= 3) {
        for (std::size_t i = 1; i + 1 < route.occurrences.size(); ++i) {
            if (route.occurrences[i - 1].stationId == route.occurrences[i + 1].stationId) {
                turnbackSet.insert(i);
            }
        }
    }

    std::optional<std::size_t> firstVisibleIdx;
    std::optional<std::size_t> lastVisibleIdx;
    for (std::size_t i = 0; i < route.occurrences.size(); ++i) {
        const auto stIt = layout.stationLayouts.find(route.occurrences[i].stationId);
        if (stIt == layout.stationLayouts.end() || !stIt->second.visible) {
            ++hiddenStationCount_;
            continue;
        }
        if (!firstVisibleIdx.has_value()) {
            firstVisibleIdx = i;
        }
        lastVisibleIdx = i;
    }

    if (!firstVisibleIdx.has_value()) {
        return;
    }

    const bool showAllOrderBadges = draftPreviewMode && route.occurrences.size() <= 12;

    // 收集需要绘制徽标的索引
    struct PendingBadge {
        std::size_t occIndex = 0;
        core::StationID stationId;
        core::OccurrenceID occId;
        QString label;
        QColor color;
        bool isTurnback = false;
        bool isAutoFilled = false;
    };
    std::vector<PendingBadge> pendingBadges;
    std::unordered_map<core::StationID, std::size_t> badgesAtStation;

    for (std::size_t i = 0; i < route.occurrences.size(); ++i) {
        const auto& occ = route.occurrences[i];
        const auto stIt = layout.stationLayouts.find(occ.stationId);
        if (stIt == layout.stationLayouts.end() || !stIt->second.visible) {
            continue;
        }
        const bool isFirst = (i == *firstVisibleIdx);
        const bool isLast = (lastVisibleIdx.has_value() && i == *lastVisibleIdx && i != *firstVisibleIdx);
        const bool isTurnback = turnbackSet.count(i) > 0;
        const bool isAutoFilled = autoFilled && i < autoFilled->size() && (*autoFilled)[i];

        if (!occ.occurrenceId.empty()) {
            occurrenceMetaById_[occ.occurrenceId] = OccurrenceMeta{
                QPointF(stIt->second.pos.x, stIt->second.pos.y - 18.0),
                static_cast<int>(i + 1),
                isTurnback,
                isAutoFilled,
            };
        }

        if (showAllOrderBadges) {
            pendingBadges.push_back(PendingBadge{
                i, occ.stationId, occ.occurrenceId,
                QString::number(i + 1), drawColor, isTurnback, isAutoFilled,
            });
            ++badgesAtStation[occ.stationId];
        } else if (isFirst || isLast || isTurnback) {
            QString label;
            QColor badgeColor = drawColor;
            if (isFirst) {
                label = QStringLiteral("始");
            } else if (isLast) {
                label = QStringLiteral("终");
                badgeColor = drawColor.darker(118);
            } else {
                label = QStringLiteral("折");
            }
            pendingBadges.push_back(PendingBadge{
                i, occ.stationId, occ.occurrenceId,
                std::move(label), badgeColor, isTurnback && !isFirst && !isLast,
                draftPreviewMode && isAutoFilled,
            });
            ++badgesAtStation[occ.stationId];
        }
    }

    std::unordered_map<core::StationID, std::size_t> seenBadgeAtStation;
    for (const auto& pb : pendingBadges) {
        const auto stIt = layout.stationLayouts.find(pb.stationId);
        if (stIt == layout.stationLayouts.end()) continue;
        const std::size_t visitIdx = seenBadgeAtStation[pb.stationId]++;
        const std::size_t totalAtSt = badgesAtStation[pb.stationId];
        const double offsetX =
            (static_cast<double>(visitIdx) - static_cast<double>(totalAtSt - 1) * 0.5) * 22.0;
        const QPointF badgePos(stIt->second.pos.x + offsetX, stIt->second.pos.y - 18.0);

        auto* badge = new BadgeItem(badgePos, pb.label, pb.color, pb.isTurnback, pb.isAutoFilled);
        addOverlayItem(badge);
        ++badgeCount_;
        badgeLabels_.push_back(pb.label);
        if (!pb.occId.empty()) {
            badgeByOccurrence_[pb.occId] = badge;
        }
    }
}

}  // namespace railweave::gui
