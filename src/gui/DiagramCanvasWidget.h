#pragma once

#include "core/Data.h"
#include "logic/ConflictChecker.h"
#include "logic/DiagramService.h"
#include "logic/TimeUtils.h"

#include <QColor>
#include <optional>
#include <vector>
#include <QImage>
#include <QString>
#include <QWidget>
#include <memory>

namespace topodia::gui {

struct AiDraftDiagramRun {
    logic::DiagramTrainRun run;
    bool isNew = false;
    bool isModified = false;
    bool isDeleted = false;
    bool isFocused = false;
    bool isHighRisk = false;
    std::string proposalId;
};

/// 交互式时间—站序列车运行图画布：支持自适应纵向站距与滚动条、自适应时间刻度、车次运行线、停站标注、双向单线提示与冲突高亮。
class DiagramCanvasWidget : public QWidget {
    Q_OBJECT

public:
    struct ConflictHitCandidate {
        std::string conflictKey;
        logic::GlobalConflictType type = logic::GlobalConflictType::SingleTrackHeadOn;
        QString title;
        QString timeText;
        QString locationText;
        QColor color;
        double distancePx = 0.0;
    };
    std::vector<ConflictHitCandidate> hitTestConflictCandidates(const QPointF& pos) const;
    void setSelectedConflictKey(const QString& conflictKey);
    QString selectedConflictKey() const;
    std::unordered_set<std::string> axisVisibleConflictKeys() const;
    std::unordered_set<std::string> viewportVisibleConflictKeys() const;
    struct RenderStats {
        double totalPaintMs = 0.0;
        double lineLayerMs = 0.0;
        double hitCollectMs = 0.0;
        double labelLayoutMs = 0.0;
        int visibleRuns = 0;
        int effectiveTrainLabelRows = 0;
        int candidateSegments = 0;
        int totalNumberCandidates = 0;
        int placedLabels = 0;
        int suppressedLabels = 0;
        int reusedLabels = 0;
        bool lineLayerReused = false;
        bool hitCacheReused = false;
        bool tempHoverLabelShown = false;
    };
    RenderStats lastRenderStats() const;
    std::vector<core::TrainID> placedNumberTrainIds() const;
    std::optional<QRectF> placedNumberRect(const core::TrainID& trainId) const;
    std::optional<QRectF> tempHoverLabelRect() const;
    void setHoveredTrainForTest(const core::TrainID& trainId,
                                std::optional<QPointF> anchorPos = std::nullopt);

    struct StationAlignmentState {
        bool active = false;
        bool hideStationLabels = false;
        std::vector<double> stationScreenY;
        int totalStations = 0;
        int alignedStations = 0;
        int hiddenStations = 0;
        int scrollMin = 0;
        int scrollMax = 0;
        int scrollPage = 0;
        int scrollValue = 0;
        QString statusHint;
    };
    void setStationAlignment(const StationAlignmentState& alignment);
    void clearStationAlignment();
    bool isStationAlignmentActive() const;
    std::optional<double> stationScreenY(std::size_t stationIndex) const;
    QString stationAlignmentHint() const;

    explicit DiagramCanvasWidget(QWidget* parent = nullptr);
    ~DiagramCanvasWidget() override;

    struct TrainHitCandidate {
        core::TrainID trainId;
        QString trainNumber;
        QColor color;
        QString directionText, locationText, timeText;
        core::OccurrenceID occurrenceId;
        core::StationID stationId;
        int preferredField = 0;
        double distancePx = 0.0;
    };
    std::vector<TrainHitCandidate> hitTestTrainCandidates(const QPointF& pos) const;
    const core::TrainID& previewTrainId() const;
    const core::TrainID& selectedTrainId() const;
    void setPreviewTrainId(const core::TrainID& trainId);

    void setDisplayData(const logic::DiagramDisplayData& data);
    void setAiDraftRuns(const std::vector<AiDraftDiagramRun>& runs);
    void clearAiDraftRuns();
    bool hasAiDraftRuns() const;
    const std::vector<AiDraftDiagramRun>& aiDraftRuns() const;
    void setSchedulePreviewRuns(const std::vector<logic::DiagramTrainRun>& runs);
    void clearSchedulePreviewRuns();
    bool hasSchedulePreviewRuns() const;
    const std::vector<logic::DiagramTrainRun>& schedulePreviewRuns() const;
    void setPinnedCompareTrains(const std::vector<core::TrainID>& trainIds);
    void clearPinnedCompareTrains();
    const std::vector<core::TrainID>& pinnedCompareTrains() const;
    void setSelectedTrainId(const core::TrainID& trainId);
    void setTrainFocusActive(bool active);
    void setRelatedTrains(const std::vector<logic::TrainRelationSummary>& relations);
    void clearRelatedTrains();
    bool hasRelatedTrains() const;
    bool isRelatedTrain(const core::TrainID& trainId) const;
    void setTrainLabelMode(int mode); // 0 自动，1 仅选中或悬停，2 隐藏
    void setTrainLabelRows(int rows); // 0 自动，每侧 1–4 行
    void setExternalLabelMode(int mode); // 0 仅选中或悬停，1 全部
    void setStopNodeMode(int mode); // 0 仅交互时显示，1 仅选中车次显示，2 全部显示，3 始终隐藏
    void setCrossMidnightStyle(logic::CrossMidnightStyle style);
    void setShowMinuteLabels(bool show);
    void setShowConflicts(bool show);
    void setConflictAnalysis(bool enabled, const std::vector<logic::GlobalConflict>& conflicts);
    void setShowSignalBoxes(bool show);
    bool showSignalBoxes() const;
    void setShowDepots(bool show);
    bool showDepots() const;
    void setShowExternalLabels(bool show);
    bool showExternalLabels() const;
    void setTimeRange(core::ServiceTime start, core::ServiceTime end);
    core::ServiceTime timeStart() const;
    core::ServiceTime timeEnd() const;
    core::ServiceTime visibleTimeStart() const;
    core::ServiceTime visibleTimeEnd() const;

    int leftAxisWidth() const;
    bool panToTrainKeepingZoom(const core::TrainID& trainId);
    double zoomX() const;
    double zoomY() const;
    void setZoomFactors(double zx, double zy);

    void setHighlightedOccurrence(const core::TrainID&, const core::OccurrenceID&, int preferredField = 0);
    void clearHighlightedOccurrence();
    const core::TrainID& highlightedOccurrenceTrainId() const;
    const core::OccurrenceID& highlightedOccurrenceId() const;
    bool simulateDragPreview(const core::TrainID&, const core::OccurrenceID&, bool, int64_t, bool);
    void cancelActiveDrag();
    bool isDraggingNode() const;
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
    /// 仅定位横向视口，保留完整时间范围和纵向视图。
    void fitTimeWindow(core::ServiceTime start, core::ServiceTime end);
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
    void alignedVerticalWheelRequested(int pixelDelta);
    void alignedVerticalScrollRequested(int value);
    void conflictViewportChanged();
    void conflictClicked(const QString& conflictKey);
    void trainCompareToggleRequested(const QString& trainId);
    void trainClicked(const QString& trainId);
    void trainLocationClicked(const QString& trainId, const QString& occurrenceId,
                              const QString& stationId, int preferredField);
    void trainDoubleClicked(const QString& trainId);
    void trainContextMenuRequested(const QString& trainId, const QPoint& globalPos);
    void stationContextMenuRequested(const QString& stationId, const QPoint& globalPos);
    void trainNodeDragPreviewChanged(const QString& trainId, const QString& occurrenceId,
                                     bool isArrival, qint64 deltaSeconds, bool cascadeFollowing);
    void trainNodeDragPreviewEnded();
    void stationClicked(const QString& stationId);
    void axisHopNetClicked(int displayRowIndex, const QPoint& globalPos);
    void hoveredInfoChanged(const QString& info);
    void trainNodeTimeDragged(const QString& trainId,
                              const QString& occurrenceId,
                              bool isArrival,
                              qint64 deltaSeconds,
                              bool cascadeFollowing);

protected:
    bool event(QEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    void commitCandidateSelection(TrainHitCandidate candidate);
    void commitPopupRow(int row);
    void showCandidatePopup(QPoint pos, std::vector<TrainHitCandidate> candidates,
                            std::vector<ConflictHitCandidate> conflicts = {});
    bool eventFilter(QObject* watched, QEvent* event) override;
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace topodia::gui
