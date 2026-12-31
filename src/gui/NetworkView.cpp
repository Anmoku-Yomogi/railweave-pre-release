#include "gui/NetworkView.h"
#include "gui/AppSettings.h"
#include "gui/GraphicsItems.h"
#include "gui/NetworkScene.h"
#include "gui/QtSessionBridge.h"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QEvent>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTextEdit>
#include <QTimer>
#include <QWheelEvent>
#include <QScopedValueRollback>
#include <algorithm>
#include <cmath>

namespace topodia::gui {

namespace {

constexpr double kMinZoom = 0.015;
constexpr double kMaxZoom = 8.0;

bool isWasdPanKey(int key) {
    return key == Qt::Key_W || key == Qt::Key_A || key == Qt::Key_S || key == Qt::Key_D;
}

bool isTextInputFocused() {
    QWidget* fw = QApplication::focusWidget();
    while (fw) {
        if (qobject_cast<QLineEdit*>(fw) || qobject_cast<QTextEdit*>(fw) ||
            qobject_cast<QPlainTextEdit*>(fw) || qobject_cast<QAbstractSpinBox*>(fw)) {
            return true;
        }
        fw = fw->parentWidget();
    }
    return false;
}

}  // namespace

NetworkView::NetworkView(NetworkScene* scene, QtSessionBridge* bridge, QWidget* parent)
    : QGraphicsView(scene, parent), networkScene_(scene), bridge_(bridge) {
    setRenderHint(QPainter::Antialiasing, true);
    setRenderHint(QPainter::TextAntialiasing, true);
    setViewportUpdateMode(SmartViewportUpdate);
    setOptimizationFlag(QGraphicsView::DontSavePainterState, true);
    setTransformationAnchor(AnchorUnderMouse);
    setResizeAnchor(AnchorViewCenter);
    setDragMode(RubberBandDrag);
    setMouseTracking(true);
    setBackgroundBrush(QColor("#FFFFFF"));

    cursorHintLabel_ = new QLabel(viewport());
    cursorHintLabel_->setObjectName(QStringLiteral("canvasCursorHint"));
    cursorHintLabel_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    cursorHintLabel_->setFocusPolicy(Qt::NoFocus);
    cursorHintLabel_->setStyleSheet(QStringLiteral(
        "QLabel#canvasCursorHint {"
        "  background: rgba(15, 23, 42, 224);"
        "  color: #FFFFFF;"
        "  font-size: 12px;"
        "  border-radius: 6px;"
        "  padding: 3px 8px;"
        "}"));
    cursorHintLabel_->hide();

    panTimer_ = new QTimer(this);
    panTimer_->setInterval(16);
    connect(panTimer_, &QTimer::timeout, this, &NetworkView::onKeyboardPanTick);

    connect(horizontalScrollBar(), &QScrollBar::valueChanged, this, [this](int) {
        if (suppressScrollSignals_) return;
        if (networkScene_) networkScene_->scheduleAdaptiveLodRefresh();
        emit viewportChanged();
    });
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int) {
        if (suppressScrollSignals_) return;
        if (networkScene_) networkScene_->scheduleAdaptiveLodRefresh();
        emit viewportChanged();
    });

    if (networkScene_) {
        connect(networkScene_, &NetworkScene::toolModeChanged, this, [this](EditorTool) {
            syncDragModeForState();
            if (cursorInsideViewport_) {
                updateCursorHint(lastCursorViewportPos_);
            } else {
                hideCursorHint();
            }
        });
        connect(networkScene_, &NetworkScene::quickSectionConfigChanged, this, [this]() {
            if (cursorInsideViewport_) {
                updateCursorHint(lastCursorViewportPos_);
            } else {
                hideCursorHint();
            }
        });
        connect(networkScene_, &NetworkScene::branchingStateChanged, this, [this](bool) {
            if (cursorInsideViewport_) {
                updateCursorHint(lastCursorViewportPos_);
            } else {
                hideCursorHint();
            }
        });
    }
    connect(&AppSettings::instance(), &AppSettings::settingsChanged, this, [this]() {
        if (cursorInsideViewport_) {
            updateCursorHint(lastCursorViewportPos_);
        }
    });
    syncDragModeForState();
}

double NetworkView::currentZoom() const {
    return transform().m11();
}

bool NetworkView::isOverviewPanZoom() const {
    double cutoff = networkScene_
                        ? networkScene_->renderOptions().lodConfig.overviewMaxZoom
                        : AppSettings::instance().lodDisplayConfig().overviewMaxZoom;
    cutoff = std::clamp(cutoff, 0.05, 3.0);
    return currentZoom() < (cutoff - 1e-4);
}

void NetworkView::syncDragModeForState() {
    if (panning_ || spacePressed_) {
        setDragMode(NoDrag);
        return;
    }
    const EditorTool tool = networkScene_ ? networkScene_->toolMode() : EditorTool::Select;
    const bool overviewPan = isOverviewPanZoom();
    const bool allowRubberBand =
        (tool == EditorTool::Select || tool == EditorTool::QuickSection) && !overviewPan;
    setDragMode(allowRubberBand ? RubberBandDrag : NoDrag);
    if (tool == EditorTool::Pan || ((tool == EditorTool::Select || tool == EditorTool::QuickSection) && overviewPan)) {
        viewport()->setCursor(Qt::OpenHandCursor);
    } else if (tool == EditorTool::SlideAlongSection) {
        viewport()->setCursor(Qt::SizeAllCursor);
    } else {
        viewport()->setCursor(Qt::ArrowCursor);
    }
}

void NetworkView::zoomBy(double factor) {
    const double cur = currentZoom();
    const double next = std::clamp(cur * factor, kMinZoom, kMaxZoom);
    if (std::abs(next - cur) < 1e-6) return;
    const double applied = next / cur;
    QScopedValueRollback guard(suppressScrollSignals_, true);
    scale(applied, applied);
    syncDragModeForState();
    if (networkScene_) networkScene_->scheduleAdaptiveLodRefresh(true);
    emit zoomChanged(currentZoom());
    emit viewportChanged();
}

void NetworkView::setZoomFactor(double zoom) {
    const double clamped = std::clamp(zoom, kMinZoom, kMaxZoom);
    QTransform t;
    t.scale(clamped, clamped);
    QScopedValueRollback guard(suppressScrollSignals_, true);
    setTransform(t);
    syncDragModeForState();
    if (networkScene_) networkScene_->refreshAdaptiveLodNow();
    emit zoomChanged(currentZoom());
    emit viewportChanged();
}

void NetworkView::resetZoom100() {
    setZoomFactor(1.0);
}

void NetworkView::fitToContent() {
    if (!scene()) return;
    if (networkScene_) {
        networkScene_->updateDynamicSceneRect();
    }
    QRectF bounds = scene()->itemsBoundingRect();
    if (bounds.isNull() || bounds.width() < 10.0) {
        bounds = QRectF(-400, -300, 800, 600);
    } else {
        const double padX = std::max(100.0, bounds.width() * 0.04);
        const double padY = std::max(100.0, bounds.height() * 0.12);
        bounds.adjust(-padX, -padY, padX, padY);
    }
    fitInView(bounds, Qt::KeepAspectRatio);
    if (currentZoom() > kMaxZoom) setZoomFactor(kMaxZoom);
    if (currentZoom() < kMinZoom) setZoomFactor(kMinZoom);
    syncDragModeForState();
    ensureViewportWithinScene();
    if (networkScene_) networkScene_->refreshAdaptiveLodNow();
    emit zoomChanged(currentZoom());
    emit viewportChanged();
}

void NetworkView::fitToSceneRect(const QRectF& targetRect, double marginPx) {
    if (!scene() || !targetRect.isValid() || targetRect.isNull()) return;
    QRectF padded = targetRect;
    const double basePad = std::max(40.0, marginPx);
    const double padX = std::max(basePad, padded.width() * 0.10);
    const double padY = std::max(basePad, padded.height() * 0.14);
    padded.adjust(-padX, -padY, padX, padY);
    if (networkScene_) {
        networkScene_->ensureSceneCoversRect(padded, 1200.0);
    }
    {
        QScopedValueRollback guard(suppressScrollSignals_, true);
        fitInView(padded, Qt::KeepAspectRatio);
        const double z = currentZoom();
        const double clampedZ = std::clamp(z, 0.15, 2.5);
        if (std::abs(clampedZ - z) > 1e-6) {
            QTransform t;
            t.scale(clampedZ, clampedZ);
            setTransform(t);
            centerOn(targetRect.center());
        }
    }
    syncDragModeForState();
    ensureViewportWithinScene();
    if (networkScene_) networkScene_->refreshAdaptiveLodNow();
    emit zoomChanged(currentZoom());
    emit viewportChanged();
}

void NetworkView::zoomToSelection() {
    if (!scene()) return;
    const auto selected = scene()->selectedItems();
    if (selected.isEmpty()) {
        fitToContent();
        return;
    }
    QRectF bounds;
    for (const auto* item : selected) {
        bounds |= item->sceneBoundingRect();
    }
    bounds.adjust(-100, -100, 100, 100);
    fitInView(bounds, Qt::KeepAspectRatio);
    if (currentZoom() > 2.5) setZoomFactor(2.5);
    syncDragModeForState();
    if (networkScene_) networkScene_->refreshAdaptiveLodNow();
    emit zoomChanged(currentZoom());
    emit viewportChanged();
}

void NetworkView::centerOnEntity(const core::StationID& stationId) {
    if (!networkScene_) return;
    if (auto* stItem = networkScene_->findStationItem(stationId)) {
        centerOn(stItem);
        const auto prevSel = scene()->selectedItems();
        const bool alreadyOnlySelected = (prevSel.size() == 1 && prevSel.front() == stItem);
        if (!alreadyOnlySelected) {
            {
                QSignalBlocker blocker(scene());
                scene()->clearSelection();
                stItem->setSelected(true);
            }
            networkScene_->onSceneSelectionChanged();
        }
        networkScene_->refreshAdaptiveLodNow();
        emit viewportChanged();
        return;
    }
    if (auto* secItem = networkScene_->findSectionItem(stationId)) {
        centerOn(secItem);
        const auto prevSel = scene()->selectedItems();
        const bool alreadyOnlySelected = (prevSel.size() == 1 && prevSel.front() == secItem);
        if (!alreadyOnlySelected) {
            {
                QSignalBlocker blocker(scene());
                scene()->clearSelection();
                secItem->setSelected(true);
            }
            networkScene_->onSceneSelectionChanged();
        }
        networkScene_->refreshAdaptiveLodNow();
        emit viewportChanged();
    }
}

void NetworkView::saveViewStateToLayout() {
    if (!bridge_ || bridge_->session().recoveryRequired()) return;
    auto& layouts = bridge_->session().mutableDocumentUnchecked().networkLayouts;
    auto it = layouts.find(bridge_->activeLayoutId());
    if (it == layouts.end()) return;
    it->second.layoutConfig.defaultZoom = currentZoom();
    it->second.layoutConfig.scrollX = horizontalScrollBar()->value();
    it->second.layoutConfig.scrollY = verticalScrollBar()->value();
}

void NetworkView::restoreViewStateFromLayout() {
    if (!bridge_) return;
    const core::NetworkLayout* nl = bridge_->activeLayout();
    if (!nl) return;
    const bool untouchedDefault =
        std::abs(nl->layoutConfig.defaultZoom - 1.0) < 1e-6 &&
        std::abs(nl->layoutConfig.scrollX) < 1e-6 &&
        std::abs(nl->layoutConfig.scrollY) < 1e-6;
    if (untouchedDefault && scene() && !scene()->itemsBoundingRect().isNull()) {
        fitToContent();
        return;
    }
    setZoomFactor(nl->layoutConfig.defaultZoom);
    ensureViewportWithinScene();
    horizontalScrollBar()->setValue(static_cast<int>(nl->layoutConfig.scrollX));
    verticalScrollBar()->setValue(static_cast<int>(nl->layoutConfig.scrollY));
}

void NetworkView::ensureViewportWithinScene() {
    if (!networkScene_) return;
    const QPointF oldCenter =
        0.5 * (mapToScene(QPoint(0, 0)) +
               mapToScene(QPoint(viewport()->width(), viewport()->height())));
    const QRectF visibleRect = mapToScene(viewport()->rect()).boundingRect();
    const QRectF prevSceneRect = networkScene_->sceneRect();
    networkScene_->ensureSceneCoversRect(visibleRect, 1200.0);
    if (networkScene_->sceneRect() != prevSceneRect) {
        centerOn(oldCenter);
    }
}

void NetworkView::panByViewportPixels(double dx, double dy) {
    if (std::abs(dx) < 1e-6 && std::abs(dy) < 1e-6) {
        return;
    }
    const QPointF oldCenter =
        0.5 * (mapToScene(QPoint(0, 0)) +
               mapToScene(QPoint(viewport()->width(), viewport()->height())));
    const double z = std::max(0.001, currentZoom());
    QScopedValueRollback guard(suppressScrollSignals_, true);
    const QPointF nextCenter(oldCenter.x() + dx / z, oldCenter.y() + dy / z);
    if (networkScene_) {
        const QSizeF viewSize(static_cast<double>(viewport()->width()) / z,
                              static_cast<double>(viewport()->height()) / z);
        const QRectF targetRect(nextCenter.x() - viewSize.width() * 0.5,
                                nextCenter.y() - viewSize.height() * 0.5,
                                viewSize.width(), viewSize.height());
        networkScene_->ensureSceneCoversRect(targetRect, 1200.0);
    }
    centerOn(nextCenter);
    if (networkScene_) {
        networkScene_->scheduleAdaptiveLodRefresh();
    }
    emit viewportChanged();
}

void NetworkView::stopKeyboardPanning() {
    pressedPanKeys_.clear();
    panShiftHeld_ = false;
    if (panTimer_ && panTimer_->isActive()) {
        panTimer_->stop();
    }
}

void NetworkView::onKeyboardPanTick() {
    if (pressedPanKeys_.isEmpty()) {
        stopKeyboardPanning();
        return;
    }
    double vx = 0.0;
    double vy = 0.0;
    if (pressedPanKeys_.contains(Qt::Key_A)) vx -= 1.0;
    if (pressedPanKeys_.contains(Qt::Key_D)) vx += 1.0;
    if (pressedPanKeys_.contains(Qt::Key_W)) vy -= 1.0;
    if (pressedPanKeys_.contains(Qt::Key_S)) vy += 1.0;
    if (vx == 0.0 && vy == 0.0) {
        stopKeyboardPanning();
        return;
    }
    const double len = std::hypot(vx, vy);
    const double speed = panShiftHeld_ ? 24.0 : 10.0;
    panByViewportPixels((vx / len) * speed, (vy / len) * speed);
}

bool NetworkView::handlePanKeyPress(QKeyEvent* event) {
    if (!event) return false;
    if (event->key() == Qt::Key_Shift) {
        panShiftHeld_ = true;
        return false;
    }
    if (!isWasdPanKey(event->key())) {
        return false;
    }
    if (event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) {
        return false;
    }
    if (isTextInputFocused()) {
        return false;
    }
    panShiftHeld_ = event->modifiers().testFlag(Qt::ShiftModifier);
    if (!event->isAutoRepeat()) {
        pressedPanKeys_.insert(event->key());
        double vx = 0.0;
        double vy = 0.0;
        if (pressedPanKeys_.contains(Qt::Key_A)) vx -= 1.0;
        if (pressedPanKeys_.contains(Qt::Key_D)) vx += 1.0;
        if (pressedPanKeys_.contains(Qt::Key_W)) vy -= 1.0;
        if (pressedPanKeys_.contains(Qt::Key_S)) vy += 1.0;
        const double len = std::max(1.0, std::hypot(vx, vy));
        const double step = panShiftHeld_ ? 32.0 : 14.0;
        panByViewportPixels((vx / len) * step, (vy / len) * step);
        if (panTimer_ && !panTimer_->isActive()) {
            panTimer_->start();
        }
    } else if (panTimer_ && !panTimer_->isActive()) {
        pressedPanKeys_.insert(event->key());
        panTimer_->start();
    }
    event->accept();
    return true;
}

bool NetworkView::handlePanKeyRelease(QKeyEvent* event) {
    if (!event) return false;
    if (event->key() == Qt::Key_Shift) {
        panShiftHeld_ = false;
        return false;
    }
    if (!isWasdPanKey(event->key())) {
        return false;
    }
    if (!event->isAutoRepeat()) {
        pressedPanKeys_.remove(event->key());
        if (pressedPanKeys_.isEmpty() && panTimer_ && panTimer_->isActive()) {
            panTimer_->stop();
        }
    }
    event->accept();
    return true;
}

void NetworkView::wheelEvent(QWheelEvent* event) {
    const double angle = event->angleDelta().y();
    if (angle != 0.0) {
        const double factor = angle > 0.0 ? 1.15 : (1.0 / 1.15);
        zoomBy(factor);
        const QRectF visible = mapToScene(viewport()->rect()).boundingRect();
        if (!sceneRect().contains(visible.adjusted(-400., -400., 400., 400.))) {
            QScopedValueRollback guard(suppressScrollSignals_, true);
            ensureViewportWithinScene();
        }
        event->accept();
        return;
    }
    QGraphicsView::wheelEvent(event);
}

void NetworkView::mousePressEvent(QMouseEvent* event) {
    const EditorTool tool = networkScene_ ? networkScene_->toolMode() : EditorTool::Select;
    const bool selectOrQuick = (tool == EditorTool::Select || tool == EditorTool::QuickSection);
    const bool overviewBlankPan = (event->button() == Qt::LeftButton && !spacePressed_ &&
                                   selectOrQuick && isOverviewPanZoom() &&
                                   itemAt(event->pos()) == nullptr);
    const bool panMode =
        (event->button() == Qt::MiddleButton) ||
        (event->button() == Qt::LeftButton &&
         (spacePressed_ || tool == EditorTool::Pan || overviewBlankPan));
    if (panMode) {
        panning_ = true;
        hideCursorHint();
        setDragMode(NoDrag);
        panStartPos_ = event->pos();
        panStartHScroll_ = horizontalScrollBar()->value();
        panStartVScroll_ = verticalScrollBar()->value();
        panStartCenter_ =
            0.5 * (mapToScene(QPoint(0, 0)) +
                   mapToScene(QPoint(viewport()->width(), viewport()->height())));
        viewport()->setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    QGraphicsView::mousePressEvent(event);
}

void NetworkView::mouseMoveEvent(QMouseEvent* event) {
    const QPointF scenePos = mapToScene(event->pos());
    const QPointF delta = scenePos - lastMouseScenePos_;
    if (!panning_ && (!hasMouseScenePos_ || QPointF::dotProduct(delta, delta) > .25)) {
        lastMouseScenePos_ = scenePos;
        hasMouseScenePos_ = true;
        emit mouseScenePosChanged(scenePos);
    }
    if (panning_) {
        hideCursorHint();
        QScopedValueRollback guard(suppressScrollSignals_, true);
        const QPoint totalDelta = event->pos() - panStartPos_;
        const double z = std::max(0.001, currentZoom());
        const QPointF nextCenter(panStartCenter_.x() - static_cast<double>(totalDelta.x()) / z,
                                 panStartCenter_.y() - static_cast<double>(totalDelta.y()) / z);
        bool sceneExpanded = false;
        if (networkScene_) {
            const QRectF prevRect = networkScene_->sceneRect();
            const QSizeF viewSize(static_cast<double>(viewport()->width()) / z,
                                  static_cast<double>(viewport()->height()) / z);
            const QRectF targetRect(nextCenter.x() - viewSize.width() * 0.5,
                                    nextCenter.y() - viewSize.height() * 0.5,
                                    viewSize.width(), viewSize.height());
            networkScene_->ensureSceneCoversRect(targetRect, 1200.0);
            sceneExpanded = (networkScene_->sceneRect() != prevRect);
        }
        if (sceneExpanded) {
            centerOn(nextCenter);
            panStartPos_ = event->pos();
            panStartHScroll_ = horizontalScrollBar()->value();
            panStartVScroll_ = verticalScrollBar()->value();
            panStartCenter_ =
                0.5 * (mapToScene(QPoint(0, 0)) +
                       mapToScene(QPoint(viewport()->width(), viewport()->height())));
        } else {
            horizontalScrollBar()->setValue(panStartHScroll_ - totalDelta.x());
            verticalScrollBar()->setValue(panStartVScroll_ - totalDelta.y());
        }
        if (networkScene_) networkScene_->scheduleAdaptiveLodRefresh();
        emit viewportChanged();
        event->accept();
        return;
    }
    QGraphicsView::mouseMoveEvent(event);
    cursorInsideViewport_ = true;
    updateCursorHint(event->pos());
}

void NetworkView::mouseReleaseEvent(QMouseEvent* event) {
    if (panning_ &&
        (event->button() == Qt::MiddleButton || event->button() == Qt::LeftButton)) {
        panning_ = false;
        if (networkScene_) networkScene_->scheduleAdaptiveLodRefresh(false);
        syncDragModeForState();
        if (cursorInsideViewport_) {
            updateCursorHint(event->pos());
        }
        event->accept();
        return;
    }
    QGraphicsView::mouseReleaseEvent(event);
}

void NetworkView::leaveEvent(QEvent* event) {
    cursorInsideViewport_ = false;
    hideCursorHint();
    QGraphicsView::leaveEvent(event);
}

void NetworkView::keyPressEvent(QKeyEvent* event) {
    if (handlePanKeyPress(event)) {
        return;
    }
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        spacePressed_ = true;
        hideCursorHint();
        setDragMode(NoDrag);
        viewport()->setCursor(Qt::OpenHandCursor);
        event->accept();
        return;
    }
    QGraphicsView::keyPressEvent(event);
}

void NetworkView::keyReleaseEvent(QKeyEvent* event) {
    if (handlePanKeyRelease(event)) {
        return;
    }
    if (event->key() == Qt::Key_Alt && networkScene_ && networkScene_->isDraggingStations()) {
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        spacePressed_ = false;
        if (!panning_ && networkScene_) {
            syncDragModeForState();
        }
        if (cursorInsideViewport_) {
            updateCursorHint(lastCursorViewportPos_);
        }
        event->accept();
        return;
    }
    QGraphicsView::keyReleaseEvent(event);
}

void NetworkView::focusOutEvent(QFocusEvent* event) {
    stopKeyboardPanning();
    spacePressed_ = false;
    hideCursorHint();
    QGraphicsView::focusOutEvent(event);
}

void NetworkView::resizeEvent(QResizeEvent* event) {
    QGraphicsView::resizeEvent(event);
    if (networkScene_) networkScene_->scheduleAdaptiveLodRefresh();
    if (cursorInsideViewport_ && cursorHintLabel_ && cursorHintLabel_->isVisible()) {
        updateCursorHint(lastCursorViewportPos_);
    }
    emit viewportChanged();
}

QString NetworkView::buildCursorHintText(const QPoint& viewportPos) const {
    if (!networkScene_ || panning_ || spacePressed_) {
        return {};
    }
    if (networkScene_->isBranchingNewStation()) {
        return QStringLiteral("点击画布放置新车站 · Shift 锁八向 · 右键或点“结束本轮”结束");
    }
    switch (networkScene_->toolMode()) {
        case EditorTool::QuickSection: {
            if (!networkScene_->hasPendingSectionStart()) {
                return QStringLiteral("点击起点站开始连线 · Esc 退出");
            }
            const auto& pendingStart = networkScene_->pendingSectionStart();
            bool hoverOtherStation = false;
            for (const QGraphicsItem* it : items(viewportPos)) {
                if (it && it->type() == StationGraphicsItem::Type) {
                    const auto* stItem = static_cast<const StationGraphicsItem*>(it);
                    if (!pendingStart || stItem->stationId() != *pendingStart) {
                        hoverOtherStation = true;
                        break;
                    }
                }
            }
            return hoverOtherStation
                       ? QStringLiteral("点击连到此站 · 右键或点“结束本轮”完成")
                       : QStringLiteral("点击下一座车站连线 · 右键或点“结束本轮”完成");
        }
        case EditorTool::AddSection:
            return networkScene_->hasPendingSectionStart()
                       ? QStringLiteral("点击终点站创建区间 · 右键取消")
                       : QStringLiteral("点击起点站 · Esc 取消");
        case EditorTool::AddStation:
            return AppSettings::instance().promptRenameOnAddStation()
                       ? QStringLiteral("点击画布放站并立即命名 · Esc 退出")
                       : QStringLiteral("点击画布连续放站 · Esc 退出");
        case EditorTool::BuildLine:
            return QStringLiteral("点击车站构建线路 · 右键撤销上段 · 双击完成");
        default:
            return {};
    }
}

void NetworkView::updateCursorHint(const QPoint& viewportPos) {
    if (!cursorHintLabel_ || !viewport()) return;
    lastCursorViewportPos_ = viewportPos;
    const QString text = buildCursorHintText(viewportPos);
    if (text.isEmpty()) {
        hideCursorHint();
        return;
    }
    if (cursorHintLabel_->text() != text) {
        cursorHintLabel_->setText(text);
        cursorHintLabel_->adjustSize();
    }
    const QRect vp = viewport()->rect();
    const QSize sz = cursorHintLabel_->sizeHint();
    cursorHintLabel_->resize(sz);
    int x = viewportPos.x() + 16;
    int y = viewportPos.y() + 18;
    if (x + sz.width() > vp.right() - 4) {
        x = viewportPos.x() - sz.width() - 12;
    }
    if (y + sz.height() > vp.bottom() - 4) {
        y = viewportPos.y() - sz.height() - 12;
    }
    const int maxX = std::max(vp.left() + 4, vp.right() - sz.width() - 4);
    const int maxY = std::max(vp.top() + 4, vp.bottom() - sz.height() - 4);
    x = std::clamp(x, vp.left() + 4, maxX);
    y = std::clamp(y, vp.top() + 4, maxY);
    cursorHintLabel_->move(x, y);
    if (!cursorHintLabel_->isVisible()) {
        cursorHintLabel_->show();
    }
    cursorHintLabel_->raise();
}

void NetworkView::hideCursorHint() {
    if (cursorHintLabel_ && cursorHintLabel_->isVisible()) {
        cursorHintLabel_->hide();
    }
}

}  // namespace topodia::gui
