#pragma once

#include "core/Data.h"
#include "gui/RenderOptions.h"

#include <QColor>
#include <QGraphicsItem>
#include <QPointF>
#include <QRectF>
#include <QString>

namespace railweave::gui {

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
