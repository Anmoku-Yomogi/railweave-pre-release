#include "gui/MinimapWidget.h"
#include "core/Data.h"
#include "gui/GraphicsItems.h"
#include "gui/NetworkScene.h"
#include "gui/NetworkView.h"
#include "gui/QtSessionBridge.h"

#include <QEvent>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace railweave::gui {

MinimapWidget::MinimapWidget(QtSessionBridge* bridge, NetworkView* view, QWidget* parent)
    : QFrame(parent), bridge_(bridge), view_(view) {
    setObjectName(QStringLiteral("MinimapWidget"));
    setFrameShape(QFrame::NoFrame);
    setStyleSheet(QStringLiteral(
        "QFrame#MinimapWidget { background: rgba(255, 255, 255, 244); "
        "border: 1px solid rgba(148, 163, 184, 115); border-radius: 12px; }"));

    auto* shadow = new QGraphicsDropShadowEffect(this);
    shadow->setBlurRadius(18.0);
    shadow->setOffset(0.0, 4.0);
    shadow->setColor(QColor(15, 23, 42, 34));
    setGraphicsEffect(shadow);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 7, 8, 8);
    root->setSpacing(5);

    toggleBtn_ = new QPushButton(QStringLiteral("缩略图"), this);
    toggleBtn_->setCursor(Qt::PointingHandCursor);
    toggleBtn_->setStyleSheet(QStringLiteral(
        "QPushButton { background: rgba(248, 250, 252, 235); color: #334155; "
        "border: 1px solid #CBD5E1; border-radius: 7px; padding: 3px 10px; "
        "font-weight: 600; font-size: 12px; }"
        "QPushButton:hover { background: #EFF6FF; border-color: #2563EB; color: #1D4ED8; }"));
    connect(toggleBtn_, &QPushButton::clicked, this, [this]() { setExpanded(true); });
    root->addWidget(toggleBtn_);

    headerBar_ = new QWidget(this);
    auto* hdrRow = new QHBoxLayout(headerBar_);
    hdrRow->setContentsMargins(4, 0, 2, 0);
    hdrRow->setSpacing(4);
    titleLabel_ = new QLabel(QStringLiteral("缩略图"), headerBar_);
    titleLabel_->setStyleSheet(
        QStringLiteral("color: #64748B; font-size: 11px; font-weight: 600;"));
    collapseBtn_ = new QPushButton(QStringLiteral("收起"), headerBar_);
    collapseBtn_->setCursor(Qt::PointingHandCursor);
    collapseBtn_->setStyleSheet(QStringLiteral(
        "QPushButton { background: transparent; color: #64748B; border: none; "
        "border-radius: 4px; font-size: 11px; padding: 2px 6px; }"
        "QPushButton:hover { background: #F1F5F9; color: #0F172A; }"));
    connect(collapseBtn_, &QPushButton::clicked, this, [this]() { setExpanded(false); });
    hdrRow->addWidget(titleLabel_, 1);
    hdrRow->addWidget(collapseBtn_);
    root->addWidget(headerBar_);

    canvas_ = new QWidget(this);
    canvas_->setFixedSize(324, 192);
    canvas_->setCursor(Qt::CrossCursor);
    canvas_->installEventFilter(this);
    root->addWidget(canvas_);

    setExpanded(false);
}

void MinimapWidget::syncSizeToHost(const QSize& hostSize) {
    if (!expanded_) {
        setFixedSize(86, 36);
        return;
    }
    const int hostW = hostSize.width();
    const int hostH = hostSize.height();
    const int w = (hostW >= 400) ? std::clamp(static_cast<int>(hostW * 0.25), 310, 460) : 340;
    const int h = (hostH >= 300) ? std::clamp(static_cast<int>(hostH * 0.27), 210, 300) : 230;
    const QSize targetCanvas(std::max(120, w - 16), std::max(80, h - 38));
    if (size() != QSize(w, h) || (canvas_ && canvas_->size() != targetCanvas)) {
        setFixedSize(w, h);
        if (canvas_) {
            canvas_->setFixedSize(targetCanvas);
        }
        cacheDirty_ = true;
        rebuildCacheIfNeeded(targetCanvas);
        updateViewportRect();
    }
}

void MinimapWidget::setStandaloneToggleVisible(bool visible) {
    standaloneToggleVisible_ = visible;
    if (!expanded_) {
        toggleBtn_->setVisible(standaloneToggleVisible_);
        setVisible(standaloneToggleVisible_);
    }
}

void MinimapWidget::setExpanded(bool expanded) {
    expanded_ = expanded;
    toggleBtn_->setVisible(!expanded_ && standaloneToggleVisible_);
    headerBar_->setVisible(expanded_);
    canvas_->setVisible(expanded_);

    if (expanded_) {
        show();
        syncSizeToHost(parentWidget() ? parentWidget()->size() : QSize());
        rebuildCacheIfNeeded(canvas_->size());
        updateViewportRect();
        raise();
    } else {
        setFixedSize(86, 36);
        if (!standaloneToggleVisible_) {
            hide();
        }
    }
    emit expandedChanged(expanded_);
}

void MinimapWidget::invalidateCache() {
    if (cacheDirty_) {
        return;
    }
    cacheDirty_ = true;
    if (expanded_ && canvas_) {
        canvas_->update();
    }
}

void MinimapWidget::updateViewportRect() {
    if (!view_ || !view_->viewport()) return;
    currentSceneViewportRect_ =
        view_->mapToScene(view_->viewport()->rect()).boundingRect();
    if (expanded_ && canvas_) {
        canvas_->update();
    }
}

MinimapWidget::Mapping MinimapWidget::computeMapping(const QSize& canvasSize) const {
    Mapping m;
    if (!bridge_ || !bridge_->activeLayout() || canvasSize.width() <= 8 ||
        canvasSize.height() <= 8) {
        return m;
    }
    const core::NetworkLayout* nl = bridge_->activeLayout();
    const auto& net = bridge_->document().railwayNetwork;

    QRectF bounds;
    for (const auto& [sid, sl] : nl->stationLayouts) {
        if (!sl.visible || !net.getStation(sid)) continue;
        const QPointF p(sl.pos.x, sl.pos.y);
        if (bounds.isNull()) {
            bounds = QRectF(p, QSizeF(1.0, 1.0));
        } else {
            bounds |= QRectF(p, QSizeF(1.0, 1.0));
        }
    }
    if (bounds.isNull()) {
        bounds = QRectF(-400.0, -300.0, 800.0, 600.0);
    } else {
        const double padX = std::max(80.0, bounds.width() * 0.12);
        const double padY = std::max(80.0, bounds.height() * 0.12);
        bounds.adjust(-padX, -padY, padX, padY);
    }

    const double drawW = static_cast<double>(canvasSize.width() - 8);
    const double drawH = static_cast<double>(canvasSize.height() - 8);
    const double sx = drawW / std::max(1.0, bounds.width());
    const double sy = drawH / std::max(1.0, bounds.height());
    m.scale = std::min(sx, sy);
    const double usedW = bounds.width() * m.scale;
    const double usedH = bounds.height() * m.scale;
    m.offset = QPointF((canvasSize.width() - usedW) * 0.5 - bounds.left() * m.scale,
                       (canvasSize.height() - usedH) * 0.5 - bounds.top() * m.scale);
    m.worldBounds = bounds;
    m.valid = true;
    return m;
}

void MinimapWidget::rebuildCacheIfNeeded(const QSize& canvasSize) {
    if (!cacheDirty_ && cachedPixmap_.size() == canvasSize) {
        return;
    }
    if (canvasSize.width() <= 0 || canvasSize.height() <= 0) {
        return;
    }

    cachedPixmap_ = QPixmap(canvasSize);
    cachedPixmap_.fill(QColor("#FAFBFC"));
    cachedMapping_ = computeMapping(canvasSize);
    cacheDirty_ = false;

    if (!cachedMapping_.valid || !bridge_ || !bridge_->activeLayout()) {
        return;
    }

    QPainter p(&cachedPixmap_);
    p.setRenderHint(QPainter::Antialiasing, true);

    auto toCanvas = [&](double wx, double wy) {
        return QPointF(wx * cachedMapping_.scale + cachedMapping_.offset.x(),
                       wy * cachedMapping_.scale + cachedMapping_.offset.y());
    };

    const core::NetworkLayout* nl = bridge_->activeLayout();
    const auto& net = bridge_->document().railwayNetwork;
    const auto* netScene = view_ ? qobject_cast<NetworkScene*>(view_->scene()) : nullptr;
    const auto* hiddenLines = netScene ? &netScene->renderOptions().hiddenLines : nullptr;
    const auto* hiddenNets = netScene ? &netScene->renderOptions().hiddenNets : nullptr;

    // 预构建被线路筛选隐藏的区间集合，避免区间循环内重复线性遍历 net.lines()
    std::unordered_set<core::SectionID> hiddenSections;
    if (hiddenLines && !hiddenLines->empty()) {
        std::unordered_map<core::SectionID, std::pair<int, int>> secLineCounts;
        for (const auto& [lineId, line] : net.lines()) {
            const bool isVisible = (hiddenLines->count(lineId) == 0);
            for (const auto& sid : line.sectionIds) {
                auto& cnt = secLineCounts[sid];
                ++cnt.first;
                if (isVisible) ++cnt.second;
            }
        }
        for (const auto& [sid, cnt] : secLineCounts) {
            if (cnt.first > 0 && cnt.second == 0) {
                hiddenSections.insert(sid);
            }
        }
    }

    // 预构建 区间 -> 首条可见线路颜色 映射，与主画布默认按线路着色保持一致
    std::unordered_map<core::SectionID, QColor> secLineColor;
    const auto& doc = bridge_->document();
    for (const auto& [lineId, line] : net.lines()) {
        if (hiddenLines && hiddenLines->count(lineId) > 0) continue;
        auto llIt = nl->lineLayouts.find(lineId);
        if (llIt == nl->lineLayouts.end() || !llIt->second.visible) continue;
        const QColor lc(QtSessionBridge::toQString(doc.getEffectiveLineColor(*nl, lineId)));
        if (!lc.isValid()) continue;
        for (const auto& sid : line.sectionIds) {
            secLineColor.emplace(sid, lc);
        }
    }

    // 现代简约纯彩色路网骨架（不绘制站点/信号场节点圆点，保留平滑贝塞尔曲线）
    for (const auto& [secId, scl] : nl->sectionLayouts) {
        if (!scl.visible) continue;
        const core::Section* sec = net.getSection(secId);
        if (!sec) continue;
        if (hiddenNets && hiddenNets->count(sec->sectionNetId) > 0) continue;
        if (!hiddenSections.empty() && hiddenSections.count(secId) > 0) continue;
        auto itA = nl->stationLayouts.find(sec->startStationId);
        auto itB = nl->stationLayouts.find(sec->endStationId);
        if (itA == nl->stationLayouts.end() || itB == nl->stationLayouts.end()) continue;
        if (!itA->second.visible || !itB->second.visible) continue;

        QColor lineCol;
        auto lcIt = secLineColor.find(secId);
        if (lcIt != secLineColor.end()) {
            lineCol = lcIt->second;
        } else {
            lineCol = QColor(QtSessionBridge::toQString(scl.color));
            if (!lineCol.isValid()) {
                lineCol = QColor("#E60033");
            }
        }

        const QPointF pA(itA->second.pos.x, itA->second.pos.y);
        const QPointF pB(itB->second.pos.x, itB->second.pos.y);
        QPainterPath path;
        if (!scl.waypoints.empty()) {
            std::vector<QPointF> mappedPts;
            mappedPts.reserve(scl.waypoints.size() + 2);
            mappedPts.push_back(toCanvas(pA.x(), pA.y()));
            for (const auto& wp : scl.waypoints) {
                mappedPts.push_back(toCanvas(wp.x, wp.y));
            }
            mappedPts.push_back(toCanvas(pB.x(), pB.y()));
            path = buildSmoothPolylinePath(mappedPts, 4.0);
        } else {
            path.moveTo(toCanvas(pA.x(), pA.y()));
            if (scl.controlPoints.empty()) {
                path.lineTo(toCanvas(pB.x(), pB.y()));
            } else if (scl.controlPoints.size() == 1) {
                const QPointF mid((pA.x() + pB.x()) * 0.5, (pA.y() + pB.y()) * 0.5);
                const QPointF ctrl = toCanvas(mid.x() + scl.controlPoints[0].x,
                                              mid.y() + scl.controlPoints[0].y);
                path.quadTo(ctrl, toCanvas(pB.x(), pB.y()));
            } else {
                const QPointF c1 = toCanvas(pA.x() + scl.controlPoints[0].x,
                                            pA.y() + scl.controlPoints[0].y);
                const QPointF c2 = toCanvas(pB.x() + scl.controlPoints[1].x,
                                            pB.y() + scl.controlPoints[1].y);
                path.cubicTo(c1, c2, toCanvas(pB.x(), pB.y()));
            }
        }

        p.setPen(QPen(lineCol, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }
}

QPointF MinimapWidget::mapCanvasPosToScene(const QPointF& canvasPos) const {
    const Mapping m = cachedMapping_.valid ? cachedMapping_
                                           : computeMapping(canvas_ ? canvas_->size() : QSize(324, 192));
    if (!m.valid || m.scale <= 1e-9) {
        return QPointF(0.0, 0.0);
    }
    return QPointF((canvasPos.x() - m.offset.x()) / m.scale,
                   (canvasPos.y() - m.offset.y()) / m.scale);
}

void MinimapWidget::centerViewAtCanvasPos(const QPointF& canvasPos) {
    if (!view_) return;
    const QPointF scenePt = mapCanvasPosToScene(canvasPos);
    view_->centerOn(scenePt);
    updateViewportRect();
}

bool MinimapWidget::eventFilter(QObject* watched, QEvent* event) {
    if (watched == canvas_) {
        if (event->type() == QEvent::Paint) {
            rebuildCacheIfNeeded(canvas_->size());
            QPainter p(canvas_);
            p.setRenderHint(QPainter::Antialiasing, true);

            const QRectF boundsF(canvas_->rect());
            QPainterPath clipPath;
            clipPath.addRoundedRect(boundsF, 8.0, 8.0);
            p.setClipPath(clipPath);

            if (!cachedPixmap_.isNull()) {
                p.drawPixmap(0, 0, cachedPixmap_);
            }
            p.setPen(QPen(QColor(226, 232, 240, 220), 1.0));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(boundsF.adjusted(0.5, 0.5, -0.5, -0.5), 8.0, 8.0);

            if (cachedMapping_.valid && !currentSceneViewportRect_.isNull()) {
                const QRectF& sr = currentSceneViewportRect_;
                const QPointF tl(sr.left() * cachedMapping_.scale + cachedMapping_.offset.x(),
                                 sr.top() * cachedMapping_.scale + cachedMapping_.offset.y());
                const QPointF br(sr.right() * cachedMapping_.scale + cachedMapping_.offset.x(),
                                 sr.bottom() * cachedMapping_.scale + cachedMapping_.offset.y());
                const QRectF vr(tl, br);
                const QRectF inner = boundsF.adjusted(1.5, 1.5, -1.5, -1.5);
                if (vr.contains(inner)) {
                    p.setPen(QPen(QColor(59, 130, 246, 120), 1.0, Qt::DashLine));
                    p.setBrush(Qt::NoBrush);
                    p.drawRoundedRect(inner, 6.0, 6.0);
                } else {
                    const QRectF clipped = vr.intersected(inner);
                    if (!clipped.isEmpty()) {
                        p.setPen(QPen(QColor(37, 99, 235, 200), 1.5));
                        p.setBrush(QColor(37, 99, 235, 24));
                        p.drawRoundedRect(clipped, 4.0, 4.0);
                    }
                }
            }
            return true;
        }
        if (event->type() == QEvent::MouseButtonPress) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                draggingViewport_ = true;
                centerViewAtCanvasPos(me->position());
                return true;
            }
        }
        if (event->type() == QEvent::MouseMove && draggingViewport_) {
            auto* me = static_cast<QMouseEvent*>(event);
            centerViewAtCanvasPos(me->position());
            return true;
        }
        if (event->type() == QEvent::MouseButtonRelease && draggingViewport_) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                draggingViewport_ = false;
                centerViewAtCanvasPos(me->position());
                return true;
            }
        }
    }
    return QFrame::eventFilter(watched, event);
}

}  // namespace railweave::gui
