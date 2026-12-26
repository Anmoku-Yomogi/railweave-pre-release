#pragma once

#include "core/Data.h"

#include <QGraphicsView>
#include <QPointF>
#include <QSet>

class QEvent;
class QFocusEvent;
class QLabel;
class QTimer;

namespace railweave::gui {

class QtSessionBridge;
class NetworkScene;

/// 线路图交互画布视图：负责缩放、平移、自适应窗口，不直接修改核心数据或布局坐标。
class NetworkView : public QGraphicsView {
    Q_OBJECT

public:
    NetworkView(NetworkScene* scene, QtSessionBridge* bridge, QWidget* parent = nullptr);

    double currentZoom() const;
    bool isOverviewPanZoom() const;
    void syncDragModeForState();
    void zoomBy(double factor);
    void setZoomFactor(double zoom);
    void resetZoom100();
    void fitToContent();
    void fitToSceneRect(const QRectF& sceneRect, double marginPx = 48.0);
    void zoomToSelection();
    void centerOnEntity(const core::StationID& stationId);

    /// 将当前缩放与滚动位置保存到活动布局的 layoutConfig 中（纯视图状态，不入撤销栈）。
    void saveViewStateToLayout();
    void restoreViewStateFromLayout();
    void ensureViewportWithinScene();

    /// 按视口像素偏移平移画布，以及支持 WASD 四向键盘平移（Shift 加速）。
    void panByViewportPixels(double dx, double dy);
    bool handlePanKeyPress(QKeyEvent* event);
    bool handlePanKeyRelease(QKeyEvent* event);
    void stopKeyboardPanning();

signals:
    void mouseScenePosChanged(const QPointF& scenePos);
    void zoomChanged(double zoom);
    void viewportChanged();

protected:
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void onKeyboardPanTick();
    void updateCursorHint(const QPoint& viewportPos);
    void hideCursorHint();
    QString buildCursorHintText(const QPoint& viewportPos) const;

    NetworkScene* networkScene_ = nullptr;
    QtSessionBridge* bridge_ = nullptr;
    QLabel* cursorHintLabel_ = nullptr;
    bool cursorInsideViewport_ = false;
    QPoint lastCursorViewportPos_;
    bool suppressScrollSignals_ = false;
    bool hasMouseScenePos_ = false;
    QPointF lastMouseScenePos_;
    bool panning_ = false;
    bool spacePressed_ = false;
    bool panShiftHeld_ = false;
    QSet<int> pressedPanKeys_;
    QTimer* panTimer_ = nullptr;
    QPoint panStartPos_;
    int panStartHScroll_ = 0;
    int panStartVScroll_ = 0;
    QPointF panStartCenter_;
};

}  // namespace railweave::gui
