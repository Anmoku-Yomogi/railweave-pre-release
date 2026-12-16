#pragma once

#include "core/Data.h"
#include "gui/SignalBoxEditorDialog.h"

#include <QColor>
#include <QPainterPath>
#include <QPointF>
#include <QString>
#include <QWidget>
#include <utility>
#include <vector>

class QKeyEvent;
class QMouseEvent;
class QPaintEvent;
class QPainter;

namespace railweave::gui {

/// TM:PE 路口画线风格交互画布：用于信号场/站内进路联锁编辑。
class SignalBoxCanvasWidget : public QWidget {
    Q_OBJECT

public:
    explicit SignalBoxCanvasWidget(SignalBoxEditorDialog* owner, QWidget* parent = nullptr);

    void refreshGeometryCache();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    struct PortGeometry {
        const SignalBoxEditorDialog::TrackPortInfo* port = nullptr;
        bool hasEntry = false;
        bool hasExit = false;
        QPointF entryPos;
        QPointF exitPos;
        QPointF hubEdgeAnchor;
        QPointF outerTip;
    };

    double hubRadius() const;
    double outerCardRadius() const;
    void recomputePortPositions();
    const PortGeometry* findPortGeom(const core::SectionID& secId) const;
    core::SectionID hitTestEntry(const QPointF& pt) const;
    core::SectionID hitTestExit(const QPointF& pt) const;
    std::pair<core::SectionID, core::SectionID> hitTestCurve(const QPointF& pt) const;
    static QPainterPath makeTransitionPath(const QPointF& from,
                                           const QPointF& to,
                                           const QPointF& hubCenter);
    static void drawArrowTip(QPainter& p,
                             const QPointF& tip,
                             const QPointF& unitDir,
                             const QColor& col,
                             double size);
    QString portShortText(const core::SectionID& secId) const;

    SignalBoxEditorDialog* owner_ = nullptr;
    std::vector<PortGeometry> portGeom_;
    core::SectionID lockedEntry_;
    core::SectionID hoveredEntry_;
    core::SectionID hoveredExit_;
    std::pair<core::SectionID, core::SectionID> hoveredCurve_;

    bool draggingFromEntry_ = false;
    bool dragMoved_ = false;
    core::SectionID dragSourceEntry_;
    QPointF dragStartPos_;
    QPointF dragCursorPos_;
};

}  // namespace railweave::gui
