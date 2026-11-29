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
class QComboBox;
class QEvent;
class QLabel;
class QMenu;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QToolBar;
class QToolButton;
class QWidget;

namespace railweave::app {
class EditorCommand;
}

namespace railweave::gui {

class NetworkScene;
class NetworkView;
struct Oud2SessionCache;
class QtSessionBridge;
class SchedulingWorkbench;
class TimetableEditorDialog;

enum class WorkspaceMode {
    Network = 0,
    Scheduling = 1
};

/// RailWeave 铁路网络与列车排图综合编辑器主窗口（双独立工作台模式：线路图编辑 + 列车排图与运行图）。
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

    void openSecondaryDrawer(DrawerPage page);
    void closeSecondaryDrawer();
    void runGlobalValidation();
    bool openProjectFile(const QString& filePath, bool promptForRecovery = true);
    QAction* shortcutAction(const QString& id) const { return shortcutActions_.value(id, nullptr); }
    Oud2SessionCache* oud2SessionCache() const { return oud2Cache_.get(); }

protected:
    void closeEvent(QCloseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    void onNewProject();
    void onOpenProject();
    void onImportOud2Network();
    void onImportOud2Trains();
    void onImportNimbyOcr();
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
    void setupQuickSectionBar();
    void refreshQuickSectionBar();
    void setupActionsMenusAndBars();
    void setupStatusBar();
    bool confirmDiscardIfDirty();
    void addRecentFile(const QString& filePath);
    void applyFormatterCommand(std::unique_ptr<app::EditorCommand> cmd);
    void toggleDrawerPage(DrawerPage page);
    void openTimetableEditorForTrain(const core::TrainID& trainId,
                                     const core::OccurrenceID& focusOccId = {});

    QtSessionBridge* bridge_ = nullptr;
    NetworkScene* scene_ = nullptr;
    NetworkView* view_ = nullptr;
    QStackedWidget* workspaceStack_ = nullptr;
    QWidget* networkWorkspace_ = nullptr;
    SchedulingWorkbench* schedulingWorkbench_ = nullptr;
    WorkspaceMode workspaceMode_ = WorkspaceMode::Network;
    std::unique_ptr<Oud2SessionCache> oud2Cache_;

    QWidget* canvasContainer_ = nullptr;
    SecondaryManagerDrawer* secondaryDrawer_ = nullptr;
    FloatingPropertyDrawer* propertyDrawer_ = nullptr;
    QHash<QString, QPointer<TimetableEditorDialog>> openTimetableDialogs_;

    QToolBar* leftRail_ = nullptr;
    QActionGroup* modeGroup_ = nullptr;
    QAction* actModeNetwork_ = nullptr;
    QAction* actModeScheduling_ = nullptr;
    QList<QAction*> networkOnlyTopActions_;

    QActionGroup* toolGroup_ = nullptr;
    QAction* actSelect_ = nullptr;
    QAction* actPan_ = nullptr;
    QAction* actAddStation_ = nullptr;
    QAction* actAddSection_ = nullptr;
    QAction* actQuickSection_ = nullptr;
    QAction* actBuildLine_ = nullptr;
    QAction* actSplitSection_ = nullptr;
    QAction* actPickRoute_ = nullptr;

    QWidget* quickSectionBar_ = nullptr;
    QToolButton* btnQuickCreateMode_ = nullptr;
    QToolButton* btnQuickModifyMode_ = nullptr;
    QComboBox* cmbQuickSecType_ = nullptr;
    QComboBox* cmbQuickSecNet_ = nullptr;
    QLabel* lblQuickSecRt_ = nullptr;
    QSpinBox* spnQuickSecRunTime_ = nullptr;
    QPushButton* btnQuickApplySelected_ = nullptr;
    QLabel* lblQuickSecHint_ = nullptr;

    std::array<QAction*, 11> drawerActions_{};

    QAction* actUndo_ = nullptr;
    QAction* actRedo_ = nullptr;
    QAction* actSettings_ = nullptr;
    QAction* actShowGrid_ = nullptr;
    QAction* actSnapGrid_ = nullptr;
    QMenu* recentFilesMenu_ = nullptr;
    QHash<QString, QAction*> shortcutActions_;

    QLabel* lblCoords_ = nullptr;
    QLabel* lblZoom_ = nullptr;
    QLabel* lblLayout_ = nullptr;
    QLabel* lblToolHint_ = nullptr;
    QLabel* lblMessage_ = nullptr;
};

}  // namespace railweave::gui
