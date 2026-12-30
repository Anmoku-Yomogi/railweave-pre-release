#pragma once

#include "gui/Panels.h"

#include <QHash>
#include <QList>
#include <QMainWindow>
#include <QPointer>
#include <array>
#include <memory>

class QAction;
class QActionGroup;
class QHBoxLayout;
class QCheckBox;
class QComboBox;
class QEvent;
class QFrame;
class QKeyEvent;
class QLabel;
class QMenu;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QToolBar;
class QToolButton;
class QWidget;

namespace topodia::app {
class EditorCommand;
}

namespace topodia::import {
struct NimbySaveParseResult;
}

namespace topodia::gui {

class MinimapWidget;
class AiMcpServer;
class AiProposalReviewDialog;
enum class EditorTool;
class NetworkScene;
class NetworkView;
class QtSessionBridge;
class SchedulingWorkbench;
class SupportNimbySyncController;
class TimetableEditorDialog;

enum class WorkspaceMode {
    Network = 0,
    Scheduling = 1
};

/// TopoDia 铁路网络与列车排图综合编辑器主窗口（双独立工作台模式：线路图编辑 + 列车排图与运行图）。
class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    QtSessionBridge* bridge() const { return bridge_; }
    NetworkScene* scene() const { return scene_; }
    NetworkView* view() const { return view_; }
    SecondaryManagerDrawer* secondaryDrawer() const { return secondaryDrawer_; }
    FloatingPropertyDrawer* propertyDrawer() const { return propertyDrawer_; }
    SchedulingWorkbench* schedulingWorkbench() const { return schedulingWorkbench_; }

    WorkspaceMode workspaceMode() const { return workspaceMode_; }
    void setWorkspaceMode(WorkspaceMode mode);
    void showTrainRouteOnNetwork(const core::TrainID& trainId,
                                 bool fromSchedulingWorkbench = false);

    void openSecondaryDrawer(DrawerPage page);
    void closeSecondaryDrawer();
    void runGlobalValidation();
    bool openProjectFile(const QString& filePath, bool promptForRecovery = true);
    void openSignalBoxEditor(const core::StationID& stationId);
    void openBatchRenameStationsDialog();
    QAction* shortcutAction(const QString& id) const { return shortcutActions_.value(id, nullptr); }
    QAction* settingsAction() const { return actSettings_; }
    QMenu* viewMenu() const { return viewMenu_; }
    QMenu* aiMenu() const { return aiMenu_; }
    AiMcpServer* aiMcpServer() const { return aiMcpServer_; }
    QWidget* aiProposalBanner() const { return aiProposalBanner_; }
    QPushButton* aiStatusPillButton() const { return btnAiStatusPill_; }
    void openAiAssistantDialog();
    void openAiProposalReviewDialog();
    void jumpToAiProposal(const QString& proposalId);
    QMenu* lineFilterMenu() const { return lineFilterMenu_; }
    QAction* showStationNamesAction() const { return actShowStationNames_; }
    QAction* showLabelLeaderLinesAction() const { return actShowLabelLeaderLines_; }
    QAction* showLineNamesAction() const { return actShowLineNames_; }
    QAction* showSignalBoxesAction() const { return actShowSignalBoxes_; }
    QAction* showSignalBoxNamesAction() const { return actShowSignalBoxNames_; }
    QAction* abbreviateSignalBoxNamesAction() const { return actAbbreviateSignalBoxNames_; }
    QAction* showDepotsAction() const { return actShowDepots_; }
    QAction* showDepotNamesAction() const { return actShowDepotNames_; }
    QAction* abbreviateDepotNamesAction() const { return actAbbreviateDepotNames_; }
    QAction* adaptiveLodAction() const { return actAdaptiveLod_; }
    QAction* scaleStationByLevelAction() const { return actScaleStationByLevel_; }
    QAction* smartSnapDragAction() const { return actSmartSnapDrag_; }
    QAction* snapToNeighborsLineAction() const { return actSnapToNeighborsLine_; }
    QToolButton* alignFormatButton() const { return btnFmtAlign_; }
    QToolButton* distributeFormatButton() const { return btnFmtDistribute_; }
    QToolButton* tidyFormatButton() const { return btnFmtTidy_; }
    QWidget* viewCapsuleWidget() const { return viewCapsule_; }
    QToolButton* capsuleZoomButton() const { return btnCapsuleZoomPct_; }
    QToolButton* capsuleMinimapButton() const { return btnCapsuleMinimap_; }
    MinimapWidget* minimap() const { return minimap_; }
    QComboBox* buildLineNetCombo() const { return cmbBuildLineNet_; }
    QComboBox* extendLineNetCombo() const { return cmbExtendLineNet_; }
    QWidget* extendLineBar() const { return extendLineBar_; }
    QAction* importNimbyStationsAction() const { return actImportNimbyStations_; }
    QAction* bindNimbySaveAction() const { return actBindNimbySave_; }
    QAction* checkNimbySyncAction() const { return actCheckNimbySync_; }
    QAction* exportNimbySaveAction() const { return actExportNimbySave_; }
    QAction* meetingAnalysisAction() const { return actMeetingAnalysis_; }
    QWidget* nimbySyncBanner() const { return nimbySyncBanner_; }
    QLabel* nimbySyncBannerLabel() const { return nimbySyncBannerLabel_; }
    QObject* nimbySaveWatcher() const;
    std::shared_ptr<import::NimbySaveParseResult> pendingNimbyParsedSave() const;
    QToolButton* panToolSlotButton() const { return btnSlotPan_; }
    QToolButton* selectToolSlotButton() const { return btnSlotSelect_; }

public slots:
    void loadDemoProject();

protected:
    void closeEvent(QCloseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

private slots:
    void onNewProject();
    void onOpenProject();
    void onImportNimbyStations();
    void onBindNimbySave();
    void onCheckNimbySyncDiff();
    void onExportNimbySave();
    void onReviewNimbySyncDiff();
    void onDismissNimbySyncBanner();
    void onCalibrateRunTimes();
    void onShowGlobalConflicts();
    void onOpenMeetingAnalysis();
    bool onSaveProject();
    bool onSaveProjectAs();
    void onExportPng();
    void onConfigureStationLevels();
    void onOpenSettings();
    void applyAppSettings();
    void updateWindowTitleAndActions();
    void updateRecentFilesMenu();
    void positionFloatingPropertyDrawer();

private:
    void setupCentralWorkspace();
    void setupNetworkEmptyGuideCard();
    void refreshNetworkEmptyGuideCard();
    void setupAddStationBar();
    void refreshAddStationBar();
    void setupQuickSectionBar();
    void refreshQuickSectionBar();
    void setupBuildLineBar();
    void refreshBuildLineBar();
    void setupExtendLineBar();
    void refreshExtendLineBar();
    void setupTrainRouteViewBar();
    void refreshTrainRouteViewBar();
    void setupActionsMenusAndBars();
    void showAboutTopoDia();
    void setupStatusBar();
    bool confirmDiscardIfDirty();
    void addRecentFile(const QString& filePath);
    void applyFormatterCommand(std::unique_ptr<app::EditorCommand> cmd);
    void updateFormattingActionsState();
    void syncStationTimetableFromSelection();
    void syncViewMenuFromRenderOptions();
    void rebuildLineFilterMenu();
    void syncLeftRailToolSlot(EditorTool tool);
    void syncLeftRailDrawerButtons(std::optional<DrawerPage> activePage);
    void toggleDrawerPage(DrawerPage page);
    void openTimetableEditorForTrain(const core::TrainID& trainId,
                                     const core::OccurrenceID& focusOccId = {});
    void syncNimbySaveWatcherFromDocument();

    QtSessionBridge* bridge_ = nullptr;
    void refreshAiStatus();
    AiMcpServer* aiMcpServer_ = nullptr;
    std::string focusedAiProposalId_;
    QPointer<AiProposalReviewDialog> aiReviewCard_;
    QMenu* aiMenu_ = nullptr;
    QAction* aiPermReadOnly_ = nullptr;
    QAction* aiPermPropose_ = nullptr;
    QAction* aiPermDangerous_ = nullptr;
    QAction* aiToggle_ = nullptr;
    QAction* aiReview_ = nullptr;
    QWidget* aiProposalBanner_ = nullptr;
    QLabel* aiBannerLabel_ = nullptr;
    QPushButton* btnAiStatusPill_ = nullptr;
    NetworkScene* scene_ = nullptr;
    NetworkView* view_ = nullptr;
    QFrame* nimbySyncBanner_ = nullptr;
    QLabel* nimbySyncBannerLabel_ = nullptr;
    QPushButton* btnNimbySyncReview_ = nullptr;
    QPushButton* btnNimbySyncDismiss_ = nullptr;
    SupportNimbySyncController* nimbySyncController_ = nullptr;
    QStackedWidget* workspaceStack_ = nullptr;
    QWidget* networkWorkspace_ = nullptr;
    SchedulingWorkbench* schedulingWorkbench_ = nullptr;
    WorkspaceMode workspaceMode_ = WorkspaceMode::Network;

    QWidget* canvasContainer_ = nullptr;
    QFrame* networkEmptyGuideCard_ = nullptr;
    QPushButton* btnGuideAddFirstStation_ = nullptr;
    QHBoxLayout* guideButtons_ = nullptr;
    QPushButton* btnGuideLoadDemo_ = nullptr;
    QPushButton* btnGuideImportNimby_ = nullptr;
    MinimapWidget* minimap_ = nullptr;
    QFrame* viewCapsule_ = nullptr;
    QToolButton* btnCapsuleMinimap_ = nullptr;
    QToolButton* btnCapsuleZoomOut_ = nullptr;
    QToolButton* btnCapsuleZoomPct_ = nullptr;
    QToolButton* btnCapsuleZoomIn_ = nullptr;
    QToolButton* btnCapsuleZoomFit_ = nullptr;

    SecondaryManagerDrawer* secondaryDrawer_ = nullptr;
    FloatingPropertyDrawer* propertyDrawer_ = nullptr;
    QHash<QString, QPointer<TimetableEditorDialog>> openTimetableDialogs_;

    QFrame* leftRail_ = nullptr;
    QToolButton* btnSlotPan_ = nullptr;
    QToolButton* btnSlotSelect_ = nullptr;
    QToolButton* btnSlotStation_ = nullptr;
    QToolButton* btnSlotSection_ = nullptr;
    QToolButton* btnSlotLine_ = nullptr;
    QToolButton* btnOverviewStations_ = nullptr;
    QToolButton* btnOverviewSections_ = nullptr;
    QToolButton* btnOverviewLines_ = nullptr;
    QToolButton* btnOverviewTrains_ = nullptr;
    QToolButton* btnOverviewValidation_ = nullptr;
    QToolButton* btnOverviewMore_ = nullptr;

    QToolBar* topBar_ = nullptr;
    QToolButton* btnFmtAlign_ = nullptr;
    QToolButton* btnFmtDistribute_ = nullptr;
    QToolButton* btnFmtTidy_ = nullptr;

    QActionGroup* modeGroup_ = nullptr;
    QToolButton* btnModeNetwork_ = nullptr;
    QToolButton* btnModeScheduling_ = nullptr;
    QAction* actModeNetwork_ = nullptr;
    QAction* actModeScheduling_ = nullptr;
    QList<QAction*> networkOnlyTopActions_;

    QActionGroup* toolGroup_ = nullptr;
    QAction* actSelect_ = nullptr;
    QAction* actSlideAlongSection_ = nullptr;
    QAction* actPan_ = nullptr;
    QAction* actAddStation_ = nullptr;
    QAction* actAddSignalBox_ = nullptr;
    QAction* actAddDepot_ = nullptr;
    QAction* actAddSection_ = nullptr;
    QAction* actQuickSection_ = nullptr;
    QAction* actBuildLine_ = nullptr;
    QAction* actSplitSection_ = nullptr;
    QAction* actPickRoute_ = nullptr;

    QWidget* addStationBar_ = nullptr;
    QComboBox* cmbAddStationLevel_ = nullptr;
    QCheckBox* chkAddStationRenameImmediately_ = nullptr;
    QPushButton* btnBatchRenameStations_ = nullptr;
    QPushButton* btnAddStationDone_ = nullptr;
    QLabel* lblAddStationHint_ = nullptr;

    QWidget* quickSectionBar_ = nullptr;
    QToolButton* btnQuickCreateMode_ = nullptr;
    QToolButton* btnQuickModifyMode_ = nullptr;
    QComboBox* cmbQuickSecType_ = nullptr;
    QComboBox* cmbQuickSecNet_ = nullptr;
    QLabel* lblBranchStationLevel_ = nullptr;
    QComboBox* cmbBranchStationLevel_ = nullptr;
    QLabel* lblQuickSecRt_ = nullptr;
    QSpinBox* spnQuickSecRunTime_ = nullptr;
    QPushButton* btnQuickApplySelected_ = nullptr;
    QPushButton* btnQuickFinishRound_ = nullptr;
    QPushButton* btnQuickExitTool_ = nullptr;
    QLabel* lblQuickSecHint_ = nullptr;

    QComboBox* cmbBuildLineNet_ = nullptr;
    QComboBox* cmbExtendLineNet_ = nullptr;
    QWidget* buildLineBar_ = nullptr;
    QToolButton* btnBuildAutoRoute_ = nullptr;
    QToolButton* btnBuildStepByStep_ = nullptr;
    QCheckBox* chkBuildLineIncludeReverse_ = nullptr;
    QPushButton* btnBuildUndoSeg_ = nullptr;
    QPushButton* btnBuildFinish_ = nullptr;
    QPushButton* btnBuildCancel_ = nullptr;
    QLabel* lblBuildLineHint_ = nullptr;

    QWidget* extendLineBar_ = nullptr;
    QLabel* lblExtendLineTitle_ = nullptr;
    QToolButton* btnExtendAuto_ = nullptr;
    QToolButton* btnExtendHead_ = nullptr;
    QToolButton* btnExtendTail_ = nullptr;
    QPushButton* btnExtendSearch_ = nullptr;
    QPushButton* btnExtendDone_ = nullptr;
    QLabel* lblExtendLineHint_ = nullptr;

    QFrame* trainRouteViewBar_ = nullptr;
    QLabel* lblTrainRouteView_ = nullptr;
    QPushButton* btnTrainRouteBackToSched_ = nullptr;
    QPushButton* btnTrainRouteClear_ = nullptr;
    bool trainRouteReturnToScheduling_ = false;

    QAction* actUndo_ = nullptr;
    QAction* actRedo_ = nullptr;
    QAction* actImportNimbyStations_ = nullptr;
    QAction* actBindNimbySave_ = nullptr;
    QAction* actCheckNimbySync_ = nullptr;
    QAction* actExportNimbySave_ = nullptr;
    QAction* actMeetingAnalysis_ = nullptr;
    QAction* actSettings_ = nullptr;
    QMenu* viewMenu_ = nullptr;
    QMenu* lineFilterMenu_ = nullptr;
    QMenu* coloringMenu_ = nullptr;
    QAction* actShowGrid_ = nullptr;
    QAction* actSnapGrid_ = nullptr;
    QAction* actShowStationNames_ = nullptr;
    QAction* actShowLabelLeaderLines_ = nullptr;
    QAction* actShowLineNames_ = nullptr;
    QAction* actShowSignalBoxes_ = nullptr;
    QAction* actShowSignalBoxNames_ = nullptr;
    QAction* actAbbreviateSignalBoxNames_ = nullptr;
    QAction* actShowDepots_ = nullptr;
    QAction* actShowDepotNames_ = nullptr;
    QAction* actAbbreviateDepotNames_ = nullptr;
    QAction* actAdaptiveLod_ = nullptr;
    QAction* actScaleStationByLevel_ = nullptr;
    QActionGroup* coloringGroup_ = nullptr;
    QAction* actColorByLine_ = nullptr;
    QAction* actColorByNet_ = nullptr;
    QAction* actColorUniform_ = nullptr;
    QAction* actSnapToNeighborsLine_ = nullptr;
    QAction* actSmartSnapDrag_ = nullptr;
    QAction* actAlignL_ = nullptr;
    QAction* actAlignCH_ = nullptr;
    QAction* actAlignR_ = nullptr;
    QAction* actAlignT_ = nullptr;
    QAction* actAlignCV_ = nullptr;
    QAction* actAlignB_ = nullptr;
    QAction* actDistH_ = nullptr;
    QAction* actDistV_ = nullptr;
    QAction* actStraighten_ = nullptr;
    QAction* actStraightenEq_ = nullptr;
    QAction* actOcti_ = nullptr;
    QAction* actSnapNow_ = nullptr;
    QAction* actLockStations_ = nullptr;
    QAction* actUnlockStations_ = nullptr;
    QAction* actAutoOffset_ = nullptr;
    QAction* actResetCurves_ = nullptr;
    QAction* actAutoLabels_ = nullptr;
    QMenu* recentFilesMenu_ = nullptr;
    QHash<QString, QAction*> shortcutActions_;

    QLabel* lblCoords_ = nullptr;
    QLabel* lblZoom_ = nullptr;
    QLabel* lblLayout_ = nullptr;
    QLabel* lblToolHint_ = nullptr;
    QLabel* lblMessage_ = nullptr;
};

}  // namespace topodia::gui
