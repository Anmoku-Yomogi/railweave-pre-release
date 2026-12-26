#pragma once

#include "core/Data.h"
#include "gui/RenderOptions.h"

#include <QFont>
#include <QGraphicsItem>
#include <QPainterPath>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <optional>

namespace railweave::gui {

class NetworkScene;
class StationGraphicsItem;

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
    void refreshStationGeometry();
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
    QPointF labelPush() const;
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
    bool isModelVisible() const { return modelVisible_; }
    bool isLodHidden() const { return lodHidden_; }
    void setLodHidden(bool hidden);
    void setSelected(bool selected);
    const core::StationID& stationId() const { return stationId_; }
    void setTransferVisualOffset(const QPointF& sceneOffset, const QPointF& clusterOutwardDir = {});
    QPointF transferVisualOffset() const { return transferVisualOffset_; }
    QPointF clusterOutwardDir() const { return clusterOutwardDir_; }
    double outerRadius(double zoom) const;
    double pillSceneExtension(double zoom) const;
    double radius() const { return radius_; }
    bool isPillShape() const { return isPillShape_; }
    double pillHalfSpan() const { return pillSceneHalfSpan_; }
    double pillAngleDeg() const { return pillAngleDeg_; }
    double dampedScreenRadius(double zoom) const;
    int stationLevel() const { return level_; }
    StationVisualTier visualTier() const { return visualTier_; }
    bool isSignalBox() const { return isSignalBox_; }
    bool isDepot() const { return isDepot_; }
    bool hasInterlockingRules() const { return hasInterlockingRules_; }
    bool isLocked() const { return locked_; }
    bool isHighlighted() const { return highlighted_; }
    bool isDimmed() const { return dimmed_; }
    bool isRoutePassed() const { return routePassed_; }
    bool isHoverHighlighted() const { return hoverHighlight_ || mouseHovered_; }
    bool isMouseHovered() const { return mouseHovered_; }
    NetworkScene* networkScene() const { return scene_; }
    StationLabelItem* labelItem() const { return labelItem_; }

    void syncFromModel(const core::ProjectDocument& doc,
                       const core::NetworkLayout& layout,
                       const RenderOptions& options,
                       const RenderFilterCache& filterCache);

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
    friend class StationLabelItem;
    double pillExtension(double zoom) const;
    void ensureAdaptiveBoundsForViewZoom();

    bool modelVisible_ = true;
    bool lodHidden_ = false;
    core::StationID stationId_;
    NetworkScene* scene_ = nullptr;
    StationLabelItem* labelItem_ = nullptr;

    QPointF transferVisualOffset_;
    QPointF clusterOutwardDir_;
    double radius_ = 6.5;
    bool isPillShape_ = false;
    bool hasStraightTracks_ = false;
    double pillSceneHalfSpan_ = 0.0;
    double pillAngleDeg_ = 0.0;
    double adaptiveBoundPad_ = 0.0;
    int level_ = 0;
    StationVisualTier visualTier_ = StationVisualTier::T3_Regular;
    bool adaptiveLod_ = true;
    LodDisplayConfig lodConfig_;
    bool isSignalBox_ = false;
    bool isDepot_ = false;
    bool hasInterlockingRules_ = false;
    bool locked_ = false;
    bool keyObject_ = false;
    bool highlighted_ = false;
    bool dimmed_ = false;
    bool routePassed_ = false;
    std::optional<QColor> routeHighlightColor_;
    bool hoverHighlight_ = false;
    bool mouseHovered_ = false;
    bool updatingFromModel_ = false;
    QPointF dragStartPos_;
};

}  // namespace railweave::gui
