#pragma once

#include "core/Data.h"
#include "logic/DiagramService.h"
#include "logic/TimeUtils.h"

#include <QImage>
#include <QString>
#include <QWidget>
#include <memory>

namespace railweave::gui {

/// 交互式时间—站序列车运行图画布：支持自适应纵向站距与滚动条、自适应时间刻度、车次运行线、停站标注、双向单线提示与冲突高亮。
class DiagramCanvasWidget : public QWidget {
    Q_OBJECT

public:
    explicit DiagramCanvasWidget(QWidget* parent = nullptr);
    ~DiagramCanvasWidget() override;

    void setDisplayData(const logic::DiagramDisplayData& data);
    void setSelectedTrainId(const core::TrainID& trainId);
    void setCrossMidnightStyle(logic::CrossMidnightStyle style);
    void setShowMinuteLabels(bool show);
    void setShowConflicts(bool show);
    void setShowSignalBoxes(bool show);
    bool showSignalBoxes() const;
    void setShowExternalLabels(bool show);
    bool showExternalLabels() const;
    void setTimeRange(core::ServiceTime start, core::ServiceTime end);
    core::ServiceTime timeStart() const;
    core::ServiceTime timeEnd() const;

    double zoomX() const;
    double zoomY() const;
    void setZoomFactors(double zx, double zy);

    void setDragEditEnabled(bool enabled);
    bool isDragEditEnabled() const;
    bool simulateDragPoint(const core::TrainID& trainId,
                           const core::OccurrenceID& occId,
                           bool isArrival,
                           int64_t deltaSeconds,
                           bool cascadeFollowing);

    void zoomXBy(double factor);
    void zoomYBy(double factor);
    void resetZoom();
    void fitToTrains();
    void fitAllStations();

    double contentWidth() const;
    double contentHeight() const;
    double horizontalScrollOffset() const;
    double verticalScrollOffset() const;
    void setHorizontalScrollOffset(double x);
    void setVerticalScrollOffset(double y);

    QImage renderToImage(int minWidth = 1600, int minHeight = 900) const;
    const logic::DiagramDisplayData& displayData() const;

signals:
    void trainClicked(const QString& trainId);
    void trainDoubleClicked(const QString& trainId);
    void stationClicked(const QString& stationId);
    void axisHopNetClicked(int displayRowIndex, const QPoint& globalPos);
    void hoveredInfoChanged(const QString& info);
    void trainNodeTimeDragged(const QString& trainId,
                              const QString& occurrenceId,
                              bool isArrival,
                              qint64 deltaSeconds,
                              bool cascadeFollowing);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace railweave::gui
