#pragma once

#include "core/Data.h"

#include <QGraphicsView>
#include <QPointF>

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
    void zoomToSelection();
    void centerOnEntity(const core::StationID& stationId);

    /// 将当前缩放与滚动位置保存到活动布局的 layoutConfig 中（纯视图状态，不入撤销栈）。
    void saveViewStateToLayout();
    void restoreViewStateFromLayout();
    void ensureViewportWithinScene();

signals:
    void mouseScenePosChanged(const QPointF& scenePos);
    void zoomChanged(double zoom);
    void viewportChanged();

protected:
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    NetworkScene* networkScene_ = nullptr;
    QtSessionBridge* bridge_ = nullptr;
    bool panning_ = false;
    bool spacePressed_ = false;
    QPoint panStartPos_;
    int panStartHScroll_ = 0;
    int panStartVScroll_ = 0;
    QPointF panStartCenter_;
};

}  // namespace railweave::gui
