#pragma once

#include "core/Data.h"
#include "gui/RenderOptions.h"

#include <QColor>
#include <QGraphicsEllipseItem>
#include <QGraphicsItem>
#include <QPainterPath>
#include <QPointF>
#include <QRectF>
#include <cstddef>
#include <vector>

namespace railweave::gui {

class NetworkScene;

/// 物理区间图元：仅持有 SectionID，粗圆角轨迹 + 单向区间灰色方向箭头。
class SectionGraphicsItem : public QGraphicsItem {
public:
    enum { Type = UserType + 2 };

    SectionGraphicsItem(core::SectionID sectionId, NetworkScene* scene);

    int type() const override { return Type; }
    const core::SectionID& sectionId() const { return sectionId_; }
    bool isMouseHovered() const { return mouseHovered_; }

    void syncFromModel(const core::ProjectDocument& doc,
                       const core::NetworkLayout& layout,
                       const RenderOptions& options,
                       const RenderFilterCache& filterCache,
                       const QPointF& startPos,
                       const QPointF& endPos,
                       const std::vector<core::Offset2D>* overrideControlPoints = nullptr,
                       const std::vector<core::Point2D>* overrideWaypoints = nullptr);

    QRectF boundingRect() const override;
    QPainterPath shape() const override;
    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override;

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;
    void hoverEnterEvent(QGraphicsSceneHoverEvent* event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent* event) override;

private:
    struct ArrowMarker {
        QPointF pos;
        double angleDeg = 0.0;
    };

    void ensureAdaptiveBoundsForViewZoom();

    core::SectionID sectionId_;
    NetworkScene* scene_ = nullptr;

    QPainterPath path_;
    QPainterPath centerPath_;
    QPainterPath hitShape_;
    QRectF baseBounds_;
    double adaptiveExtraPad_ = 0.0;
    QPointF startPos_;
    QPointF endPos_;
    double parallelOffset_ = 0.0;
    bool hasControlPoints_ = false;
    bool hasWaypoints_ = false;
    bool adaptiveLod_ = true;
    LodDisplayConfig lodConfig_;
    QColor color_{"#E60033"};
    core::SectionDirection direction_ = core::SectionDirection::Bidirectional;
    std::vector<ArrowMarker> arrows_;
    std::vector<ArrowMarker> centerArrows_;
    double lineWidth_ = 4.5;
    bool highlighted_ = false;
    bool dimmed_ = false;
    bool mouseHovered_ = false;
};

/// 按固定法向偏移多段中心折线，拐角按夹角斜接平滑（平行复线沿弯曲同步偏移）。
std::vector<QPointF> buildOffsetPolyline(const std::vector<QPointF>& centerPts,
                                         double parallelOffset);

/// 将有序折线拐点生成带小圆角倒角（平滑折线）的 QPainterPath。
QPainterPath buildSmoothPolylinePath(const std::vector<QPointF>& pts,
                                     double cornerRadius = 18.0);

/// 选中区间后显示的贝塞尔曲线控制点或路径锚点手柄。
class ControlPointHandleItem : public QGraphicsEllipseItem {
public:
    enum { Type = UserType + 3 };
    enum class HandleKind {
        BezierControlPoint,
        Waypoint
    };

    ControlPointHandleItem(core::SectionID sectionId,
                           std::size_t cpIndex,
                           NetworkScene* scene,
                           HandleKind kind = HandleKind::BezierControlPoint);

    int type() const override { return Type; }
    HandleKind kind() const { return kind_; }
    const core::SectionID& sectionId() const { return sectionId_; }
    std::size_t cpIndex() const { return cpIndex_; }

    void setUpdatingFromModel(bool flag) { updatingFromModel_ = flag; }

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent* event) override;
    void contextMenuEvent(QGraphicsSceneContextMenuEvent* event) override;

private:
    core::SectionID sectionId_;
    std::size_t cpIndex_ = 0;
    NetworkScene* scene_ = nullptr;
    HandleKind kind_ = HandleKind::BezierControlPoint;
    bool updatingFromModel_ = false;
    QPointF dragStartPos_;
};

}  // namespace railweave::gui
