#pragma once
#include "gui/LineTimetableModel.h"
#include <QTableView>
class QComboBox;
class QCheckBox;
namespace railweave::gui {
class DiagramCanvasWidget;
class LineTimetableWidget final : public QWidget {
    Q_OBJECT
public:
    explicit LineTimetableWidget(DiagramCanvasWidget*, QWidget*);
    QTableView* view() const { return table; }
    LineTimetableModel* model() const { return m; }
    void refresh(const core::ProjectDocument&, const logic::DiagramAxis&, const logic::DiagramDisplayData&,
                 bool showSignalBoxes, bool showDepots = true);
    void setMaximized(bool);
    int trackStripWidth() const;
    bool stationAlignEnabled() const;
    void setStationAlignEnabled(bool enabled);
    void syncStationAlignment();
    bool syncWithDiagramEnabled() const;
    void setSyncWithDiagramEnabled(bool enabled);
    bool scrollToTrain(const core::TrainID& trainId);
    bool scrollToCell(const core::TrainID& trainId, const core::OccurrenceID& occurrenceId = {},
                      const core::StationID& stationId = {}, int preferredField = 0);
    bool isEditing() const;
    void setDragPreview(const core::TrainID& id, const LineTimetableModel::PreviewMap& overrides) {
        m->setDragPreview(id, overrides);
    }
    void clearDragPreview() { m->clearDragPreview(); }
    bool hasDragPreview() const { return m->hasDragPreview(); }
    using MultiPreviewMap = LineTimetableModel::MultiPreviewMap;
    void setSchedulePreview(const MultiPreviewMap& overrides) { m->setSchedulePreview(overrides); }
    void clearSchedulePreview() { m->clearSchedulePreview(); }
    bool hasSchedulePreview() const { return m->hasSchedulePreview(); }
    void setPinnedTrains(const std::vector<core::TrainID>& trainIds);
    bool pinnedOnlyEnabled() const { return state.filter.pinnedOnly; }
    void setPinnedOnlyEnabled(bool enabled);
    void setFilter(LineFilter, bool sync, bool visible = false);
    void setStationRule(const QString&, std::optional<LinePreferences::Rule>);
    bool synchronized() const { return syncCanvas; }
    QRect addTrainPromptRect() const;
    void triggerAddEmptyTrain(bool oppositeDirection = false);
signals:
    void addEmptyTrainRequested(bool oppositeDirection);
    void stationAlignToggled(bool enabled);
    void cellLocationSelected(const railweave::core::TrainID&, const railweave::core::OccurrenceID&,
                              const railweave::core::StationID&, int preferredField);
    void syncWithDiagramToggled(bool enabled);
    void clearPinnedRequested();
    void trainSelectedInTable(const railweave::core::TrainID& trainId);
    void copyTrainRequested(const railweave::core::TrainID& trainId);
    void pasteTrainRequested();
    void trainHeaderMenuRequested(const railweave::core::TrainID& trainId, const QPoint& globalPos);
    void hint(const QString&, bool);
    void editRequested(int, int, bool);

protected:
    void resizeEvent(QResizeEvent*) override;
    void moveEvent(QMoveEvent*) override;
    bool eventFilter(QObject*, QEvent*) override;

private:
    void rules();
    void filters();
    void stationMenu(QPoint);
    void updateView(bool save = false, bool sourceChanged = false);
    void updateWindow();
    void sync();
    DiagramCanvasWidget* canvas;
    const logic::DiagramDisplayData* display = nullptr;
    QTableView* table;
    LineTimetableModel* m;
    QComboBox *density, *mode, *direction;
    QCheckBox* syncSelection;
    QCheckBox* stationAlignCheck = nullptr;
    bool syncingAlignScroll = false;
    QString lastAlignmentHint;
    QCheckBox* pinnedOnlyCheck;
    QAction* pinnedOnlyAction;
    QAction* clearPinnedAction;
    bool restoring = false;
    LineLayout state;
    bool maximized = false, syncCanvas = false, visibleWindow = false;
    struct Anchor {
        QString train, occ, station;
        int row = -1, col = -1, field = -1, x = 0, y = 0;
    } anchor;
    void capture();
    void restore();
};
} // namespace railweave::gui
