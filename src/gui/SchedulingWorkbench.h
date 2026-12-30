#pragma once
#include "app/AiBridgeService.h"
#include "logic/StationTrackQuery.h"

#include "core/Data.h"
#include "gui/TrainFilterIndex.h"
#include "gui/StationTimetablePage.h"
#include <QPersistentModelIndex>
#include "logic/DiagramService.h"
#include "logic/ConflictChecker.h"
#include "logic/TimeUtils.h"

#include <QString>
#include <QShortcut>
#include <QVariant>
#include <QWidget>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QEvent;
class QFrame;
class QLabel;
class QLineEdit;
class QMenu;
class QListWidget;
class QTimer;
class QPushButton;
class QSpinBox;
class QSplitter;
class QStackedWidget;
class QTabWidget;
class QTableView;
class QTableWidget;
class QTableWidgetItem;
class QToolButton;

namespace topodia::gui {
class BatchGeneratePanel;
class LineTimetableWidget;

class DiagramCanvasWidget;
class GlobalConflictPanel;
class QtSessionBridge;
class RoutePanel;
class StationTimetablePage;
class TrainPickerWidget;
class TrainTypesPage;
class TrainsPage;

/// 独立列车排图与运行图工作台：整合纵轴投影、双向单线/复线视图、单站定制排图计划、对齐时刻表矩阵与列车路径/种别管理。
class SchedulingWorkbench : public QWidget {
    Q_OBJECT

public:
    std::vector<logic::ReachableTrackOption> availablePlanTracksForRow(std::size_t row) const;
    bool selectPlanTrackForRow(std::size_t row, std::optional<core::StationTrackID> id);
    bool assignAxisCellTrack(const core::TrainID&, const core::OccurrenceID&,
                             std::optional<core::StationTrackID>);

    core::TrainID insertEmptyTrainOnAxis(bool oppositeDirection = false);
    bool rerouteTrainAlongCurrentAxisToRow(
        const core::TrainID& tid, int targetAxisRow,
        std::optional<core::ServiceTime> targetArrival = std::nullopt,
        std::optional<core::ServiceTime> targetDeparture = std::nullopt,
        bool allowOverwriteActiveTail = false);
    bool setAxisCellStopType(const core::TrainID& tid,
                             const core::OccurrenceID& occ,
                             core::StopType stopType);
    bool trimTrainRouteEndpointOnAxis(const core::TrainID& tid,
                                      const core::OccurrenceID& occ,
                                      bool asOrigin);
    bool propagateAxisTimesFromCell(const core::TrainID& tid,
                                    const core::OccurrenceID& occ,
                                    bool forward);
    bool editTrainInfoInline(const core::TrainID& tid,
                             const std::string& number,
                             const std::string& name,
                             const core::TrainTypeID& typeId,
                             const std::string& directionLabel,
                             const std::string& formation);

    explicit SchedulingWorkbench(QtSessionBridge* bridge, QWidget* parent = nullptr);
    ~SchedulingWorkbench() override = default;

    void refreshAll();
    void setWorkspaceActive(bool active);
    void setAiDraftBadges(const app::AiDraftBadgeSummary& badges);
    void setAiDraftOverlay(const app::AiDraftVisualOverlay& overlay);
    void clearAiDraftOverlay();
    void focusAiDeparture(core::ServiceTime departure);
    void setAxisMode(logic::DiagramAxisMode mode);
    void selectLineAxis(const core::LineID& lineId);
    void selectTrainAxis(const core::TrainID& trainId);
    void setCustomEndpoints(const core::StationID& origin, const core::StationID& dest);
    bool switchAxisHopSectionNet(std::size_t hopIndex, const core::SectionNetID& targetNetId);
    std::size_t switchAxisAllParallelHopsToNet(const core::SectionNetID& targetNetId);

    void setIncludeOppositeTrack(bool include);
    bool includeOppositeTrack() const;

    void toggleInvertAxis();
    bool isAxisInverted() const;

    void selectTrainForScheduling(const core::TrainID& trainId);
    bool switchCurrentTrainHopSection(std::size_t hopIndex, const core::SectionID& targetSectionId);
    void setStationStopTypeInPlan(std::size_t row,
                                  core::StopType stopType,
                                  std::optional<int64_t> customDwellSec = std::nullopt);
    bool applyCurrentSchedulePlan();
    void applyDefaultDwellSetting(int seconds);
    void setParamSectionExpanded(bool expanded);
    bool hasUnsavedPlanChanges() const { return planDirty_; }
    bool isPlanPreviewActive() const { return previewSource_ == PreviewSource::SchedulePlan; }
    bool isPlanPreviewStale() const { return planPreviewStale_; }
    const logic::ScheduleConflictDiff& currentPlanConflictDiff() const { return previewDiff_; }
    void flushPlanPreviewNow();
    void applySchedulePreview(const std::vector<logic::SchedulePreviewOverride>& overrides,
                              const logic::ScheduleConflictDiff& diff, const QString& label);
    void clearSchedulePreview();
    bool copyAxisTrain(const core::TrainID& trainId);
    bool hasCopiedAxisTrain() const;
    core::TrainID pasteAxisTrain();
    core::TrainID duplicateTrain(const core::TrainID& srcId,
                                 const std::string& newNumber,
                                 int64_t shiftSeconds = 0,
                                 bool copySchedule = true);
    void filterPlanStations(const QString& keyword, int stopFilterIndex = 0);
    int visiblePlanRowCount() const;

    DiagramCanvasWidget* diagramCanvas() const { ensureCurrent(); return diagramCanvas_; }
    const std::vector<core::TrainID>& pinnedCompareTrains() const { ensureCurrent(); return pinnedCompareTrains_; }
    bool isTrainPinnedForCompare(const core::TrainID& id) const;
    void pinTrainForCompare(const core::TrainID& id);
    void pinTrainsForCompare(const std::vector<core::TrainID>& ids);
    void unpinTrainForCompare(const core::TrainID& id);
    void toggleTrainComparePin(const core::TrainID& id);
    void clearCompareTrains();
    void enterStationFullscreen(const core::StationID& stationId = {});
    void leaveStationFullscreen();
    bool isStationFullscreenActive() const { return stationFullscreen_.has_value(); }
    StationTimetablePage* stationTimetablePage() const { return stationTimetablePage_; }
    LineTimetableWidget* lineTimetableWidget() const { ensureCurrent(); return lineTable_; }
    QTableView* axisTimetableTable() const { ensureCurrent(); return axisTimetableTable_; }
    BatchGeneratePanel* batchGeneratePanel() const { return batchPanel_; }
    QPushButton* previewPlanButton() const { return previewPlanBtn_; }
    QPushButton* cancelPlanButton() const { return cancelPlanBtn_; }
    QTableWidget* planTable() const { ensureCurrent(); return planTable_; }
    QTabWidget* leftTabs() const { return leftTabs_; }
    QToolButton* editorMoreButton() const { return editorMoreBtn_; }
    void showEditorPage(int index);
    TrainTypesPage* trainTypesPage() const { return trainTypesPage_; }
    void showTrainTypesPage();
    void showSchedulePlanPage();
    void showBatchGeneratePage();
    void showRouteConfigPage();
    void showTrainInTimetable(const core::TrainID& trainId);
    GlobalConflictPanel* globalConflictPanel() const { return globalConflictPanel_; }
    QString diagramToolHint() const;
    void showGlobalConflictTab();
    void jumpToConflict(const QString& trainId,
                        const QString& sectionId = {},
                        const QString& occurrenceId = {});
    QToolButton* paramToggleButton() const { return paramToggleBtn_; }
    QWidget* paramContentWidget() const { return paramContentWidget_; }
    QCheckBox* templateOnlyCheck() const { return templateOnlyCheck_; }
    QCheckBox* syncWithBaseCheck() const { return syncWithBaseCheck_; }
    QAction* showDepotsAction() const { return showDepotsAction_; }
    QCheckBox* showSignalBoxesCheck() const { return showSignalBoxesCheck_; }
    QCheckBox* showExternalLabelsCheck() const { return showExternalLabelsCheck_; }
    QCheckBox* parallelNetsCheckBox() const { return parallelNetsCheck_; }
    QPushButton* batchRenumberBtn() const { return batchRenumberBtn_; }
    RoutePanel* routePanel() const { return routePanel_; }
    TrainPickerWidget* axisTrainPicker() const { ensureCurrent(); return axisTrainPicker_; }
    TrainPickerWidget* schedTrainPicker() const { ensureCurrent(); return schedTrainPicker_; }
    QComboBox* customOriginCombo() const { ensureCurrent(); return customOriginCombo_; }
    QComboBox* customDestCombo() const { ensureCurrent(); return customDestCombo_; }
    QComboBox* customNetCombo() const { ensureCurrent(); return customNetCombo_; }
    QComboBox* customCandidateCombo() const { ensureCurrent(); return customCandidateCombo_; }

    bool applyDiagramConfig(const core::DiagramID& diagramId);
    core::DiagramID saveCurrentAsDiagramConfig(const QString& name);
    bool renameDiagramConfig(const core::DiagramID& diagramId, const QString& newName);
    bool deleteDiagramConfig(const core::DiagramID& diagramId);
    QComboBox* diagramConfigCombo() const { ensureCurrent(); return diagramConfigCombo_; }
    QComboBox* focusModeCombo() const { return focusModeCombo_; }
    QPushButton* saveDiagramConfigButton() const { return saveDiagramConfigBtn_; }
    QPushButton* newDiagramConfigButton() const { return newDiagramConfigBtn_; }
    QPushButton* renameDiagramConfigButton() const { return renameDiagramConfigBtn_; }
    QPushButton* deleteDiagramConfigButton() const { return deleteDiagramConfigBtn_; }

signals:
    void switchToNetworkRequested();
    void switchToNetworkWithToolRequested(int editorToolInt);
    void showTrainRouteOnNetworkRequested(const QString& trainId);
    void requestPickRouteOnNetwork(const QString& trainId);
    void openTimetableDialogRequested(const QString& trainId, const QString& occId);
    void statusHintChanged(const QString& text, bool isError);
    void diagramToolHintChanged(const QString& text);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    void onDataChanged(const std::vector<topodia::core::DataChangedEvent>& events);
    void onDocumentReset();

    void onAxisModeComboChanged(int index);
    void onLineComboChanged(int index);
    void onAxisTrainChanged(const topodia::core::TrainID& trainId);
    void onFindCustomAxis();
    void onCustomCandidateChanged(int index);
    void onOppositeTrackToggled(bool checked);
    void onParallelNetsToggled(bool checked);
    void onInvertAxisClicked();
    void onTimeRangeChanged(int index);
    void onProportionalYToggled(bool checked);
    void onMinuteLabelsToggled(bool checked);
    void onConflictToggled(bool checked);
    void onExportPng();
    void onDiagramConfigComboChanged(int index);
    void onSaveDiagramConfig();
    void onNewDiagramConfig();
    void onRenameDiagramConfig();
    void onDeleteDiagramConfig();

    void onSchedTrainChanged(const topodia::core::TrainID& trainId);
    void onQuickNewTrain();
    void onDuplicateCurrentTrain();
    void onTemplateOnlyToggled(bool checked);
    void onSyncWithBaseToggled(bool checked);
    void onNumberRangeManager();
    void onPlanParamsChanged();
    void onPlanTableItemChanged(QTableWidgetItem* item);
    void onPlanTableContextMenu(const QPoint& pos);
    void onApplyStopPreset(int presetMode);
    void onBatchScheduleDialog();
    void onReverseReturnDialog();

    void onAxisTimetableCellDoubleClicked(int row, int col, bool track);
    void onCanvasTrainClicked(const QString& trainId);
    void onCanvasTrainDoubleClicked(const QString& trainId);
    void onCanvasStationClicked(const QString& stationId);
    void onCanvasAxisHopNetClicked(int displayRowIndex, const QPoint& globalPos);
    void onCanvasNodeTimeDragged(const QString& trainId,
                                 const QString& occurrenceId,
                                 bool isArrival,
                                 qint64 deltaSeconds,
                                 bool cascadeFollowing);

private:
    // 隐藏期间只合并刷新范围，不保留大量事件或工程对象指针。
    struct PendingRefresh {
        bool full = false;
        bool axis = false;
        bool configs = false;
        bool trains = false;
        bool display = false;
        bool currentTrain = false;
        bool times = false;
        bool network = false;
    } pending_;
    bool workspaceActive_ = true;
    bool syncingConflictCanvas_ = false;
    void refreshWorkspace();
    void ensureCurrent();
    void ensureCurrent() const { const_cast<SchedulingWorkbench*>(this)->ensureCurrent(); }
    struct AxisExtension {
        std::size_t pivot = 0;
        bool overwrites = false;
        std::vector<std::size_t> rows;
        std::vector<const core::Section*> sections;
    };
    std::optional<AxisExtension> planAxisExtension(const core::TrainID&, int, bool);
    std::vector<const core::Section*> chooseAxisSections(
        const std::vector<std::size_t>& axisIndices, const core::SectionID* incoming,
        bool requireConnected);
    void pickPlanTrack(int row, int col);
    void onAxisTrackMenu(const QPoint& pos);
    void onAxisHeaderMenu(const core::TrainID& trainId, const QPoint& globalPos);
    void openEditTrainInfoDialog(const core::TrainID& tid);
    bool commitAxisTrack(const core::TrainID&, const core::OccurrenceID&,
                         std::optional<core::StationTrackID>, const std::string& legacy);
    std::optional<core::ScheduleRecord> planTrackRecord(std::size_t row) const;
    enum PlanColumn {
        PlanSequence, PlanStation, PlanStopType, PlanDwell, PlanRunTime, PlanNet,
        PlanPlatform, PlanLock, PlanArrival, PlanDeparture, PlanColumnCount
    };

    void buildUi();
    void connectSignals();
    void setupDiagramEmptyGuideCard();
    void refreshDiagramEmptyGuideCard();
    void positionDiagramEmptyGuideCard();

    bool initializeDiagramAxis();
    void focusCurrentTrain(bool onlyIfOutsideAxis);
    void fitTrainTimeWindow();
    bool initialAxisPending_ = true;

    void applyCanvasDrag(const QString&, const QString&, bool, qint64, bool, bool preview);
    struct StationFullscreenSnapshot {
        bool editorVisible, editorMaximized;
        int editorWidth, editorTab;
        QList<int> horizontalSizes;
        double panX, panY;
        QPersistentModelIndex currentIndex;
        int scrollX, scrollY;
        StationTimetablePage::StationViewState station;
    };
    std::optional<StationFullscreenSnapshot> stationFullscreen_;
    void finishStationFullscreen(bool restoreContent);
    struct ConflictOriginSnapshot {
        logic::DiagramAxis axis;
        bool valid, inverted;
        int mode, candidate, range;
        QVariant line, origin, destination, via, net;
        core::TrainID axisTrain;
        core::DiagramID diagram;
        core::ServiceTime start, end;
        double zoomX, zoomY, panX, panY;
    };
    struct FocusSnapshot : ConflictOriginSnapshot {
        bool showDepots = true;
        std::vector<std::pair<QCheckBox*, bool>> displayOptions;
        int trainLabelMode, trainLabelRows = 0, externalLabelMode, stopNodeMode;
        TrainFilterCriteria axisFilter, scheduleFilter;
        QString stationSearch;
        int stopFilter;
        int editorTab, editorWidth;
        bool editorVisible, editorMaximized;
        QList<int> horizontalSizes;
    };
    std::optional<FocusSnapshot> focusSnapshot_;
    struct ConflictCompareSnapshot : ConflictOriginSnapshot {
        std::vector<core::TrainID> pinnedTrains;
        core::TrainID currentTrainId;
        bool pinnedOnly, editorVisible, editorMaximized;
        int editorTab;
        QList<int> horizontalSizes;
        std::optional<ConflictOriginSnapshot> originBeforeCompare;
    };
    std::optional<ConflictOriginSnapshot> conflictOriginSnapshot_;
    std::optional<ConflictCompareSnapshot> conflictCompareSnapshot_;
    void saveAxisView(ConflictOriginSnapshot& view) const;
    void restoreAxisControls(const ConflictOriginSnapshot& view);
    void restoreAxisView(const ConflictOriginSnapshot& view);
    void refreshConflictCanvas();
    void syncConflictVisibility();
    void rememberConflictOrigin();
    void locateConflict(const logic::GlobalConflict& c);
    void returnFromConflictOrigin();
    void adjustConflictTrain(const QString& trainId, const QString& occId, const QString& stationId);
    void enterConflictCompare(const logic::GlobalConflict& c);
    void exitConflictCompare();
    QComboBox* trainLabelMode_ = nullptr;
    QSpinBox* trainLabelRows_ = nullptr;
    QComboBox* externalLabelMode_ = nullptr;
    QComboBox* stopNodeMode_ = nullptr;
    QShortcut* exitFocusShortcut_ = nullptr;
    void enterTrainFocus();
    void leaveTrainFocus(bool restore);
    void updateTrainFocusControls();
    void syncFocusRelatedTrains();
    void setTrainAxisControls(const core::TrainID& trainId);

    void refreshAxisTrainPicker();
    void repopulateAxisSelectors();
    void repopulateDiagramConfigCombo();
    void clearActiveDiagramConfigSelection(bool keepFocus = false);
    void repopulateSchedTrainCombo();
    core::DiagramConfig buildDiagramConfigSnapshot(const core::DiagramID& id,
                                                   const std::string& name) const;
    void rebuildAxisAndDisplay(bool fitTimeRangeIfAuto = true);
    void rebuildDisplayData(bool fitTimeRangeIfAuto = true);
    void refreshSwitchedAxis(const core::SectionNetID& targetNetId, std::size_t changed);
    void populateAxisTimetableTable();

    void loadPlanForTrain(const core::TrainID& trainId);
    void syncTemplateControlsFromCurrentTrain();
    void syncPlanUiFromCurrentPlan();
    void syncCurrentPlanFromUiParams();
    void populatePlanTable();
    void populatePlanNetCell(int row, const core::Train* train);
    void refreshPlanTableTimesOnly();
    void applyPlanTableFilter();
    void cacheCurrentPlan();
    void setPlanDirty(bool dirty);
    bool confirmDiscardOrSavePlan(const QString& actionLabel);
    bool switchEditingTrain(core::TrainID trainId);
    core::TrainID previousAxisTrainId_;
    void openCustomStationPicker(QComboBox* targetCombo, const QString& title);

    logic::DiagramRenderOptions buildRenderOptions() const;
    QString stationDisplayName(const core::StationID& id) const;

    QtSessionBridge* bridge_ = nullptr;
    bool syncingTrainSelection_ = false;
    bool populating_ = false;
    void previewPlan();
    void projectSchedulePreview();
    void syncAiDraftRunsToCanvas();
    void resetPreviewResults();
    void invalidatePlanPreview();
    void updatePreviewBar();
    core::OperationResult<core::Schedule> generateCurrentSchedule(const core::Train& train) const;
    enum class PreviewSource { None, SchedulePlan, ExternalAssist };
    PreviewSource previewSource_ = PreviewSource::None;
    std::vector<logic::SchedulePreviewOverride> previewOverrides_;
    logic::ScheduleConflictDiff previewDiff_;
    std::unordered_map<core::OccurrenceID, core::ScheduleRecord> draftTimes_;
    bool planPreviewStale_ = false;
    bool applyingPlan_ = false;
    QTimer* planPreviewDebounceTimer_ = nullptr;
    QWidget* planPreviewBar_ = nullptr;
    QLabel* planPreviewStatusLabel_ = nullptr;
    QListWidget* planPreviewConflictList_ = nullptr;
    QPushButton* planPreviewRefreshBtn_ = nullptr;
    void updatePlanSummary();
    std::optional<core::Schedule> previewSchedule_;
    QPushButton* previewPlanBtn_ = nullptr;
    QPushButton* cancelPlanBtn_ = nullptr;
    bool planDirty_ = false;

    // 当前运行图纵轴与显示数据状态
    logic::DiagramAxis currentAxis_;
    bool hasValidAxis_ = false;
    bool axisInverted_ = false;
    std::vector<logic::DiagramAxis> customAxes_;
    logic::DiagramDisplayData displayData_;
    app::AiDraftVisualOverlay aiDraftOverlay_;
    core::DiagramID currentDiagramConfigId_;

    // 当前排图计划与按列车 ID 缓存的未提交草稿
    void addAxisClipboardActions(QMenu& menu, const core::TrainID& trainId);
    std::optional<core::TrainID> copiedAxisTrainId_;
    core::TrainID currentTrainId_;
    logic::TrainSchedulePlan currentPlan_;
    std::unordered_map<core::TrainID, logic::TrainSchedulePlan> planCache_;

    // 顶部控制栏控件
    QComboBox* axisModeCombo_ = nullptr;
    QStackedWidget* modeInputStack_ = nullptr;
    QComboBox* lineCombo_ = nullptr;
    TrainPickerWidget* axisTrainPicker_ = nullptr;
    QComboBox* customOriginCombo_ = nullptr;
    QToolButton* customOriginPickBtn_ = nullptr;
    QComboBox* customDestCombo_ = nullptr;
    QToolButton* customDestPickBtn_ = nullptr;
    QComboBox* customViaCombo_ = nullptr;
    QComboBox* customNetCombo_ = nullptr;
    QPushButton* findCustomAxisBtn_ = nullptr;
    QComboBox* customCandidateCombo_ = nullptr;

    QCheckBox* oppositeTrackCheck_ = nullptr;
    QCheckBox* parallelNetsCheck_ = nullptr;
    QPushButton* invertAxisBtn_ = nullptr;
    QComboBox* timeRangeCombo_ = nullptr;
    QPushButton* focusTrainBtn_ = nullptr;
    QComboBox* focusModeCombo_ = nullptr;
    QCheckBox* proportionalYCheck_ = nullptr;
    QCheckBox* minuteLabelsCheck_ = nullptr;
    QCheckBox* conflictCheck_ = nullptr;
    QAction* showDepotsAction_ = nullptr;
    QCheckBox* showSignalBoxesCheck_ = nullptr;
    QCheckBox* showExternalLabelsCheck_ = nullptr;
    QToolButton* zoomOutBtn_ = nullptr;
    QToolButton* zoomInBtn_ = nullptr;
    QToolButton* zoomYOutBtn_ = nullptr;
    QToolButton* zoomYInBtn_ = nullptr;
    QToolButton* fitAllBtn_ = nullptr;
    QPushButton* exportPngBtn_ = nullptr;
    QPushButton* backToNetworkBtn_ = nullptr;

    QComboBox* diagramConfigCombo_ = nullptr;
    QPushButton* saveDiagramConfigBtn_ = nullptr;
    QPushButton* newDiagramConfigBtn_ = nullptr;
    QPushButton* renameDiagramConfigBtn_ = nullptr;
    QPushButton* deleteDiagramConfigBtn_ = nullptr;

    // 主布局与左侧选项卡
    void syncEditorButtons();
    QWidget* editorPane_ = nullptr;
    QLabel* editorTitle_ = nullptr;
    QToolButton* editorMoreBtn_ = nullptr;
    void updateStationAlignmentAvailability();
    void collapseEditor();
    std::vector<QToolButton*> editorButtons_;
    void rememberLayout();
    void setEditorMaximized(bool maximized);
    void refreshTrainDetails();
    void saveTrainProperties();
    QWidget* conflictTabWidget_ = nullptr;
    QToolButton* editorMaximizeBtn_ = nullptr;
    std::vector<core::TrainID> pinnedCompareTrains_;
    void refreshCompare();
    QLineEdit *numberEdit_, *nameEdit_, *formationEdit_, *directionEdit_;
    QComboBox* typeEdit_ = nullptr;
    QPushButton* savePropertiesBtn_ = nullptr;
    BatchGeneratePanel* batchPanel_ = nullptr;
    bool editorMaximized_ = false;
    int editorWidth_ = 0;

    QSplitter* mainSplitter_ = nullptr;
    QTabWidget* leftTabs_ = nullptr;

    // 排图与单站停站
    TrainPickerWidget* schedTrainPicker_ = nullptr;
    QCheckBox* templateOnlyCheck_ = nullptr;
    QCheckBox* syncWithBaseCheck_ = nullptr;
    QPushButton* batchRenumberBtn_ = nullptr;

    QToolButton* trainPropsToggleBtn_ = nullptr;
    QToolButton* paramToggleBtn_ = nullptr;
    QWidget* paramContentWidget_ = nullptr;
    QComboBox* anchorModeCombo_ = nullptr;
    QLineEdit* anchorTimeEdit_ = nullptr;
    QSpinBox* defaultDwellSpin_ = nullptr;
    QSpinBox* penaltySpin_ = nullptr;
    QSpinBox* fallbackRunSpin_ = nullptr;
    QDoubleSpinBox* factorOverrideSpin_ = nullptr;
    QComboBox* roundingCombo_ = nullptr;

    QSpinBox* minLevelSpin_ = nullptr;
    QLineEdit* planStationSearchEdit_ = nullptr;
    QComboBox* planStopFilterCombo_ = nullptr;
    QTableWidget* planTable_ = nullptr;
    QLabel* planSummaryLabel_ = nullptr;

    QPushButton* applyPlanBtn_ = nullptr;
    QPushButton* batchScheduleBtn_ = nullptr;
    QPushButton* reverseReturnBtn_ = nullptr;

    // 其余嵌入面板
    TrainsPage* trainsPage_ = nullptr;
    TrainTypesPage* trainTypesPage_ = nullptr;
    // indexOf 需要实际加入页签的滚动容器。
    QWidget* lineTabWidget_ = nullptr;
    QWidget* planTabWidget_ = nullptr;
    QWidget* trainsTabWidget_ = nullptr;
    QWidget* batchTabWidget_ = nullptr;
    QWidget* trainTypesTabWidget_ = nullptr;
    QWidget* stationTabWidget_ = nullptr;
    QWidget* routeTabWidget_ = nullptr;
    QPushButton* pickRouteOnNetworkBtn_ = nullptr;
    RoutePanel* routePanel_ = nullptr;

    // 运行图画布和时刻表
    DiagramCanvasWidget* diagramCanvas_ = nullptr;
    QFrame* diagramEmptyGuideCard_ = nullptr;
    QLabel* diagramEmptyTitleLabel_ = nullptr;
    QLabel* diagramEmptyDescLabel_ = nullptr;
    QPushButton* diagramEmptyActionBtn_ = nullptr;
    int diagramEmptyTargetTool_ = 0;
    LineTimetableWidget* lineTable_ = nullptr;
    QTableView* axisTimetableTable_ = nullptr;
    StationTimetablePage* stationTimetablePage_ = nullptr;
    GlobalConflictPanel* globalConflictPanel_ = nullptr;
    bool conflictAnalysisActive_ = false;
    void syncConflictAnalysis();
};

}  // namespace topodia::gui
