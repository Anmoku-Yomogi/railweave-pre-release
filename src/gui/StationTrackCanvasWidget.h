#pragma once

#include "core/Data.h"
#include <QColor>
#include <QLineF>
#include <QString>
#include <QWidget>
#include <map>
#include <vector>

namespace railweave::gui {

class StationTrackEditorDialog;

enum class StationYardVisualStyle { DarkInterlocking = 0, LightBlueprint = 1 };

class StationTrackCanvasWidget final : public QWidget {
    Q_OBJECT
public:
    explicit StationTrackCanvasWidget(StationTrackEditorDialog* editor);
    void refresh();
    QRect yardBoxRect() const;
    QLineF trackLineSegment(const core::StationTrackID& trackId) const;
    QPointF portAnchorPoint(const core::SectionID& sectionId) const;

    void setVisualStyle(StationYardVisualStyle style);
    StationYardVisualStyle visualStyle() const { return style_; }
    void setFocusOnlyMode(bool enabled);
    bool focusOnlyMode() const { return focusOnly_; }
    void fitToView();
    double zoomFactor() const { return zoom_; }
    void setZoomFactor(double zoom);
    int ladderBusCount(core::StationThroatSide side) const;

protected:
    void wheelEvent(QWheelEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void paintEvent(QPaintEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;

private:
    struct Hit {
        core::SectionID section;
        core::StationTrackID track;
        core::StationThroatSide side = core::StationThroatSide::Left;
    };
    QLineF trackLine(int row) const;
    QPointF anchor(int row, core::StationThroatSide side) const;
    struct LadderGroup {
        std::vector<int> rows, ports;
        double busX = 0;
        QColor color;
        QString label;
    };
    struct Throat {
        std::vector<core::SectionID> ports;
        std::vector<LadderGroup> groups;
        double anchorX = 0;
    };
    std::map<core::StationThroatSide, Throat> throats_;
    std::map<core::StationTrackID, int> indices_;
    std::vector<double> rowY_;
    QRectF sceneYardBox_, sceneRect_;
    QPointF sceneToWidget(QPointF point) const;
    QPointF widgetToScene(QPointF point) const;
    void zoomAt(double zoom, QPointF point);
    double zoom_ = 1;
    QPointF pan_, panStart_;
    bool autoFit_ = true;
    bool focusOnly_ = false;
    Qt::MouseButton panButton_ = Qt::NoButton;
    StationYardVisualStyle style_ = StationYardVisualStyle::DarkInterlocking;
    QPointF endpoint(const Hit& hit) const;
    void showPortMenu(Hit hit, QPoint global);
    Hit pressed_;
    QPoint pressPos_, pointer_;
    bool dragging_ = false;
    Hit hitTest(QPoint pos) const;
    StationTrackEditorDialog* editor_;
    Hit hover_, selected_;
};

}  // namespace railweave::gui
