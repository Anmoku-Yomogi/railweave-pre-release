#pragma once

#include <QFrame>
#include <QPixmap>
#include <QPointF>
#include <QRectF>

class QLabel;
class QPushButton;
class QWidget;

namespace railweave::gui {

class NetworkView;
class QtSessionBridge;

/// 线路图画布左下角可折叠悬浮缩略图导航组件（离线缓存骨架底图，仅叠加动态视口框）。
class MinimapWidget : public QFrame {
    Q_OBJECT

public:
    MinimapWidget(QtSessionBridge* bridge, NetworkView* view, QWidget* parent = nullptr);

    bool isExpanded() const { return expanded_; }
    void setExpanded(bool expanded);
    void setStandaloneToggleVisible(bool visible);
    void syncSizeToHost(const QSize& hostSize);

    QPushButton* toggleButton() const { return toggleBtn_; }
    QWidget* canvasWidget() const { return canvas_; }
    bool hasValidCache() const { return !cachedPixmap_.isNull() && !cacheDirty_; }

    /// 地图点击坐标映射为场景坐标（供测试与内部交互复用）。
    QPointF mapCanvasPosToScene(const QPointF& canvasPos) const;

public slots:
    void invalidateCache();
    void updateViewportRect();

signals:
    void expandedChanged(bool expanded);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Mapping {
        QRectF worldBounds;
        double scale = 1.0;
        QPointF offset;
        bool valid = false;
    };

    Mapping computeMapping(const QSize& canvasSize) const;
    void rebuildCacheIfNeeded(const QSize& canvasSize);
    void centerViewAtCanvasPos(const QPointF& canvasPos);

    QtSessionBridge* bridge_ = nullptr;
    NetworkView* view_ = nullptr;
    bool expanded_ = false;
    bool standaloneToggleVisible_ = true;
    bool cacheDirty_ = true;
    bool draggingViewport_ = false;

    QPushButton* toggleBtn_ = nullptr;
    QWidget* headerBar_ = nullptr;
    QLabel* titleLabel_ = nullptr;
    QPushButton* collapseBtn_ = nullptr;
    QWidget* canvas_ = nullptr;

    QPixmap cachedPixmap_;
    Mapping cachedMapping_;
    QRectF currentSceneViewportRect_;
};

}  // namespace railweave::gui
