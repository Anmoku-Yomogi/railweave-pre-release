#include <QScreen>
#include "gui/MainWindow.h"
#include "gui/AiMcpServer.h"
#include "gui/AiAssistantDialog.h"
#include "gui/AiProposalReviewDialog.h"

#include "app/Commands.h"
#include "gui/AppSettings.h"
#include "gui/Dialogs.h"
#include "gui/GuiUtils.h"
#include "gui/IconFactory.h"
#include "gui/MinimapWidget.h"
#include "gui/NetworkScene.h"
#include "gui/NetworkView.h"
#include "gui/QtSessionBridge.h"
#include "gui/RouteOverlay.h"
#include "gui/RoutePanel.h"
#include "gui/RunTimeCalibrationDialog.h"
#include "gui/SchedulingWorkbench.h"
#include "gui/SignalBoxEditorDialog.h"
#include "gui/StationTrackEditorDialog.h"
#include "gui/SupportExtension.h"
#include "gui/TimetableEditorDialog.h"
#include "gui/TrainPanels.h"

#include <QAction>
#include <QCloseEvent>
#include <QDialog>
#include <QEvent>
#include <QFileInfo>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStatusBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace topodia::gui {

namespace {

QString toolHintText(EditorTool tool) {
    switch (tool) {
        case EditorTool::Select:
            return QStringLiteral("选择：单击/框选元素，拖动移动，双击重命名，Tab 轮换平行区间");
        case EditorTool::SlideAlongSection:
            return QStringLiteral("沿区间滑动：拖动车站或信号场时锁定在连接区间的延长线上，Esc 退出");
        case EditorTool::AddStation:
            return QStringLiteral("添加车站：在画布单击放置新车站，Esc 退出");
        case EditorTool::AddSignalBox:
            return QStringLiteral("添加信号场：在画布单击放置信号场，双击配置咽喉进路，Esc 退出");
        case EditorTool::AddDepot:
            return QStringLiteral("放置列车所：在画布单击放置列车所，Esc 退出");
        case EditorTool::AddSection:
            return QStringLiteral("添加区间：依次点击起点站与终点站，Esc 取消");
        case EditorTool::QuickSection:
            return QStringLiteral("快速区间：依次点击车站可连续串联新建/修改（默认以上一站为新起点），右键结束本轮，Esc 退出");
        case EditorTool::BuildLine:
            return QStringLiteral("构建线路：点选起点与终点站自动寻路（也可加途径站或切逐站手选），右键撤销上段，双击/Enter 完成");
        case EditorTool::ExtendLine:
            return QStringLiteral("延长线路：悬停预览自动寻路延长段，左键点击目标站并入线路，也可点击上方搜索选站，右键或 Esc 退出");
        case EditorTool::SplitSection:
            return QStringLiteral("区间插站：点击既有区间插入车站并自动拆分");
        case EditorTool::PickRoute:
            return QStringLiteral("选点构路：在画布点选起终点或途经站以生成路径，Esc 退出");
        case EditorTool::Pan:
            return QStringLiteral("移动：左键或中键拖拽平移画布，也可使用 WASD 键四向移动（Shift 加速）");
    }
    return QString();
}

}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    setWindowIcon(IconFactory::makeAppIcon());
    resize(1360, 860);

    setStyleSheet(QStringLiteral(
        "QMainWindow { background: #FFFFFF; }"
        "QMenuBar { background: #FFFFFF; border-bottom: 1px solid #E5E7EB; padding: 2px 6px; }"
        "QMenuBar::item { padding: 4px 10px; border-radius: 5px; }"
        "QMenuBar::item:selected { background: #F1F5F9; }"
        "QStatusBar { background: #F8FAFC; border-top: 1px solid #E5E7EB; color: #475569; padding: 2px 6px; font-size: 12px; }"
        "QStatusBar QLabel { font-size: 12px; padding: 0px 4px; }"
        "QFrame#LeftRail { background: #FFFFFF; border-right: 1px solid #E5E7EB; }"
        "QFrame#LeftRail QToolButton {"
        "  border: none; border-left: 3px solid transparent; border-radius: 8px;"
        "  padding: 4px 2px 3px 0px; color: #475569; font-size: 12px; font-weight: 500;"
        "  background: transparent;"
        "}"
        "QFrame#LeftRail QToolButton::menu-indicator { image: none; width: 0px; }"
        "QFrame#LeftRail QToolButton:hover { background: #F1F5F9; color: #0F172A; }"
        "QFrame#LeftRail QToolButton:checked {"
        "  background: rgba(230, 0, 51, 26); color: #E60033;"
        "  border-left: 3px solid #E60033; font-weight: 600;"
        "}"
        "QFrame#LeftRailOverviewWell {"
        "  background: #F1F5F9; border: 1px solid #E2E8F0; border-radius: 10px;"
        "}"
        "QFrame#LeftRailOverviewWell QToolButton {"
        "  border: none; border-left: 3px solid transparent; border-radius: 7px;"
        "  padding: 4px 2px 3px 0px; color: #475569; font-size: 12px; font-weight: 500;"
        "  background: transparent;"
        "}"
        "QFrame#LeftRailOverviewWell QToolButton::menu-indicator { image: none; width: 0px; }"
        "QFrame#LeftRailOverviewWell QToolButton:hover { background: #E2E8F0; color: #0F172A; }"
        "QFrame#LeftRailOverviewWell QToolButton:checked {"
        "  background: rgba(230, 0, 51, 24); color: #E60033;"
        "  border-left: 3px solid #E60033; font-weight: 600;"
        "}"
        "QToolBar#TopBar { background: #FFFFFF; border-bottom: 1px solid #E5E7EB; spacing: 3px; padding: 3px 6px; }"
        "QToolBar#TopBar QToolButton { border: none; border-radius: 6px; padding: 4px 6px; color: #334155; font-size: 12px; }"
        "QToolBar#TopBar QToolButton:hover { background: #F1F5F9; color: #0F172A; }"
        "QToolBar#TopBar QToolButton:disabled { color: #94A3B8; background: transparent; }"
        "QFrame#ViewCapsule {"
        "  background: rgba(255, 255, 255, 244); border: 1px solid #CBD5E1; border-radius: 10px;"
        "}"
        "QFrame#ViewCapsule QToolButton {"
        "  border: none; border-radius: 6px; padding: 4px 7px; color: #334155; font-size: 12px; font-weight: 500;"
        "  background: transparent;"
        "}"
        "QFrame#ViewCapsule QToolButton::menu-indicator { width: 0px; image: none; }"
        "QFrame#ViewCapsule QToolButton:hover { background: #F1F5F9; color: #0F172A; }"
        "QFrame#ViewCapsule QToolButton:checked { background: rgba(230, 0, 51, 24); color: #E60033; font-weight: 600; }"));

    bridge_ = new QtSessionBridge(this);
    aiMcpServer_ = new AiMcpServer(bridge_,this);
    AppSettings::instance().initializeProjectDefaults(bridge_->session().mutableDocumentUnchecked());
    scene_ = new NetworkScene(bridge_, this);
    view_ = new NetworkView(scene_, bridge_, this);

    setupCentralWorkspace();
    setupActionsMenusAndBars();
    setupStatusBar();
    connect(aiMcpServer_,&AiMcpServer::proposalsChanged,this,&MainWindow::refreshAiStatus);
    connect(aiMcpServer_,&AiMcpServer::listeningChanged,this,&MainWindow::refreshAiStatus);
    refreshAiStatus();

    if (auto* ext = activeSupportExtension()) {
        SupportNimbySyncHost host;
        host.bridge = bridge_;
        host.parentWindow = this;
        host.syncBanner = nimbySyncBanner_;
        host.syncBannerLabel = nimbySyncBannerLabel_;
        host.defaultStationLevel = [this]() {
            return scene_ ? scene_->defaultNewStationLevel() : 0;
        };
        host.fallbackCenter = [this]() {
            return (view_ && view_->viewport())
                       ? view_->mapToScene(view_->viewport()->rect().center())
                       : QPointF(0.0, 0.0);
        };
        host.doubleTrackHandedness = []() {
            return AppSettings::instance().defaultDoubleTrackHandedness();
        };
        host.fitViewIfEmptyBeforeSync = [this]() {
            if (view_) view_->fitToContent();
        };
        host.showStatusMessage = [this](const QString& msg, int timeoutMs) {
            if (statusBar()) statusBar()->showMessage(msg, timeoutMs);
        };
        nimbySyncController_ = ext->attachNimbySyncController(host, this);
    }

    connect(bridge_, &QtSessionBridge::sessionStateChanged, this,
            &MainWindow::updateWindowTitleAndActions);
    connect(bridge_, &QtSessionBridge::documentReset, this, [this]() {
        if (scene_) {
            RenderOptions opts = scene_->renderOptions();
            if (!opts.hiddenLines.empty()) {
                opts.hiddenLines.clear();
                scene_->setRenderOptions(opts);
            }
        }
        syncViewMenuFromRenderOptions();
        if (minimap_) minimap_->invalidateCache();
        if (nimbySyncController_) {
            nimbySyncController_->resetPendingState();
        } else if (nimbySyncBanner_) {
            nimbySyncBanner_->hide();
        }
        trainRouteReturnToScheduling_ = false;
        refreshTrainRouteViewBar();
        syncNimbySaveWatcherFromDocument();
        refreshNetworkEmptyGuideCard();
    });
    connect(bridge_, &QtSessionBridge::activeLayoutChanged, this, [this]() {
        refreshAiStatus();
        updateWindowTitleAndActions();
        if (minimap_) {
            minimap_->invalidateCache();
            minimap_->updateViewportRect();
        }
    });
    connect(bridge_, &QtSessionBridge::dataChanged, this,
            [this](const std::vector<core::DataChangedEvent>& events) {
                if (!aiMcpServer_->service().pendingProposals().empty()) refreshAiStatus();
                if (minimap_) minimap_->invalidateCache();
                for (const auto& ev : events) {
                    if (ev.entity == core::DataChangedEvent::EntityType::NimbySyncBinding) {
                        syncNimbySaveWatcherFromDocument();
                        break;
                    }
                }
                refreshNetworkEmptyGuideCard();
            });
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
            case EditorTool::SlideAlongSection: actSlideAlongSection_->setChecked(true); break;
            case EditorTool::Pan: actPan_->setChecked(true); break;
            case EditorTool::AddStation: actAddStation_->setChecked(true); break;
            case EditorTool::AddSignalBox: actAddSignalBox_->setChecked(true); break;
            case EditorTool::AddDepot: actAddDepot_->setChecked(true); break;
            case EditorTool::AddSection: actAddSection_->setChecked(true); break;
            case EditorTool::QuickSection: actQuickSection_->setChecked(true); break;
            case EditorTool::BuildLine: actBuildLine_->setChecked(true); break;
            case EditorTool::ExtendLine: break;
            case EditorTool::SplitSection: actSplitSection_->setChecked(true); break;
            case EditorTool::PickRoute: actPickRoute_->setChecked(true); break;
        }
        syncLeftRailToolSlot(tool);
        refreshAddStationBar();
        refreshQuickSectionBar();
        refreshBuildLineBar();
        refreshExtendLineBar();
        if (RoutePanel* rp = secondaryDrawer_ ? secondaryDrawer_->routePanel() : nullptr) {
            rp->setPickModeActive(tool == EditorTool::PickRoute);
        }
        if (tool == EditorTool::PickRoute && secondaryDrawer_ &&
            (!secondaryDrawer_->isVisible() ||
             secondaryDrawer_->currentPage() != DrawerPage::Routes)) {
            openSecondaryDrawer(DrawerPage::Routes);
        }
        refreshNetworkEmptyGuideCard();
    });

    connect(scene_, &NetworkScene::entitySelectionChanged, this,
            &MainWindow::updateFormattingActionsState);
    connect(scene_, &NetworkScene::entitySelectionChanged, this,
            &MainWindow::syncStationTimetableFromSelection);
    connect(bridge_, &QtSessionBridge::dataChanged, this,
            &MainWindow::updateFormattingActionsState);
    connect(bridge_, &QtSessionBridge::documentReset, this,
            &MainWindow::updateFormattingActionsState);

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
        const QString pctText = QStringLiteral("%1%").arg(qRound(z * 100.0));
        lblZoom_->setText(pctText);
        if (btnCapsuleZoomPct_) {
            btnCapsuleZoomPct_->setText(QStringLiteral("%1 ▾").arg(pctText));
        }
    });

    connect(&AppSettings::instance(), &AppSettings::settingsChanged, this,
            &MainWindow::applyAppSettings);
    applyAppSettings();
    updateFormattingActionsState();

    updateWindowTitleAndActions();
    updateRecentFilesMenu();
    syncNimbySaveWatcherFromDocument();
    refreshNetworkEmptyGuideCard();
    QString autoStartErr;
    if (!aiMcpServer_->restoreAutoStartIfEnabled(&autoStartErr))
        statusBar()->showMessage(tr("本地 AI 服务自动启动失败：%1").arg(autoStartErr),5000);
}

MainWindow::~MainWindow() {
    if (nimbySyncController_) {
        nimbySyncController_->stopWatching();
    }
    for (auto it = openTimetableDialogs_.begin(); it != openTimetableDialogs_.end(); ++it) {
        if (it.value()) {
            disconnect(it.value(), nullptr, this, nullptr);
        }
    }
    openTimetableDialogs_.clear();
}

void MainWindow::setupCentralWorkspace() {
    auto* centralContainer = new QWidget(this);
    auto* centralLayout = new QVBoxLayout(centralContainer);
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);

    // 双工作台共用顶部非侵入式 NIMBY 存档变更横幅（默认隐藏）
    nimbySyncBanner_ = new QFrame(centralContainer);
    nimbySyncBanner_->setObjectName(QStringLiteral("NimbySyncBanner"));
    nimbySyncBanner_->setStyleSheet(QStringLiteral(
        "QFrame#NimbySyncBanner { background: #EFF6FF; border-bottom: 1px solid #BFDBFE; }"
        "QLabel { color: #1E3A8A; font-weight: 600; font-size: 12px; }"
        "QPushButton#BtnNimbySyncReview { background: #2563EB; color: #FFFFFF; border: none; border-radius: 5px; padding: 4px 12px; font-weight: 600; font-size: 12px; }"
        "QPushButton#BtnNimbySyncReview:hover { background: #1D4ED8; }"
        "QPushButton#BtnNimbySyncDismiss { background: #FFFFFF; color: #475569; border: 1px solid #CBD5E1; border-radius: 5px; padding: 4px 10px; font-size: 12px; }"
        "QPushButton#BtnNimbySyncDismiss:hover { background: #F1F5F9; }"));
    auto* bannerLayout = new QHBoxLayout(nimbySyncBanner_);
    bannerLayout->setContentsMargins(12, 6, 12, 6);
    bannerLayout->setSpacing(10);
    nimbySyncBannerLabel_ = new QLabel(nimbySyncBanner_);
    nimbySyncBannerLabel_->setWordWrap(false);
    btnNimbySyncReview_ = new QPushButton(QStringLiteral("查看差异并同步"), nimbySyncBanner_);
    btnNimbySyncReview_->setObjectName(QStringLiteral("BtnNimbySyncReview"));
    btnNimbySyncDismiss_ = new QPushButton(QStringLiteral("暂不处理"), nimbySyncBanner_);
    btnNimbySyncDismiss_->setObjectName(QStringLiteral("BtnNimbySyncDismiss"));
    connect(btnNimbySyncReview_, &QPushButton::clicked, this, &MainWindow::onReviewNimbySyncDiff);
    connect(btnNimbySyncDismiss_, &QPushButton::clicked, this,
            &MainWindow::onDismissNimbySyncBanner);
    bannerLayout->addWidget(nimbySyncBannerLabel_, 1);
    bannerLayout->addWidget(btnNimbySyncReview_);
    bannerLayout->addWidget(btnNimbySyncDismiss_);
    nimbySyncBanner_->hide();
    centralLayout->addWidget(nimbySyncBanner_);

    aiProposalBanner_ = new QWidget(centralContainer);
    aiProposalBanner_->setObjectName("AiProposalBanner");
    auto* aiLayout = new QHBoxLayout(aiProposalBanner_);
    aiLayout->setContentsMargins(12,5,12,5);
    aiBannerLabel_ = new QLabel;
    aiBannerLabel_->setTextFormat(Qt::PlainText);
    aiBannerLabel_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    auto* review = new QPushButton(tr("查看与合并"));
    review->setObjectName("BtnAiProposalReview");
    auto* dismiss = new QPushButton(tr("全部丢弃"));
    dismiss->setObjectName("BtnAiProposalDismiss");
    aiLayout->addWidget(aiBannerLabel_,1);
    aiLayout->addWidget(review);
    aiLayout->addWidget(dismiss);
    aiProposalBanner_->hide();
    centralLayout->addWidget(aiProposalBanner_);
    connect(review,&QPushButton::clicked,this,&MainWindow::openAiProposalReviewDialog);
    connect(dismiss,&QPushButton::clicked,this,[this] {
        aiMcpServer_->service().clearPendingProposals();
        emit aiMcpServer_->proposalsChanged();
    });

    workspaceStack_ = new QStackedWidget(centralContainer);

    // 工作台 0: 线路图编辑器（左：顶底分区竖向工具栏 | 中：画布 + 左侧悬浮总览抽屉 + 右侧属性编辑卡片 + 右下视图胶囊）
    networkWorkspace_ = new QWidget(workspaceStack_);
    auto* rootLayout = new QHBoxLayout(networkWorkspace_);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    leftRail_ = new QFrame(networkWorkspace_);
    leftRail_->setObjectName(QStringLiteral("LeftRail"));
    leftRail_->setFixedWidth(64);
    rootLayout->addWidget(leftRail_);

    // 画布容器（100% 展示干净白色线路图画布）
    canvasContainer_ = new QWidget(networkWorkspace_);
    auto* canvasLayout = new QVBoxLayout(canvasContainer_);
    canvasLayout->setContentsMargins(0, 0, 0, 0);
    canvasLayout->setSpacing(0);
    setupAddStationBar();
    setupQuickSectionBar();
    setupBuildLineBar();
    setupExtendLineBar();
    setupTrainRouteViewBar();
    canvasLayout->addWidget(addStationBar_);
    canvasLayout->addWidget(quickSectionBar_);
    canvasLayout->addWidget(buildLineBar_);
    canvasLayout->addWidget(extendLineBar_);
    canvasLayout->addWidget(trainRouteViewBar_);
    canvasLayout->addWidget(view_);
    canvasContainer_->installEventFilter(this);

    // 左侧总览悬浮抽屉卡片（紧贴左侧栏右缘 12px，与右侧属性编辑卡片左查右改互不遮挡）
    secondaryDrawer_ = new SecondaryManagerDrawer(bridge_, scene_, view_, canvasContainer_);
    secondaryDrawer_->hide();

    propertyDrawer_ = new FloatingPropertyDrawer(bridge_, scene_, canvasContainer_);
    propertyDrawer_->hide();

    setupNetworkEmptyGuideCard();

    // 右下角统一悬浮视图胶囊：[缩略图] | [- 100%▾ + 适应]
    viewCapsule_ = new QFrame(canvasContainer_);
    viewCapsule_->setObjectName(QStringLiteral("ViewCapsule"));
    auto* vcShadow = new QGraphicsDropShadowEffect(viewCapsule_);
    vcShadow->setBlurRadius(14.0);
    vcShadow->setOffset(0.0, 3.0);
    vcShadow->setColor(QColor(15, 23, 42, 26));
    viewCapsule_->setGraphicsEffect(vcShadow);

    auto* vcLayout = new QHBoxLayout(viewCapsule_);
    vcLayout->setContentsMargins(6, 4, 6, 4);
    vcLayout->setSpacing(3);

    btnCapsuleMinimap_ = new QToolButton(viewCapsule_);
    btnCapsuleMinimap_->setText(QStringLiteral("缩略图"));
    btnCapsuleMinimap_->setCheckable(true);
    btnCapsuleMinimap_->setCursor(Qt::PointingHandCursor);
    btnCapsuleMinimap_->setToolTip(QStringLiteral("展开/收起路网导航缩略图"));
    vcLayout->addWidget(btnCapsuleMinimap_);

    auto* vcDiv = new QFrame(viewCapsule_);
    vcDiv->setFrameShape(QFrame::VLine);
    vcDiv->setFixedWidth(1);
    vcDiv->setFixedHeight(16);
    vcDiv->setStyleSheet(QStringLiteral("background: #E2E8F0; border: none;"));
    vcLayout->addWidget(vcDiv);

    btnCapsuleZoomOut_ = new QToolButton(viewCapsule_);
    btnCapsuleZoomOut_->setIcon(IconFactory::make(IconId::ZoomOut));
    btnCapsuleZoomOut_->setIconSize(QSize(16, 16));
    btnCapsuleZoomOut_->setCursor(Qt::PointingHandCursor);
    btnCapsuleZoomOut_->setToolTip(QStringLiteral("缩小 (Ctrl+-)"));
    connect(btnCapsuleZoomOut_, &QToolButton::clicked, this, [this]() { view_->zoomBy(1.0 / 1.2); });
    vcLayout->addWidget(btnCapsuleZoomOut_);

    btnCapsuleZoomPct_ = new QToolButton(viewCapsule_);
    btnCapsuleZoomPct_->setText(QStringLiteral("100% ▾"));
    btnCapsuleZoomPct_->setPopupMode(QToolButton::InstantPopup);
    btnCapsuleZoomPct_->setCursor(Qt::PointingHandCursor);
    btnCapsuleZoomPct_->setToolTip(QStringLiteral("快速切换画布缩放比例"));
    auto* zoomMenu = new QMenu(btnCapsuleZoomPct_);
    for (int pct : {15, 25, 50, 75, 100, 150, 200, 300}) {
        zoomMenu->addAction(QStringLiteral("%1%").arg(pct), this,
                            [this, pct]() { view_->setZoomFactor(pct / 100.0); });
    }
    zoomMenu->addSeparator();
    zoomMenu->addAction(IconFactory::make(IconId::ZoomFit), QStringLiteral("适应全部内容"), this,
                        [this]() { view_->fitToContent(); });
    zoomMenu->addAction(QStringLiteral("缩放到选区"), this,
                        [this]() { view_->zoomToSelection(); });
    btnCapsuleZoomPct_->setMenu(zoomMenu);
    vcLayout->addWidget(btnCapsuleZoomPct_);

    btnCapsuleZoomIn_ = new QToolButton(viewCapsule_);
    btnCapsuleZoomIn_->setIcon(IconFactory::make(IconId::ZoomIn));
    btnCapsuleZoomIn_->setIconSize(QSize(16, 16));
    btnCapsuleZoomIn_->setCursor(Qt::PointingHandCursor);
    btnCapsuleZoomIn_->setToolTip(QStringLiteral("放大 (Ctrl+=)"));
    connect(btnCapsuleZoomIn_, &QToolButton::clicked, this, [this]() { view_->zoomBy(1.2); });
    vcLayout->addWidget(btnCapsuleZoomIn_);

    btnCapsuleZoomFit_ = new QToolButton(viewCapsule_);
    btnCapsuleZoomFit_->setIcon(IconFactory::make(IconId::ZoomFit));
    btnCapsuleZoomFit_->setIconSize(QSize(16, 16));
    btnCapsuleZoomFit_->setCursor(Qt::PointingHandCursor);
    btnCapsuleZoomFit_->setToolTip(QStringLiteral("适应全部内容"));
    connect(btnCapsuleZoomFit_, &QToolButton::clicked, this, [this]() { view_->fitToContent(); });
    vcLayout->addWidget(btnCapsuleZoomFit_);

    minimap_ = new MinimapWidget(bridge_, view_, canvasContainer_);
    minimap_->setStandaloneToggleVisible(false);
    connect(btnCapsuleMinimap_, &QToolButton::toggled, minimap_, &MinimapWidget::setExpanded);
    connect(minimap_, &MinimapWidget::expandedChanged, this, [this](bool exp) {
        if (btnCapsuleMinimap_) {
            QSignalBlocker b(btnCapsuleMinimap_);
            btnCapsuleMinimap_->setChecked(exp);
        }
        positionFloatingPropertyDrawer();
    });
    connect(view_, &NetworkView::viewportChanged, minimap_, &MinimapWidget::updateViewportRect);
    positionFloatingPropertyDrawer();

    rootLayout->addWidget(canvasContainer_, 1);
    workspaceStack_->addWidget(networkWorkspace_);

    // 工作台 1: 独立列车排图与运行图工作台
    schedulingWorkbench_ = new SchedulingWorkbench(bridge_, workspaceStack_);
    schedulingWorkbench_->setWorkspaceActive(false);
    workspaceStack_->addWidget(schedulingWorkbench_);

    centralLayout->addWidget(workspaceStack_, 1);
    setCentralWidget(centralContainer);

    connect(secondaryDrawer_, &SecondaryManagerDrawer::closeRequested, this,
            &MainWindow::closeSecondaryDrawer);
    connect(secondaryDrawer_, &SecondaryManagerDrawer::entitySelected, propertyDrawer_,
            &FloatingPropertyDrawer::showEntity);
    connect(scene_, &NetworkScene::blankCanvasClicked, this, [this]() {
        if (propertyDrawer_) propertyDrawer_->dismiss();
        if (secondaryDrawer_) secondaryDrawer_->clearHighlightSelection();
        if (scene_) {
            RenderOptions opts = scene_->renderOptions();
            if (opts.highlightedLineId.has_value() || opts.highlightedNetId.has_value()) {
                opts.highlightedLineId.reset();
                opts.highlightedNetId.reset();
                scene_->setRenderOptions(opts);
            }
            scene_->clearRouteOverlay();
        }
    });
    connect(scene_, &NetworkScene::highlightedTrainRouteChanged, this,
            [this](const QString&) { refreshTrainRouteViewBar(); });
    connect(secondaryDrawer_, &SecondaryManagerDrawer::locateEntityRequested, this,
            [this](const QString& id) {
                view_->centerOnEntity(QtSessionBridge::fromQString(id));
            });
    connect(secondaryDrawer_, &SecondaryManagerDrawer::highlightLineChanged, this,
            [this](const std::optional<core::LineID>& lid) {
                RenderOptions opts = scene_->renderOptions();
                if (opts.highlightedLineId == lid) return;
                opts.highlightedLineId = lid;
                scene_->setRenderOptions(opts);
            });
    connect(secondaryDrawer_, &SecondaryManagerDrawer::highlightNetChanged, this,
            [this](const std::optional<core::SectionNetID>& nid) {
                RenderOptions opts = scene_->renderOptions();
                if (opts.highlightedNetId == nid) return;
                opts.highlightedNetId = nid;
                scene_->setRenderOptions(opts);
            });
    connect(secondaryDrawer_, &SecondaryManagerDrawer::renderOptionsUpdated, this, [this]() {
        syncViewMenuFromRenderOptions();
        if (minimap_) minimap_->invalidateCache();
    });
    connect(propertyDrawer_, &FloatingPropertyDrawer::visibilityChanged, this, [this](bool vis) {
        if (vis) positionFloatingPropertyDrawer();
        refreshNetworkEmptyGuideCard();
    });
    connect(propertyDrawer_, &FloatingPropertyDrawer::extendLineRequested, this,
            [this](const QString& lid) {
                if (scene_ && !lid.isEmpty()) {
                    scene_->startExtendLine(QtSessionBridge::fromQString(lid));
                }
            });

    connect(scene_, &NetworkScene::branchingStateChanged, this, [this](bool) {
        refreshAddStationBar();
        refreshQuickSectionBar();
    });
    connect(scene_, &NetworkScene::branchSectionTypeChanged, this,
            [this](QuickSectionType) { refreshQuickSectionBar(); });
    connect(scene_, &NetworkScene::defaultNewStationLevelChanged, this, [this](int) {
        refreshAddStationBar();
        refreshQuickSectionBar();
    });
    connect(scene_, &NetworkScene::quickSectionConfigChanged, this,
            [this]() { refreshQuickSectionBar(); });
    connect(scene_, &NetworkScene::entitySelectionChanged, this,
            [this]() { refreshQuickSectionBar(); });
    connect(scene_, &NetworkScene::buildLineStateChanged, this,
            [this]() { refreshBuildLineBar(); });
    connect(scene_, &NetworkScene::extendLineStateChanged, this,
            [this]() { refreshExtendLineBar(); });
    connect(bridge_, &QtSessionBridge::dataChanged, this, [this]() {
        if (addStationBar_ && addStationBar_->isVisible()) {
            refreshAddStationBar();
        }
        if (quickSectionBar_ && quickSectionBar_->isVisible()) {
            refreshQuickSectionBar();
        }
        if (extendLineBar_ && extendLineBar_->isVisible()) {
            refreshExtendLineBar();
        }
    });
    connect(bridge_, &QtSessionBridge::documentReset, this, [this]() {
        refreshAddStationBar();
        refreshQuickSectionBar();
    });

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
            const core::TrainID tid = QtSessionBridge::fromQString(trainId);
            if (scene_->toolMode() == EditorTool::PickRoute) {
                scene_->setToolMode(EditorTool::Select);
            }
            scene_->setHighlightedTrainRoute(tid);
            if (TrainsPage* tp = secondaryDrawer_->trainsPage()) {
                tp->syncTrainSelection(tid);
            }
            setWorkspaceMode(WorkspaceMode::Scheduling);
            if (schedulingWorkbench_) {
                schedulingWorkbench_->showTrainInTimetable(tid);
            }
        });
    }

    if (TrainsPage* tp = secondaryDrawer_->trainsPage()) {
        connect(tp, &TrainsPage::trainSelected, this, [this](const QString& trainId) {
            trainRouteReturnToScheduling_ = false;
            if (trainId.isEmpty()) {
                scene_->clearRouteOverlay();
            } else {
                scene_->setHighlightedTrainRoute(QtSessionBridge::fromQString(trainId));
            }
        });
        connect(tp, &TrainsPage::showOnNetworkMapRequested, this, [this](const QString& trainId) {
            showTrainRouteOnNetwork(QtSessionBridge::fromQString(trainId), false);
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
    connect(scene_, &NetworkScene::signalBoxEditorRequested, this, [this](const QString& sid) {
        openSignalBoxEditor(QtSessionBridge::fromQString(sid));
    });
    connect(propertyDrawer_, &FloatingPropertyDrawer::signalBoxEditorRequested, this,
            [this](const QString& sid) {
                openSignalBoxEditor(QtSessionBridge::fromQString(sid));
            });

    if (schedulingWorkbench_) {
        connect(schedulingWorkbench_, &SchedulingWorkbench::switchToNetworkRequested, this,
                [this]() { setWorkspaceMode(WorkspaceMode::Network); });
        connect(schedulingWorkbench_, &SchedulingWorkbench::switchToNetworkWithToolRequested,
                this, [this](int editorToolInt) {
                    setWorkspaceMode(WorkspaceMode::Network);
                    if (scene_) {
                        scene_->setToolMode(static_cast<EditorTool>(editorToolInt));
                    }
                });
        connect(schedulingWorkbench_, &SchedulingWorkbench::showTrainRouteOnNetworkRequested,
                this, [this](const QString& trainId) {
                    showTrainRouteOnNetwork(QtSessionBridge::fromQString(trainId), true);
                });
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
        connect(schedulingWorkbench_, &SchedulingWorkbench::diagramToolHintChanged, this,
                [this](const QString& text) {
                    if (workspaceMode() == WorkspaceMode::Scheduling) lblToolHint_->setText(text);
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

void MainWindow::positionFloatingPropertyDrawer() {
    if (!canvasContainer_) return;
    const int margin = 14;
    int topBarH = 0;
    if (addStationBar_ && addStationBar_->isVisible()) topBarH += addStationBar_->height();
    if (quickSectionBar_ && quickSectionBar_->isVisible()) topBarH += quickSectionBar_->height();
    if (buildLineBar_ && buildLineBar_->isVisible()) topBarH += buildLineBar_->height();
    if (extendLineBar_ && extendLineBar_->isVisible()) topBarH += extendLineBar_->height();
    if (trainRouteViewBar_ && trainRouteViewBar_->isVisible()) topBarH += trainRouteViewBar_->height();
    const int topOffset = (topBarH > 0) ? (topBarH + margin) : margin;
    const int canvasW = canvasContainer_->width();
    const int canvasH = canvasContainer_->height();

    if (secondaryDrawer_) {
        const int dw = secondaryDrawer_->width();
        const int dh = std::max(260, canvasH - topOffset - margin);
        secondaryDrawer_->setGeometry(12, topOffset, dw, dh);
        if (secondaryDrawer_->isVisible()) {
            secondaryDrawer_->raise();
        }
    }

    int capsuleY = std::max(margin, canvasH - 46 - margin);
    if (viewCapsule_) {
        viewCapsule_->adjustSize();
        const int cw = viewCapsule_->width();
        const int ch = viewCapsule_->height();
        const int cx = std::max(margin, canvasW - cw - margin);
        capsuleY = std::max(margin, canvasH - ch - margin);
        viewCapsule_->move(cx, capsuleY);
        viewCapsule_->raise();
    }

    if (minimap_) {
        minimap_->syncSizeToHost(canvasContainer_->size());
        if (minimap_->isExpanded()) {
            const int mx = std::max(margin, canvasW - minimap_->width() - margin);
            const int my = std::max(margin, capsuleY - minimap_->height() - 10);
            minimap_->move(mx, my);
            minimap_->raise();
        }
    }

    if (propertyDrawer_) {
        const int w = propertyDrawer_->width();
        // 底部至少保留 66px 安全区，防止编辑卡片向下延伸遮挡右下角视图胶囊
        const int bottomSafe = 66;
        const int maxH = std::max(200, canvasH - topOffset - bottomSafe);
        const int h = std::min(560, maxH);
        const int x = std::max(margin, canvasW - w - margin);
        propertyDrawer_->setGeometry(x, topOffset, w, h);
        if (propertyDrawer_->isVisible()) {
            propertyDrawer_->raise();
        }
    }

    if (viewCapsule_) {
        viewCapsule_->raise();
    }
    refreshNetworkEmptyGuideCard();
}

void MainWindow::loadDemoProject() {
    if (!confirmDiscardIfDirty()) return;
    using namespace core;
    ProjectDocument doc;
    auto& net = doc.railwayNetwork;
    auto& layout = doc.networkLayouts[app::ProjectSession::kDefaultLayoutId];
    layout.id = app::ProjectSession::kDefaultLayoutId;
    layout.name = app::ProjectSession::kDefaultLayoutName;
    layout.newEntityPolicy = NewEntityPolicy::AutoAdd;
    auto station = [&](const std::string& id, const char* name, int level, Point2D pos) {
        net.addStation(Station{id, name, "", level, ""});
        layout.stationLayouts[id] = StationLayout{id, pos};
    };
    station("A", "中央枢纽", 8, {-360, 0});
    station("B", "东城", 5, {-120, 0});
    station("C", "滨海交汇", 6, {120, 0});
    station("D", "北山", 4, {360, -160});
    station("E", "空港", 6, {360, 160});

    net.addSectionNet(SectionNet{"airport", "空港单线", false});
    auto track = [&](const std::string& a, const std::string& b, int seconds, bool single = false) {
        const auto id = a + b;
        const auto name = net.getStation(a)->name + "—" + net.getStation(b)->name;
        net.addSection(Section{id, name, a, b, Duration{seconds},
                               single ? SectionDirection::Bidirectional : SectionDirection::ForwardOnly,
                               single ? "airport" : RailwayNetwork::kDefaultNetId});
        layout.sectionLayouts[id] = SectionLayout{id};
    };
    track("A", "B", 240);
    track("B", "A", 240);
    track("B", "C", 300);
    track("C", "B", 300);
    track("C", "D", 360);
    track("D", "C", 360);
    track("C", "E", 300, true);
    net.addLine(Line{"main", "主干线", {"A", "B", "C", "D"}, {"AB", "BC", "CD"},
                     {}, {"BA", "CB", "DC"}});
    net.addLine(Line{"branch", "空港支线", {"A", "B", "C", "E"}, {"AB", "BC", "CE"},
                     "main", {"BA", "CB", std::nullopt}});
    layout.lineLayouts["main"] = LineLayout{"main", "#0F4C81"};
    layout.lineLayouts["branch"] = LineLayout{"branch", "#E60033"};
    doc.trainTypes["express"] = TrainType{"express", "特快", "特", {}, 8, 6, 1.0, "#E60033"};
    doc.trainTypes["local"] = TrainType{"local", "普通", "普", {}, 4, 0, 1.0, "#0284C7"};

    auto service = [&](const std::string& number, const char* type,
                       const std::vector<SectionID>& route, int minute) {
        auto& train = doc.trains[number];
        train.id = train.trainNumber = number;
        train.trainTypeId = type;
        train.route.sectionIds = route;
        train.route.directions.assign(route.size(), TraversalDirection::StartToEnd);
        train.schedule.id = "schedule_" + number;
        int64_t time = 8 * 3600 + minute * 60;
        for (std::size_t i = 0; i <= route.size(); ++i) {
            const auto& section = *net.getSection(route[i ? i - 1 : 0]);
            ScheduleRecord record;
            record.stationId = i ? section.endStationId : section.startStationId;
            record.occurrenceId = number + "_" + record.stationId;
            train.route.occurrences.push_back({record.occurrenceId, record.stationId});
            record.stopType = StopType::Stop;
            if (i) {
                time += section.baseRunTime->seconds;
                record.arrivalTime = ServiceTime{time};
                time += train.trainTypeId == "express" ? 30 : 60;
            }
            if (i < route.size()) record.departureTime = ServiceTime{time};
            train.schedule.records.push_back(record);
        }
    };
    service("T101", "express", {"AB", "BC", "CD"}, 0);
    service("T102", "express", {"DC", "CB", "BA"}, 5);
    service("K201", "local", {"AB", "BC", "CD"}, 12);
    service("A301", "local", {"AB", "BC", "CE"}, 24);

    bridge_->session().loadDocument(std::move(doc), false);
    secondaryDrawer_->setValidationResults({});
    propertyDrawer_->dismiss();
    view_->fitToContent();
    refreshNetworkEmptyGuideCard();
    statusBar()->showMessage(QStringLiteral("已加载内置示例路网（5 座车站、2 条线路、4 趟车次），可点击顶部「列车排图工作台」体验运行图与时刻表"), 10000);
}

void MainWindow::setupNetworkEmptyGuideCard() {
    if (!canvasContainer_) return;
    networkEmptyGuideCard_ = new QFrame(canvasContainer_);
    networkEmptyGuideCard_->setObjectName(QStringLiteral("networkEmptyGuideCard"));
    networkEmptyGuideCard_->setStyleSheet(QStringLiteral(
        "QFrame#networkEmptyGuideCard {"
        "  background: rgba(255, 255, 255, 248); border: 1px solid #E2E8F0; border-radius: 14px;"
        "}"
        "QFrame#networkEmptyGuideCard QLabel#guideTitle {"
        "  color: #0F172A; font-size: 16px; font-weight: 700; background: transparent; border: none;"
        "}"
        "QFrame#networkEmptyGuideCard QLabel#guideSteps {"
        "  color: #334155; background: #F8FAFC; border: 1px solid #E2E8F0;"
        "  border-radius: 8px; padding: 6px 12px; font-size: 12px; font-weight: 600;"
        "}"
        "QFrame#networkEmptyGuideCard QLabel#guideDesc {"
        "  color: #475569; font-size: 12px; background: transparent; border: none;"
        "}"
        "QPushButton#btnGuideAddFirstStation {"
        "  background: #E60033; color: #FFFFFF; border: none; border-radius: 7px;"
        "  padding: 7px 16px; font-size: 12px; font-weight: 600;"
        "}"
        "QPushButton#btnGuideAddFirstStation:hover { background: #C8002C; }"
        "QPushButton#btnGuideLoadDemo, QPushButton#btnGuideImportNimby {"
        "  background: #FFFFFF; color: #334155; border: 1px solid #CBD5E1; border-radius: 7px;"
        "  padding: 7px 14px; font-size: 12px; font-weight: 500;"
        "}"
        "QPushButton#btnGuideLoadDemo:hover, QPushButton#btnGuideImportNimby:hover { background: #F1F5F9; color: #0F172A; }"));
    auto* shadow = new QGraphicsDropShadowEffect(networkEmptyGuideCard_);
    shadow->setBlurRadius(22.0);
    shadow->setOffset(0.0, 6.0);
    shadow->setColor(QColor(15, 23, 42, 30));
    networkEmptyGuideCard_->setGraphicsEffect(shadow);

    auto* layout = new QVBoxLayout(networkEmptyGuideCard_);
    layout->setContentsMargins(24, 22, 24, 20);
    layout->setSpacing(12);

    auto* title = new QLabel(QStringLiteral("开始构建你的铁路网"), networkEmptyGuideCard_);
    title->setObjectName(QStringLiteral("guideTitle"));
    title->setAlignment(Qt::AlignCenter);
    layout->addWidget(title);

    auto* steps = new QLabel(
        QStringLiteral("① 建站  →  ② 连区间  →  ③ 建线路  →  ④ 排车次"),
        networkEmptyGuideCard_);
    steps->setObjectName(QStringLiteral("guideSteps"));
    steps->setAlignment(Qt::AlignCenter);
    layout->addWidget(steps);

    auto* desc = new QLabel(
        QStringLiteral("先放置至少 2 座车站、连接区间并构建逻辑线路，随后即可在排图工作台绘制运行图。"),
        networkEmptyGuideCard_);
    desc->setObjectName(QStringLiteral("guideDesc"));
    desc->setWordWrap(true);
    desc->setAlignment(Qt::AlignCenter);
    layout->addWidget(desc);

    auto* btnRow = new QHBoxLayout();
    guideButtons_ = btnRow;
    btnRow->setContentsMargins(0, 4, 0, 0);
    btnRow->setSpacing(10);
    btnRow->addStretch(1);

    btnGuideAddFirstStation_ = new QPushButton(QStringLiteral("开始放第一座站"), networkEmptyGuideCard_);
    btnGuideAddFirstStation_->setObjectName(QStringLiteral("btnGuideAddFirstStation"));
    btnGuideAddFirstStation_->setCursor(Qt::PointingHandCursor);
    connect(btnGuideAddFirstStation_, &QPushButton::clicked, this, [this]() {
        if (scene_) {
            scene_->setToolMode(EditorTool::AddStation);
        }
        refreshNetworkEmptyGuideCard();
    });
    btnRow->addWidget(btnGuideAddFirstStation_);

    btnGuideLoadDemo_ = new QPushButton(QStringLiteral("体验示例路网"), networkEmptyGuideCard_);
    btnGuideLoadDemo_->setObjectName(QStringLiteral("btnGuideLoadDemo"));
    btnGuideLoadDemo_->setCursor(Qt::PointingHandCursor);
    connect(btnGuideLoadDemo_, &QPushButton::clicked, this, &MainWindow::loadDemoProject);
    btnRow->addWidget(btnGuideLoadDemo_);

    btnGuideImportNimby_ = new QPushButton(QStringLiteral("导入 NIMBY 存档…"), networkEmptyGuideCard_);
    btnGuideImportNimby_->setObjectName(QStringLiteral("btnGuideImportNimby"));
    btnGuideImportNimby_->setCursor(Qt::PointingHandCursor);
    connect(btnGuideImportNimby_, &QPushButton::clicked, this, [this]() {
        if (actImportNimbyStations_) {
            actImportNimbyStations_->trigger();
        }
    });
    btnRow->addWidget(btnGuideImportNimby_);

    btnRow->addStretch(1);
    layout->addLayout(btnRow);

    networkEmptyGuideCard_->setFixedWidth(500);
    networkEmptyGuideCard_->hide();
}

void MainWindow::refreshNetworkEmptyGuideCard() {
    if (!networkEmptyGuideCard_ || !canvasContainer_) return;
    const bool isEmptyNet =
        bridge_ && bridge_->document().railwayNetwork.stations().empty();
    const bool isSelectOrPan =
        scene_ && (scene_->toolMode() == EditorTool::Select ||
                   scene_->toolMode() == EditorTool::Pan);
    const bool noDrawerBlocking =
        (!secondaryDrawer_ || !secondaryDrawer_->isVisible()) &&
        (!propertyDrawer_ || !propertyDrawer_->isVisible());
    const bool shouldShow =
        (workspaceMode_ == WorkspaceMode::Network) && isEmptyNet && isSelectOrPan && noDrawerBlocking;

    if (!shouldShow) {
        networkEmptyGuideCard_->hide();
        return;
    }

    const QRect area = (view_ && view_->width() > 40 && view_->height() > 40)
                           ? view_->geometry()
                           : canvasContainer_->rect();
    const int targetW = std::min(500, std::max(260, area.width() - 32));
    guideButtons_->setDirection(targetW < 480 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    if (networkEmptyGuideCard_->width() != targetW) {
        networkEmptyGuideCard_->setFixedWidth(targetW);
    }
    networkEmptyGuideCard_->adjustSize();
    const int x = area.left() + std::max(12, (area.width() - networkEmptyGuideCard_->width()) / 2);
    const int y = area.top() + std::max(12, (area.height() - networkEmptyGuideCard_->height()) / 2);
    networkEmptyGuideCard_->move(x, y);
    networkEmptyGuideCard_->show();
    networkEmptyGuideCard_->raise();
    if (viewCapsule_) {
        viewCapsule_->raise();
    }
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == canvasContainer_ && event->type() == QEvent::Resize) {
        positionFloatingPropertyDrawer();
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::keyPressEvent(QKeyEvent* event) {
    if (workspaceMode_ == WorkspaceMode::Network && view_ && view_->handlePanKeyPress(event)) {
        return;
    }
    if (event->key() == Qt::Key_Escape && secondaryDrawer_ && secondaryDrawer_->isVisible() &&
        scene_ && scene_->toolMode() == EditorTool::Select) {
        closeSecondaryDrawer();
        event->accept();
        return;
    }
    QMainWindow::keyPressEvent(event);
}

void MainWindow::keyReleaseEvent(QKeyEvent* event) {
    if (workspaceMode_ == WorkspaceMode::Network && view_ && view_->handlePanKeyRelease(event)) {
        return;
    }
    QMainWindow::keyReleaseEvent(event);
}

void MainWindow::setWorkspaceMode(WorkspaceMode mode) {
    workspaceMode_ = mode;
    if (schedulingWorkbench_) schedulingWorkbench_->setWorkspaceActive(mode == WorkspaceMode::Scheduling);
    if (workspaceStack_) {
        workspaceStack_->setCurrentIndex(static_cast<int>(mode));
    }
    const bool isNet = (mode == WorkspaceMode::Network);
    lblCoords_->setVisible(isNet);
    lblZoom_->setVisible(isNet);
    lblLayout_->setVisible(isNet);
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
        lblToolHint_->setText(schedulingWorkbench_->diagramToolHint());
    } else if (isNet && scene_) {
        lblToolHint_->setText(toolHintText(scene_->toolMode()));
    }
    refreshNetworkEmptyGuideCard();
}

void MainWindow::setupTrainRouteViewBar() {
    trainRouteViewBar_ = new QFrame(canvasContainer_);
    trainRouteViewBar_->setObjectName(QStringLiteral("trainRouteViewBar"));
    trainRouteViewBar_->setStyleSheet(QStringLiteral(
        "QFrame#trainRouteViewBar { background: #F0F9FF; border-bottom: 1px solid #BAE6FD; }"
        "QLabel { color: #0F172A; font-weight: 600; font-size: 12px; }"
        "QPushButton { background: #FFFFFF; color: #334155; border: 1px solid #CBD5E1;"
        " border-radius: 5px; padding: 3px 10px; font-size: 12px; }"
        "QPushButton:hover { background: #F1F5F9; color: #0F172A; }"
        "QPushButton#btnTrainRouteBackToSched { background: #2563EB; color: #FFFFFF;"
        " border-color: #2563EB; font-weight: 600; }"
        "QPushButton#btnTrainRouteBackToSched:hover { background: #1D4ED8; }"));

    auto* layout = new QHBoxLayout(trainRouteViewBar_);
    layout->setContentsMargins(12, 5, 12, 5);
    layout->setSpacing(8);

    lblTrainRouteView_ = new QLabel(trainRouteViewBar_);
    lblTrainRouteView_->setObjectName(QStringLiteral("lblTrainRouteView"));
    lblTrainRouteView_->setWordWrap(false);

    btnTrainRouteBackToSched_ = new QPushButton(QStringLiteral("返回排图"), trainRouteViewBar_);
    btnTrainRouteBackToSched_->setObjectName(QStringLiteral("btnTrainRouteBackToSched"));
    btnTrainRouteBackToSched_->setCursor(Qt::PointingHandCursor);
    connect(btnTrainRouteBackToSched_, &QPushButton::clicked, this, [this]() {
        trainRouteReturnToScheduling_ = false;
        if (scene_) scene_->clearRouteOverlay();
        setWorkspaceMode(WorkspaceMode::Scheduling);
    });

    btnTrainRouteClear_ = new QPushButton(QStringLiteral("退出高亮"), trainRouteViewBar_);
    btnTrainRouteClear_->setObjectName(QStringLiteral("btnTrainRouteClear"));
    btnTrainRouteClear_->setCursor(Qt::PointingHandCursor);
    connect(btnTrainRouteClear_, &QPushButton::clicked, this, [this]() {
        trainRouteReturnToScheduling_ = false;
        if (scene_) scene_->clearRouteOverlay();
    });

    layout->addWidget(lblTrainRouteView_, 1);
    layout->addWidget(btnTrainRouteBackToSched_);
    layout->addWidget(btnTrainRouteClear_);
    trainRouteViewBar_->hide();
}

void MainWindow::refreshTrainRouteViewBar() {
    if (!trainRouteViewBar_ || !lblTrainRouteView_) return;
    const auto highlightedId = scene_ ? scene_->highlightedTrainId() : std::optional<core::TrainID>{};
    if (bridge_ && highlightedId.has_value()) {
        const auto& doc = bridge_->document();
        const auto it = doc.trains.find(*highlightedId);
        if (it != doc.trains.end() && !it->second.route.occurrences.empty()) {
            const core::Train& tr = it->second;
            const QString trainNum = QtSessionBridge::toQString(tr.trainNumber);
            const QString origin = formatStationLabel(
                doc.railwayNetwork, tr.route.occurrences.front().stationId);
            const QString dest = formatStationLabel(
                doc.railwayNetwork, tr.route.occurrences.back().stationId);
            lblTrainRouteView_->setText(
                QStringLiteral("正在查看车次 %1 路径（%2 → %3）").arg(trainNum, origin, dest));
            if (btnTrainRouteBackToSched_) {
                btnTrainRouteBackToSched_->setVisible(trainRouteReturnToScheduling_);
            }
            trainRouteViewBar_->show();
            positionFloatingPropertyDrawer();
            return;
        }
    }
    trainRouteReturnToScheduling_ = false;
    trainRouteViewBar_->hide();
    positionFloatingPropertyDrawer();
}

void MainWindow::showTrainRouteOnNetwork(const core::TrainID& trainId,
                                         bool fromSchedulingWorkbench) {
    if (!bridge_ || !scene_ || !view_ || trainId.empty()) return;
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(trainId);
    if (it == doc.trains.end() || it->second.route.occurrences.size() < 2) {
        const QString msg = QStringLiteral("该车次尚未配置运行路径");
        if (lblMessage_) {
            lblMessage_->setText(msg);
            lblMessage_->setStyleSheet(QStringLiteral("color: #DC2626; font-weight: bold;"));
        }
        statusBar()->showMessage(msg, 4000);
        return;
    }

    trainRouteReturnToScheduling_ = fromSchedulingWorkbench;
    setWorkspaceMode(WorkspaceMode::Network);
    if (secondaryDrawer_) secondaryDrawer_->clearHighlightSelection();
    RenderOptions opts = scene_->renderOptions();
    if (opts.highlightedLineId.has_value() || opts.highlightedNetId.has_value()) {
        opts.highlightedLineId.reset();
        opts.highlightedNetId.reset();
        scene_->setRenderOptions(opts);
    }

    scene_->setHighlightedTrainRoute(trainId);
    refreshTrainRouteViewBar();
    if (scene_->routeOverlay()) {
        const QRectF bounds = scene_->routeOverlay()->boundingRect();
        if (bounds.isValid() && !bounds.isNull()) {
            view_->fitToSceneRect(bounds);
        }
    }
}

void MainWindow::syncStationTimetableFromSelection() {
    if (!secondaryDrawer_ || !secondaryDrawer_->isVisible() ||
        secondaryDrawer_->currentPage() != DrawerPage::StationTimetable || !scene_ || !bridge_) {
        return;
    }
    const auto selStations = scene_->selectedStationIds();
    if (selStations.size() != 1) {
        return;
    }
    const core::Station* st = bridge_->document().railwayNetwork.getStation(selStations.front());
    if (!st || st->isSignalBox()) {
        return;
    }
    if (StationTimetablePage* stp = secondaryDrawer_->stationTimetablePage()) {
        stp->selectStation(st->id);
    }
}

void MainWindow::openSecondaryDrawer(DrawerPage page) {
    if (workspaceMode_ != WorkspaceMode::Network) {
        setWorkspaceMode(WorkspaceMode::Network);
    }
    secondaryDrawer_->openPage(page);
    positionFloatingPropertyDrawer();
    secondaryDrawer_->raise();
    syncLeftRailDrawerButtons(page);
    if (page == DrawerPage::StationTimetable) {
        syncStationTimetableFromSelection();
    }
    refreshNetworkEmptyGuideCard();
}

void MainWindow::closeSecondaryDrawer() {
    secondaryDrawer_->hide();
    syncLeftRailDrawerButtons(std::nullopt);
    refreshNetworkEmptyGuideCard();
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

void MainWindow::openAiAssistantDialog() {
    AiAssistantDialog(aiMcpServer_,this).exec();
}

void MainWindow::openAiProposalReviewDialog() {
    if (!aiReviewCard_) {
        aiReviewCard_ = new AiProposalReviewDialog(aiMcpServer_,bridge_,this);
        connect(aiReviewCard_,&AiProposalReviewDialog::jumpToProposalRequested,this,&MainWindow::jumpToAiProposal);
    }
    aiReviewCard_->show();
    aiReviewCard_->raise();
    aiReviewCard_->activateWindow();
}

void MainWindow::jumpToAiProposal(const QString& proposalId) {
    auto& service = aiMcpServer_->service();
    const auto id = proposalId.toStdString();
    const auto& doc = bridge_->document();
    const auto target = service.resolveProposalJumpTarget(id,doc,bridge_->activeLayoutId(),aiMcpServer_->documentRevision());
    if (!target) {
        statusBar()->showMessage(tr("该 AI 草稿已不在待审列表中"),5000);
        return;
    }
    focusedAiProposalId_ = id;
    if (service.markProposalReviewed(id)) emit aiMcpServer_->proposalsChanged();
    else refreshAiStatus();
    const auto& net = doc.railwayNetwork;
    QString message = tr("已定位至 AI 草稿区域：%1").arg(QString::fromStdString(target->description));
    if (target->preferSchedulingWorkbench) {
        setWorkspaceMode(WorkspaceMode::Scheduling);
        if (target->category == app::AiProposalCategory::TypesAndRanges) {
            schedulingWorkbench_->showTrainTypesPage();
        } else {
            if (net.getLine(target->lineId)) schedulingWorkbench_->selectLineAxis(target->lineId);
            if (doc.trains.count(target->trainId)) schedulingWorkbench_->showTrainInTimetable(target->trainId);
            if (target->category == app::AiProposalCategory::ConflictFixes)
                schedulingWorkbench_->showGlobalConflictTab();
            if (target->focusTime) {
                schedulingWorkbench_->focusAiDeparture(*target->focusTime);
                message += tr(" · 首发 %1").arg(QString::fromStdString(target->focusTime->format(true)));
            }
        }
    } else {
        setWorkspaceMode(WorkspaceMode::Network);
        if (net.getStation(target->stationId)) scene_->selectEntities({target->stationId},{});
        else if (net.getSection(target->sectionId)) scene_->selectEntities({},{target->sectionId});
        else if (net.getLine(target->lineId)) {
            auto options = scene_->renderOptions();
            options.highlightedLineId = target->lineId;
            scene_->setRenderOptions(options);
        }
        if (target->focusPoint) {
            const QPointF point(target->focusPoint->x,target->focusPoint->y);
            if (view_->currentZoom() < 0.5) view_->setZoomFactor(1.0);
            auto bounds = view_->mapToScene(view_->viewport()->rect()).boundingRect();
            bounds.moveCenter(point);
            scene_->ensureSceneCoversRect(bounds);
            view_->centerOn(point);
        } else {
            message = tr("当前布局中暂无该草稿的位置：%1").arg(QString::fromStdString(target->description));
        }
    }
    statusBar()->showMessage(message,5000);
    if (aiReviewCard_ && aiReviewCard_->isVisible()) aiReviewCard_->raise();
}

void MainWindow::refreshAiStatus() {
    if (aiMcpServer_->mergingProposals()) return;
    const auto& proposals = aiMcpServer_->service().pendingProposals();
    if (proposals.empty() || aiMcpServer_->service().hasOnlyMetadataProposals()) {
        if (proposals.empty()) focusedAiProposalId_.clear();
        scene_->clearAiDraftOverlay();
        schedulingWorkbench_->clearAiDraftOverlay();
    } else {
        const auto overlay = aiMcpServer_->service().buildDraftVisualOverlay(
            bridge_->document(), bridge_->activeLayoutId(), focusedAiProposalId_, aiMcpServer_->documentRevision());
        scene_->setAiDraftOverlay(overlay);
        schedulingWorkbench_->setAiDraftOverlay(overlay);
    }
    const auto badges = aiMcpServer_->service().computeDraftBadges();
    const int count = badges.totalCount;
    setAiDraftDot(btnModeNetwork_,badges.networkWorkbench);
    setAiDraftDot(btnModeScheduling_,badges.schedulingWorkbench);
    setAiDraftDot(btnOverviewStations_,badges.stationsEntry);
    setAiDraftDot(btnOverviewSections_,badges.sectionsEntry);
    setAiDraftDot(btnOverviewLines_,badges.linesEntry);
    setAiDraftDot(btnOverviewTrains_,badges.trainsEntry);
    schedulingWorkbench_->setAiDraftBadges(badges);
    setAiDraftDot(btnAiStatusPill_,badges.overall);
    setAiDraftDot(aiProposalBanner_,badges.overall);
    const bool listening = aiMcpServer_->isListening();
    const auto& config = aiMcpServer_->config();
    aiPermReadOnly_->setChecked(!config.allowWriteProposals);
    aiPermPropose_->setChecked(config.allowWriteProposals);
    aiPermDangerous_->setEnabled(aiPermDangerous_->isVisible() && config.allowWriteProposals);
    aiPermDangerous_->setChecked(config.allowDangerousOperations);
    aiToggle_->setChecked(listening);
    const auto summary = badges.unreadCount ? tr("待审 %1 (未读 %2)").arg(count).arg(badges.unreadCount)
        : count ? tr("待审 %1 (已全读)").arg(count) : tr("待审 0");
    aiReview_->setText(tr("AI 草稿审阅 · %1…").arg(summary));
    aiReview_->setIcon(aiReviewIcon(badges.overall));
    aiProposalBanner_->setVisible(count > 0);
    if (count) aiBannerLabel_->setText(tr("AI: %1（最新：「%2」）")
        .arg(summary,QString::fromStdString(proposals.back().title).left(80)));
    btnAiStatusPill_->setVisible(listening || count);
    const auto port = aiMcpServer_->serverPort();
    const auto mode = !listening ? tr("服务已关闭") : !config.allowWriteProposals ? tr("只读 (%1)").arg(port)
        : (config.allowDangerousOperations ? tr("可提案·含高危 (%1)") : tr("可提案 (%1)")).arg(port);
    btnAiStatusPill_->setText(tr("AI: %1").arg(count ? summary : mode));
    btnAiStatusPill_->setToolTip(mode);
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
    btnAiStatusPill_ = new QPushButton(statusBar());
    btnAiStatusPill_->setObjectName("BtnAiStatusPill");
    btnAiStatusPill_->setFlat(true);
    statusBar()->addPermanentWidget(btnAiStatusPill_);
    connect(btnAiStatusPill_,&QPushButton::clicked,this,[this] {
        if (aiMcpServer_->service().pendingProposals().empty()) openAiAssistantDialog();
        else openAiProposalReviewDialog();
    });
}

void MainWindow::updateWindowTitleAndActions() {
    const auto& sess = bridge_->session();
    const QString fileTitle =
        sess.filePath().empty()
            ? QStringLiteral("未命名工程")
            : QFileInfo(QtSessionBridge::toQString(sess.filePath())).fileName();
    const QString dirtyMark = sess.isDirty() ? QStringLiteral("*") : QString();
    const bool writable = !sess.recoveryRequired();
    const auto warning = writable ? QString() : QStringLiteral("（已停止编辑，请重新打开或新建工程）");
    setWindowTitle(QStringLiteral("TopoDia - %1%2%3").arg(fileTitle, dirtyMark, warning));
    if (auto* save = shortcutAction(QStringLiteral("file.save"))) save->setEnabled(writable);
    if (auto* saveAs = shortcutAction(QStringLiteral("file.saveAs"))) saveAs->setEnabled(writable);
    if (actExportNimbySave_) actExportNimbySave_->setEnabled(writable);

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

void MainWindow::closeEvent(QCloseEvent* event) {
    if (!confirmDiscardIfDirty()) {
        event->ignore();
        return;
    }
    if (!bridge_->session().recoveryRequired()) {
        view_->saveViewStateToLayout();
        bridge_->session().removeRecoverySnapshot();
    }
    event->accept();
}

void MainWindow::onConfigureStationLevels() {
    StationLevelConfigDialog dlg(bridge_->document().railwayNetwork.stationLevelConfig(), this);
    if (dlg.exec() == QDialog::Accepted) {
        bridge_->execute(
            std::make_unique<app::ModifyStationLevelConfigCommand>(dlg.resultConfig()), false);
    }
}

void MainWindow::onOpenSettings() {
    const core::StationLevelConfig* lvlCfg =
        bridge_ ? &bridge_->document().railwayNetwork.stationLevelConfig() : nullptr;
    const core::ProjectEditorDefaults* projDefs =
        bridge_ ? &bridge_->document().editorDefaults : nullptr;
    SettingsDialog dlg(this, lvlCfg, projDefs);
    if (dlg.exec() == QDialog::Accepted && scene_) {
        scene_->updateProjectEditorDefaults(dlg.selectedBranchSectionType(),
                                            dlg.selectedDefaultNewStationLevel(),
                                            dlg.selectedAllowSignalBoxTurnback());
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
    if (auto* ext = activeSupportExtension()) {
        ext->openMeetingAnalysisDialog(
            bridge_, this,
            [this](const QString& trainId, const QString& sectionId, const QString& occId) {
                setWorkspaceMode(WorkspaceMode::Scheduling);
                if (schedulingWorkbench_) {
                    schedulingWorkbench_->jumpToConflict(trainId, sectionId, occId);
                }
            });
    }
}

QObject* MainWindow::nimbySaveWatcher() const {
    return nimbySyncController_ ? nimbySyncController_->watcherObject() : nullptr;
}

std::shared_ptr<import::NimbySaveParseResult> MainWindow::pendingNimbyParsedSave() const {
    return nimbySyncController_ ? nimbySyncController_->pendingParsedSave() : nullptr;
}

void MainWindow::applyAppSettings() {
    const AppSettings& s = AppSettings::instance();
    for (auto it = shortcutActions_.cbegin(); it != shortcutActions_.cend(); ++it) {
        if (QAction* act = it.value()) {
            act->setShortcut(s.shortcut(it.key()));
        }
    }
    // 同步当前默认停站/默认网格/默认引出区间类型与默认车站等级等参数
    if (scene_) {
        scene_->setBranchSectionType(s.defaultBranchSectionType());
        scene_->setDefaultNewStationLevel(s.defaultNewStationLevel());
        scene_->setSmartSnapDragEnabled(s.defaultSmartSnapDrag());
        RenderOptions opts = scene_->renderOptions();
        if (opts.lodConfig != s.lodDisplayConfig()) {
            opts.lodConfig = s.lodDisplayConfig();
            scene_->setRenderOptions(opts);
        }
    }
    if (view_) {
        view_->syncDragModeForState();
    }
    if (minimap_) {
        minimap_->invalidateCache();
    }
    if (actSmartSnapDrag_) {
        QSignalBlocker b(actSmartSnapDrag_);
        actSmartSnapDrag_->setChecked(s.defaultSmartSnapDrag());
    }
    if (schedulingWorkbench_) {
        schedulingWorkbench_->applyDefaultDwellSetting(s.defaultDwellSeconds());
    }
    refreshAddStationBar();
    syncViewMenuFromRenderOptions();
}

void MainWindow::openTimetableEditorForTrain(const core::TrainID& trainId,
                                             const core::OccurrenceID& focusOccId) {
    if (!bridge_ || trainId.empty()) return;
    if (bridge_->document().trains.count(trainId) == 0) return;

    const QString key = QtSessionBridge::toQString(trainId);
    auto existing = openTimetableDialogs_.value(key);
    if (!existing) {
        auto* dlg = new TimetableEditorDialog(bridge_, trainId, this);
        dlg->setWindowFlags(Qt::Window);
        dlg->setModal(false);
        const QRect area = screen()->availableGeometry();
        const int step = openTimetableDialogs_.size();
        dlg->resize(dlg->size().boundedTo(area.size()));
        const QPoint origin = area.center() - dlg->rect().center();
        dlg->move(std::clamp(origin.x() + step * 32, area.x(), area.x() + area.width() - dlg->width()),
                  std::clamp(origin.y() + step * 28, area.y(), area.y() + area.height() - dlg->height()));
        connect(dlg, &TimetableEditorDialog::openTrainTimetableRequested, this,
                [this](const QString& id, const QString& occ) {
                    openTimetableEditorForTrain(QtSessionBridge::fromQString(id),
                                                QtSessionBridge::fromQString(occ));
                });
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

void MainWindow::openSignalBoxEditor(const core::StationID& stationId) {
    if (!bridge_ || stationId.empty()) return;
    const auto* station = bridge_->document().railwayNetwork.getStation(stationId);
    if (!station) return;
    if (station->isSignalBox())
        SignalBoxEditorDialog(bridge_, stationId, this).exec();
    else
        StationTrackEditorDialog(bridge_, stationId, this).exec();
}

}  // namespace topodia::gui
