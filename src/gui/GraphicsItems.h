#pragma once

#include "core/Data.h"

#include <QColor>
#include <QGraphicsEllipseItem>
#include <QGraphicsItem>
#include <QPainterPath>
#include <QPointF>
#include <QString>
#include <optional>
#include <unordered_set>
#include <vector>

namespace railweave::gui {

class NetworkScene;
class StationGraphicsItem;

/// 视图渲染参数（纯视图状态，不污染核心数据）。
struct RenderOptions {
    enum class ColoringMode {
        ByLine,
        BySectionNet,
        Uniform
    };

    ColoringMode coloringMode = ColoringMode::ByLine;
    bool scaleStationByLevel = true;
    std::unordered_set<core::SectionNetID> hiddenNets;
    std::optional<core::LineID> highlightedLineId;
    std::optional<core::SectionNetID> highlightedNetId;
};

/// 车站名称标签图元：作为车站图元的非交互子图元展示主名称与可选副标题，按 StationLayout::labelOffset 定位。
class StationLabelItem : public QGraphicsItem {
public:
    explicit StationLabelItem(StationGraphicsItem* parentStation);

    void setLabels(const QString& title, const QString& subtitle);

    QRectF boundingRect() const override { return bounds_; }
    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override;

private:
    void recomputeBounds();

    QString title_;
    QString subtitle_;
    QRectF bounds_;
};

/// 车站图元：仅持有 StationID，采用地铁/轨道交通示意图风格（白底深边圆点）。
class StationGraphicsItem : public QGraphicsItem {
public:
    enum { Type = UserType + 1 };

    StationGraphicsItem(core::StationID stationId, NetworkScene* scene);

    int type() const override { return Type; }
    const core::StationID& stationId() const { return stationId_; }
    double radius() const { return radius_; }
    NetworkScene* networkScene() const { return scene_; }
    StationLabelItem* labelItem() const { return labelItem_; }

    void syncFromModel(const core::ProjectDocument& doc,
                       const core::NetworkLayout& layout,
                       const RenderOptions& options);

    void setHoverHighlight(bool hover);

    QRectF boundingRect() const override;
    QPainterPath shape() const override;
    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override;

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) override;

private:
    core::StationID stationId_;
    NetworkScene* scene_ = nullptr;
    StationLabelItem* labelItem_ = nullptr;

    double radius_ = 6.5;
    int level_ = 0;
    bool highlighted_ = false;
    bool hoverHighlight_ = false;
    bool updatingFromModel_ = false;
    QPointF dragStartPos_;
};

/// 物理区间图元：仅持有 SectionID，粗圆角轨迹 + 单向区间灰色方向箭头。
class SectionGraphicsItem : public QGraphicsItem {
public:
    enum { Type = UserType + 2 };

    SectionGraphicsItem(core::SectionID sectionId, NetworkScene* scene);

    int type() const override { return Type; }
    const core::SectionID& sectionId() const { return sectionId_; }

    void syncFromModel(const core::ProjectDocument& doc,
                       const core::NetworkLayout& layout,
                       const RenderOptions& options,
                       const QPointF& startPos,
                       const QPointF& endPos,
                       const std::vector<core::Offset2D>* overrideControlPoints = nullptr);

    QRectF boundingRect() const override;
    QPainterPath shape() const override;
    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override;

private:
    struct ArrowMarker {
        QPointF pos;
        double angleDeg = 0.0;
    };

    core::SectionID sectionId_;
    NetworkScene* scene_ = nullptr;

    QPainterPath path_;
    QPainterPath hitShape_;
    QColor color_{"#E60033"};
    core::SectionDirection direction_ = core::SectionDirection::Bidirectional;
    std::vector<ArrowMarker> arrows_;
    double lineWidth_ = 4.5;
    bool highlighted_ = false;
    bool dimmed_ = false;
};

/// 选中区间后显示的贝塞尔曲线控制点手柄。
class ControlPointHandleItem : public QGraphicsEllipseItem {
public:
    enum { Type = UserType + 3 };

    ControlPointHandleItem(core::SectionID sectionId,
                           std::size_t cpIndex,
                           NetworkScene* scene);

    int type() const override { return Type; }
    const core::SectionID& sectionId() const { return sectionId_; }
    std::size_t cpIndex() const { return cpIndex_; }

    void setUpdatingFromModel(bool flag) { updatingFromModel_ = flag; }

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent* event) override;

private:
    core::SectionID sectionId_;
    std::size_t cpIndex_ = 0;
    NetworkScene* scene_ = nullptr;
    bool updatingFromModel_ = false;
    QPointF dragStartPos_;
};

}  // namespace railweave::gui
