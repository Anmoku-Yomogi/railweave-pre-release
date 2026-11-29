#include "gui/MainWindow.h"
#include "app/Commands.h"
#include "app/LayoutFormatter.h"
#include "core/Validation.h"
#include "gui/AppSettings.h"
#include "gui/AssistDialogs.h"
#include "gui/Dialogs.h"
#include "gui/IconFactory.h"
#include "gui/NetworkScene.h"
#include "gui/NetworkView.h"
#include "gui/NimbyOcrDialog.h"
#include "gui/Oud2ImportDialogs.h"
#include "gui/QtSessionBridge.h"
#include "gui/RoutePanel.h"
#include "gui/SchedulingWorkbench.h"
#include "gui/TimetableEditorDialog.h"
#include "gui/TrainPanels.h"

#include <QAction>
#include <QActionGroup>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QComboBox>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStatusBar>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace railweave::gui {

namespace {

QString toolHintText(EditorTool tool) {
    switch (tool) {
        case EditorTool::Select:
            return QStringLiteral("选择：单击/框选元素，拖动移动，双击重命名，Tab 轮换平行区间");
        case EditorTool::AddStation:
            return QStringLiteral("添加车站：在画布单击放置新车站，Esc 退出");
        case EditorTool::AddSection:
            return QStringLiteral("添加区间：依次点击起点站与终点站，Esc 取消");
        case EditorTool::QuickSection:
            return QStringLiteral("快速区间：点选起终点一键新建/修改，或拖框选区间后批量修改，Esc 退出");
        case EditorTool::BuildLine:
            return QStringLiteral("构建线路：依次点选连续车站，双击或按 Enter 完成，Esc 取消");
        case EditorTool::SplitSection:
            return QStringLiteral("区间插站：点击既有区间插入车站并自动拆分");
        case EditorTool::PickRoute:
            return QStringLiteral("选点构路：在画布点选起终点或途经站以生成路径，Esc 退出");
        case EditorTool::Pan:
            return QStringLiteral("平移：左键或中键拖拽平移画布");
    }
    return QString();
}

}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    resize(1360, 860);

    setStyleSheet(QStringLiteral(
        "QMainWindow { background: #FFFFFF; }"
        "QMenuBar { background: #FFFFFF; border-bottom: 1px solid #E5E7EB; padding: 2px 4px; }"
        "QStatusBar { background: #F8FAFC; border-top: 1px solid #E5E7EB; color: #475569; }"
        "QToolBar#LeftRail { background: #FFFFFF; border-right: 1px solid #E5E7EB; spacing: 4px; padding: 6px 4px; }"
        "QToolBar#LeftRail QToolButton { border: none; border-radius: 7px; padding: 6px; margin: 1px; }"
        "QToolBar#LeftRail QToolButton:hover { background: #F1F5F9; }"
        "QToolBar#LeftRail QToolButton:checked { background: #E60033; color: #FFFFFF; }"
        "QToolBar#TopBar { background: #FFFFFF; border-bottom: 1px solid #E5E7EB; spacing: 2px; padding: 3px 6px; }"
        "QToolBar#TopBar QToolButton { border: none; border-radius: 5px; padding: 4px; }"
        "QToolBar#TopBar QToolButton:hover { background: #F1F5F9; }"));

    bridge_ = new QtSessionBridge(this);
    oud2Cache_ = std::make_unique<Oud2SessionCache>();
    scene_ = new NetworkScene(bridge_, this);
    view_ = new NetworkView(scene_, bridge_, this);

    setupCentralWorkspace();
    setupActionsMenusAndBars();
    setupStatusBar();

    connect(bridge_, &QtSessionBridge::sessionStateChanged, this,
            &MainWindow::updateWindowTitleAndActions);
    connect(bridge_, &QtSessionBridge::documentReset, this, [this]() {
        if (oud2Cache_) {
            oud2Cache_->clear();
        }
    });
    connect(bridge_, &QtSessionBridge::activeLayoutChanged, this,
            &MainWindow::updateWindowTitleAndActions);
    connect(bridge_, &QtSessionBridge::statusMessage, this,
            [this](const QString& msg, bool isError) {
                lblMessage_->setText(msg);
                lblMessage_->setStyleSheet(
                    isError ? QStringLiteral("color: #DC2626; font-weight: bold;")
                            : QStringLiteral("color: #334155;"));
                if (isError) {
                    statusBar()->showMessage(msg, 5000);
                }
            });

    connect(scene_, &NetworkScene::toolModeChanged, this, [this](EditorTool tool) {
        lblToolHint_->setText(toolHintText(tool));
        switch (tool) {
            case EditorTool::Select: actSelect_->setChecked(true); break;
            case EditorTool::Pan: actPan_->setChecked(true); break;
            case EditorTool::AddStation: actAddStation_->setChecked(true); break;
            case EditorTool::AddSection: actAddSection_->setChecked(true); break;
            case EditorTool::QuickSection: actQuickSection_->setChecked(true); break;
            case EditorTool::BuildLine: actBuildLine_->setChecked(true); break;
            case EditorTool::SplitSection: actSplitSection_->setChecked(true); break;
            case EditorTool::PickRoute: actPickRoute_->setChecked(true); break;
        }
        refreshQuickSectionBar();
        if (RoutePanel* rp = secondaryDrawer_ ? secondaryDrawer_->routePanel() : nullptr) {
            rp->setPickModeActive(tool == EditorTool::PickRoute);
        }
        if (tool == EditorTool::PickRoute && secondaryDrawer_ &&
            (!secondaryDrawer_->isVisible() ||
             secondaryDrawer_->currentPage() != DrawerPage::Routes)) {
            openSecondaryDrawer(DrawerPage::Routes);
        }
    });

    connect(scene_, &NetworkScene::reachabilityHintChanged, this,
            [this](const QString& text, bool isWarning) {
                lblMessage_->setText(text);
                lblMessage_->setStyleSheet(
                    isWarning ? QStringLiteral("color: #DC2626; font-weight: bold;")
                              : QStringLiteral("color: #059669;"));
            });

    connect(view_, &NetworkView::mouseScenePosChanged, this, [this](const QPointF& p) {
        lblCoords_->setText(
            QStringLiteral("X: %1, Y: %2").arg(p.x(), 0, 'f', 0).arg(p.y(), 0, 'f', 0));
    });
    connect(view_, &NetworkView::zoomChanged, this, [this](double z) {
        lblZoom_->setText(QStringLiteral("%1%").arg(qRound(z * 100.0)));
    });

    connect(&AppSettings::instance(), &AppSettings::settingsChanged, this,
            &MainWindow::applyAppSettings);
    applyAppSettings();

    updateWindowTitleAndActions();
    updateRecentFilesMenu();
}

MainWindow::~MainWindow() {
    for (auto it = openTimetableDialogs_.begin(); it != openTimetableDialogs_.end(); ++it) {
        if (it.value()) {
            disconnect(it.value(), nullptr, this, nullptr);
        }
    }
    openTimetableDialogs_.clear();
}

void MainWindow::setupCentralWorkspace() {
    workspaceStack_ = new QStackedWidget(this);

    // 工作台 0: 线路图编辑器
    networkWorkspace_ = new QWidget(workspaceStack_);
    auto* rootLayout = new QHBoxLayout(networkWorkspace_);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // 左侧可收起二级管理抽屉（启动时默认收起，保持主界面极简）
    secondaryDrawer_ = new SecondaryManagerDrawer(bridge_, scene_, view_, networkWorkspace_);
    secondaryDrawer_->hide();
    rootLayout->addWidget(secondaryDrawer_);

    // 画布容器（100% 展示干净白色线路图画布）+ 上下文快速区间条 + 右侧悬浮属性面板
    canvasContainer_ = new QWidget(networkWorkspace_);
    auto* canvasLayout = new QVBoxLayout(canvasContainer_);
    canvasLayout->setContentsMargins(0, 0, 0, 0);
    canvasLayout->setSpacing(0);
    setupQuickSectionBar();
    canvasLayout->addWidget(quickSectionBar_);
    canvasLayout->addWidget(view_);
    canvasContainer_->installEventFilter(this);

    propertyDrawer_ = new FloatingPropertyDrawer(bridge_, scene_, canvasContainer_);
    propertyDrawer_->hide();

    rootLayout->addWidget(canvasContainer_, 1);
    workspaceStack_->addWidget(networkWorkspace_);

    // 工作台 1: 独立列车排图与运行图工作台
    schedulingWorkbench_ = new SchedulingWorkbench(bridge_, workspaceStack_);
    workspaceStack_->addWidget(schedulingWorkbench_);

    setCentralWidget(workspaceStack_);

    connect(secondaryDrawer_, &SecondaryManagerDrawer::closeRequested, this,
            &MainWindow::closeSecondaryDrawer);
    connect(secondaryDrawer_, &SecondaryManagerDrawer::entitySelected, propertyDrawer_,
            &FloatingPropertyDrawer::showEntity);
    connect(scene_, &NetworkScene::blankCanvasClicked, propertyDrawer_,
            &FloatingPropertyDrawer::dismiss);
    connect(secondaryDrawer_, &SecondaryManagerDrawer::locateEntityRequested, this,
            [this](const QString& id) {
                view_->centerOnEntity(QtSessionBridge::fromQString(id));
            });
    connect(secondaryDrawer_, &SecondaryManagerDrawer::highlightLineChanged, this,
            [this](const std::optional<core::LineID>& lid) {
                RenderOptions opts = scene_->renderOptions();
                opts.highlightedLineId = lid;
                scene_->setRenderOptions(opts);
            });
    connect(secondaryDrawer_, &SecondaryManagerDrawer::highlightNetChanged, this,
            [this](const std::optional<core::SectionNetID>& nid) {
                RenderOptions opts = scene_->renderOptions();
                opts.highlightedNetId = nid;
                scene_->setRenderOptions(opts);
            });
    connect(propertyDrawer_, &FloatingPropertyDrawer::visibilityChanged, this, [this](bool vis) {
        if (vis) positionFloatingPropertyDrawer();
    });

    connect(scene_, &NetworkScene::branchingStateChanged, this,
            [this](bool) { refreshQuickSectionBar(); });
    connect(scene_, &NetworkScene::branchSectionTypeChanged, this,
            [this](QuickSectionType) { refreshQuickSectionBar(); });
    connect(scene_, &NetworkScene::quickSectionConfigChanged, this,
            [this]() { refreshQuickSectionBar(); });
    connect(scene_, &NetworkScene::entitySelectionChanged, this,
            [this]() { refreshQuickSectionBar(); });
    connect(bridge_, &QtSessionBridge::dataChanged, this, [this]() {
        if (quickSectionBar_ && quickSectionBar_->isVisible()) {
            refreshQuickSectionBar();
        }
    });
    connect(bridge_, &QtSessionBridge::documentReset, this,
            [this]() { refreshQuickSectionBar(); });

    // 第三/四阶段跨视图联动：路径叠加层、画布交互选点、列车表与车站时刻表联调
    if (RoutePanel* rp = secondaryDrawer_->routePanel()) {
        connect(rp, &RoutePanel::pickRouteModeToggled, this, [this](bool enabled) {
            scene_->setToolMode(enabled ? EditorTool::PickRoute : EditorTool::Select);
        });
        connect(rp, &RoutePanel::pickAnchorStationChanged, this, [this](const QString& sid) {
            if (sid.isEmpty()) {
                scene_->setPickAnchorStation(std::nullopt);
            } else {
                scene_->setPickAnchorStation(QtSessionBridge::fromQString(sid));
            }
        });
        connect(scene_, &NetworkScene::routePickStationClicked, rp,
                &RoutePanel::onCanvasStationClicked);
        connect(scene_, &NetworkScene::routePickSectionClicked, rp,
                &RoutePanel::onCanvasSectionClicked);
        connect(rp, &RoutePanel::previewRouteChanged, this,
                [this](const core::TrainRoute& route, const QColor& color,
                       const std::vector<bool>& autoFilled,
                       const std::vector<std::size_t>& turnbacks) {
                    scene_->setPreviewRoute(route, color, autoFilled, turnbacks);
                });
        connect(rp, &RoutePanel::clearPreviewRequested, scene_, &NetworkScene::clearRouteOverlay);
        connect(rp, &RoutePanel::routeCommitted, this, [this](const QString& trainId) {
            scene_->setHighlightedTrainRoute(QtSessionBridge::fromQString(trainId));
            if (TrainsPage* tp = secondaryDrawer_->trainsPage()) {
                tp->selectTrain(QtSessionBridge::fromQString(trainId));
            }
        });
    }

    if (TrainsPage* tp = secondaryDrawer_->trainsPage()) {
        connect(tp, &TrainsPage::trainSelected, this, [this](const QString& trainId) {
            if (trainId.isEmpty()) {
                scene_->clearRouteOverlay();
            } else {
                scene_->setHighlightedTrainRoute(QtSessionBridge::fromQString(trainId));
            }
        });
        connect(tp, &TrainsPage::editTrainRouteRequested, this, [this](const QString& trainId) {
            openSecondaryDrawer(DrawerPage::Routes);
            if (RoutePanel* rp = secondaryDrawer_->routePanel()) {
                rp->loadTrainForEditing(QtSessionBridge::fromQString(trainId));
            }
        });
        connect(tp, &TrainsPage::editTimetableRequested, this, [this](const QString& trainId) {
            openTimetableEditorForTrain(QtSessionBridge::fromQString(trainId));
        });
    }

    if (StationTimetablePage* stp = secondaryDrawer_->stationTimetablePage()) {
        connect(stp, &StationTimetablePage::openTrainTimetableRequested, this,
                [this](const QString& trainId, const QString& occId) {
                    openTimetableEditorForTrain(QtSessionBridge::fromQString(trainId),
                                                QtSessionBridge::fromQString(occId));
                });
    }

    connect(scene_, &NetworkScene::stationTimetableRequested, this, [this](const QString& sid) {
        openSecondaryDrawer(DrawerPage::StationTimetable);
        if (StationTimetablePage* stp = secondaryDrawer_->stationTimetablePage()) {
            stp->selectStation(QtSessionBridge::fromQString(sid));
        }
    });

    if (schedulingWorkbench_) {
        connect(schedulingWorkbench_, &SchedulingWorkbench::switchToNetworkRequested, this,
                [this]() { setWorkspaceMode(WorkspaceMode::Network); });
        connect(schedulingWorkbench_, &SchedulingWorkbench::requestPickRouteOnNetwork, this,
                [this](const QString& trainId) {
                    setWorkspaceMode(WorkspaceMode::Network);
                    openSecondaryDrawer(DrawerPage::Routes);
                    if (RoutePanel* rp = secondaryDrawer_->routePanel()) {
                        if (!trainId.isEmpty()) {
                            rp->loadTrainForEditing(QtSessionBridge::fromQString(trainId));
                        }
                    }
                    scene_->setToolMode(EditorTool::PickRoute);
                });
        connect(schedulingWorkbench_, &SchedulingWorkbench::openTimetableDialogRequested, this,
                [this](const QString& trainId, const QString& occId) {
                    openTimetableEditorForTrain(QtSessionBridge::fromQString(trainId),
                                                QtSessionBridge::fromQString(occId));
                });
        connect(schedulingWorkbench_, &SchedulingWorkbench::statusHintChanged, this,
                [this](const QString& text, bool isError) {
                    lblMessage_->setText(text);
                    lblMessage_->setStyleSheet(
                        isError ? QStringLiteral("color: #DC2626; font-weight: bold;")
                                : QStringLiteral("color: #334155;"));
                });
    }
}

void MainWindow::setupQuickSectionBar() {
    quickSectionBar_ = new QWidget(canvasContainer_);
    quickSectionBar_->setObjectName(QStringLiteral("QuickSectionBar"));
    quickSectionBar_->setStyleSheet(QStringLiteral(
        "QWidget#QuickSectionBar { background: #F8FAFC; border-bottom: 1px solid #E2E8F0; }"
        "QToolButton { border: 1px solid #CBD5E1; border-radius: 5px; padding: 3px 10px; background: #FFFFFF; }"
        "QToolButton:checked { background: #2563EB; color: #FFFFFF; border-color: #2563EB; }"
        "QPushButton { background: #2563EB; color: #FFFFFF; border: none; border-radius: 5px; padding: 4px 12px; font-weight: bold; }"
        "QPushButton:disabled { background: #CBD5E1; color: #64748B; }"));

    auto* row = new QHBoxLayout(quickSectionBar_);
    row->setContentsMargins(10, 5, 10, 5);
    row->setSpacing(8);

    auto* modeGroup = new QButtonGroup(quickSectionBar_);
    modeGroup->setExclusive(true);
    btnQuickCreateMode_ = new QToolButton(quickSectionBar_);
    btnQuickCreateMode_->setText(QStringLiteral("新增模式"));
    btnQuickCreateMode_->setCheckable(true);
    btnQuickCreateMode_->setChecked(true);
    btnQuickModifyMode_ = new QToolButton(quickSectionBar_);
    btnQuickModifyMode_->setText(QStringLiteral("修改模式"));
    btnQuickModifyMode_->setCheckable(true);
    modeGroup->addButton(btnQuickCreateMode_);
    modeGroup->addButton(btnQuickModifyMode_);

    connect(btnQuickCreateMode_, &QToolButton::clicked, this, [this]() {
        scene_->setQuickSectionActionMode(QuickSectionActionMode::Create);
    });
    connect(btnQuickModifyMode_, &QToolButton::clicked, this, [this]() {
        scene_->setQuickSectionActionMode(QuickSectionActionMode::Modify);
    });

    auto* lblType = new QLabel(QStringLiteral("区间类型:"), quickSectionBar_);
    cmbQuickSecType_ = new QComboBox(quickSectionBar_);
    cmbQuickSecType_->addItem(quickSectionTypeLabel(QuickSectionType::DoubleTrack),
                              static_cast<int>(QuickSectionType::DoubleTrack));
    cmbQuickSecType_->addItem(quickSectionTypeLabel(QuickSectionType::Bidirectional),
                              static_cast<int>(QuickSectionType::Bidirectional));
    cmbQuickSecType_->addItem(quickSectionTypeLabel(QuickSectionType::ForwardOnly),
                              static_cast<int>(QuickSectionType::ForwardOnly));
    cmbQuickSecType_->addItem(quickSectionTypeLabel(QuickSectionType::BackwardOnly),
                              static_cast<int>(QuickSectionType::BackwardOnly));
    connect(cmbQuickSecType_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int idx) {
                if (idx < 0) return;
                const auto t = static_cast<QuickSectionType>(cmbQuickSecType_->itemData(idx).toInt());
                if (scene_->isBranchingNewStation()) {
                    scene_->setBranchSectionType(t);
                    AppSettings::instance().setDefaultBranchSectionType(t);
                } else {
                    scene_->setQuickSectionType(t);
                }
            });

    auto* lblNet = new QLabel(QStringLiteral("区间网:"), quickSectionBar_);
    cmbQuickSecNet_ = new QComboBox(quickSectionBar_);
    cmbQuickSecNet_->setMinimumWidth(110);
    connect(cmbQuickSecNet_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int idx) {
                if (idx < 0) return;
                const auto netId =
                    QtSessionBridge::fromQString(cmbQuickSecNet_->itemData(idx).toString());
                if (scene_->isBranchingNewStation()) {
                    scene_->setActiveSectionNetId(netId);
                } else {
                    scene_->setQuickSectionNetId(netId);
                }
            });

    lblQuickSecRt_ = new QLabel(QStringLiteral("基准历时:"), quickSectionBar_);
    spnQuickSecRunTime_ = new QSpinBox(quickSectionBar_);
    spnQuickSecRunTime_->setRange(0, 86400);
    spnQuickSecRunTime_->setSingleStep(30);
    spnQuickSecRunTime_->setSpecialValueText(QStringLiteral("保持/未设"));
    spnQuickSecRunTime_->setSuffix(QStringLiteral(" s"));
    connect(spnQuickSecRunTime_, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int val) {
                scene_->setQuickSectionRunTime(
                    val > 0 ? std::optional<core::Duration>(core::Duration(val)) : std::nullopt);
            });

    btnQuickApplySelected_ = new QPushButton(QStringLiteral("一键修改选中区间 (0)"), quickSectionBar_);
    btnQuickApplySelected_->setEnabled(false);
    connect(btnQuickApplySelected_, &QPushButton::clicked, this, [this]() {
        scene_->quickModifySections(scene_->selectedSectionIds());
    });

    lblQuickSecHint_ = new QLabel(quickSectionBar_);
    lblQuickSecHint_->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));

    row->addWidget(btnQuickCreateMode_);
    row->addWidget(btnQuickModifyMode_);
    row->addWidget(lblType);
    row->addWidget(cmbQuickSecType_);
    row->addWidget(lblNet);
    row->addWidget(cmbQuickSecNet_);
    row->addWidget(lblQuickSecRt_);
    row->addWidget(spnQuickSecRunTime_);
    row->addWidget(btnQuickApplySelected_);
    row->addWidget(lblQuickSecHint_, 1);

    quickSectionBar_->hide();
}

void MainWindow::refreshQuickSectionBar() {
    if (!quickSectionBar_ || !scene_ || !bridge_) return;
    const bool isBranching = scene_->isBranchingNewStation();
    const bool isQuickTool = (scene_->toolMode() == EditorTool::QuickSection);
    const bool visible = isBranching || isQuickTool;
    quickSectionBar_->setVisible(visible);

    if (!visible) {
        if (propertyDrawer_ && propertyDrawer_->isVisible()) {
            positionFloatingPropertyDrawer();
        }
        return;
    }

    {
        QSignalBlocker b1(btnQuickCreateMode_);
        QSignalBlocker b2(btnQuickModifyMode_);
        QSignalBlocker b3(cmbQuickSecType_);
        QSignalBlocker b4(cmbQuickSecNet_);
        QSignalBlocker b5(spnQuickSecRunTime_);

        const bool isModifyMode =
            scene_->quickSectionActionMode() == QuickSectionActionMode::Modify;
        btnQuickCreateMode_->setVisible(!isBranching);
        btnQuickModifyMode_->setVisible(!isBranching);
        btnQuickCreateMode_->setChecked(!isModifyMode);
        btnQuickModifyMode_->setChecked(isModifyMode);
        lblQuickSecRt_->setVisible(!isBranching);
        spnQuickSecRunTime_->setVisible(!isBranching);
        btnQuickApplySelected_->setVisible(!isBranching);

        const QuickSectionType activeType =
            isBranching ? scene_->branchSectionType() : scene_->quickSectionType();
        const int typeIdx = cmbQuickSecType_->findData(static_cast<int>(activeType));
        if (typeIdx >= 0) {
            cmbQuickSecType_->setCurrentIndex(typeIdx);
        }

        cmbQuickSecNet_->clear();
        const auto& nets = bridge_->document().railwayNetwork.sectionNets();
        for (const auto& [nid, netObj] : nets) {
            const QString label = QStringLiteral("%1 (%2)")
                                      .arg(QtSessionBridge::toQString(netObj.name),
                                           netObj.isDoubleLine ? QStringLiteral("复线")
                                                               : QStringLiteral("单线"));
            cmbQuickSecNet_->addItem(label, QtSessionBridge::toQString(nid));
        }
        const core::SectionNetID activeNet =
            isBranching ? scene_->activeSectionNetId() : scene_->quickSectionNetId();
        int netIdx = cmbQuickSecNet_->findData(QtSessionBridge::toQString(activeNet));
        if (netIdx < 0 && cmbQuickSecNet_->count() > 0) {
            netIdx = 0;
        }
        if (netIdx >= 0) {
            cmbQuickSecNet_->setCurrentIndex(netIdx);
        }

        spnQuickSecRunTime_->setValue(
            scene_->quickSectionRunTime() ? static_cast<int>(scene_->quickSectionRunTime()->seconds)
                                          : 0);
    }

    if (isBranching) {
        lblQuickSecHint_->setText(
            QStringLiteral("引出新车站：固定 45° 方向，可切换连接区间默认类型与区间网"));
    } else {
        const auto selSecs = scene_->selectedSectionIds();
        btnQuickApplySelected_->setText(
            QStringLiteral("一键修改选中区间 (%1)").arg(selSecs.size()));
        btnQuickApplySelected_->setEnabled(!selSecs.empty());
        if (scene_->quickSectionActionMode() == QuickSectionActionMode::Create) {
            lblQuickSecHint_->setText(
                QStringLiteral("左键点选起终点一键新建区间；拖拽框选或点选区间后点击左侧按钮可批量修改"));
        } else {
            lblQuickSecHint_->setText(
                QStringLiteral("点选起终点或拖拽框选区间后点击“一键修改选中区间”批量转换类型"));
        }
    }

    if (propertyDrawer_ && propertyDrawer_->isVisible()) {
        positionFloatingPropertyDrawer();
    }
}

void MainWindow::positionFloatingPropertyDrawer() {
    if (!canvasContainer_ || !propertyDrawer_) return;
    const int margin = 14;
    const int topOffset = (quickSectionBar_ && quickSectionBar_->isVisible())
                              ? (quickSectionBar_->height() + margin)
                              : margin;
    const int w = propertyDrawer_->width();
    const int maxH = std::max(220, canvasContainer_->height() - topOffset - margin);
    const int h = std::min(560, maxH);
    const int x = std::max(margin, canvasContainer_->width() - w - margin);
    propertyDrawer_->setGeometry(x, topOffset, w, h);
    propertyDrawer_->raise();
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == canvasContainer_ && event->type() == QEvent::Resize) {
        positionFloatingPropertyDrawer();
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::setWorkspaceMode(WorkspaceMode mode) {
    workspaceMode_ = mode;
    if (workspaceStack_) {
        workspaceStack_->setCurrentIndex(static_cast<int>(mode));
    }
    const bool isNet = (mode == WorkspaceMode::Network);
    if (leftRail_) {
        leftRail_->setVisible(isNet);
    }
    for (QAction* act : networkOnlyTopActions_) {
        if (act) {
            act->setVisible(isNet);
        }
    }
    if (actModeNetwork_ && actModeScheduling_) {
        QSignalBlocker b1(actModeNetwork_);
        QSignalBlocker b2(actModeScheduling_);
        actModeNetwork_->setChecked(isNet);
        actModeScheduling_->setChecked(!isNet);
    }
    if (!isNet && schedulingWorkbench_) {
        schedulingWorkbench_->refreshAll();
        lblToolHint_->setText(QStringLiteral(
            "列车排图工作台：支持按线路/车次/自定义起终点绘运行图、单站停站定制与倒置线路"));
    } else if (isNet && scene_) {
        lblToolHint_->setText(toolHintText(scene_->toolMode()));
    }
}

void MainWindow::openSecondaryDrawer(DrawerPage page) {
    if (workspaceMode_ != WorkspaceMode::Network) {
        setWorkspaceMode(WorkspaceMode::Network);
    }
    secondaryDrawer_->openPage(page);
    const std::size_t idx = static_cast<std::size_t>(page);
    for (std::size_t i = 0; i < drawerActions_.size(); ++i) {
        if (drawerActions_[i]) {
            QSignalBlocker blocker(drawerActions_[i]);
            drawerActions_[i]->setChecked(i == idx);
        }
    }
}

void MainWindow::closeSecondaryDrawer() {
    secondaryDrawer_->hide();
    for (auto* act : drawerActions_) {
        if (act) {
            QSignalBlocker blocker(act);
            act->setChecked(false);
        }
    }
}

void MainWindow::toggleDrawerPage(DrawerPage page) {
    if (secondaryDrawer_->isVisible() && secondaryDrawer_->currentPage() == page) {
        closeSecondaryDrawer();
    } else {
        openSecondaryDrawer(page);
    }
}

void MainWindow::runGlobalValidation() {
    secondaryDrawer_->runValidation(true);
    openSecondaryDrawer(DrawerPage::Validation);
}

void MainWindow::setupActionsMenusAndBars() {
    // ========================================================================
    // 1. 顶部精简菜单栏（含“管理”二级菜单入口，不把列表堆在主界面）
    // ========================================================================
    QMenu* fileMenu = menuBar()->addMenu(QStringLiteral("文件(&F)"));
    QAction* actNew = fileMenu->addAction(
        IconFactory::make(IconId::FileNew), QStringLiteral("新建工程(&N)"), QKeySequence::New,
        this, &MainWindow::onNewProject);
    QAction* actOpen = fileMenu->addAction(
        IconFactory::make(IconId::FileOpen), QStringLiteral("打开工程(&O)..."), QKeySequence::Open,
        this, &MainWindow::onOpenProject);
    recentFilesMenu_ = fileMenu->addMenu(QStringLiteral("最近打开的文件"));
    fileMenu->addAction(QStringLiteral("导入 .oud2 路网与拼接..."), this,
                        &MainWindow::onImportOud2Network);
    fileMenu->addAction(QStringLiteral("导入 .oud2 车次与跨线合成..."), this,
                        &MainWindow::onImportOud2Trains);
    fileMenu->addAction(QStringLiteral("NIMBY Rails 截图 OCR 导入..."), this,
                        &MainWindow::onImportNimbyOcr);
    fileMenu->addSeparator();
    QAction* actSave = fileMenu->addAction(
        IconFactory::make(IconId::FileSave), QStringLiteral("保存(&S)"), QKeySequence::Save,
        this, &MainWindow::onSaveProject);
    QAction* actSaveAs = fileMenu->addAction(QStringLiteral("另存为(&A)..."), QKeySequence::SaveAs, this,
                        &MainWindow::onSaveProjectAs);
    QAction* actExport = fileMenu->addAction(
        IconFactory::make(IconId::ExportPng), QStringLiteral("导出画布为 PNG..."), this,
                        &MainWindow::onExportPng);
    fileMenu->addSeparator();
    fileMenu->addAction(QStringLiteral("退出(&Q)"), QKeySequence::Quit, this, &QWidget::close);

    QMenu* editMenu = menuBar()->addMenu(QStringLiteral("编辑(&E)"));
    actUndo_ = editMenu->addAction(
        IconFactory::make(IconId::Undo), QStringLiteral("撤销(&U)"), QKeySequence::Undo,
        bridge_, &QtSessionBridge::undo);
    actRedo_ = editMenu->addAction(
        IconFactory::make(IconId::Redo), QStringLiteral("重做(&R)"), QKeySequence::Redo,
        bridge_, &QtSessionBridge::redo);
    editMenu->addSeparator();
    editMenu->addAction(QStringLiteral("复制选中车站"), QKeySequence::Copy, scene_,
                        &NetworkScene::copySelectedToClipboard);
    editMenu->addAction(QStringLiteral("粘贴副本"), QKeySequence::Paste, scene_,
                        &NetworkScene::duplicatePasteFromClipboard);
    editMenu->addAction(QStringLiteral("删除/隐藏选中元素..."), QKeySequence::Delete, scene_,
                        &NetworkScene::deleteSelectedEntities);
    editMenu->addAction(QStringLiteral("全选"), QKeySequence::SelectAll, this, [this]() {
        for (auto* item : scene_->items()) {
            if (item->flags().testFlag(QGraphicsItem::ItemIsSelectable) && item->isVisible()) {
                item->setSelected(true);
            }
        }
    });
    editMenu->addSeparator();
    editMenu->addAction(QStringLiteral("配置车站规模等级名称 (0–10)..."), this,
                        &MainWindow::onConfigureStationLevels);
    actSettings_ = editMenu->addAction(QStringLiteral("设置与快捷键(&P)..."),
                                       QKeySequence(QStringLiteral("Ctrl+,")), this,
                                       &MainWindow::onOpenSettings);

    // 工作台切换二级菜单
    QMenu* workMenu = menuBar()->addMenu(QStringLiteral("工作台(&W)"));
    modeGroup_ = new QActionGroup(this);
    actModeNetwork_ = workMenu->addAction(
        IconFactory::make(IconId::WorkspaceNetwork), QStringLiteral("线路图工作台"),
        QKeySequence(QStringLiteral("Ctrl+1")), this,
        [this]() { setWorkspaceMode(WorkspaceMode::Network); });
    actModeNetwork_->setCheckable(true);
    actModeNetwork_->setChecked(true);
    modeGroup_->addAction(actModeNetwork_);

    actModeScheduling_ = workMenu->addAction(
        IconFactory::make(IconId::WorkspaceScheduling), QStringLiteral("列车排图工作台"),
        QKeySequence(QStringLiteral("Ctrl+2")), this,
        [this]() { setWorkspaceMode(WorkspaceMode::Scheduling); });
    actModeScheduling_->setCheckable(true);
    modeGroup_->addAction(actModeScheduling_);

    // 二级菜单：管理面板入口
    QMenu* manageMenu = menuBar()->addMenu(QStringLiteral("管理(&M)"));
    manageMenu->addAction(IconFactory::make(IconId::DrawerStations), QStringLiteral("车站管理"),
                          this, [this]() { openSecondaryDrawer(DrawerPage::Stations); });
    manageMenu->addAction(IconFactory::make(IconId::DrawerSections), QStringLiteral("区间管理"),
                          this, [this]() { openSecondaryDrawer(DrawerPage::Sections); });
    manageMenu->addAction(IconFactory::make(IconId::DrawerLines), QStringLiteral("逻辑线路管理"),
                          this, [this]() { openSecondaryDrawer(DrawerPage::Lines); });
    manageMenu->addAction(IconFactory::make(IconId::DrawerSectionNets),
                          QStringLiteral("SectionNet 集合"), this,
                          [this]() { openSecondaryDrawer(DrawerPage::SectionNets); });
    manageMenu->addSeparator();
    manageMenu->addAction(IconFactory::make(IconId::DrawerLayouts),
                          QStringLiteral("多布局与视图样式"), this,
                          [this]() { openSecondaryDrawer(DrawerPage::Layouts); });
    QAction* actValidate = manageMenu->addAction(
        IconFactory::make(IconId::DrawerValidation),
        QStringLiteral("分级工程校验"), this,
        &MainWindow::runGlobalValidation);

    shortcutActions_.insert(QStringLiteral("file.new"), actNew);
    shortcutActions_.insert(QStringLiteral("file.open"), actOpen);
    shortcutActions_.insert(QStringLiteral("file.save"), actSave);
    shortcutActions_.insert(QStringLiteral("file.saveAs"), actSaveAs);
    shortcutActions_.insert(QStringLiteral("edit.undo"), actUndo_);
    shortcutActions_.insert(QStringLiteral("edit.redo"), actRedo_);
    shortcutActions_.insert(QStringLiteral("edit.settings"), actSettings_);
    shortcutActions_.insert(QStringLiteral("workspace.network"), actModeNetwork_);
    shortcutActions_.insert(QStringLiteral("workspace.scheduling"), actModeScheduling_);
    shortcutActions_.insert(QStringLiteral("manage.validate"), actValidate);
    manageMenu->addAction(IconFactory::make(IconId::DrawerHistory), QStringLiteral("撤销历史"),
                          this, [this]() { openSecondaryDrawer(DrawerPage::History); });
    manageMenu->addSeparator();
    manageMenu->addAction(IconFactory::make(IconId::DrawerRoutes), QStringLiteral("列车路径管理"),
                          this, [this]() { openSecondaryDrawer(DrawerPage::Routes); });
    manageMenu->addAction(IconFactory::make(IconId::DrawerTrainTypes),
                          QStringLiteral("列车种别管理"), this,
                          [this]() { openSecondaryDrawer(DrawerPage::TrainTypes); });
    manageMenu->addAction(IconFactory::make(IconId::DrawerTrains),
                          QStringLiteral("列车与时刻表管理"), this,
                          [this]() { openSecondaryDrawer(DrawerPage::Trains); });
    manageMenu->addAction(IconFactory::make(IconId::DrawerStationTimetable),
                          QStringLiteral("车站时刻表查询"), this,
                          [this]() { openSecondaryDrawer(DrawerPage::StationTimetable); });
    manageMenu->addSeparator();
    manageMenu->addAction(QStringLiteral("校准区间基准运行时间..."), this,
                          &MainWindow::onCalibrateRunTimes);
    manageMenu->addAction(QStringLiteral("全网冲突检查面板"), this,
                          &MainWindow::onShowGlobalConflicts);
    manageMenu->addAction(QStringLiteral("单线交会与待避分析..."), this,
                          &MainWindow::onOpenMeetingAnalysis);

    // 排版格式化二级菜单
    QMenu* fmtMenu = menuBar()->addMenu(QStringLiteral("排版(&L)"));
    auto makeFmtAct = [this, fmtMenu](IconId iconId, const QString& tip, auto builder) {
        QAction* act = fmtMenu->addAction(IconFactory::make(iconId), tip, [this, builder]() {
            applyFormatterCommand(builder());
        });
        act->setToolTip(tip);
        return act;
    };

    QAction* actAlignL = makeFmtAct(IconId::AlignLeft, QStringLiteral("左对齐选中车站"), [this]() {
        return app::LayoutFormatter::buildAlignStationsCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
            app::AlignMode::Left);
    });
    QAction* actAlignCH =
        makeFmtAct(IconId::AlignCenterH, QStringLiteral("水平居中对齐 (同一水平线)"), [this]() {
            return app::LayoutFormatter::buildAlignStationsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
                app::AlignMode::CenterHorizontal);
        });
    QAction* actAlignR = makeFmtAct(IconId::AlignRight, QStringLiteral("右对齐选中车站"), [this]() {
        return app::LayoutFormatter::buildAlignStationsCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
            app::AlignMode::Right);
    });
    QAction* actAlignT = makeFmtAct(IconId::AlignTop, QStringLiteral("顶对齐选中车站"), [this]() {
        return app::LayoutFormatter::buildAlignStationsCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
            app::AlignMode::Top);
    });
    QAction* actAlignCV =
        makeFmtAct(IconId::AlignCenterV, QStringLiteral("垂直居中对齐 (同一竖直线)"), [this]() {
            return app::LayoutFormatter::buildAlignStationsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
                app::AlignMode::CenterVertical);
        });
    QAction* actAlignB =
        makeFmtAct(IconId::AlignBottom, QStringLiteral("底对齐选中车站"), [this]() {
            return app::LayoutFormatter::buildAlignStationsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
                app::AlignMode::Bottom);
        });
    fmtMenu->addSeparator();
    QAction* actDistH = makeFmtAct(IconId::DistributeH, QStringLiteral("水平等距分布"), [this]() {
        return app::LayoutFormatter::buildDistributeStationsCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
            app::DistributeAxis::Horizontal);
    });
    QAction* actDistV = makeFmtAct(IconId::DistributeV, QStringLiteral("垂直等距分布"), [this]() {
        return app::LayoutFormatter::buildDistributeStationsCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
            app::DistributeAxis::Vertical);
    });
    QAction* actStraighten =
        makeFmtAct(IconId::Straighten, QStringLiteral("拉直并等距排列选中车站"), [this]() {
            return app::LayoutFormatter::buildStraightenStationsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(), true);
        });
    QAction* actOcti =
        makeFmtAct(IconId::Octilinear45, QStringLiteral("八向 (45°/90°) 规整排版"), [this]() {
            return app::LayoutFormatter::buildOctilinearSnapCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds());
        });
    QAction* actSnapNow =
        makeFmtAct(IconId::SnapGrid, QStringLiteral("将选中车站吸附到网格"), [this]() {
            const double gs = bridge_->activeLayout()
                                  ? bridge_->activeLayout()->layoutConfig.gridSize
                                  : 40.0;
            return app::LayoutFormatter::buildSnapToGridCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(), gs);
        });
    fmtMenu->addSeparator();
    QAction* actAutoOffset =
        makeFmtAct(IconId::ParallelOffset, QStringLiteral("平行复线自动对称偏移"), [this]() {
            return app::LayoutFormatter::buildAutoOffsetParallelSectionsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedSectionIds(), 8.0);
        });
    QAction* actResetCurves =
        makeFmtAct(IconId::ResetStraight, QStringLiteral("重置选中区间为直线"), [this]() {
            return app::LayoutFormatter::buildResetCurvesCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedSectionIds());
        });

    QMenu* viewMenu = menuBar()->addMenu(QStringLiteral("视图(&V)"));
    QAction* actZoomIn = viewMenu->addAction(
        IconFactory::make(IconId::ZoomIn), QStringLiteral("放大"), QKeySequence::ZoomIn, view_,
        [this]() { view_->zoomBy(1.2); });
    QAction* actZoomOut = viewMenu->addAction(
        IconFactory::make(IconId::ZoomOut), QStringLiteral("缩小"), QKeySequence::ZoomOut, view_,
        [this]() { view_->zoomBy(1.0 / 1.2); });
    QAction* actResetZoom =
        viewMenu->addAction(QStringLiteral("实际大小 (100%)"), this, [this]() { view_->resetZoom100(); });
    QAction* actZoomFit = viewMenu->addAction(
        IconFactory::make(IconId::ZoomFit), QStringLiteral("适应全部内容"), this,
        [this]() { view_->fitToContent(); });
    viewMenu->addAction(QStringLiteral("缩放到选区"), this, [this]() { view_->zoomToSelection(); });
    shortcutActions_.insert(QStringLiteral("view.zoomIn"), actZoomIn);
    shortcutActions_.insert(QStringLiteral("view.zoomOut"), actZoomOut);
    shortcutActions_.insert(QStringLiteral("view.resetZoom"), actResetZoom);
    shortcutActions_.insert(QStringLiteral("view.fitContent"), actZoomFit);
    viewMenu->addSeparator();

    actShowGrid_ = viewMenu->addAction(QStringLiteral("显示参考网格"));
    actShowGrid_->setCheckable(true);
    actShowGrid_->setChecked(true);
    connect(actShowGrid_, &QAction::toggled, this, [this](bool on) {
        if (!bridge_ || !bridge_->activeLayout()) return;
        const auto& nl = *bridge_->activeLayout();
        if (nl.layoutConfig.showGrid == on) return;
        core::LayoutConfig cfg = nl.layoutConfig;
        cfg.showGrid = on;
        bridge_->execute(
            std::make_unique<app::ModifyLayoutCommand>(nl.id, nl.name, nl.newEntityPolicy, cfg),
            false);
    });

    actSnapGrid_ = viewMenu->addAction(QStringLiteral("拖动时吸附网格"));
    actSnapGrid_->setCheckable(true);
    actSnapGrid_->setChecked(false);
    connect(actSnapGrid_, &QAction::toggled, this, [this](bool on) {
        if (!bridge_ || !bridge_->activeLayout()) return;
        const auto& nl = *bridge_->activeLayout();
        if (nl.layoutConfig.snapToGrid == on) return;
        core::LayoutConfig cfg = nl.layoutConfig;
        cfg.snapToGrid = on;
        bridge_->execute(
            std::make_unique<app::ModifyLayoutCommand>(nl.id, nl.name, nl.newEntityPolicy, cfg),
            false);
    });

    // ========================================================================
    // 2. 左侧极简竖向图标栏（模仿截图风格：纯图标 + 红色选中高亮 + 触发二级面板）
    // ========================================================================
    leftRail_ = new QToolBar(QStringLiteral("工具栏"), this);
    leftRail_->setObjectName(QStringLiteral("LeftRail"));
    leftRail_->setMovable(false);
    leftRail_->setFloatable(false);
    leftRail_->setIconSize(QSize(22, 22));
    leftRail_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    addToolBar(Qt::LeftToolBarArea, leftRail_);

    QToolBar* leftRail = leftRail_;

    toolGroup_ = new QActionGroup(this);
    auto makeTool = [this, leftRail](IconId iconId, const QString& tip, EditorTool tool) {
        QAction* act = leftRail->addAction(IconFactory::make(iconId), tip);
        act->setToolTip(tip);
        act->setCheckable(true);
        toolGroup_->addAction(act);
        connect(act, &QAction::triggered, this, [this, tool]() { scene_->setToolMode(tool); });
        return act;
    };

    actSelect_ = makeTool(IconId::Select, QStringLiteral("选择与移动 (Esc)"), EditorTool::Select);
    actPan_ = makeTool(IconId::Pan, QStringLiteral("平移画布 (或按住空格/中键)"), EditorTool::Pan);
    actAddStation_ = makeTool(IconId::AddStation, QStringLiteral("添加车站"), EditorTool::AddStation);
    actAddSection_ = makeTool(IconId::AddSection, QStringLiteral("添加区间"), EditorTool::AddSection);
    actQuickSection_ = makeTool(IconId::QuickSection, QStringLiteral("快速新增/修改区间"),
                                EditorTool::QuickSection);
    actBuildLine_ = makeTool(IconId::BuildLine, QStringLiteral("构建逻辑线路"), EditorTool::BuildLine);
    actSplitSection_ =
        makeTool(IconId::SplitSection, QStringLiteral("区间中间插站拆分"), EditorTool::SplitSection);
    actPickRoute_ =
        makeTool(IconId::PickRoute, QStringLiteral("画布选点构路"), EditorTool::PickRoute);
    actSelect_->setChecked(true);

    shortcutActions_.insert(QStringLiteral("tool.select"), actSelect_);
    shortcutActions_.insert(QStringLiteral("tool.pan"), actPan_);
    shortcutActions_.insert(QStringLiteral("tool.addStation"), actAddStation_);
    shortcutActions_.insert(QStringLiteral("tool.addSection"), actAddSection_);
    shortcutActions_.insert(QStringLiteral("tool.quickSection"), actQuickSection_);
    shortcutActions_.insert(QStringLiteral("tool.buildLine"), actBuildLine_);
    shortcutActions_.insert(QStringLiteral("tool.splitSection"), actSplitSection_);
    shortcutActions_.insert(QStringLiteral("tool.pickRoute"), actPickRoute_);

    QAction* actCurve = leftRail->addAction(
        IconFactory::make(IconId::CurveCycle), QStringLiteral("切换选中区间的贝塞尔曲线控制点 (0/1/2)"));
    actCurve->setToolTip(QStringLiteral("切换选中区间的曲线控制点 (0/1/2 点)"));
    connect(actCurve, &QAction::triggered, this, [this]() {
        const auto secs = scene_->selectedSectionIds();
        if (secs.size() == 1) {
            scene_->addOrCycleControlPoints(secs.front());
        } else {
            statusBar()->showMessage(QStringLiteral("请先选中 1 条区间以切换曲线控制点"), 3000);
        }
    });

    leftRail->addSeparator();

    // 左侧底部：二级抽屉菜单入口图标
    auto makeDrawerBtn = [this, leftRail](IconId iconId, const QString& tip, DrawerPage page) {
        QAction* act = leftRail->addAction(IconFactory::make(iconId), tip);
        act->setToolTip(tip);
        act->setCheckable(true);
        connect(act, &QAction::triggered, this, [this, page]() { toggleDrawerPage(page); });
        drawerActions_[static_cast<std::size_t>(page)] = act;
        return act;
    };

    makeDrawerBtn(IconId::DrawerStations, QStringLiteral("二级菜单：车站管理"), DrawerPage::Stations);
    makeDrawerBtn(IconId::DrawerSections, QStringLiteral("二级菜单：区间管理"), DrawerPage::Sections);
    makeDrawerBtn(IconId::DrawerLines, QStringLiteral("二级菜单：逻辑线路"), DrawerPage::Lines);
    makeDrawerBtn(IconId::DrawerSectionNets, QStringLiteral("二级菜单：SectionNet 集合"),
                  DrawerPage::SectionNets);
    makeDrawerBtn(IconId::DrawerLayouts, QStringLiteral("二级菜单：多布局与视图显示"),
                  DrawerPage::Layouts);
    makeDrawerBtn(IconId::DrawerValidation, QStringLiteral("二级菜单：工程校验结果"),
                  DrawerPage::Validation);
    makeDrawerBtn(IconId::DrawerHistory, QStringLiteral("二级菜单：撤销历史"), DrawerPage::History);
    leftRail->addSeparator();
    makeDrawerBtn(IconId::DrawerRoutes, QStringLiteral("二级菜单：列车路径管理"),
                  DrawerPage::Routes);
    makeDrawerBtn(IconId::DrawerTrainTypes, QStringLiteral("二级菜单：列车种别"),
                  DrawerPage::TrainTypes);
    makeDrawerBtn(IconId::DrawerTrains, QStringLiteral("二级菜单：列车与时刻表"),
                  DrawerPage::Trains);
    makeDrawerBtn(IconId::DrawerStationTimetable, QStringLiteral("二级菜单：车站时刻表"),
                  DrawerPage::StationTimetable);

    // ========================================================================
    // 3. 顶部紧凑纯图标工具栏（文件 / 撤销重做 / 可视化格式化排版图标 / 缩放）
    // ========================================================================
    QToolBar* topBar = new QToolBar(QStringLiteral("快捷与排版工具栏"), this);
    topBar->setObjectName(QStringLiteral("TopBar"));
    topBar->setMovable(false);
    topBar->setFloatable(false);
    topBar->setIconSize(QSize(20, 20));
    topBar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    addToolBar(Qt::TopToolBarArea, topBar);

    auto makeModeBtn = [this, topBar](QAction* act, const QString& tip) {
        auto* btn = new QToolButton(topBar);
        btn->setDefaultAction(act);
        btn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        btn->setToolTip(tip);
        btn->setStyleSheet(QStringLiteral(
            "QToolButton { padding: 4px 10px; border-radius: 6px; font-weight: 600; color: #334155; }"
            "QToolButton:hover { background: #F1F5F9; }"
            "QToolButton:checked { background: #E60033; color: #FFFFFF; }"));
        topBar->addWidget(btn);
    };
    makeModeBtn(actModeNetwork_, QStringLiteral("切换到线路图拓扑与布局编辑工作台 (Ctrl+1)"));
    makeModeBtn(actModeScheduling_, QStringLiteral("切换到独立列车排图与运行图工作台 (Ctrl+2)"));
    topBar->addSeparator();

    topBar->addAction(actNew);
    topBar->addAction(actOpen);
    topBar->addAction(actSave);
    topBar->addAction(actExport);
    topBar->addSeparator();
    topBar->addAction(actUndo_);
    topBar->addAction(actRedo_);

    networkOnlyTopActions_.clear();
    auto trackNet = [this](QAction* a) { networkOnlyTopActions_.push_back(a); };
    trackNet(topBar->addSeparator());
    trackNet(actAlignL);
    trackNet(actAlignCH);
    trackNet(actAlignR);
    trackNet(actAlignT);
    trackNet(actAlignCV);
    trackNet(actAlignB);
    trackNet(topBar->addSeparator());
    trackNet(actDistH);
    trackNet(actDistV);
    trackNet(actStraighten);
    trackNet(actOcti);
    trackNet(actSnapNow);
    trackNet(topBar->addSeparator());
    trackNet(actAutoOffset);
    trackNet(actResetCurves);
    trackNet(topBar->addSeparator());
    trackNet(actZoomIn);
    trackNet(actZoomOut);
    trackNet(actZoomFit);

    topBar->addAction(actAlignL);
    topBar->addAction(actAlignCH);
    topBar->addAction(actAlignR);
    topBar->addAction(actAlignT);
    topBar->addAction(actAlignCV);
    topBar->addAction(actAlignB);
    topBar->addAction(actDistH);
    topBar->addAction(actDistV);
    topBar->addAction(actStraighten);
    topBar->addAction(actOcti);
    topBar->addAction(actSnapNow);
    topBar->addAction(actAutoOffset);
    topBar->addAction(actResetCurves);
    topBar->addAction(actZoomIn);
    topBar->addAction(actZoomOut);
    topBar->addAction(actZoomFit);
}

void MainWindow::setupStatusBar() {
    lblCoords_ = new QLabel(QStringLiteral("X: 0, Y: 0"), this);
    lblZoom_ = new QLabel(QStringLiteral("100%"), this);
    lblLayout_ = new QLabel(QStringLiteral("布局: -"), this);
    lblToolHint_ = new QLabel(toolHintText(EditorTool::Select), this);
    lblMessage_ = new QLabel(QStringLiteral("就绪"), this);

    statusBar()->addWidget(lblCoords_, 0);
    statusBar()->addWidget(lblZoom_, 0);
    statusBar()->addWidget(lblLayout_, 0);
    statusBar()->addWidget(lblToolHint_, 1);
    statusBar()->addPermanentWidget(lblMessage_, 0);
}

void MainWindow::updateWindowTitleAndActions() {
    const auto& sess = bridge_->session();
    const QString fileTitle =
        sess.filePath().empty()
            ? QStringLiteral("未命名工程")
            : QFileInfo(QtSessionBridge::toQString(sess.filePath())).fileName();
    const QString dirtyMark = sess.isDirty() ? QStringLiteral("*") : QString();
    setWindowTitle(QStringLiteral("RailWeave - %1%2").arg(fileTitle, dirtyMark));

    actUndo_->setEnabled(sess.canUndo());
    actUndo_->setToolTip(sess.canUndo()
                             ? QStringLiteral("撤销: %1 (Ctrl+Z)")
                                   .arg(QtSessionBridge::toQString(sess.undoText()))
                             : QStringLiteral("撤销 (Ctrl+Z)"));
    actRedo_->setEnabled(sess.canRedo());
    actRedo_->setToolTip(sess.canRedo()
                             ? QStringLiteral("重做: %1 (Ctrl+Y)")
                                   .arg(QtSessionBridge::toQString(sess.redoText()))
                             : QStringLiteral("重做 (Ctrl+Y)"));

    if (const auto* nl = bridge_->activeLayout()) {
        lblLayout_->setText(
            QStringLiteral("布局: %1").arg(QtSessionBridge::toQString(nl->name)));
        QSignalBlocker b1(actShowGrid_), b2(actSnapGrid_);
        actShowGrid_->setChecked(nl->layoutConfig.showGrid);
        actSnapGrid_->setChecked(nl->layoutConfig.snapToGrid);
    }
}

void MainWindow::applyFormatterCommand(std::unique_ptr<app::EditorCommand> cmd) {
    if (!cmd) {
        statusBar()->showMessage(QStringLiteral("请先在画布选中足够的车站或区间"), 3000);
        return;
    }
    bridge_->execute(std::move(cmd), false);
}

bool MainWindow::confirmDiscardIfDirty() {
    if (!bridge_->session().isDirty()) return true;
    const auto ret = QMessageBox::question(
        this, QStringLiteral("未保存的修改"),
        QStringLiteral("当前工程存在未保存的修改，是否在继续前保存？"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (ret == QMessageBox::Cancel) return false;
    if (ret == QMessageBox::Save) return onSaveProject();
    return true;
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (!confirmDiscardIfDirty()) {
        event->ignore();
        return;
    }
    view_->saveViewStateToLayout();
    bridge_->session().removeRecoverySnapshot();
    event->accept();
}

void MainWindow::onNewProject() {
    if (!confirmDiscardIfDirty()) return;
    bridge_->newProject();
    secondaryDrawer_->setValidationResults({});
    propertyDrawer_->dismiss();
    view_->resetZoom100();
}

void MainWindow::onOpenProject() {
    if (!confirmDiscardIfDirty()) return;
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("打开 RailWeave 工程"), QString(),
        QStringLiteral("RailWeave 工程 (*.rwproj *.json);;所有文件 (*.*)"));
    if (path.isEmpty()) return;
    openProjectFile(path);
}

bool MainWindow::openProjectFile(const QString& filePath, bool promptForRecovery) {
    QString pathToLoad = filePath;
    const QString recoveryPath = QtSessionBridge::toQString(
        persistence::ProjectWriter::recoveryFilePath(QtSessionBridge::fromQString(filePath)));
    if (promptForRecovery && QGuiApplication::platformName() != QStringLiteral("offscreen") &&
        QFileInfo::exists(recoveryPath)) {
        const auto ans = QMessageBox::question(
            this, QStringLiteral("发现自动恢复快照"),
            QStringLiteral("检测到该工程存在未清理的自动恢复文件，是否恢复上次未保存的快照？"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (ans == QMessageBox::Yes) {
            pathToLoad = recoveryPath;
        }
    }

    auto res = bridge_->loadFromFile(pathToLoad);
    if (!res.success) {
        QMessageBox::critical(this, QStringLiteral("打开失败"),
                              QtSessionBridge::toQString(res.errorMessage));
        return false;
    }
    if (pathToLoad == recoveryPath) {
        bridge_->session().setFilePath(QtSessionBridge::fromQString(filePath));
        bridge_->session().markDirty();
    }
    view_->restoreViewStateFromLayout();
    secondaryDrawer_->setValidationResults(res.value.validationIssues);
    if (!res.value.validationIssues.empty()) {
        openSecondaryDrawer(DrawerPage::Validation);
    }
    addRecentFile(filePath);
    return true;
}

bool MainWindow::onSaveProject() {
    view_->saveViewStateToLayout();
    if (bridge_->session().filePath().empty()) {
        return onSaveProjectAs();
    }
    auto res = bridge_->save();
    if (!res.success) {
        QMessageBox::critical(this, QStringLiteral("保存失败"),
                              QtSessionBridge::toQString(res.errorMessage));
        return false;
    }
    return true;
}

bool MainWindow::onSaveProjectAs() {
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("另存为 RailWeave 工程"), QStringLiteral("project.rwproj"),
        QStringLiteral("RailWeave 工程 (*.rwproj);;JSON 文件 (*.json)"));
    if (path.isEmpty()) return false;
    view_->saveViewStateToLayout();
    auto res = bridge_->saveAs(path);
    if (!res.success) {
        QMessageBox::critical(this, QStringLiteral("保存失败"),
                              QtSessionBridge::toQString(res.errorMessage));
        return false;
    }
    addRecentFile(path);
    return true;
}

void MainWindow::onExportPng() {
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("导出线路图为 PNG"), QStringLiteral("network.png"),
        QStringLiteral("PNG 图片 (*.png)"));
    if (path.isEmpty()) return;

    QRectF bounds = scene_->itemsBoundingRect();
    if (bounds.isNull()) bounds = QRectF(-400, -300, 800, 600);
    bounds.adjust(-60, -60, 60, 60);

    const int w = qBound(400, static_cast<int>(bounds.width() * 2.0), 4096);
    const int h = qBound(300, static_cast<int>(bounds.height() * 2.0), 4096);
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(Qt::white);

    QPainter painter(&img);
    painter.setRenderHint(QPainter::Antialiasing, true);
    scene_->render(&painter, QRectF(0, 0, w, h), bounds);
    painter.end();

    if (img.save(path)) {
        statusBar()->showMessage(QStringLiteral("已导出图片: ") + path, 4000);
    } else {
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法写入 PNG 文件。"));
    }
}

void MainWindow::onConfigureStationLevels() {
    StationLevelConfigDialog dlg(bridge_->document().railwayNetwork.stationLevelConfig(), this);
    if (dlg.exec() == QDialog::Accepted) {
        bridge_->execute(
            std::make_unique<app::ModifyStationLevelConfigCommand>(dlg.resultConfig()), false);
    }
}

void MainWindow::onOpenSettings() {
    SettingsDialog dlg(this);
    dlg.exec();
}

void MainWindow::onImportOud2Network() {
    Oud2NetworkStitchDialog dlg(bridge_, oud2Cache_.get(), this);
    if (dlg.exec() == QDialog::Accepted) {
        view_->fitToContent();
        statusBar()->showMessage(QStringLiteral("已完成 .oud2 路网与拓扑拼接导入"), 4500);
    }
}

void MainWindow::onImportOud2Trains() {
    Oud2TrainMergeWizard dlg(bridge_, oud2Cache_.get(), this);
    if (dlg.exec() == QDialog::Accepted) {
        statusBar()->showMessage(QStringLiteral("已完成 .oud2 车次与时刻表导入"), 4500);
    }
}

void MainWindow::onImportNimbyOcr() {
    NimbyOcrReviewDialog dlg(bridge_, this);
    if (dlg.exec() == QDialog::Accepted) {
        statusBar()->showMessage(QStringLiteral("已完成 NIMBY OCR 时刻表导入"), 4500);
    }
}

void MainWindow::onCalibrateRunTimes() {
    RunTimeCalibrationDialog dlg(bridge_, this);
    if (dlg.exec() == QDialog::Accepted) {
        statusBar()->showMessage(QStringLiteral("已更新区间基准运行时间"), 4500);
    }
}

void MainWindow::onShowGlobalConflicts() {
    setWorkspaceMode(WorkspaceMode::Scheduling);
    if (schedulingWorkbench_) {
        schedulingWorkbench_->showGlobalConflictTab();
    }
}

void MainWindow::onOpenMeetingAnalysis() {
    MeetingTableDialog dlg(bridge_, this);
    connect(&dlg, &MeetingTableDialog::jumpToConflictRequested, this,
            [this](const QString& trainId, const QString& sectionId, const QString& occId) {
                setWorkspaceMode(WorkspaceMode::Scheduling);
                if (schedulingWorkbench_) {
                    schedulingWorkbench_->jumpToConflict(trainId, sectionId, occId);
                }
            });
    dlg.exec();
}

void MainWindow::applyAppSettings() {
    const AppSettings& s = AppSettings::instance();
    for (auto it = shortcutActions_.cbegin(); it != shortcutActions_.cend(); ++it) {
        if (QAction* act = it.value()) {
            act->setShortcut(s.shortcut(it.key()));
        }
    }
    // 同步当前默认停站/默认网格/默认引出区间类型等参数
    if (scene_) {
        scene_->setBranchSectionType(s.defaultBranchSectionType());
    }
    if (schedulingWorkbench_) {
        schedulingWorkbench_->applyDefaultDwellSetting(s.defaultDwellSeconds());
    }
}

void MainWindow::openTimetableEditorForTrain(const core::TrainID& trainId,
                                             const core::OccurrenceID& focusOccId) {
    if (!bridge_ || trainId.empty()) return;
    if (bridge_->document().trains.count(trainId) == 0) return;

    const QString key = QtSessionBridge::toQString(trainId);
    auto existing = openTimetableDialogs_.value(key);
    if (!existing) {
        auto* dlg = new TimetableEditorDialog(bridge_, trainId, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose, true);
        connect(dlg, &TimetableEditorDialog::stationFocusRequested, this,
                [this](const QString& sid) {
                    view_->centerOnEntity(QtSessionBridge::fromQString(sid));
                });
        connect(dlg, &QObject::destroyed, this,
                [this, key]() { openTimetableDialogs_.remove(key); });
        openTimetableDialogs_.insert(key, dlg);
        existing = dlg;
    }

    existing->refresh();
    if (!focusOccId.empty()) {
        existing->focusOccurrence(focusOccId);
    }
    scene_->setHighlightedTrainRoute(trainId);
    existing->show();
    existing->raise();
    existing->activateWindow();
}

void MainWindow::addRecentFile(const QString& filePath) {
    QSettings settings(QStringLiteral("RailWeave"), QStringLiteral("RailWeaveEditor"));
    QStringList files = settings.value(QStringLiteral("recentFiles")).toStringList();
    files.removeAll(filePath);
    files.prepend(filePath);
    while (files.size() > 8) files.removeLast();
    settings.setValue(QStringLiteral("recentFiles"), files);
    updateRecentFilesMenu();
}

void MainWindow::updateRecentFilesMenu() {
    if (!recentFilesMenu_) return;
    recentFilesMenu_->clear();
    QSettings settings(QStringLiteral("RailWeave"), QStringLiteral("RailWeaveEditor"));
    const QStringList files = settings.value(QStringLiteral("recentFiles")).toStringList();
    if (files.isEmpty()) {
        recentFilesMenu_->addAction(QStringLiteral("(无)"))->setEnabled(false);
        return;
    }
    for (const QString& path : files) {
        recentFilesMenu_->addAction(path, [this, path]() {
            if (confirmDiscardIfDirty()) {
                openProjectFile(path);
            }
        });
    }
}

}  // namespace railweave::gui
