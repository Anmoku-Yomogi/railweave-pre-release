#pragma once
#include "logic/StationTrackQuery.h"

#include "core/Data.h"
#include "gui/TrainFilterIndex.h"
#include "gui/StationTimetablePage.h"
#include <QPersistentModelIndex>
#include "logic/DiagramService.h"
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
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QSplitter;
class QStackedWidget;
class QTabWidget;
class QTableView;
class QTableWidget;
class QTableWidgetItem;
class QToolButton;

namespace railweave::gui {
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

    explicit SchedulingWorkbench(QtSessionBridge* bridge, QWidget* parent = nullptr);
    ~SchedulingWorkbench() override = default;

    void refreshAll();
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
    core::TrainID duplicateTrain(const core::TrainID& srcId,
                                 const std::string& newNumber,
                                 int64_t shiftSeconds = 0,
                                 bool copySchedule = true);
    void filterPlanStations(const QString& keyword, int stopFilterIndex = 0);
    int visiblePlanRowCount() const;

    DiagramCanvasWidget* diagramCanvas() const { return diagramCanvas_; }
    const std::vector<core::TrainID>& pinnedCompareTrains() const { return pinnedCompareTrains_; }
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
    LineTimetableWidget* lineTimetableWidget() const { return lineTable_; }
    QTableView* axisTimetableTable() const { return axisTimetableTable_; }
    QTableWidget* planTable() const { return planTable_; }
    QTabWidget* leftTabs() const { return leftTabs_; }
    QTabWidget* bottomTabs() const { return bottomTabs_; }
    void showEditorPage(int index);
    TrainTypesPage* trainTypesPage() const { return trainTypesPage_; }
    void showTrainTypesPage();
    void showBottomPage(int index);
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
    QCheckBox* showSignalBoxesCheck() const { return showSignalBoxesCheck_; }
    QCheckBox* showExternalLabelsCheck() const { return showExternalLabelsCheck_; }
    QCheckBox* parallelNetsCheckBox() const { return parallelNetsCheck_; }
    QPushButton* numberRangeBtn() const { return numberRangeBtn_; }
    QPushButton* batchRenumberBtn() const { return batchRenumberBtn_; }
    RoutePanel* routePanel() const { return routePanel_; }
    TrainPickerWidget* axisTrainPicker() const { return axisTrainPicker_; }
    TrainPickerWidget* schedTrainPicker() const { return schedTrainPicker_; }
    QComboBox* customOriginCombo() const { return customOriginCombo_; }
    QComboBox* customDestCombo() const { return customDestCombo_; }
    QComboBox* customNetCombo() const { return customNetCombo_; }
    QComboBox* customCandidateCombo() const { return customCandidateCombo_; }

    bool applyDiagramConfig(const core::DiagramID& diagramId);
    core::DiagramID saveCurrentAsDiagramConfig(const QString& name);
    bool renameDiagramConfig(const core::DiagramID& diagramId, const QString& newName);
    bool deleteDiagramConfig(const core::DiagramID& diagramId);
    QComboBox* diagramConfigCombo() const { return diagramConfigCombo_; }
    QComboBox* focusModeCombo() const { return focusModeCombo_; }
    QPushButton* saveDiagramConfigButton() const { return saveDiagramConfigBtn_; }
    QPushButton* newDiagramConfigButton() const { return newDiagramConfigBtn_; }
    QPushButton* renameDiagramConfigButton() const { return renameDiagramConfigBtn_; }
    QPushButton* deleteDiagramConfigButton() const { return deleteDiagramConfigBtn_; }

signals:
    void switchToNetworkRequested();
    void requestPickRouteOnNetwork(const QString& trainId);
    void openTimetableDialogRequested(const QString& trainId, const QString& occId);
    void statusHintChanged(const QString& text, bool isError);
    void diagramToolHintChanged(const QString& text);

private slots:
    void onDataChanged(const std::vector<railweave::core::DataChangedEvent>& events);
    void onDocumentReset();

    void onAxisModeComboChanged(int index);
    void onLineComboChanged(int index);
    void onAxisTrainChanged(const railweave::core::TrainID& trainId);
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

    void onSchedTrainChanged(const railweave::core::TrainID& trainId);
    void onQuickNewTrain();
    void onDuplicateCurrentTrain();
    void onOpenCurrentTimetable();
    void onOpenCurrentRouteConfig();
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
    void pickPlanTrack(int row, int col);
    void onAxisTrackMenu(const QPoint& pos);
    bool commitAxisTrack(const core::TrainID&, const core::OccurrenceID&,
                         std::optional<core::StationTrackID>, const std::string& legacy);
    std::optional<core::ScheduleRecord> planTrackRecord(std::size_t row) const;
    enum PlanColumn {
        PlanSequence, PlanStation, PlanStopType, PlanDwell, PlanRunTime, PlanNet,
        PlanPlatform, PlanLock, PlanArrival, PlanDeparture, PlanColumnCount
    };

    void buildUi();
    void connectSignals();

    bool initializeDiagramAxis();
    void focusCurrentTrain(bool onlyIfOutsideAxis);
    void fitTrainTimeWindow();
    bool initialAxisPending_ = true;

    void applyCanvasDrag(const QString&, const QString&, bool, qint64, bool, bool preview);
    struct StationFullscreenSnapshot {
        bool editorVisible, editorMaximized, bottomVisible, bottomMaximized;
        int editorWidth, editorTab, bottomHeight, bottomTab;
        QList<int> horizontalSizes, verticalSizes;
        double panX, panY;
        QPersistentModelIndex currentIndex;
        int scrollX, scrollY;
        StationTimetablePage::StationViewState station;
    };
    std::optional<StationFullscreenSnapshot> stationFullscreen_;
    void finishStationFullscreen(bool restoreContent);
    struct FocusSnapshot {
        logic::DiagramAxis axis;
        bool valid, inverted;
        int mode, candidate, range;
        QVariant line, origin, destination, via, net;
        core::TrainID axisTrain;
        core::DiagramID diagram;
        core::ServiceTime start, end;
        double zoomX, zoomY, panX, panY;
        std::vector<std::pair<QCheckBox*, bool>> displayOptions;
        int trainLabelMode, trainLabelRows, externalLabelMode, stopNodeMode;
        TrainFilterCriteria axisFilter, scheduleFilter;
        QString stationSearch;
        int stopFilter;
        int editorTab, bottomTab, editorWidth, bottomHeight;
        bool editorVisible, bottomVisible, maximized, editorMaximized;
        QList<int> horizontalSizes, verticalSizes;
    };
    std::optional<FocusSnapshot> focusSnapshot_;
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
    bool planDirty_ = false;

    // 当前运行图纵轴与显示数据状态
    logic::DiagramAxis currentAxis_;
    bool hasValidAxis_ = false;
    bool axisInverted_ = false;
    std::vector<logic::DiagramAxis> customAxes_;
    logic::DiagramDisplayData displayData_;
    core::DiagramID currentDiagramConfigId_;

    // 当前排图计划与按列车 ID 缓存的未提交草稿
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
    void setBottomMaximized(bool maximized);
    QWidget* editorPane_ = nullptr;
    QLabel* editorTitle_ = nullptr;
    QToolButton* bottomCollapseBtn_ = nullptr;
    void updateStationAlignmentAvailability();
    void collapseEditor();
    void collapseBottom();
    QWidget* bottomPane_ = nullptr;
    std::vector<QToolButton*> editorButtons_;
    std::vector<QToolButton*> bottomButtons_;
    QToolButton* bottomMaximizeBtn_ = nullptr;
    void rememberLayout();
    void setEditorMaximized(bool maximized);
    void refreshTrainDetails();
    void saveTrainProperties();
    QWidget* upperPane_ = nullptr;
    QToolButton* editorMaximizeBtn_ = nullptr;
    std::vector<core::TrainID> pinnedCompareTrains_;
    void refreshCompare();
    QLineEdit *numberEdit_, *nameEdit_, *formationEdit_, *directionEdit_;
    QComboBox* typeEdit_ = nullptr;
    QPushButton* savePropertiesBtn_ = nullptr;
    TrainPickerWidget* batchPicker_ = nullptr;
    bool editorMaximized_ = false;
    int editorWidth_ = 0;
    int bottomHeight_ = 300;

    QSplitter* mainSplitter_ = nullptr;
    QTabWidget* leftTabs_ = nullptr;

    // Tab 0: 列车排图与单站停站
    TrainPickerWidget* schedTrainPicker_ = nullptr;
    QPushButton* quickNewTrainBtn_ = nullptr;
    QPushButton* duplicateTrainBtn_ = nullptr;
    QPushButton* detailTimetableBtn_ = nullptr;
    QPushButton* configRouteBtn_ = nullptr;
    QCheckBox* templateOnlyCheck_ = nullptr;
    QCheckBox* syncWithBaseCheck_ = nullptr;
    QPushButton* numberRangeBtn_ = nullptr;
    QPushButton* batchRenumberBtn_ = nullptr;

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
    QWidget* trainTypesTabWidget_ = nullptr;
    QWidget* stationTabWidget_ = nullptr;
    QWidget* routeTabWidget_ = nullptr;
    QPushButton* pickRouteOnNetworkBtn_ = nullptr;
    RoutePanel* routePanel_ = nullptr;

    // 右侧运行图画布与底部时刻表选项卡
    QSplitter* verticalSplitter_ = nullptr;
    DiagramCanvasWidget* diagramCanvas_ = nullptr;
    QTabWidget* bottomTabs_ = nullptr;
    LineTimetableWidget* lineTable_ = nullptr;
    QTableView* axisTimetableTable_ = nullptr;
    StationTimetablePage* stationTimetablePage_ = nullptr;
    GlobalConflictPanel* globalConflictPanel_ = nullptr;
    bool conflictAnalysisActive_ = false;
    void syncConflictAnalysis();
};

}  // namespace railweave::gui
