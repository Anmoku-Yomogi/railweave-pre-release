#pragma once

#include <cstdint>
#include <limits>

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
class SectionGraphicsItem;

class SectionCasingGraphicsItem final : public QGraphicsItem {
public:
    explicit SectionCasingGraphicsItem(const SectionGraphicsItem& section);
    void sync();
    QRectF boundingRect() const override { return bounds_; }
    QPainterPath shape() const override { return {}; }
    void paint(QPainter*, const QStyleOptionGraphicsItem*, QWidget*) override;

private:
    const SectionGraphicsItem& section_;
    QRectF bounds_;
};

/// 物理区间图元：仅持有 SectionID，粗圆角轨迹 + 单向区间灰色方向箭头。
class SectionGraphicsItem : public QGraphicsItem {
public:
    enum { Type = UserType + 2 };

    SectionGraphicsItem(core::SectionID sectionId, NetworkScene* scene);

    int type() const override { return Type; }
    void setCasingItem(SectionCasingGraphicsItem* item);
    void ensureAdaptiveBoundsForViewZoom();
    void setReachHighlight(double intensity, bool softDim);
    const core::SectionID& sectionId() const { return sectionId_; }
    const QPainterPath& renderedPath() const { return path_; }
    bool isDimmed() const { return dimmed_; }
    bool isSecondary() const { return secondary_; }
    std::uint64_t geometryVersion() const { return geometryVersion_; }
    int adaptivePathBuildCount() const { return adaptivePathBuildCount_; }
    struct SnippetCache {
        std::uint64_t version = 0;
        bool adaptive = false;
        double zoom = -1;
        double bandWidth = -1;
        QPainterPath cachedTrimmedPath;
        std::vector<QPainterPath> cachedBandPaths;
    };
    bool paintPathSnippet(QPainter*, const QStyleOptionGraphicsItem*, double startFraction,
                          double endFraction, bool casingPass, SnippetCache& cache, bool reuse = false) const;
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
    friend class SectionCasingGraphicsItem;
    SectionCasingGraphicsItem* casingItem_ = nullptr;
    struct StrokeGeometry {
        double zoom, baseWidth, width, offset;
        bool adaptive;
        QPainterPath path;
    };
    void paintTrack(QPainter*, const StrokeGeometry&, Qt::PenCapStyle,
                    const std::vector<QPainterPath>* bands = nullptr) const;
    StrokeGeometry strokeGeometry(QPainter*, const QStyleOptionGraphicsItem*) const;

    bool resolveHaloStyle(QColor& outColor, double& outExtra) const;
    void paintHalo(QPainter*, const StrokeGeometry&, Qt::PenCapStyle) const;

    core::SectionID sectionId_;
    core::SectionID mergedMateId_;
    NetworkScene* scene_ = nullptr;

    std::uint64_t geometryVersion_ = 0;
    mutable std::uint64_t cachedAdaptiveVersion_ = 0;
    mutable double cachedAdaptiveOffset_ = std::numeric_limits<double>::quiet_NaN();
    mutable QPainterPath cachedAdaptivePath_;
    mutable std::uint64_t cachedBandsVersion_ = 0;
    mutable bool cachedBandsAdaptive_ = false;
    mutable double cachedBandsZoom_ = -1.0;
    mutable double cachedBandsWidth_ = -1.0;
    mutable double cachedBandsOffset_ = std::numeric_limits<double>::quiet_NaN();
    mutable std::vector<QPainterPath> cachedBandsPaths_;
    mutable int adaptivePathBuildCount_ = 0;
    QPainterPath path_;
    QPainterPath centerPath_;
    QPainterPath hitShape_;
    QRectF baseBounds_;
    double adaptiveExtraPad_ = 0.0;
    QPointF startPos_;
    QPointF endPos_;
    double parallelOffset_ = 0.0;
    bool adaptiveLod_ = true;
    QColor color_{"#E60033"};
    core::SectionDirection direction_ = core::SectionDirection::Bidirectional;
    std::vector<double> arrows_;
    bool merged_ = false;
    bool secondary_ = false;
    double canonicalSign_ = 1;
    std::vector<QColor> bandColors_;
    std::vector<QPointF> centerPoints_;
    QPainterPath offsetPath(double distance) const;
    double lineWidth_ = 3.8;
    bool highlighted_ = false;
    bool dimmed_ = false;
    double reachHighlightIntensity_ = 0.0;
    bool reachHighlightSoftDim_ = false;
    bool mouseHovered_ = false;
};

/// 图元和避让缓存共用的未偏移路径。直线无需填充折线点。
QPainterPath buildSectionCenterPath(QPointF start, QPointF end,
                                    const std::vector<core::Offset2D>& controls,
                                    const std::vector<core::Point2D>& waypoints,
                                    bool reverse, std::vector<QPointF>& points);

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
