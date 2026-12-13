#pragma once

#include "core/Data.h"

#include <QColor>
#include <QFont>
#include <QGraphicsEllipseItem>
#include <QGraphicsItem>
#include <QPainterPath>
#include <QPointF>
#include <QString>
#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace railweave::gui {

class NetworkScene;
class StationGraphicsItem;

enum class StationVisualTier {
    T1_Hub = 1,
    T2_Backbone = 2,
    T3_Regular = 3,
    T4_SignalBox = 4
};

struct LodThresholds {
    static constexpr double kOverviewMaxZoom = 0.25;
    static constexpr double kMidMaxZoom = 0.70;
    static constexpr double kSignalBoxMinZoom = 0.80;
    static constexpr double kArrowMinZoom = 0.45;
    static constexpr double kAdaptiveMaxZoom = 1.0;
    static constexpr double kDampingAlpha = 0.45;
};

/// 可由用户自定义的缩小阶段站名与等级 LOD 策略（仅在 zoom < 1.0 时生效）。
struct LodDisplayConfig {
    int overviewMinLevel = 7;   ///< 全局俯瞰阶段最低显示站名等级（0..10，11 表示该阶段全部隐藏）
    int midMinLevel = 4;        ///< 中景阶段最低显示站名等级（0..10，11 表示该阶段全部隐藏）
    int nearMinLevel = 0;       ///< 近景缩小阶段最低显示站名等级（0..10，11 表示该阶段全部隐藏）
    double overviewMaxZoom = LodThresholds::kOverviewMaxZoom;    ///< 远景与中景分界缩放比例（同时作为禁止框选切平移阈值）
    double midMaxZoom = LodThresholds::kMidMaxZoom;              ///< 中景与近景分界缩放比例
    double nearMaxZoom = 1.0;                                    ///< 近景与全显分界缩放比例（≥此比例显示全部普通站名）
    double signalBoxMinZoom = LodThresholds::kSignalBoxMinZoom;  ///< 信号场站名开始显示的缩放比例
    bool autoPromoteJunctions = true;  ///< 换乘站 (>=2条线) 自动归入枢纽、分叉站 (>=3邻站) 自动归入骨干

    void normalize() {
        overviewMinLevel = std::clamp(overviewMinLevel, 0, 11);
        midMinLevel = std::clamp(midMinLevel, 0, 11);
        nearMinLevel = std::clamp(nearMinLevel, 0, 11);
        overviewMaxZoom = std::clamp(overviewMaxZoom, 0.05, 3.0);
        const double minMid = std::min(4.0, overviewMaxZoom + 0.05);
        midMaxZoom = std::clamp(midMaxZoom, minMid, 4.0);
        const double minNear = std::min(5.0, midMaxZoom + 0.05);
        nearMaxZoom = std::clamp(nearMaxZoom, minNear, 5.0);
        signalBoxMinZoom = std::clamp(signalBoxMinZoom, 0.05, 5.0);
    }

    bool operator==(const LodDisplayConfig& o) const {
        return overviewMinLevel == o.overviewMinLevel &&
               midMinLevel == o.midMinLevel &&
               nearMinLevel == o.nearMinLevel &&
               std::abs(overviewMaxZoom - o.overviewMaxZoom) < 1e-6 &&
               std::abs(midMaxZoom - o.midMaxZoom) < 1e-6 &&
               std::abs(nearMaxZoom - o.nearMaxZoom) < 1e-6 &&
               std::abs(signalBoxMinZoom - o.signalBoxMinZoom) < 1e-6 &&
               autoPromoteJunctions == o.autoPromoteJunctions;
    }

    bool operator!=(const LodDisplayConfig& o) const { return !(*this == o); }
};

inline bool isAdaptiveZoomActive(bool adaptiveLodEnabled, double zoom) {
    return adaptiveLodEnabled && zoom < (LodThresholds::kAdaptiveMaxZoom - 1e-4);
}

inline double computeDampedScreenSize(double basePx,
                                      double zoom,
                                      double minPx,
                                      double maxPx,
                                      double alpha = LodThresholds::kDampingAlpha) {
    const double z = std::max(0.005, zoom);
    return std::clamp(basePx * std::pow(z, alpha), minPx, maxPx);
}

inline QPointF computeAdaptiveLabelScreenPush(const QPointF& labelOffset,
                                              double zoom,
                                              double dotRadiusScreen) {
    if (zoom >= 0.99) return QPointF(0.0, 0.0);
    const QPointF rawScreen(labelOffset.x() * zoom, labelOffset.y() * zoom);
    const double dist = std::hypot(rawScreen.x(), rawScreen.y());
    const double minClearance = dotRadiusScreen + 5.0;
    if (dist >= minClearance) return QPointF(0.0, 0.0);
    const QPointF dir = (dist > 1e-3) ? (rawScreen / dist) : QPointF(0.707, -0.707);
    return dir * (minClearance - dist);
}

/// 视图渲染参数（纯视图状态，不污染核心数据）。
struct RenderOptions {
    enum class ColoringMode {
        ByLine,
        BySectionNet,
        Uniform
    };

    ColoringMode coloringMode = ColoringMode::ByLine;
    bool scaleStationByLevel = true;
    bool showStationNames = true;
    bool showLabelLeaderLines = true;
    bool showLineNames = true;
    bool showSignalBoxes = true;
    bool showSignalBoxNames = true;
    bool abbreviateSignalBoxNames = false;
    bool adaptiveLod = true;
    LodDisplayConfig lodConfig;
    std::unordered_set<core::SectionNetID> hiddenNets;
    std::unordered_set<core::LineID> hiddenLines;
    std::optional<core::LineID> highlightedLineId;
    std::optional<core::SectionNetID> highlightedNetId;

    bool operator==(const RenderOptions& o) const {
        return coloringMode == o.coloringMode &&
               scaleStationByLevel == o.scaleStationByLevel &&
               showStationNames == o.showStationNames &&
               showLabelLeaderLines == o.showLabelLeaderLines &&
               showLineNames == o.showLineNames &&
               showSignalBoxes == o.showSignalBoxes &&
               showSignalBoxNames == o.showSignalBoxNames &&
               abbreviateSignalBoxNames == o.abbreviateSignalBoxNames &&
               adaptiveLod == o.adaptiveLod &&
               lodConfig == o.lodConfig &&
               hiddenNets == o.hiddenNets &&
               hiddenLines == o.hiddenLines &&
               highlightedLineId == o.highlightedLineId &&
               highlightedNetId == o.highlightedNetId;
    }

    bool operator!=(const RenderOptions& o) const { return !(*this == o); }
};

/// 预建渲染筛选与线路归属索引缓存（单次 O(L × |line|) 构建，供批量 syncFromModel 达到 O(1) 查找）。
struct RenderFilterCache {
    std::unordered_map<core::StationID, std::vector<core::LineID>> stationLines;
    std::unordered_map<core::SectionID, std::vector<core::LineID>> sectionLines;
    std::unordered_set<core::StationID> hiddenStations;
    std::unordered_set<core::SectionID> hiddenSections;
    std::unordered_map<core::SectionID, core::LineID> primaryLineBySection;
};

RenderFilterCache buildRenderFilterCache(const core::ProjectDocument& doc,
                                         const RenderOptions& opts);

/// 判断指定物理区间/节点是否在当前线路多选显示筛选下被隐藏。
bool isSectionHiddenByLineFilter(const core::RailwayNetwork& net,
                                 const core::SectionID& sectionId,
                                 const std::unordered_set<core::LineID>& hiddenLines);
bool isStationHiddenByLineFilter(const core::RailwayNetwork& net,
                                 const core::StationID& stationId,
                                 const std::unordered_set<core::LineID>& hiddenLines);

/// 车站名称标签图元：作为车站图元的非交互子图元展示主名称与可选副标题，按 StationLayout::labelOffset 定位。
class StationLabelItem : public QGraphicsItem {
public:
    explicit StationLabelItem(StationGraphicsItem* parentStation);

    void setLabels(const QString& title, const QString& subtitle);
    void setSignalBoxStyle(bool isSignalBox);
    void setAdaptiveLod(bool enabled);
    void setVisualTier(StationVisualTier tier);
    void setMidMaxZoom(double midMaxZoom);
    void setCurrentZoom(double zoom);
    void setLeaderLineEnabled(bool enabled);
    bool isSignalBoxStyle() const { return isSignalBox_; }
    bool isAdaptiveLod() const { return adaptiveLod_; }
    bool isEffectiveAdaptiveLod() const;
    bool leaderLineEnabled() const { return leaderLineEnabled_; }
    const QString& titleText() const { return title_; }
    const QString& subtitleText() const { return subtitle_; }
    QRectF textRect() const { return textBounds_; }

    QRectF boundingRect() const override { return bounds_; }
    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override;

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;

private:
    struct LeaderLineGeom {
        bool active = false;
        QPointF start;
        QPointF end;
    };

    void ensureMetricsCache() const;
    void recomputeBounds();
    void syncEffectiveAdaptiveState();
    LeaderLineGeom computeLeaderLine(const QPointF& push) const;

    StationGraphicsItem* parentStation_ = nullptr;
    QString title_;
    QString subtitle_;
    bool isSignalBox_ = false;
    bool adaptiveLod_ = true;
    bool leaderLineEnabled_ = true;
    StationVisualTier visualTier_ = StationVisualTier::T3_Regular;
    double midMaxZoom_ = LodThresholds::kMidMaxZoom;
    double currentZoom_ = 1.0;
    QRectF textBounds_;
    QRectF bounds_;

    mutable QFont cachedMainFont_;
    mutable QFont cachedSubFont_;
    mutable QRectF cachedMainTextRect_;
    mutable QRectF cachedSubTextRect_;
    mutable double cachedMainAscent_ = 0.0;
    mutable double cachedMainHeight_ = 0.0;
    mutable double cachedSubAscent_ = 0.0;
    mutable double cachedSubHeight_ = 0.0;
    mutable double cachedMainFontPt_ = -1.0;
    mutable bool cachedMainBold_ = false;
    mutable bool cachedSignalBoxStyle_ = false;
    mutable bool cachedMetricsValid_ = false;
};

/// 车站图元：仅持有 StationID，采用地铁/轨道交通示意图风格（白底深边圆点）。
class StationGraphicsItem : public QGraphicsItem {
public:
    enum { Type = UserType + 1 };

    StationGraphicsItem(core::StationID stationId, NetworkScene* scene);

    int type() const override { return Type; }
    const core::StationID& stationId() const { return stationId_; }
    double radius() const { return radius_; }
    double dampedScreenRadius(double zoom) const;
    int stationLevel() const { return level_; }
    StationVisualTier visualTier() const { return visualTier_; }
    bool isSignalBox() const { return isSignalBox_; }
    bool hasInterlockingRules() const { return hasInterlockingRules_; }
    bool isLocked() const { return locked_; }
    bool isKeyObject() const { return keyObject_; }
    bool isHighlighted() const { return highlighted_; }
    bool isHoverHighlighted() const { return hoverHighlight_ || mouseHovered_; }
    bool isMouseHovered() const { return mouseHovered_; }
    NetworkScene* networkScene() const { return scene_; }
    StationLabelItem* labelItem() const { return labelItem_; }

    void syncFromModel(const core::ProjectDocument& doc,
                       const core::NetworkLayout& layout,
                       const RenderOptions& options,
                       const RenderFilterCache* filterCache = nullptr);

    void setHoverHighlight(bool hover);
    void setKeyObject(bool key);
    void setPreviewPosDirect(const QPointF& p);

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
    void hoverEnterEvent(QGraphicsSceneHoverEvent* event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent* event) override;

private:
    void ensureAdaptiveBoundsForViewZoom();

    core::StationID stationId_;
    NetworkScene* scene_ = nullptr;
    StationLabelItem* labelItem_ = nullptr;

    double radius_ = 6.5;
    double adaptiveBoundPad_ = 0.0;
    int level_ = 0;
    StationVisualTier visualTier_ = StationVisualTier::T3_Regular;
    bool adaptiveLod_ = true;
    LodDisplayConfig lodConfig_;
    bool isSignalBox_ = false;
    bool hasInterlockingRules_ = false;
    bool locked_ = false;
    bool keyObject_ = false;
    bool highlighted_ = false;
    bool hoverHighlight_ = false;
    bool mouseHovered_ = false;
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
    bool isMouseHovered() const { return mouseHovered_; }

    void syncFromModel(const core::ProjectDocument& doc,
                       const core::NetworkLayout& layout,
                       const RenderOptions& options,
                       const QPointF& startPos,
                       const QPointF& endPos,
                       const std::vector<core::Offset2D>* overrideControlPoints = nullptr,
                       const std::vector<core::Point2D>* overrideWaypoints = nullptr,
                       const RenderFilterCache* filterCache = nullptr);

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

/// 现代铁路图风格线路名称路旁标志牌（白底圆角方框 + 边缘线路标志色）。
class LineBadgeGraphicsItem : public QGraphicsItem {
public:
    enum { Type = UserType + 4 };

    explicit LineBadgeGraphicsItem(core::LineID lineId, QGraphicsItem* parent = nullptr);

    int type() const override { return Type; }
    const core::LineID& lineId() const { return lineId_; }

    void syncBadge(const QString& name,
                   const QColor& lineColor,
                   const QPointF& anchorPos,
                   const QPointF& unitNormal,
                   bool highlighted,
                   bool dimmed,
                   bool adaptiveLod,
                   const QString& parentLineName = QString());
    void setCurrentZoom(double zoom);
    bool isEffectiveAdaptiveLod() const;
    bool isBranchBadge() const { return !parentLineName_.isEmpty(); }
    const QString& parentLineName() const { return parentLineName_; }
    const QPointF& anchorPos() const { return anchorPos_; }
    const QPointF& unitNormal() const { return unitNormal_; }
    const QRectF& badgeRect() const { return badgeRect_; }

    QRectF boundingRect() const override;
    void paint(QPainter* painter,
               const QStyleOptionGraphicsItem* option,
               QWidget* widget) override;

private:
    void syncEffectiveAdaptiveState();
    void updateGeometry();

    core::LineID lineId_;
    QString text_;
    QString parentLineName_;
    QColor borderColor_{"#E60033"};
    QPointF anchorPos_;
    QPointF unitNormal_{0.0, -1.0};
    double currentZoom_ = 1.0;
    bool adaptiveLod_ = true;
    bool highlighted_ = false;
    bool dimmed_ = false;
    QRectF badgeRect_;
};

}  // namespace railweave::gui
