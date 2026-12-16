#include "gui/LineBadgeGraphicsItem.h"

#include <QFont>
#include <QFontMetricsF>
#include <QPainter>
#include <QPen>
#include <algorithm>
#include <cmath>

namespace railweave::gui {

// ============================================================================
// LineBadgeGraphicsItem
// ============================================================================

LineBadgeGraphicsItem::LineBadgeGraphicsItem(core::LineID lineId, QGraphicsItem* parent)
    : QGraphicsItem(parent), lineId_(std::move(lineId)) {
    setAcceptedMouseButtons(Qt::NoButton);
    setZValue(28.0);
}

void LineBadgeGraphicsItem::syncBadge(const QString& name,
                                      const QColor& lineColor,
                                      const QPointF& anchorPos,
                                      const QPointF& unitNormal,
                                      bool highlighted,
                                      bool dimmed,
                                      bool adaptiveLod,
                                      const QString& parentLineName) {
    text_ = name;
    parentLineName_ = parentLineName.trimmed();
    borderColor_ = lineColor.isValid() ? lineColor : QColor("#E60033");
    anchorPos_ = anchorPos;
    unitNormal_ = unitNormal;
    highlighted_ = highlighted;
    dimmed_ = dimmed;
    adaptiveLod_ = adaptiveLod;
    syncEffectiveAdaptiveState();
    updateGeometry();
    update();
}

void LineBadgeGraphicsItem::setCurrentZoom(double zoom) {
    const double clamped = std::max(0.005, zoom);
    if (std::abs(currentZoom_ - clamped) < 1e-4) return;
    currentZoom_ = clamped;
    syncEffectiveAdaptiveState();
}

bool LineBadgeGraphicsItem::isEffectiveAdaptiveLod() const {
    return isAdaptiveZoomActive(adaptiveLod_, currentZoom_);
}

void LineBadgeGraphicsItem::syncEffectiveAdaptiveState() {
    const bool eff = isEffectiveAdaptiveLod();
    if (flags().testFlag(ItemIgnoresTransformations) != eff) {
        prepareGeometryChange();
        setFlag(ItemIgnoresTransformations, eff);
    }
}

void LineBadgeGraphicsItem::updateGeometry() {
    prepareGeometryChange();
    if (isBranchBadge()) {
        QFont fParent;
        fParent.setPointSizeF(7.2);
        QFont fChild;
        fChild.setPointSizeF(8.0);
        fChild.setWeight(QFont::DemiBold);
        const QFontMetricsF fmParent(fParent);
        const QFontMetricsF fmChild(fChild);
        const QString sep = QStringLiteral(" · ");
        const qreal textW = fmParent.horizontalAdvance(parentLineName_) +
                            fmParent.horizontalAdvance(sep) + fmChild.horizontalAdvance(text_);
        const qreal padX = 6.5;
        const qreal padY = 2.2;
        const qreal dotGap = 6.0;
        const qreal w = std::max<qreal>(30.0, textW) + padX * 2.0 + dotGap;
        const qreal h = std::max(fmChild.height(), fmParent.height()) + padY * 2.0;
        badgeRect_ = QRectF(-w * 0.5, -h * 0.5, w, h);
        return;
    }

    QFont font;
    font.setPointSizeF(9.5);
    font.setWeight(QFont::Bold);
    const QFontMetricsF fm(font);
    const qreal padX = 9.0;
    const qreal padY = 4.0;
    const qreal textW = std::max<qreal>(22.0, fm.horizontalAdvance(text_));
    const qreal w = textW + padX * 2.0 + 4.0;
    const qreal h = fm.height() + padY * 2.0;
    badgeRect_ = QRectF(-w * 0.5, -h * 0.5, w, h);
}

QRectF LineBadgeGraphicsItem::boundingRect() const {
    return badgeRect_.adjusted(-4.0, -4.0, 4.0, 4.0);
}

void LineBadgeGraphicsItem::paint(QPainter* painter,
                                  const QStyleOptionGraphicsItem*,
                                  QWidget*) {
    if (text_.isEmpty()) return;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::TextAntialiasing, true);

    if (dimmed_) {
        painter->setOpacity(0.28);
    }

    const QRectF& localBox = badgeRect_;

    if (isBranchBadge()) {
        // 支线次级路旁标牌：更紧凑圆角方框 + 虚线边缘线色 + 左侧小圆点 + 主线名前缀标识
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(15, 23, 42, 16));
        painter->drawRoundedRect(localBox.translated(0.6, 0.9), 4.0, 4.0);

        painter->setBrush(QColor("#FFFFFF"));
        painter->drawRoundedRect(localBox, 4.0, 4.0);
        painter->setBrush(QColor(borderColor_.red(), borderColor_.green(), borderColor_.blue(), 16));
        QPen dashPen(borderColor_, highlighted_ ? 2.0 : 1.5, Qt::CustomDashLine, Qt::RoundCap,
                     Qt::RoundJoin);
        dashPen.setDashPattern({3.6, 2.0});
        painter->setPen(dashPen);
        painter->drawRoundedRect(localBox, 4.0, 4.0);

        const QPointF dotCenter(localBox.left() + 6.5, localBox.center().y());
        painter->setPen(Qt::NoPen);
        painter->setBrush(borderColor_);
        painter->drawEllipse(dotCenter, 2.2, 2.2);

        QFont fParent;
        fParent.setPointSizeF(7.2);
        QFont fChild;
        fChild.setPointSizeF(8.0);
        fChild.setWeight(QFont::DemiBold);
        const QFontMetricsF fmParent(fParent);
        const QFontMetricsF fmChild(fChild);
        const QString sep = QStringLiteral(" · ");
        const qreal wParent = fmParent.horizontalAdvance(parentLineName_);
        const qreal wSep = fmParent.horizontalAdvance(sep);
        const qreal wChild = fmChild.horizontalAdvance(text_);
        const qreal totalW = wParent + wSep + wChild;

        const QRectF textBox = localBox.adjusted(9.5, 0.0, -3.5, 0.0);
        const qreal startX = textBox.left() + std::max<qreal>(0.0, (textBox.width() - totalW) * 0.5);
        const qreal baseY = textBox.center().y() + (fmChild.ascent() - fmChild.descent()) * 0.5;

        painter->setFont(fParent);
        painter->setPen(QColor("#64748B"));
        painter->drawText(QPointF(startX, baseY), parentLineName_);
        painter->setPen(QColor("#94A3B8"));
        painter->drawText(QPointF(startX + wParent, baseY), sep);

        painter->setFont(fChild);
        painter->setPen(QColor("#0F172A"));
        painter->drawText(QPointF(startX + wParent + wSep, baseY), text_);

        painter->restore();
        return;
    }

    // 主线标志牌：轻量柔和阴影 + 纯白圆角方框 + 边缘实线标志色描边 + 左侧粗色条
    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor(15, 23, 42, 24));
    painter->drawRoundedRect(localBox.translated(0.8, 1.2), 5.0, 5.0);

    painter->setBrush(QColor("#FFFFFF"));
    painter->setPen(QPen(borderColor_, highlighted_ ? 2.6 : 2.1, Qt::SolidLine, Qt::RoundCap,
                         Qt::RoundJoin));
    painter->drawRoundedRect(localBox, 5.0, 5.0);

    const qreal stripW = 3.2;
    const QRectF leftStrip(localBox.left() + 2.4, localBox.top() + 3.0,
                           stripW, std::max<qreal>(4.0, localBox.height() - 6.0));
    painter->setPen(Qt::NoPen);
    painter->setBrush(borderColor_);
    painter->drawRoundedRect(leftStrip, 1.5, 1.5);

    QFont font;
    font.setPointSizeF(9.5);
    font.setWeight(QFont::Bold);
    painter->setFont(font);
    painter->setPen(QColor("#0F172A"));
    const QRectF textBox = localBox.adjusted(5.5, 0.0, -2.0, 0.0);
    painter->drawText(textBox, Qt::AlignCenter, text_);

    painter->restore();
}

}  // namespace railweave::gui
