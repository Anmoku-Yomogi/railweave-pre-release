#include "gui/SignalBoxCanvasWidget.h"

#include "gui/QtSessionBridge.h"

#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPolygonF>
#include <algorithm>
#include <cmath>
#include <map>

namespace railweave::gui {

SignalBoxCanvasWidget::SignalBoxCanvasWidget(SignalBoxEditorDialog* owner, QWidget* parent)
    : QWidget(parent), owner_(owner) {
    setMinimumSize(540, 440);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setStyleSheet(QStringLiteral("background: #F8FAFC; border: 1px solid #CBD5E1; border-radius: 8px;"));
}

void SignalBoxCanvasWidget::refreshGeometryCache() {
    update();
}

void SignalBoxCanvasWidget::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    p.fillRect(rect(), QColor("#F8FAFC"));

    recomputePortPositions();

    const QPointF center(width() * 0.5, height() * 0.5);
    const double hubR = hubRadius();

    // 1. 先绘制连接通道外臂与邻站卡片
    struct NeighborGroupBox {
        QString name;
        double angle = 0.0;
        QPointF anchorPos;
    };
    std::map<core::StationID, NeighborGroupBox> neighborCards;
    for (const auto& port : owner_->ports_) {
        if (neighborCards.find(port.neighborId) == neighborCards.end()) {
            const double cardR = outerCardRadius();
            neighborCards[port.neighborId] = NeighborGroupBox{
                QtSessionBridge::toQString(port.neighborName),
                port.angleRad,
                QPointF(center.x() + cardR * std::cos(port.angleRad),
                        center.y() + cardR * std::sin(port.angleRad))};
        }
    }

    // 2. 绘制外围物理区间线与方向箭头
    for (const auto& pg : portGeom_) {
        QPen lanePen(pg.port->netColor, 3.0, Qt::SolidLine, Qt::RoundCap);
        p.setPen(lanePen);
        p.drawLine(pg.outerTip, pg.hubEdgeAnchor);

        // 在通道中段绘制方向标识
        const QPointF mid = (pg.outerTip + pg.hubEdgeAnchor) * 0.5;
        const QPointF dirVec(std::cos(pg.port->angleRad), std::sin(pg.port->angleRad));
        if (pg.port->direction == core::SectionDirection::Bidirectional) {
            drawArrowTip(p, mid + dirVec * 6.0, dirVec, pg.port->netColor, 5.0);
            drawArrowTip(p, mid - dirVec * 6.0, -dirVec, pg.port->netColor, 5.0);
        } else if (pg.port->canEnter && !pg.port->canLeave) {
            drawArrowTip(p, mid, -dirVec, pg.port->netColor, 6.0);
        } else if (pg.port->canLeave && !pg.port->canEnter) {
            drawArrowTip(p, mid, dirVec, pg.port->netColor, 6.0);
        }
    }

    // 3. 中央信号场/枢纽圆盘背景
    p.setPen(QPen(owner_->isSignalBox_ ? QColor("#0F766E") : QColor("#334155"), 2.4));
    p.setBrush(QColor("#FFFFFF"));
    p.drawEllipse(center, hubR, hubR);

    p.setPen(QPen(QColor("#E2E8F0"), 1.0, Qt::DashLine));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(center, hubR - 14.0, hubR - 14.0);

    // 4. 收集与绘制所有允许通行的贝塞尔联络线
    const bool focusActive =
        !lockedEntry_.empty() || !hoveredEntry_.empty() || !hoveredExit_.empty() ||
        !hoveredCurve_.first.empty();

    auto isCurveHighlighted = [this](const core::SectionID& inId,
                                     const core::SectionID& outId) -> bool {
        if (!lockedEntry_.empty()) return inId == lockedEntry_;
        if (!hoveredCurve_.first.empty()) {
            return hoveredCurve_.first == inId && hoveredCurve_.second == outId;
        }
        if (!hoveredEntry_.empty()) return inId == hoveredEntry_;
        if (!hoveredExit_.empty()) return outId == hoveredExit_;
        return false;
    };

    // 先画非高亮线（降噪 15%），再画高亮线
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto& inPg : portGeom_) {
            if (!inPg.hasEntry) continue;
            for (const auto& outPg : portGeom_) {
                if (!outPg.hasExit) continue;
                const core::SectionID& inId = inPg.port->sectionId;
                const core::SectionID& outId = outPg.port->sectionId;
                if (inId == outId) continue;
                if (!owner_->computeIsAllowed(inId, outId)) continue;

                const bool hi = isCurveHighlighted(inId, outId);
                if ((pass == 0 && hi) || (pass == 1 && !hi)) continue;

                const QPainterPath path = makeTransitionPath(inPg.entryPos, outPg.exitPos, center);
                QColor col = inPg.port->entryColor;
                if (focusActive && !hi) {
                    col.setAlpha(38);  // 15% 透明度降噪
                } else {
                    col.setAlpha(hi ? 245 : 205);
                }
                const double w = hi ? 3.2 : 2.1;
                p.setPen(QPen(col, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.setBrush(Qt::NoBrush);
                p.drawPath(path);

                // 出口末端方向小箭头
                const QPointF endPt = path.pointAtPercent(0.88);
                const QPointF tan = outPg.exitPos - endPt;
                const double len = std::hypot(tan.x(), tan.y());
                if (len > 1e-3) {
                    drawArrowTip(p, outPg.exitPos - (tan / len) * 8.5, tan / len, col,
                                 hi ? 5.8 : 4.6);
                }
            }
        }
    }

    // 5. 拖拽实时预览线
    if (draggingFromEntry_ && !dragSourceEntry_.empty()) {
        if (const auto* src = findPortGeom(dragSourceEntry_); src && src->hasEntry) {
            const QPointF targetPt =
                (!hoveredExit_.empty() && findPortGeom(hoveredExit_) &&
                 hoveredExit_ != dragSourceEntry_)
                    ? findPortGeom(hoveredExit_)->exitPos
                    : dragCursorPos_;
            const QPainterPath previewPath = makeTransitionPath(src->entryPos, targetPt, center);
            QColor prevCol = src->port->entryColor;
            prevCol.setAlpha(220);
            p.setPen(QPen(prevCol, 2.6, Qt::DashLine, Qt::RoundCap));
            p.setBrush(Qt::NoBrush);
            p.drawPath(previewPath);
        }
    }

    // 6. 绘制入口实心圆点与出口空心靶环
    for (const auto& pg : portGeom_) {
        if (pg.hasEntry) {
            const bool active =
                (lockedEntry_ == pg.port->sectionId) ||
                (dragSourceEntry_ == pg.port->sectionId) ||
                (hoveredEntry_ == pg.port->sectionId);
            const double r = active ? 8.2 : 6.6;
            if (active) {
                QColor glow = pg.port->entryColor;
                glow.setAlpha(85);
                p.setPen(Qt::NoPen);
                p.setBrush(glow);
                p.drawEllipse(pg.entryPos, r + 4.0, r + 4.0);
            }
            p.setPen(QPen(QColor("#FFFFFF"), 1.8));
            p.setBrush(pg.port->entryColor);
            p.drawEllipse(pg.entryPos, r, r);
        }
        if (pg.hasExit) {
            const bool active = (hoveredExit_ == pg.port->sectionId);
            const double r = active ? 8.0 : 6.5;
            p.setPen(QPen(active ? QColor("#2563EB") : QColor("#0F172A"), active ? 2.4 : 2.0));
            p.setBrush(QColor("#FFFFFF"));
            p.drawEllipse(pg.exitPos, r, r);
            p.setPen(Qt::NoPen);
            p.setBrush(active ? QColor("#2563EB") : QColor("#64748B"));
            p.drawEllipse(pg.exitPos, 2.4, 2.4);
        }
    }

    // 7. 绘制邻站名片标签
    QFont cardFont = font();
    cardFont.setPointSizeF(9.0);
    cardFont.setBold(true);
    p.setFont(cardFont);
    const QFontMetrics fm(cardFont);
    for (const auto& [_, card] : neighborCards) {
        const QRect textRect = fm.boundingRect(card.name);
        const QRectF pill(card.anchorPos.x() - textRect.width() * 0.5 - 10.0,
                          card.anchorPos.y() - textRect.height() * 0.5 - 5.0,
                          textRect.width() + 20.0, textRect.height() + 10.0);
        p.setPen(QPen(QColor("#CBD5E1"), 1.2));
        p.setBrush(QColor("#FFFFFF"));
        p.drawRoundedRect(pill, 6.0, 6.0);
        p.setPen(QColor("#0F172A"));
        p.drawText(pill, Qt::AlignCenter, card.name);
    }

    // 8. 左上角简洁操作图例提示
    QFont hintFont = font();
    hintFont.setPointSizeF(8.2);
    p.setFont(hintFont);
    p.setPen(QColor("#475569"));
    const QString hintText = lockedEntry_.empty()
                                 ? QStringLiteral("拖拽或先点入口彩点(实心)再点出口靶环(空心)切换进路 · 悬停聚焦")
                                 : QStringLiteral("已锁定入口 [%1]：继续点选多个出口靶环连线/断开 · 右键或 Esc 退出锁定")
                                       .arg(portShortText(lockedEntry_));
    p.drawText(QRectF(10.0, 8.0, width() - 20.0, 22.0), Qt::AlignLeft | Qt::AlignVCenter,
               hintText);
}

void SignalBoxCanvasWidget::mousePressEvent(QMouseEvent* event) {
    setFocus();
    recomputePortPositions();
    if (event->button() == Qt::RightButton) {
        const core::SectionID entryHit = hitTestEntry(event->position());
        if (!entryHit.empty()) {
            QMenu menu(this);
            menu.addAction(QStringLiteral("放行该入口全部出路"),
                           [this, entryHit]() { owner_->allowAllForEntry(entryHit); });
            menu.addAction(QStringLiteral("断开该入口全部出路"),
                           [this, entryHit]() { owner_->clearAllForEntry(entryHit); });
            menu.exec(event->globalPosition().toPoint());
            event->accept();
            return;
        }
        if (!lockedEntry_.empty()) {
            lockedEntry_.clear();
            update();
            event->accept();
            return;
        }
    }

    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }

    const QPointF pt = event->position();
    const core::SectionID entryHit = hitTestEntry(pt);
    const core::SectionID exitHit = hitTestExit(pt);

    // 若当前处于点选锁定状态且点中某个有效出口，直接切换进路
    if (!lockedEntry_.empty() && !exitHit.empty() && exitHit != lockedEntry_) {
        owner_->toggleTransition(lockedEntry_, exitHit);
        update();
        event->accept();
        return;
    }

    if (!entryHit.empty()) {
        draggingFromEntry_ = true;
        dragMoved_ = false;
        dragSourceEntry_ = entryHit;
        dragStartPos_ = pt;
        dragCursorPos_ = pt;
        update();
        event->accept();
        return;
    }

    if (!exitHit.empty() && !lockedEntry_.empty()) {
        owner_->toggleTransition(lockedEntry_, exitHit);
        update();
        event->accept();
        return;
    }

    if (!lockedEntry_.empty()) {
        lockedEntry_.clear();
        update();
    }
    QWidget::mousePressEvent(event);
}

void SignalBoxCanvasWidget::mouseMoveEvent(QMouseEvent* event) {
    recomputePortPositions();
    const QPointF pt = event->position();
    if (draggingFromEntry_) {
        dragCursorPos_ = pt;
        if (std::hypot(pt.x() - dragStartPos_.x(), pt.y() - dragStartPos_.y()) > 5.0) {
            dragMoved_ = true;
        }
        hoveredExit_ = hitTestExit(pt);
        update();
        return;
    }

    const core::SectionID nextEntry = hitTestEntry(pt);
    const core::SectionID nextExit = nextEntry.empty() ? hitTestExit(pt) : core::SectionID{};
    std::pair<core::SectionID, core::SectionID> nextCurve;
    if (nextEntry.empty() && nextExit.empty()) {
        nextCurve = hitTestCurve(pt);
    }

    if (nextEntry != hoveredEntry_ || nextExit != hoveredExit_ || nextCurve != hoveredCurve_) {
        hoveredEntry_ = nextEntry;
        hoveredExit_ = nextExit;
        hoveredCurve_ = nextCurve;
        update();
    }
}

void SignalBoxCanvasWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && draggingFromEntry_) {
        recomputePortPositions();
        const QPointF pt = event->position();
        const core::SectionID targetExit = hitTestExit(pt);
        const core::SectionID sourceEntry = dragSourceEntry_;
        const bool moved = dragMoved_;

        draggingFromEntry_ = false;
        dragSourceEntry_.clear();

        if (moved && !targetExit.empty() && targetExit != sourceEntry) {
            owner_->toggleTransition(sourceEntry, targetExit);
            lockedEntry_.clear();
        } else if (!moved) {
            // 短点击进入或切换 Click-to-Connect 锁定态
            lockedEntry_ = (lockedEntry_ == sourceEntry) ? core::SectionID{} : sourceEntry;
        }
        update();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void SignalBoxCanvasWidget::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) {
        if (!lockedEntry_.empty() || draggingFromEntry_) {
            lockedEntry_.clear();
            draggingFromEntry_ = false;
            dragSourceEntry_.clear();
            update();
            event->accept();
            return;
        }
    } else if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
        const core::SectionID target =
            !lockedEntry_.empty() ? lockedEntry_ : hoveredEntry_;
        if (!target.empty()) {
            owner_->clearAllForEntry(target);
            update();
            event->accept();
            return;
        }
    }
    QWidget::keyPressEvent(event);
}

double SignalBoxCanvasWidget::hubRadius() const {
    return std::max(68.0, std::min(width(), height()) * 0.24);
}

double SignalBoxCanvasWidget::outerCardRadius() const {
    return std::max(hubRadius() + 78.0, std::min(width(), height()) * 0.43);
}

void SignalBoxCanvasWidget::recomputePortPositions() {
    portGeom_.clear();
    const QPointF center(width() * 0.5, height() * 0.5);
    const double hubR = hubRadius();
    const double armOuterR = std::max(hubR + 34.0, outerCardRadius() - 28.0);

    for (const auto& port : owner_->ports_) {
        const QPointF dir(std::cos(port.angleRad), std::sin(port.angleRad));
        const QPointF nrm(-dir.y(), dir.x());
        const QPointF laneShift = nrm * port.laneOffsetPx;

        PortGeometry pg;
        pg.port = &port;
        pg.hasEntry = port.canEnter;
        pg.hasExit = port.canLeave;
        pg.hubEdgeAnchor = center + dir * (hubR + 4.0) + laneShift;
        pg.outerTip = center + dir * armOuterR + laneShift;

        const QPointF baseRingPt = center + dir * (hubR - 2.0) + laneShift;
        if (pg.hasEntry && pg.hasExit) {
            pg.entryPos = baseRingPt + nrm * 7.5;
            pg.exitPos = baseRingPt - nrm * 7.5;
        } else {
            pg.entryPos = baseRingPt;
            pg.exitPos = baseRingPt;
        }
        portGeom_.push_back(pg);
    }
}

const SignalBoxCanvasWidget::PortGeometry* SignalBoxCanvasWidget::findPortGeom(
    const core::SectionID& secId) const {
    for (const auto& pg : portGeom_) {
        if (pg.port && pg.port->sectionId == secId) return &pg;
    }
    return nullptr;
}

core::SectionID SignalBoxCanvasWidget::hitTestEntry(const QPointF& pt) const {
    double bestDist = 14.0;
    core::SectionID best;
    for (const auto& pg : portGeom_) {
        if (!pg.hasEntry) continue;
        const double d = std::hypot(pt.x() - pg.entryPos.x(), pt.y() - pg.entryPos.y());
        if (d < bestDist) {
            bestDist = d;
            best = pg.port->sectionId;
        }
    }
    return best;
}

core::SectionID SignalBoxCanvasWidget::hitTestExit(const QPointF& pt) const {
    double bestDist = 14.0;
    core::SectionID best;
    for (const auto& pg : portGeom_) {
        if (!pg.hasExit) continue;
        const double d = std::hypot(pt.x() - pg.exitPos.x(), pt.y() - pg.exitPos.y());
        if (d < bestDist) {
            bestDist = d;
            best = pg.port->sectionId;
        }
    }
    return best;
}

std::pair<core::SectionID, core::SectionID> SignalBoxCanvasWidget::hitTestCurve(
    const QPointF& pt) const {
    const QPointF center(width() * 0.5, height() * 0.5);
    double bestDist = 8.0;
    std::pair<core::SectionID, core::SectionID> best;
    for (const auto& inPg : portGeom_) {
        if (!inPg.hasEntry) continue;
        for (const auto& outPg : portGeom_) {
            if (!outPg.hasExit) continue;
            if (inPg.port->sectionId == outPg.port->sectionId) continue;
            if (!owner_->computeIsAllowed(inPg.port->sectionId, outPg.port->sectionId)) continue;
            const QPainterPath path = makeTransitionPath(inPg.entryPos, outPg.exitPos, center);
            for (int s = 1; s <= 15; ++s) {
                const QPointF q = path.pointAtPercent(static_cast<double>(s) / 16.0);
                const double d = std::hypot(pt.x() - q.x(), pt.y() - q.y());
                if (d < bestDist) {
                    bestDist = d;
                    best = {inPg.port->sectionId, outPg.port->sectionId};
                }
            }
        }
    }
    return best;
}

QPainterPath SignalBoxCanvasWidget::makeTransitionPath(const QPointF& from,
                                                       const QPointF& to,
                                                       const QPointF& hubCenter) {
    QPainterPath path(from);
    const QPointF mid = (from + to) * 0.5;
    // 若两点同侧靠近（如复线折返），适度向圆心拉近避免弧线贴死边界
    const QPointF ctrl = mid * 0.35 + hubCenter * 0.65;
    path.quadTo(ctrl, to);
    return path;
}

void SignalBoxCanvasWidget::drawArrowTip(QPainter& p,
                                         const QPointF& tip,
                                         const QPointF& unitDir,
                                         const QColor& col,
                                         double size) {
    const QPointF nrm(-unitDir.y(), unitDir.x());
    QPolygonF tri;
    tri << (tip + unitDir * size)
        << (tip - unitDir * (size * 0.7) + nrm * (size * 0.6))
        << (tip - unitDir * (size * 0.7) - nrm * (size * 0.6));
    p.save();
    p.setPen(Qt::NoPen);
    p.setBrush(col);
    p.drawPolygon(tri);
    p.restore();
}

QString SignalBoxCanvasWidget::portShortText(const core::SectionID& secId) const {
    if (const auto* port = owner_->findPort(secId)) {
        return owner_->formatSectionShortLabel(*port);
    }
    return QtSessionBridge::toQString(secId);
}

}  // namespace railweave::gui
