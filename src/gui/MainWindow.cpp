#include "gui/MainWindow.h"
#include "app/Commands.h"
#include "app/LayoutFormatter.h"
#include "core/Validation.h"
#include "gui/AppSettings.h"
#include "gui/AssistDialogs.h"
#include "gui/Dialogs.h"
#include "gui/GraphicsItems.h"
#include "gui/IconFactory.h"
#include "gui/MinimapWidget.h"
#include "gui/NetworkScene.h"
#include "gui/NetworkView.h"
#include "gui/NimbySaveExportDialog.h"
#include "gui/NimbySaveImportDialog.h"
#include "gui/NimbySaveWatcher.h"
#include "gui/QtSessionBridge.h"
#include "import/NimbySaveSyncDiff.h"
#include "gui/RoutePanel.h"
#include "gui/SchedulingWorkbench.h"
#include "gui/SignalBoxEditorDialog.h"
#include "gui/StationSearchUtils.h"
#include "gui/TimetableEditorDialog.h"
#include "gui/TrainPanels.h"

#include <QAction>
#include <QActionGroup>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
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
#include <functional>

namespace railweave::gui {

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

/// 支持标记为 `stayOpen` 的选项在触发后保持菜单展开，便于在视图菜单中连续调节多个显示开关。
class StayOpenMenu final : public QMenu {
public:
    using QMenu::QMenu;

protected:
    void mouseReleaseEvent(QMouseEvent* event) override {
        QAction* act = activeAction();
        if (act && act->isEnabled() && !act->menu() && act->property("stayOpen").toBool()) {
            act->trigger();
            event->accept();
            return;
        }
        QMenu::mouseReleaseEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
            event->key() == Qt::Key_Space) {
            QAction* act = activeAction();
            if (act && act->isEnabled() && !act->menu() && act->property("stayOpen").toBool()) {
                act->trigger();
                event->accept();
                return;
            }
        }
        QMenu::keyPressEvent(event);
    }
};

QIcon makeLineSwatchIcon(const QColor& col) {
    QPixmap pm(12, 12);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(QColor("#CBD5E1"), 0.8));
    p.setBrush(col.isValid() ? col : QColor("#E60033"));
    p.drawRoundedRect(QRectF(1.0, 1.0, 10.0, 10.0), 2.5, 2.5);
    return QIcon(pm);
}

/// 左侧栏主槽位按钮：上方图标 + 下方 2 字中文微标签，右下角可选下拉角标，右侧弹出完整子菜单。
class RailSlotButton final : public QToolButton {
public:
    explicit RailSlotButton(bool hasSubmenu,
                            bool smartSelectSlot = false,
                            QWidget* parent = nullptr)
        : QToolButton(parent), hasSubmenu_(hasSubmenu), smartSelectSlot_(smartSelectSlot) {
        setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        setIconSize(QSize(18, 18));
        setFixedSize(56, 48);
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        connect(this, &QToolButton::clicked, this, [this](bool) {
            if (smartSelectSlot_ && onPrimaryClick_) {
                onPrimaryClick_();
            }
        });
    }

    void setOnPrimaryClick(std::function<void()> cb) { onPrimaryClick_ = std::move(cb); }

protected:
    void paintEvent(QPaintEvent* event) override {
        QToolButton::paintEvent(event);
        if (hasSubmenu_) {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(isChecked() ? QColor("#E60033") : QColor("#94A3B8"));
            const qreal rx = width() - 5.0;
            const qreal by = height() - 5.0;
            QPolygonF tri;
            tri << QPointF(rx, by) << QPointF(rx - 5.0, by) << QPointF(rx, by - 5.0);
            p.drawPolygon(tri);
        }
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && menu()) {
            if (smartSelectSlot_) {
                const bool cornerClick = (event->position().x() >= width() - 16.0 &&
                                          event->position().y() >= height() - 16.0);
                if (!cornerClick && !isChecked() && onPrimaryClick_) {
                    onPrimaryClick_();
                    event->accept();
                    return;
                }
                menu()->popup(mapToGlobal(QPoint(width() + 6, 0)));
                event->accept();
                return;
            }
            if (popupMode() == QToolButton::InstantPopup) {
                menu()->popup(mapToGlobal(QPoint(width() + 6, 0)));
                event->accept();
                return;
            }
        }
        QToolButton::mousePressEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent* event) override {
        if (menu()) {
            menu()->popup(event->globalPos());
            event->accept();
            return;
        }
        QToolButton::contextMenuEvent(event);
    }

private:
    bool hasSubmenu_ = false;
    bool smartSelectSlot_ = false;
    std::function<void()> onPrimaryClick_;
};

}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    setWindowIcon(IconFactory::makeAppIcon());
    resize(1360, 860);

    setStyleSheet(QStringLiteral(
        "QMainWindow { background: #FFFFFF; }"
        "QMenuBar { background: #FFFFFF; border-bottom: 1px solid #E5E7EB; padding: 2px 6px; }"
        "QMenuBar::item { padding: 4px 10px; border-radius: 5px; }"
        "QMenuBar::item:selected { background: #F1F5F9; }"
        "QStatusBar { background: #F8FAFC; border-top: 1px solid #E5E7EB; color: #475569; }"
        "QFrame#LeftRail { background: #FFFFFF; border-right: 1px solid #E5E7EB; }"
        "QFrame#LeftRail QToolButton {"
        "  border: none; border-left: 3px solid transparent; border-radius: 8px;"
        "  padding: 4px 2px 3px 0px; color: #475569; font-size: 11px; font-weight: 500;"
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
        "  padding: 4px 2px 3px 0px; color: #475569; font-size: 11px; font-weight: 500;"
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
    scene_ = new NetworkScene(bridge_, this);
    view_ = new NetworkView(scene_, bridge_, this);
    nimbySaveWatcher_ = new NimbySaveWatcher(this);

    setupCentralWorkspace();
    setupActionsMenusAndBars();
    setupStatusBar();

    connect(nimbySaveWatcher_, &NimbySaveWatcher::saveChangedOnDisk, this,
            &MainWindow::onNimbySaveChangedOnDisk);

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
        pendingParsedSave_.reset();
        pendingNimbySavePath_.clear();
        pendingNimbyFingerprint_.clear();
        dismissedNimbyFingerprint_.clear();
        if (nimbySyncBanner_) nimbySyncBanner_->hide();
        syncNimbySaveWatcherFromDocument();
    });
    connect(bridge_, &QtSessionBridge::activeLayoutChanged, this, [this]() {
        updateWindowTitleAndActions();
        if (minimap_) {
            minimap_->invalidateCache();
            minimap_->updateViewportRect();
        }
    });
    connect(bridge_, &QtSessionBridge::dataChanged, this,
            [this](const std::vector<core::DataChangedEvent>& events) {
                if (minimap_) minimap_->invalidateCache();
                for (const auto& ev : events) {
                    if (ev.entity == core::DataChangedEvent::EntityType::NimbySyncBinding) {
                        syncNimbySaveWatcherFromDocument();
                        break;
                    }
                }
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
            case EditorTool::AddSection: actAddSection_->setChecked(true); break;
            case EditorTool::QuickSection: actQuickSection_->setChecked(true); break;
            case EditorTool::BuildLine: actBuildLine_->setChecked(true); break;
            case EditorTool::ExtendLine: break;
            case EditorTool::SplitSection: actSplitSection_->setChecked(true); break;
            case EditorTool::PickRoute: actPickRoute_->setChecked(true); break;
        }
        syncLeftRailToolSlot(tool);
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
}

MainWindow::~MainWindow() {
    if (nimbySaveWatcher_) {
        nimbySaveWatcher_->stopWatching();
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
    setupQuickSectionBar();
    setupBuildLineBar();
    setupExtendLineBar();
    canvasLayout->addWidget(quickSectionBar_);
    canvasLayout->addWidget(buildLineBar_);
    canvasLayout->addWidget(extendLineBar_);
    canvasLayout->addWidget(view_);
    canvasContainer_->installEventFilter(this);

    // 左侧总览悬浮抽屉卡片（紧贴左侧栏右缘 12px，与右侧属性编辑卡片左查右改互不遮挡）
    secondaryDrawer_ = new SecondaryManagerDrawer(bridge_, scene_, view_, canvasContainer_);
    secondaryDrawer_->hide();

    propertyDrawer_ = new FloatingPropertyDrawer(bridge_, scene_, canvasContainer_);
    propertyDrawer_->hide();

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
        }
    });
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
    });
    connect(propertyDrawer_, &FloatingPropertyDrawer::extendLineRequested, this,
            [this](const QString& lid) {
                if (scene_ && !lid.isEmpty()) {
                    scene_->startExtendLine(QtSessionBridge::fromQString(lid));
                }
            });

    connect(scene_, &NetworkScene::branchingStateChanged, this,
            [this](bool) { refreshQuickSectionBar(); });
    connect(scene_, &NetworkScene::branchSectionTypeChanged, this,
            [this](QuickSectionType) { refreshQuickSectionBar(); });
    connect(scene_, &NetworkScene::defaultNewStationLevelChanged, this,
            [this](int) { refreshQuickSectionBar(); });
    connect(scene_, &NetworkScene::quickSectionConfigChanged, this,
            [this]() { refreshQuickSectionBar(); });
    connect(scene_, &NetworkScene::entitySelectionChanged, this,
            [this]() { refreshQuickSectionBar(); });
    connect(scene_, &NetworkScene::buildLineStateChanged, this,
            [this]() { refreshBuildLineBar(); });
    connect(scene_, &NetworkScene::extendLineStateChanged, this,
            [this]() { refreshExtendLineBar(); });
    connect(bridge_, &QtSessionBridge::dataChanged, this, [this]() {
        if (quickSectionBar_ && quickSectionBar_->isVisible()) {
            refreshQuickSectionBar();
        }
        if (extendLineBar_ && extendLineBar_->isVisible()) {
            refreshExtendLineBar();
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
                    scene_->updateProjectEditorDefaults(t, scene_->defaultNewStationLevel());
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

    lblBranchStationLevel_ = new QLabel(QStringLiteral("默认等级:"), quickSectionBar_);
    cmbBranchStationLevel_ = new QComboBox(quickSectionBar_);
    cmbBranchStationLevel_->setMinimumWidth(115);
    connect(cmbBranchStationLevel_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int idx) {
                if (idx < 0 || !scene_) return;
                const int lvl = cmbBranchStationLevel_->itemData(idx).toInt();
                scene_->updateProjectEditorDefaults(scene_->branchSectionType(), lvl);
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
    row->addWidget(lblBranchStationLevel_);
    row->addWidget(cmbBranchStationLevel_);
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
        QSignalBlocker b6(cmbBranchStationLevel_);

        const bool isModifyMode =
            scene_->quickSectionActionMode() == QuickSectionActionMode::Modify;
        const bool showBranchLevel = isBranching && !scene_->isBranchingSignalBox();
        btnQuickCreateMode_->setVisible(!isBranching);
        btnQuickModifyMode_->setVisible(!isBranching);
        btnQuickCreateMode_->setChecked(!isModifyMode);
        btnQuickModifyMode_->setChecked(isModifyMode);
        if (lblBranchStationLevel_) lblBranchStationLevel_->setVisible(showBranchLevel);
        if (cmbBranchStationLevel_) cmbBranchStationLevel_->setVisible(showBranchLevel);
        lblQuickSecRt_->setVisible(!isBranching);
        spnQuickSecRunTime_->setVisible(!isBranching);
        btnQuickApplySelected_->setVisible(!isBranching);

        if (showBranchLevel && cmbBranchStationLevel_) {
            cmbBranchStationLevel_->clear();
            const auto& lvlCfg = bridge_->document().railwayNetwork.stationLevelConfig();
            for (int lvl = core::StationLevelConfig::kMinLevel;
                 lvl <= core::StationLevelConfig::kMaxLevel; ++lvl) {
                cmbBranchStationLevel_->addItem(
                    QStringLiteral("Lv.%1 - %2")
                        .arg(lvl)
                        .arg(QString::fromStdString(lvlCfg.getName(lvl))),
                    lvl);
            }
            const int lvlIdx = cmbBranchStationLevel_->findData(scene_->defaultNewStationLevel());
            if (lvlIdx >= 0) {
                cmbBranchStationLevel_->setCurrentIndex(lvlIdx);
            }
        }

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
        if (scene_->isBranchingSignalBox()) {
            lblQuickSecHint_->setText(
                scene_->isBranchingContinuous()
                    ? QStringLiteral("连续引出信号场：支持八向/延长线/对齐吸附（Shift 锁八向 / Ctrl 自由），左键续建，右键结束")
                    : QStringLiteral("引出新信号场：支持八向/延长线/对齐吸附（Shift 锁八向 / Ctrl 自由），左键放置，右键取消"));
        } else {
            lblQuickSecHint_->setText(
                scene_->isBranchingContinuous()
                    ? QStringLiteral("连续新建车站：支持八向/延长线/对齐吸附（Shift 锁八向 / Ctrl 自由），左键续建，右键结束")
                    : QStringLiteral("引出新车站：支持八向/延长线/对齐吸附（Shift 锁八向 / Ctrl 自由），左键放置，右键取消"));
        }
    } else {
        const auto selSecs = scene_->selectedSectionIds();
        btnQuickApplySelected_->setText(
            QStringLiteral("一键修改选中区间 (%1)").arg(selSecs.size()));
        btnQuickApplySelected_->setEnabled(!selSecs.empty());
        if (scene_->quickSectionActionMode() == QuickSectionActionMode::Create) {
            lblQuickSecHint_->setText(
                QStringLiteral("左键依次点选车站可连续串联新建区间，右键结束本轮；也可框选区间批量修改"));
        } else {
            lblQuickSecHint_->setText(
                QStringLiteral("左键连续点选车站或框选区间，批量转换选中区间类型，右键结束本轮"));
        }
    }

    if (propertyDrawer_ && propertyDrawer_->isVisible()) {
        positionFloatingPropertyDrawer();
    }
}

void MainWindow::setupBuildLineBar() {
    buildLineBar_ = new QWidget(canvasContainer_);
    buildLineBar_->setObjectName(QStringLiteral("BuildLineBar"));
    buildLineBar_->setStyleSheet(QStringLiteral(
        "QWidget#BuildLineBar { background: #FFFBEB; border-bottom: 1px solid #FDE68A; }"
        "QToolButton { border: 1px solid #D97706; border-radius: 5px; padding: 3px 10px; background: #FFFFFF; color: #92400E; }"
        "QToolButton:checked { background: #D97706; color: #FFFFFF; }"
        "QPushButton { background: #D97706; color: #FFFFFF; border: none; border-radius: 5px; padding: 4px 10px; font-weight: bold; }"
        "QPushButton:disabled { background: #E2E8F0; color: #64748B; }"));

    auto* row = new QHBoxLayout(buildLineBar_);
    row->setContentsMargins(10, 5, 10, 5);
    row->setSpacing(8);

    auto* modeGroup = new QButtonGroup(buildLineBar_);
    modeGroup->setExclusive(true);
    btnBuildAutoRoute_ = new QToolButton(buildLineBar_);
    btnBuildAutoRoute_->setText(QStringLiteral("起终点自动寻路"));
    btnBuildAutoRoute_->setCheckable(true);
    btnBuildAutoRoute_->setChecked(true);
    btnBuildStepByStep_ = new QToolButton(buildLineBar_);
    btnBuildStepByStep_->setText(QStringLiteral("逐站手选"));
    btnBuildStepByStep_->setCheckable(true);
    modeGroup->addButton(btnBuildAutoRoute_);
    modeGroup->addButton(btnBuildStepByStep_);

    connect(btnBuildAutoRoute_, &QToolButton::clicked, this,
            [this]() { scene_->setBuildLineMode(BuildLineMode::AutoRoute); });
    connect(btnBuildStepByStep_, &QToolButton::clicked, this,
            [this]() { scene_->setBuildLineMode(BuildLineMode::StepByStep); });

    chkBuildLineIncludeReverse_ = new QCheckBox(QStringLiteral("包含对向复线"), buildLineBar_);
    chkBuildLineIncludeReverse_->setChecked(true);
    connect(chkBuildLineIncludeReverse_, &QCheckBox::toggled, this,
            [this](bool on) { scene_->setBuildLineIncludeReverse(on); });

    btnBuildUndoSeg_ = new QPushButton(QStringLiteral("撤销上段"), buildLineBar_);
    btnBuildFinish_ = new QPushButton(QStringLiteral("完成建线"), buildLineBar_);
    btnBuildCancel_ = new QPushButton(QStringLiteral("取消"), buildLineBar_);
    connect(btnBuildUndoSeg_, &QPushButton::clicked, this,
            [this]() { scene_->undoLastBuildLineSegment(); });
    connect(btnBuildFinish_, &QPushButton::clicked, this,
            [this]() { scene_->finishBuildLineNow(); });
    connect(btnBuildCancel_, &QPushButton::clicked, this,
            [this]() { scene_->cancelBuildLine(); });

    lblBuildLineHint_ = new QLabel(buildLineBar_);
    lblBuildLineHint_->setStyleSheet(QStringLiteral("color: #78350F; font-size: 12px;"));

    row->addWidget(btnBuildAutoRoute_);
    row->addWidget(btnBuildStepByStep_);
    row->addWidget(chkBuildLineIncludeReverse_);
    row->addWidget(btnBuildUndoSeg_);
    row->addWidget(btnBuildFinish_);
    row->addWidget(btnBuildCancel_);
    row->addWidget(lblBuildLineHint_, 1);

    buildLineBar_->hide();
}

void MainWindow::refreshBuildLineBar() {
    if (!buildLineBar_ || !scene_) return;
    const bool visible = (scene_->toolMode() == EditorTool::BuildLine);
    buildLineBar_->setVisible(visible);
    if (visible) {
        QSignalBlocker b1(btnBuildAutoRoute_), b2(btnBuildStepByStep_),
            b3(chkBuildLineIncludeReverse_);
        btnBuildAutoRoute_->setChecked(scene_->buildLineMode() == BuildLineMode::AutoRoute);
        btnBuildStepByStep_->setChecked(scene_->buildLineMode() == BuildLineMode::StepByStep);
        chkBuildLineIncludeReverse_->setChecked(scene_->buildLineIncludeReverse());
        const auto cnt = scene_->buildingLineStationCount();
        btnBuildUndoSeg_->setEnabled(cnt >= 2);
        btnBuildFinish_->setEnabled(cnt >= 2);
        lblBuildLineHint_->setText(
            cnt == 0 ? QStringLiteral("请先点击起点站")
                     : QStringLiteral("已选 %1 站 · 点选下一途径站/终点站，双击或点击“完成建线”生成线路")
                           .arg(cnt));
    }
    if (propertyDrawer_ && propertyDrawer_->isVisible()) {
        positionFloatingPropertyDrawer();
    }
}

void MainWindow::setupExtendLineBar() {
    extendLineBar_ = new QWidget(canvasContainer_);
    extendLineBar_->setObjectName(QStringLiteral("ExtendLineBar"));
    extendLineBar_->setStyleSheet(QStringLiteral(
        "QWidget#ExtendLineBar { background: #ECFDF5; border-bottom: 1px solid #A7F3D0; }"
        "QToolButton { border: 1px solid #0F766E; border-radius: 5px; padding: 3px 9px; background: #FFFFFF; color: #115E59; }"
        "QToolButton:checked { background: #0F766E; color: #FFFFFF; font-weight: 600; }"
        "QPushButton { background: #0F766E; color: #FFFFFF; border: none; border-radius: 5px; padding: 4px 10px; font-weight: bold; }"
        "QPushButton:hover { background: #0D9488; }"
        "QPushButton#ExtendDoneBtn { background: #475569; }"
        "QPushButton#ExtendDoneBtn:hover { background: #334155; }"));

    auto* row = new QHBoxLayout(extendLineBar_);
    row->setContentsMargins(10, 5, 10, 5);
    row->setSpacing(8);

    lblExtendLineTitle_ = new QLabel(QStringLiteral("延长线路"), extendLineBar_);
    lblExtendLineTitle_->setStyleSheet(QStringLiteral("color: #065F46; font-weight: 600;"));

    auto* endGroup = new QButtonGroup(extendLineBar_);
    endGroup->setExclusive(true);
    btnExtendAuto_ = new QToolButton(extendLineBar_);
    btnExtendAuto_->setText(QStringLiteral("自动匹配端点"));
    btnExtendAuto_->setCheckable(true);
    btnExtendAuto_->setChecked(true);
    btnExtendHead_ = new QToolButton(extendLineBar_);
    btnExtendHead_->setText(QStringLiteral("从首端延长"));
    btnExtendHead_->setCheckable(true);
    btnExtendTail_ = new QToolButton(extendLineBar_);
    btnExtendTail_->setText(QStringLiteral("从末端延长"));
    btnExtendTail_->setCheckable(true);
    endGroup->addButton(btnExtendAuto_);
    endGroup->addButton(btnExtendHead_);
    endGroup->addButton(btnExtendTail_);

    connect(btnExtendAuto_, &QToolButton::clicked, this,
            [this]() { if (scene_) scene_->setExtendLineEnd(LineExtendEnd::Auto); });
    connect(btnExtendHead_, &QToolButton::clicked, this,
            [this]() { if (scene_) scene_->setExtendLineEnd(LineExtendEnd::Head); });
    connect(btnExtendTail_, &QToolButton::clicked, this,
            [this]() { if (scene_) scene_->setExtendLineEnd(LineExtendEnd::Tail); });

    btnExtendSearch_ = new QPushButton(QStringLiteral("搜索选站延长…"), extendLineBar_);
    connect(btnExtendSearch_, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || !scene_ || !scene_->extendingLineId()) return;
        StationPickerDialog dlg(bridge_->document().railwayNetwork,
                                QStringLiteral("选择延长目标站"), {}, this, true);
        if (dlg.exec() == QDialog::Accepted && dlg.selectedStationId()) {
            QString err;
            if (!scene_->extendLineToStation(*scene_->extendingLineId(),
                                              *dlg.selectedStationId(),
                                              scene_->extendLineEnd(), &err) &&
                !err.isEmpty()) {
                QMessageBox::warning(this, QStringLiteral("无法延长线路"), err);
            }
        }
    });

    btnExtendDone_ = new QPushButton(QStringLiteral("完成退出"), extendLineBar_);
    btnExtendDone_->setObjectName(QStringLiteral("ExtendDoneBtn"));
    connect(btnExtendDone_, &QPushButton::clicked, this,
            [this]() { if (scene_) scene_->stopExtendLine(); });

    lblExtendLineHint_ = new QLabel(extendLineBar_);
    lblExtendLineHint_->setStyleSheet(QStringLiteral("color: #047857; font-size: 12px;"));

    row->addWidget(lblExtendLineTitle_);
    row->addWidget(btnExtendAuto_);
    row->addWidget(btnExtendHead_);
    row->addWidget(btnExtendTail_);
    row->addWidget(btnExtendSearch_);
    row->addWidget(btnExtendDone_);
    row->addWidget(lblExtendLineHint_, 1);

    extendLineBar_->hide();
}

void MainWindow::refreshExtendLineBar() {
    if (!extendLineBar_ || !scene_ || !bridge_) return;
    const bool visible =
        (scene_->toolMode() == EditorTool::ExtendLine) && scene_->extendingLineId().has_value();
    extendLineBar_->setVisible(visible);
    if (visible) {
        const core::Line* line =
            bridge_->document().railwayNetwork.getLine(*scene_->extendingLineId());
        if (!line || line->stationIds.empty()) {
            scene_->stopExtendLine();
            return;
        }
        const auto& net = bridge_->document().railwayNetwork;
        const auto* stHead = net.getStation(line->stationIds.front());
        const auto* stTail = net.getStation(line->stationIds.back());
        const QString headName =
            stHead ? QtSessionBridge::toQString(stHead->name)
                   : QtSessionBridge::toQString(line->stationIds.front());
        const QString tailName =
            stTail ? QtSessionBridge::toQString(stTail->name)
                   : QtSessionBridge::toQString(line->stationIds.back());
        lblExtendLineTitle_->setText(
            QStringLiteral("延长：%1 (%2 站)").arg(QtSessionBridge::toQString(line->name))
                .arg(line->stationIds.size()));
        lblExtendLineHint_->setText(
            QStringLiteral("首端「%1」 · 末端「%2」 · 点击画布车站或搜索目标站自动寻路并入")
                .arg(headName, tailName));

        QSignalBlocker b1(btnExtendAuto_), b2(btnExtendHead_), b3(btnExtendTail_);
        btnExtendAuto_->setChecked(scene_->extendLineEnd() == LineExtendEnd::Auto);
        btnExtendHead_->setChecked(scene_->extendLineEnd() == LineExtendEnd::Head);
        btnExtendTail_->setChecked(scene_->extendLineEnd() == LineExtendEnd::Tail);
    }
    if (propertyDrawer_ && propertyDrawer_->isVisible()) {
        positionFloatingPropertyDrawer();
    }
}

void MainWindow::positionFloatingPropertyDrawer() {
    if (!canvasContainer_) return;
    const int margin = 14;
    int topBarH = 0;
    if (quickSectionBar_ && quickSectionBar_->isVisible()) topBarH += quickSectionBar_->height();
    if (buildLineBar_ && buildLineBar_->isVisible()) topBarH += buildLineBar_->height();
    if (extendLineBar_ && extendLineBar_->isVisible()) topBarH += extendLineBar_->height();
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

void MainWindow::syncLeftRailToolSlot(EditorTool tool) {
    auto setSlotChecked = [](QToolButton* btn, bool on) {
        if (btn) {
            QSignalBlocker b(btn);
            btn->setChecked(on);
        }
    };
    const bool isPanGrp = (tool == EditorTool::Pan);
    const bool isSelectGrp =
        (tool == EditorTool::Select || tool == EditorTool::SlideAlongSection);
    const bool isStationGrp =
        (tool == EditorTool::AddStation || tool == EditorTool::AddSignalBox ||
         tool == EditorTool::SplitSection);
    const bool isSectionGrp =
        (tool == EditorTool::QuickSection || tool == EditorTool::AddSection);
    const bool isLineGrp = (tool == EditorTool::BuildLine || tool == EditorTool::ExtendLine ||
                            tool == EditorTool::PickRoute);

    setSlotChecked(btnSlotPan_, isPanGrp);
    setSlotChecked(btnSlotSelect_, isSelectGrp);
    setSlotChecked(btnSlotStation_, isStationGrp);
    setSlotChecked(btnSlotSection_, isSectionGrp);
    setSlotChecked(btnSlotLine_, isLineGrp);

    const QColor normalCol("#475569");
    const QColor activeCol("#E60033");
    if (btnSlotPan_) {
        btnSlotPan_->setIcon(IconFactory::make(IconId::Pan, normalCol, activeCol));
    }
    if (btnSlotSelect_) {
        IconId ic = IconId::Select;
        QString tip = QStringLiteral("选择 (Esc) — 单击/框选元素并智能吸附移动；点击右下角展开沿区间滑动");
        if (tool == EditorTool::SlideAlongSection) {
            ic = IconId::SlideAlongSection;
            tip = QStringLiteral("沿区间滑动 (M) — 锁定车站沿相连区间延长线移动");
        }
        btnSlotSelect_->setIcon(IconFactory::make(ic, normalCol, activeCol));
        btnSlotSelect_->setToolTip(tip);
    }
    if (btnSlotStation_) {
        IconId ic = IconId::AddStation;
        if (tool == EditorTool::AddSignalBox) ic = IconId::AddSignalBox;
        else if (tool == EditorTool::SplitSection) ic = IconId::SplitSection;
        btnSlotStation_->setIcon(IconFactory::make(ic, normalCol, activeCol));
    }
    if (btnSlotSection_) {
        IconId ic = IconId::QuickSection;
        if (tool == EditorTool::AddSection) ic = IconId::AddSection;
        btnSlotSection_->setIcon(IconFactory::make(ic, normalCol, activeCol));
    }
    if (btnSlotLine_) {
        IconId ic = IconId::BuildLine;
        if (tool == EditorTool::PickRoute) ic = IconId::PickRoute;
        btnSlotLine_->setIcon(IconFactory::make(ic, normalCol, activeCol));
    }
}

void MainWindow::syncLeftRailDrawerButtons(std::optional<DrawerPage> activePage) {
    auto setBtn = [](QToolButton* btn, bool on) {
        if (btn) {
            QSignalBlocker b(btn);
            btn->setChecked(on);
        }
    };
    setBtn(btnOverviewStations_, activePage == DrawerPage::Stations);
    setBtn(btnOverviewSections_, activePage == DrawerPage::Sections);
    setBtn(btnOverviewLines_, activePage == DrawerPage::Lines);
    setBtn(btnOverviewValidation_, activePage == DrawerPage::Validation);
    const bool isMore = activePage.has_value() && *activePage != DrawerPage::Stations &&
                        *activePage != DrawerPage::Sections && *activePage != DrawerPage::Lines &&
                        *activePage != DrawerPage::Validation;
    setBtn(btnOverviewMore_, isMore);
}

void MainWindow::updateFormattingActionsState() {
    const std::size_t stCount = scene_ ? scene_->selectedStationIds().size() : 0;
    const bool multiSt = (stCount >= 2);
    const bool singleSt = (stCount == 1);
    const bool anySt = (stCount >= 1);

    for (QAction* a : {actAlignL_, actAlignCH_, actAlignR_, actAlignT_, actAlignCV_, actAlignB_,
                       actDistH_, actDistV_, actStraighten_, actStraightenEq_, actOcti_}) {
        if (a) a->setEnabled(multiSt);
    }
    if (actSnapToNeighborsLine_) actSnapToNeighborsLine_->setEnabled(singleSt);
    for (QAction* a : {actSnapNow_, actLockStations_, actUnlockStations_}) {
        if (a) a->setEnabled(anySt);
    }
    if (btnFmtAlign_) btnFmtAlign_->setEnabled(multiSt);
    if (btnFmtDistribute_) btnFmtDistribute_->setEnabled(multiSt);
    if (btnFmtTidy_) btnFmtTidy_->setEnabled(true);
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
}

void MainWindow::closeSecondaryDrawer() {
    secondaryDrawer_->hide();
    syncLeftRailDrawerButtons(std::nullopt);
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
    actImportNimbyStations_ = fileMenu->addAction(
        QStringLiteral("导入NimbyRails存档..."), this,
        &MainWindow::onImportNimbyStations);
    actBindNimbySave_ = fileMenu->addAction(
        QStringLiteral("绑定并监听 NIMBY 存档..."), this,
        &MainWindow::onBindNimbySave);
    actCheckNimbySync_ = fileMenu->addAction(
        QStringLiteral("检查 NIMBY 存档差异并同步..."), this,
        &MainWindow::onCheckNimbySyncDiff);
    actExportNimbySave_ = fileMenu->addAction(
        QStringLiteral("导出时刻表至 NIMBY 存档副本..."), this,
        &MainWindow::onExportNimbySave);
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

    // 工作台切换动作（由顶部双胶囊切换栏与全局快捷键驱动，不再占用顶栏菜单栏位）
    modeGroup_ = new QActionGroup(this);
    actModeNetwork_ = new QAction(
        IconFactory::make(IconId::WorkspaceNetwork), QStringLiteral("线路图工作台"), this);
    actModeNetwork_->setShortcut(QKeySequence(QStringLiteral("Ctrl+1")));
    actModeNetwork_->setCheckable(true);
    actModeNetwork_->setChecked(true);
    connect(actModeNetwork_, &QAction::triggered, this,
            [this]() { setWorkspaceMode(WorkspaceMode::Network); });
    modeGroup_->addAction(actModeNetwork_);
    addAction(actModeNetwork_);

    actModeScheduling_ = new QAction(
        IconFactory::make(IconId::WorkspaceScheduling), QStringLiteral("列车排图工作台"), this);
    actModeScheduling_->setShortcut(QKeySequence(QStringLiteral("Ctrl+2")));
    actModeScheduling_->setCheckable(true);
    connect(actModeScheduling_, &QAction::triggered, this,
            [this]() { setWorkspaceMode(WorkspaceMode::Scheduling); });
    modeGroup_->addAction(actModeScheduling_);
    addAction(actModeScheduling_);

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

    actAlignL_ = makeFmtAct(IconId::AlignLeft, QStringLiteral("左对齐选中车站"), [this]() {
        return app::LayoutFormatter::buildAlignStationsCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
            app::AlignMode::Left, scene_->keyStationId());
    });
    actAlignCH_ =
        makeFmtAct(IconId::AlignCenterH, QStringLiteral("水平对齐选中车站 (基准站/众数零漂移)"), [this]() {
            return app::LayoutFormatter::buildAlignStationsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
                app::AlignMode::CenterHorizontal, scene_->keyStationId());
        });
    actAlignR_ = makeFmtAct(IconId::AlignRight, QStringLiteral("右对齐选中车站"), [this]() {
        return app::LayoutFormatter::buildAlignStationsCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
            app::AlignMode::Right, scene_->keyStationId());
    });
    actAlignT_ = makeFmtAct(IconId::AlignTop, QStringLiteral("顶对齐选中车站"), [this]() {
        return app::LayoutFormatter::buildAlignStationsCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
            app::AlignMode::Top, scene_->keyStationId());
    });
    actAlignCV_ =
        makeFmtAct(IconId::AlignCenterV, QStringLiteral("垂直对齐选中车站 (基准站/众数零漂移)"), [this]() {
            return app::LayoutFormatter::buildAlignStationsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
                app::AlignMode::CenterVertical, scene_->keyStationId());
        });
    actAlignB_ =
        makeFmtAct(IconId::AlignBottom, QStringLiteral("底对齐选中车站"), [this]() {
            return app::LayoutFormatter::buildAlignStationsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
                app::AlignMode::Bottom, scene_->keyStationId());
        });
    fmtMenu->addSeparator();
    actDistH_ = makeFmtAct(IconId::DistributeH, QStringLiteral("水平等距分布"), [this]() {
        return app::LayoutFormatter::buildDistributeStationsCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
            app::DistributeAxis::Horizontal);
    });
    actDistV_ = makeFmtAct(IconId::DistributeV, QStringLiteral("垂直等距分布"), [this]() {
        return app::LayoutFormatter::buildDistributeStationsCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
            app::DistributeAxis::Vertical);
    });
    actStraighten_ =
        makeFmtAct(IconId::Straighten, QStringLiteral("拉直选中车站 (首尾锚点投影)"), [this]() {
            return app::LayoutFormatter::buildStraightenStationsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(), false);
        });
    actStraightenEq_ =
        makeFmtAct(IconId::Straighten, QStringLiteral("拉直并等距排列选中车站"), [this]() {
            return app::LayoutFormatter::buildStraightenStationsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(), true);
        });
    actSnapToNeighborsLine_ =
        makeFmtAct(IconId::SlideAlongSection, QStringLiteral("单站归位至前后站连线"), [this]() {
            const auto sel = scene_->selectedStationIds();
            if (sel.size() != 1) return std::unique_ptr<app::EditorCommand>{};
            return app::LayoutFormatter::buildSnapStationToNeighborsLineCommand(
                bridge_->document(), bridge_->activeLayoutId(), sel.front());
        });
    shortcutActions_.insert(QStringLiteral("format.snapToNeighborsLine"),
                            actSnapToNeighborsLine_);
    actOcti_ =
        makeFmtAct(IconId::Octilinear45, QStringLiteral("八向 (45°/90°) 规整排版"), [this]() {
            return app::LayoutFormatter::buildOctilinearSnapCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds());
        });
    actSnapNow_ =
        makeFmtAct(IconId::SnapGrid, QStringLiteral("将选中车站吸附到网格"), [this]() {
            const double gs = bridge_->activeLayout()
                                  ? bridge_->activeLayout()->layoutConfig.gridSize
                                  : 40.0;
            return app::LayoutFormatter::buildSnapToGridCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(), gs);
        });
    fmtMenu->addSeparator();
    actLockStations_ = makeFmtAct(IconId::Select, QStringLiteral("锁定选中车站坐标"), [this]() {
        return app::LayoutFormatter::buildSetStationsLockedCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(), true);
    });
    actUnlockStations_ = makeFmtAct(IconId::Select, QStringLiteral("解锁选中车站坐标"), [this]() {
        return app::LayoutFormatter::buildSetStationsLockedCommand(
            bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(), false);
    });
    actSmartSnapDrag_ = fmtMenu->addAction(QStringLiteral("智能吸附移动 (关闭则为自由拖动)"));
    actSmartSnapDrag_->setCheckable(true);
    actSmartSnapDrag_->setChecked(AppSettings::instance().defaultSmartSnapDrag());
    connect(actSmartSnapDrag_, &QAction::toggled, this, [this](bool on) {
        if (scene_) scene_->setSmartSnapDragEnabled(on);
        AppSettings::instance().setDefaultSmartSnapDrag(on);
    });
    fmtMenu->addSeparator();
    actAutoOffset_ =
        makeFmtAct(IconId::ParallelOffset, QStringLiteral("平行复线自动对称偏移"), [this]() {
            return app::LayoutFormatter::buildAutoOffsetParallelSectionsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedSectionIds(), 8.0);
        });
    actResetCurves_ =
        makeFmtAct(IconId::ResetStraight, QStringLiteral("重置选中区间为直线"), [this]() {
            return app::LayoutFormatter::buildResetCurvesCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedSectionIds());
        });
    actAutoLabels_ =
        makeFmtAct(IconId::AutoLayoutLabels, QStringLiteral("站名自动防重叠排版"), [this]() {
            std::unordered_map<core::StationID, std::pair<double, double>> exactSizes;
            if (bridge_ && scene_) {
                for (const auto& [sid, _] : bridge_->document().railwayNetwork.stations()) {
                    if (auto* stItem = scene_->findStationItem(sid);
                        stItem && stItem->labelItem()) {
                        const QRectF br = stItem->labelItem()->textRect();
                        exactSizes[sid] = {br.width(), br.height()};
                    }
                }
            }
            return app::LayoutFormatter::buildAutoLayoutLabelsCommand(
                bridge_->document(), bridge_->activeLayoutId(), scene_->selectedStationIds(),
                exactSizes);
        });

    viewMenu_ = new StayOpenMenu(QStringLiteral("视图(&V)"), menuBar());
    menuBar()->addMenu(viewMenu_);
    QAction* actZoomIn = viewMenu_->addAction(
        IconFactory::make(IconId::ZoomIn), QStringLiteral("放大"), QKeySequence::ZoomIn, view_,
        [this]() { view_->zoomBy(1.2); });
    QAction* actZoomOut = viewMenu_->addAction(
        IconFactory::make(IconId::ZoomOut), QStringLiteral("缩小"), QKeySequence::ZoomOut, view_,
        [this]() { view_->zoomBy(1.0 / 1.2); });
    QAction* actResetZoom = viewMenu_->addAction(
        QStringLiteral("实际大小 (100%)"), this, [this]() { view_->resetZoom100(); });
    QAction* actZoomFit = viewMenu_->addAction(
        IconFactory::make(IconId::ZoomFit), QStringLiteral("适应全部内容"), this,
        [this]() { view_->fitToContent(); });
    viewMenu_->addAction(QStringLiteral("缩放到选区"), this, [this]() { view_->zoomToSelection(); });
    shortcutActions_.insert(QStringLiteral("view.zoomIn"), actZoomIn);
    shortcutActions_.insert(QStringLiteral("view.zoomOut"), actZoomOut);
    shortcutActions_.insert(QStringLiteral("view.resetZoom"), actResetZoom);
    shortcutActions_.insert(QStringLiteral("view.fitContent"), actZoomFit);
    viewMenu_->addSeparator();

    auto updateRenderOpts = [this](const std::function<void(RenderOptions&)>& mutator) {
        if (!scene_) return;
        RenderOptions opts = scene_->renderOptions();
        mutator(opts);
        scene_->setRenderOptions(opts);
        if (secondaryDrawer_) {
            secondaryDrawer_->syncRenderOptionsToUi();
        }
        if (minimap_) {
            minimap_->invalidateCache();
        }
    };

    actShowStationNames_ = viewMenu_->addAction(QStringLiteral("显示站名"));
    actShowStationNames_->setCheckable(true);
    actShowStationNames_->setChecked(true);
    actShowStationNames_->setProperty("stayOpen", true);
    connect(actShowStationNames_, &QAction::toggled, this, [updateRenderOpts](bool on) {
        updateRenderOpts([on](RenderOptions& opts) { opts.showStationNames = on; });
    });

    actShowLabelLeaderLines_ = viewMenu_->addAction(QStringLiteral("显示偏移站名引导线"));
    actShowLabelLeaderLines_->setCheckable(true);
    actShowLabelLeaderLines_->setChecked(true);
    actShowLabelLeaderLines_->setProperty("stayOpen", true);
    connect(actShowLabelLeaderLines_, &QAction::toggled, this, [updateRenderOpts](bool on) {
        updateRenderOpts([on](RenderOptions& opts) { opts.showLabelLeaderLines = on; });
    });

    actShowLineNames_ = viewMenu_->addAction(QStringLiteral("显示线路名称"));
    actShowLineNames_->setCheckable(true);
    actShowLineNames_->setChecked(true);
    actShowLineNames_->setProperty("stayOpen", true);
    connect(actShowLineNames_, &QAction::toggled, this, [updateRenderOpts](bool on) {
        updateRenderOpts([on](RenderOptions& opts) { opts.showLineNames = on; });
    });

    actShowSignalBoxes_ = viewMenu_->addAction(QStringLiteral("显示信号场"));
    actShowSignalBoxes_->setCheckable(true);
    actShowSignalBoxes_->setChecked(true);
    actShowSignalBoxes_->setProperty("stayOpen", true);
    connect(actShowSignalBoxes_, &QAction::toggled, this, [updateRenderOpts](bool on) {
        updateRenderOpts([on](RenderOptions& opts) { opts.showSignalBoxes = on; });
    });

    actShowSignalBoxNames_ = viewMenu_->addAction(QStringLiteral("显示信号场名"));
    actShowSignalBoxNames_->setCheckable(true);
    actShowSignalBoxNames_->setChecked(true);
    actShowSignalBoxNames_->setProperty("stayOpen", true);
    connect(actShowSignalBoxNames_, &QAction::toggled, this, [updateRenderOpts](bool on) {
        updateRenderOpts([on](RenderOptions& opts) { opts.showSignalBoxNames = on; });
    });

    actAbbreviateSignalBoxNames_ =
        viewMenu_->addAction(QStringLiteral("省略信号场名称 (仅显示 [信])"));
    actAbbreviateSignalBoxNames_->setCheckable(true);
    actAbbreviateSignalBoxNames_->setChecked(false);
    actAbbreviateSignalBoxNames_->setProperty("stayOpen", true);
    connect(actAbbreviateSignalBoxNames_, &QAction::toggled, this, [updateRenderOpts](bool on) {
        updateRenderOpts([on](RenderOptions& opts) { opts.abbreviateSignalBoxNames = on; });
    });

    viewMenu_->addSeparator();
    lineFilterMenu_ = new StayOpenMenu(QStringLiteral("线路显示筛选"), viewMenu_);
    viewMenu_->addMenu(lineFilterMenu_);
    connect(lineFilterMenu_, &QMenu::aboutToShow, this, &MainWindow::rebuildLineFilterMenu);

    coloringMenu_ = new StayOpenMenu(QStringLiteral("着色模式"), viewMenu_);
    viewMenu_->addMenu(coloringMenu_);
    coloringGroup_ = new QActionGroup(coloringMenu_);
    coloringGroup_->setExclusive(true);
    auto addColorMode = [&](const QString& label, RenderOptions::ColoringMode mode) {
        QAction* act = coloringMenu_->addAction(label);
        act->setCheckable(true);
        act->setProperty("stayOpen", true);
        coloringGroup_->addAction(act);
        connect(act, &QAction::triggered, this, [updateRenderOpts, mode]() {
            updateRenderOpts([mode](RenderOptions& opts) { opts.coloringMode = mode; });
        });
        return act;
    };
    actColorByLine_ = addColorMode(QStringLiteral("按线路着色"), RenderOptions::ColoringMode::ByLine);
    actColorByNet_ =
        addColorMode(QStringLiteral("按区间网着色"), RenderOptions::ColoringMode::BySectionNet);
    actColorUniform_ =
        addColorMode(QStringLiteral("统一颜色"), RenderOptions::ColoringMode::Uniform);
    actColorByLine_->setChecked(true);

    viewMenu_->addSeparator();
    actAdaptiveLod_ =
        viewMenu_->addAction(QStringLiteral("自适应缩放显示 (关闭为真实比例预览)"));
    actAdaptiveLod_->setCheckable(true);
    actAdaptiveLod_->setChecked(true);
    actAdaptiveLod_->setProperty("stayOpen", true);
    connect(actAdaptiveLod_, &QAction::toggled, this, [updateRenderOpts](bool on) {
        updateRenderOpts([on](RenderOptions& opts) { opts.adaptiveLod = on; });
    });

    actScaleStationByLevel_ = viewMenu_->addAction(QStringLiteral("按等级缩放车站大小"));
    actScaleStationByLevel_->setCheckable(true);
    actScaleStationByLevel_->setChecked(true);
    actScaleStationByLevel_->setProperty("stayOpen", true);
    connect(actScaleStationByLevel_, &QAction::toggled, this, [updateRenderOpts](bool on) {
        updateRenderOpts([on](RenderOptions& opts) { opts.scaleStationByLevel = on; });
    });

    actShowGrid_ = viewMenu_->addAction(QStringLiteral("显示参考网格"));
    actShowGrid_->setCheckable(true);
    actShowGrid_->setChecked(true);
    actShowGrid_->setProperty("stayOpen", true);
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

    actSnapGrid_ = viewMenu_->addAction(QStringLiteral("拖动时吸附网格"));
    actSnapGrid_->setCheckable(true);
    actSnapGrid_->setChecked(false);
    actSnapGrid_->setProperty("stayOpen", true);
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

    // 独立一级菜单入口：点击直接弹出设置对话框（快捷键 Ctrl+,）
    actSettings_ = new QAction(QStringLiteral("设置(&S)"), this);
    actSettings_->setShortcut(QKeySequence(QStringLiteral("Ctrl+,")));
    actSettings_->setToolTip(QStringLiteral("打开偏好设置与快捷键 (Ctrl+,)"));
    connect(actSettings_, &QAction::triggered, this, &MainWindow::onOpenSettings);
    menuBar()->addAction(actSettings_);
    shortcutActions_.insert(QStringLiteral("edit.settings"), actSettings_);

    // ========================================================================
    // 2. 左侧工具栏重构：顶底强分区 + 折叠子工具组 + 2 字微标签 + 沉底总览独立槽
    // ========================================================================
    auto* leftLayout = new QVBoxLayout(leftRail_);
    leftLayout->setContentsMargins(4, 8, 4, 8);
    leftLayout->setSpacing(6);
    leftLayout->setAlignment(Qt::AlignHCenter);

    toolGroup_ = new QActionGroup(this);
    auto makeTool = [this](IconId iconId, const QString& text, const QString& tip,
                           EditorTool tool) {
        QAction* act = new QAction(IconFactory::make(iconId), text, this);
        act->setToolTip(tip);
        act->setCheckable(true);
        toolGroup_->addAction(act);
        addAction(act);
        connect(act, &QAction::triggered, this, [this, tool]() {
            if (tool == EditorTool::Select && scene_->toolMode() == EditorTool::Select &&
                secondaryDrawer_ && secondaryDrawer_->isVisible()) {
                closeSecondaryDrawer();
            } else {
                scene_->setToolMode(tool);
            }
        });
        return act;
    };

    actSelect_ = makeTool(IconId::Select, QStringLiteral("选择工具"),
                          QStringLiteral("选择 (Esc) — 单击/框选元素并智能吸附移动"),
                          EditorTool::Select);
    actSlideAlongSection_ =
        makeTool(IconId::SlideAlongSection, QStringLiteral("沿区间滑动"),
                 QStringLiteral("沿区间滑动 (M) — 锁定车站沿连接区间延长线移动"),
                 EditorTool::SlideAlongSection);
    actPan_ = makeTool(IconId::Pan, QStringLiteral("移动画布"),
                       QStringLiteral("移动画布 (H / 空格 / 中键 / WASD) — 左键拖拽平移画布"), EditorTool::Pan);
    actAddStation_ = makeTool(IconId::AddStation, QStringLiteral("添加车站"),
                              QStringLiteral("添加车站 — 在画布单击放置新普通/枢纽车站"),
                              EditorTool::AddStation);
    actAddSignalBox_ =
        makeTool(IconId::AddSignalBox, QStringLiteral("添加信号场"),
                 QStringLiteral("添加信号场 — 在画布单击放置咽喉/线路所信号场"),
                 EditorTool::AddSignalBox);
    actSplitSection_ =
        makeTool(IconId::SplitSection, QStringLiteral("在线插站拆分"),
                 QStringLiteral("在线插站拆分 — 点击既有区间插入车站并自动拆分"),
                 EditorTool::SplitSection);
    actQuickSection_ =
        makeTool(IconId::QuickSection, QStringLiteral("快速区间"),
                 QStringLiteral("快速区间 — 点选起终点一键新建/修改，或拖框批量修改"),
                 EditorTool::QuickSection);
    actAddSection_ = makeTool(IconId::AddSection, QStringLiteral("添加区间"),
                              QStringLiteral("添加区间 — 依次点击起点站与终点站建立物理区间"),
                              EditorTool::AddSection);
    actBuildLine_ =
        makeTool(IconId::BuildLine, QStringLiteral("构建逻辑线路"),
                 QStringLiteral("构建逻辑线路 — 选定起终点自动寻路或逐站串联生成线路"),
                 EditorTool::BuildLine);
    actPickRoute_ =
        makeTool(IconId::PickRoute, QStringLiteral("画布选点构路"),
                 QStringLiteral("画布选点构路 — 在画布点选途经站快速规划列车路径"),
                 EditorTool::PickRoute);
    actSelect_->setChecked(true);

    shortcutActions_.insert(QStringLiteral("tool.select"), actSelect_);
    shortcutActions_.insert(QStringLiteral("tool.slideAlongSection"), actSlideAlongSection_);
    shortcutActions_.insert(QStringLiteral("tool.pan"), actPan_);
    shortcutActions_.insert(QStringLiteral("tool.addStation"), actAddStation_);
    shortcutActions_.insert(QStringLiteral("tool.addSignalBox"), actAddSignalBox_);
    shortcutActions_.insert(QStringLiteral("tool.addSection"), actAddSection_);
    shortcutActions_.insert(QStringLiteral("tool.quickSection"), actQuickSection_);
    shortcutActions_.insert(QStringLiteral("tool.buildLine"), actBuildLine_);
    shortcutActions_.insert(QStringLiteral("tool.splitSection"), actSplitSection_);
    shortcutActions_.insert(QStringLiteral("tool.pickRoute"), actPickRoute_);

    actCurve_ = new QAction(IconFactory::make(IconId::CurveCycle),
                            QStringLiteral("切换区间曲线控制点 (0/1/2)"), this);
    actCurve_->setToolTip(QStringLiteral("切换区间曲线控制点 — 为选中区间增减贝塞尔弧度控制点"));
    addAction(actCurve_);
    connect(actCurve_, &QAction::triggered, this, [this]() {
        const auto secs = scene_->selectedSectionIds();
        if (secs.size() == 1) {
            scene_->addOrCycleControlPoints(secs.front());
        } else {
            statusBar()->showMessage(QStringLiteral("请先选中 1 条区间以切换曲线控制点"), 3000);
        }
    });

    const QColor railNormal("#475569");
    const QColor railActive("#E60033");

    auto* slotPanBtn = new RailSlotButton(false, false, leftRail_);
    slotPanBtn->setText(QStringLiteral("移动"));
    slotPanBtn->setIcon(IconFactory::make(IconId::Pan, railNormal, railActive));
    slotPanBtn->setToolTip(QStringLiteral("移动画布 (H / 空格 / 中键 / WASD) — 左键拖拽平移画布"));
    connect(slotPanBtn, &QToolButton::clicked, this, [this]() {
        actPan_->trigger();
        if (view_) view_->setFocus();
    });
    btnSlotPan_ = slotPanBtn;
    leftLayout->addWidget(btnSlotPan_, 0, Qt::AlignHCenter);

    auto* drawMenuSelect = new QMenu(leftRail_);
    drawMenuSelect->addAction(actSelect_);
    drawMenuSelect->addAction(actSlideAlongSection_);

    auto* slotSelectBtn = new RailSlotButton(true, true, leftRail_);
    slotSelectBtn->setText(QStringLiteral("选择"));
    slotSelectBtn->setIcon(IconFactory::make(IconId::Select, railNormal, railActive));
    slotSelectBtn->setMenu(drawMenuSelect);
    slotSelectBtn->setOnPrimaryClick([this]() {
        actSelect_->trigger();
        if (view_) view_->setFocus();
    });
    btnSlotSelect_ = slotSelectBtn;
    leftLayout->addWidget(btnSlotSelect_, 0, Qt::AlignHCenter);

    auto makeGroupSlot = [this, &leftLayout, &railNormal, &railActive](
                             IconId ic, const QString& label, const QString& tip,
                             const std::vector<QAction*>& acts) {
        auto* m = new QMenu(leftRail_);
        for (QAction* a : acts) {
            if (a) m->addAction(a);
        }
        auto* btn = new RailSlotButton(true, false, leftRail_);
        btn->setText(label);
        btn->setIcon(IconFactory::make(ic, railNormal, railActive));
        btn->setToolTip(tip);
        btn->setPopupMode(QToolButton::InstantPopup);
        btn->setMenu(m);
        leftLayout->addWidget(btn, 0, Qt::AlignHCenter);
        return btn;
    };

    btnSlotStation_ = makeGroupSlot(
        IconId::AddStation, QStringLiteral("车站"),
        QStringLiteral("车站创建工具 — 点击展开：添加车站、添加信号场、在线插站拆分"),
        {actAddStation_, actAddSignalBox_, actSplitSection_});
    btnSlotSection_ = makeGroupSlot(
        IconId::QuickSection, QStringLiteral("区间"),
        QStringLiteral("区间编辑工具 — 点击展开：快速区间、添加区间、切换曲线控制点"),
        {actQuickSection_, actAddSection_, actCurve_});
    btnSlotLine_ = makeGroupSlot(
        IconId::BuildLine, QStringLiteral("线路"),
        QStringLiteral("线路与构路工具 — 点击展开：构建逻辑线路、画布选点构路"),
        {actBuildLine_, actPickRoute_});
    syncLeftRailToolSlot(scene_ ? scene_->toolMode() : EditorTool::Select);

    // 顶部绘图工具与底部数据总览区之间的弹性留白
    leftLayout->addStretch(1);

    // 底部：沉底总览管理独立浅灰圆角容器槽
    auto* overviewWell = new QFrame(leftRail_);
    overviewWell->setObjectName(QStringLiteral("LeftRailOverviewWell"));
    auto* wellLayout = new QVBoxLayout(overviewWell);
    wellLayout->setContentsMargins(3, 6, 3, 6);
    wellLayout->setSpacing(3);

    auto* lblWellHdr = new QLabel(QStringLiteral("总览"), overviewWell);
    lblWellHdr->setAlignment(Qt::AlignCenter);
    lblWellHdr->setStyleSheet(QStringLiteral("color: #94A3B8; font-size: 10px; font-weight: 600;"));
    wellLayout->addWidget(lblWellHdr);

    auto makeOverviewBtn = [this, overviewWell, wellLayout, &railNormal, &railActive](
                               IconId ic, const QString& label, const QString& tip,
                               DrawerPage page) {
        auto* btn = new RailSlotButton(false, false, overviewWell);
        btn->setFixedSize(50, 44);
        btn->setIconSize(QSize(16, 16));
        btn->setText(label);
        btn->setIcon(IconFactory::make(ic, railNormal, railActive));
        btn->setToolTip(tip);
        connect(btn, &QToolButton::clicked, this, [this, page]() { toggleDrawerPage(page); });
        wellLayout->addWidget(btn, 0, Qt::AlignHCenter);
        return btn;
    };

    btnOverviewStations_ = makeOverviewBtn(
        IconId::DrawerStations, QStringLiteral("车站"),
        QStringLiteral("车站总览抽屉 — 浏览车站列表并在右侧实时编辑属性"), DrawerPage::Stations);
    btnOverviewSections_ = makeOverviewBtn(
        IconId::DrawerSections, QStringLiteral("区间"),
        QStringLiteral("区间总览抽屉 — 浏览区间列表并在右侧实时编辑属性"), DrawerPage::Sections);
    btnOverviewLines_ = makeOverviewBtn(
        IconId::DrawerLines, QStringLiteral("线路"),
        QStringLiteral("线路总览抽屉 — 浏览逻辑线路、高亮重点与调整属性"), DrawerPage::Lines);
    btnOverviewValidation_ = makeOverviewBtn(
        IconId::DrawerValidation, QStringLiteral("校验"),
        QStringLiteral("工程校验抽屉 — 查看分级拓扑与规则检查结果"), DrawerPage::Validation);

    auto* moreMenu = new QMenu(overviewWell);
    auto addMorePage = [this, moreMenu](IconId ic, const QString& text, DrawerPage page) {
        moreMenu->addAction(IconFactory::make(ic), text, this,
                            [this, page]() { openSecondaryDrawer(page); });
    };
    addMorePage(IconId::DrawerSectionNets, QStringLiteral("SectionNet 集合"),
                DrawerPage::SectionNets);
    addMorePage(IconId::DrawerLayouts, QStringLiteral("多布局与视图显示"), DrawerPage::Layouts);
    addMorePage(IconId::DrawerHistory, QStringLiteral("撤销 / 重做历史"), DrawerPage::History);
    moreMenu->addSeparator();
    addMorePage(IconId::DrawerRoutes, QStringLiteral("列车路径管理"), DrawerPage::Routes);
    addMorePage(IconId::DrawerTrainTypes, QStringLiteral("列车种别管理"), DrawerPage::TrainTypes);
    addMorePage(IconId::DrawerTrains, QStringLiteral("列车与时刻表"), DrawerPage::Trains);
    addMorePage(IconId::DrawerStationTimetable, QStringLiteral("车站时刻表查询"),
                DrawerPage::StationTimetable);

    auto* moreBtn = new RailSlotButton(true, false, overviewWell);
    moreBtn->setFixedSize(50, 44);
    moreBtn->setIconSize(QSize(16, 16));
    moreBtn->setText(QStringLiteral("更多"));
    moreBtn->setIcon(IconFactory::make(IconId::DrawerLayouts, railNormal, railActive));
    moreBtn->setToolTip(QStringLiteral("更多管理抽屉 — 展开 SectionNet、多布局、历史与列车管理"));
    moreBtn->setPopupMode(QToolButton::InstantPopup);
    moreBtn->setMenu(moreMenu);
    btnOverviewMore_ = moreBtn;
    wellLayout->addWidget(btnOverviewMore_, 0, Qt::AlignHCenter);

    leftLayout->addWidget(overviewWell, 0, Qt::AlignHCenter);

    // ========================================================================
    // 3. 顶部工具栏：左半部分工作台切换与文件历史 | 右半部分归组格式化下拉（按选区置灰）
    // ========================================================================
    topBar_ = new QToolBar(QStringLiteral("快捷与排版工具栏"), this);
    topBar_->setObjectName(QStringLiteral("TopBar"));
    topBar_->setMovable(false);
    topBar_->setFloatable(false);
    topBar_->setIconSize(QSize(18, 18));
    topBar_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    addToolBar(Qt::TopToolBarArea, topBar_);
    QToolBar* topBar = topBar_;

    auto makeModeBtn = [topBar](QAction* act, const QString& tip) {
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
    networkOnlyTopActions_.push_back(topBar->addSeparator());

    auto makeTopDropdown = [this, topBar](IconId ic, const QString& label, const QString& tip,
                                          std::initializer_list<QAction*> items) {
        auto* btn = new QToolButton(topBar);
        btn->setIcon(IconFactory::make(ic));
        btn->setText(label);
        btn->setToolTip(tip);
        btn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        btn->setPopupMode(QToolButton::InstantPopup);
        btn->setCursor(Qt::PointingHandCursor);
        auto* m = new QMenu(btn);
        for (QAction* item : items) {
            if (item == nullptr) {
                m->addSeparator();
            } else {
                m->addAction(item);
            }
        }
        btn->setMenu(m);
        networkOnlyTopActions_.push_back(topBar->addWidget(btn));
        return btn;
    };

    btnFmtAlign_ = makeTopDropdown(
        IconId::AlignCenterH, QStringLiteral("对齐 ▾"),
        QStringLiteral("对齐选中车站 (至少选中 2 个车站)"),
        {actAlignL_, actAlignCH_, actAlignR_, nullptr, actAlignT_, actAlignCV_, actAlignB_});
    btnFmtDistribute_ = makeTopDropdown(
        IconId::DistributeH, QStringLiteral("分布 ▾"),
        QStringLiteral("等距分布选中车站 (至少选中 2 个车站)"),
        {actDistH_, actDistV_});
    btnFmtTidy_ = makeTopDropdown(
        IconId::Straighten, QStringLiteral("规整 ▾"),
        QStringLiteral("线路拉直、八向规整、单站归位与站名防重叠排版"),
        {actStraighten_, actStraightenEq_, actOcti_, actSnapToNeighborsLine_, actSnapNow_, nullptr,
         actLockStations_, actUnlockStations_, nullptr, actAutoOffset_, actResetCurves_,
         actAutoLabels_});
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
    setWindowTitle(QStringLiteral("NetDia - %1%2").arg(fileTitle, dirtyMark));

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
        this, QStringLiteral("打开 NetDia 工程"), QString(),
        QStringLiteral("NetDia 工程 (*.ndproj *.rwproj *.json);;所有文件 (*.*)"));
    if (path.isEmpty()) return;
    openProjectFile(path);
}

bool MainWindow::openProjectFile(const QString& filePath, bool promptForRecovery) {
    QString pathToLoad = filePath;
    const QString recoveryPath = QtSessionBridge::toQString(
        persistence::ProjectWriter::recoveryFilePath(QtSessionBridge::fromQString(filePath)));
    const QString legacyRecoveryPath = filePath + QStringLiteral(".rwrecovery");
    const QString activeRecoveryPath = QFileInfo::exists(recoveryPath)
                                           ? recoveryPath
                                           : (QFileInfo::exists(legacyRecoveryPath) ? legacyRecoveryPath
                                                                                     : QString());
    if (promptForRecovery && QGuiApplication::platformName() != QStringLiteral("offscreen") &&
        !activeRecoveryPath.isEmpty()) {
        const auto ans = QMessageBox::question(
            this, QStringLiteral("发现自动恢复快照"),
            QStringLiteral("检测到该工程存在未清理的自动恢复文件，是否恢复上次未保存的快照？"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (ans == QMessageBox::Yes) {
            pathToLoad = activeRecoveryPath;
        }
    }

    auto res = bridge_->loadFromFile(pathToLoad);
    if (!res.success) {
        QMessageBox::critical(this, QStringLiteral("打开失败"),
                              QtSessionBridge::toQString(res.errorMessage));
        return false;
    }
    if (!activeRecoveryPath.isEmpty() && pathToLoad == activeRecoveryPath) {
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
        this, QStringLiteral("另存为 NetDia 工程"), QStringLiteral("project.ndproj"),
        QStringLiteral("NetDia 工程 (*.ndproj);;兼容旧版工程 (*.rwproj);;JSON 文件 (*.json)"));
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

    const RenderOptions savedOpts = scene_->renderOptions();
    if (savedOpts.adaptiveLod) {
        RenderOptions wyOpts = savedOpts;
        wyOpts.adaptiveLod = false;
        scene_->setRenderOptions(wyOpts);
    }

    QPainter painter(&img);
    painter.setRenderHint(QPainter::Antialiasing, true);
    scene_->render(&painter, QRectF(0, 0, w, h), bounds);
    painter.end();

    if (savedOpts.adaptiveLod) {
        scene_->setRenderOptions(savedOpts);
    }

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
    const core::StationLevelConfig* lvlCfg =
        bridge_ ? &bridge_->document().railwayNetwork.stationLevelConfig() : nullptr;
    const core::ProjectEditorDefaults* projDefs =
        bridge_ ? &bridge_->document().editorDefaults : nullptr;
    SettingsDialog dlg(this, lvlCfg, projDefs);
    if (dlg.exec() == QDialog::Accepted && scene_) {
        scene_->updateProjectEditorDefaults(dlg.selectedBranchSectionType(),
                                            dlg.selectedDefaultNewStationLevel());
    }
}

void MainWindow::onImportNimbyStations() {
    if (!bridge_ || !scene_ || !view_) return;
    const bool wasEmpty = bridge_->document().railwayNetwork.stations().empty();
    const QPointF center = view_->viewport()
                               ? view_->mapToScene(view_->viewport()->rect().center())
                               : QPointF(0.0, 0.0);
    NimbySaveImportDialog dlg(bridge_, scene_->defaultNewStationLevel(), center, this,
                              AppSettings::instance().defaultDoubleTrackHandedness());
    if (dlg.exec() == QDialog::Accepted) {
        if (wasEmpty) {
            view_->fitToContent();
        }
        QStringList parts;
        if (dlg.importedStationCount() > 0) {
            parts << QStringLiteral("%1 座车站").arg(dlg.importedStationCount());
        }
        if (dlg.importedSignalBoxCount() > 0) {
            parts << QStringLiteral("%1 座分叉信号场").arg(dlg.importedSignalBoxCount());
        }
        if (dlg.importedSectionCount() > 0) {
            parts << QStringLiteral("%1 条区间").arg(dlg.importedSectionCount());
        }
        if (dlg.importedTrainTypeCount() > 0) {
            parts << QStringLiteral("%1 种列车种别").arg(dlg.importedTrainTypeCount());
        }
        if (dlg.importedTemplateTrainCount() > 0) {
            parts << QStringLiteral("%1 个运行模板").arg(dlg.importedTemplateTrainCount());
        }
        if (dlg.importedDispatchedTrainCount() > 0) {
            parts << QStringLiteral("%1 趟全天班次").arg(dlg.importedDispatchedTrainCount());
        }
        if (parts.isEmpty()) {
            statusBar()->showMessage(QStringLiteral("已完成 NimbyRails 存档导入"), 4500);
        } else {
            statusBar()->showMessage(
                QStringLiteral("已导入 NimbyRails 存档：") + parts.join(QStringLiteral("、")), 6000);
        }
    }
}

void MainWindow::syncNimbySaveWatcherFromDocument() {
    if (!bridge_ || !nimbySaveWatcher_) return;
    const auto& binding = bridge_->document().nimbySyncBinding;
    const QString boundPath = QtSessionBridge::toQString(binding.boundSavePath);
    const QString knownFp = QtSessionBridge::toQString(binding.lastSyncFingerprint);
    nimbySaveWatcher_->setTarget(boundPath, knownFp, binding.autoWatchSave);

    if (!binding.autoWatchSave || boundPath.isEmpty() ||
        (!knownFp.isEmpty() && knownFp == pendingNimbyFingerprint_)) {
        if (nimbySyncBanner_) nimbySyncBanner_->hide();
        pendingParsedSave_.reset();
        pendingNimbySavePath_.clear();
        pendingNimbyFingerprint_.clear();
    }
}

void MainWindow::onNimbySaveChangedOnDisk(
    const QString& savePath,
    const QString& fingerprint,
    std::shared_ptr<railweave::import::NimbySaveParseResult> parsed) {
    if (!bridge_ || !scene_ || !parsed) return;
    if (!dismissedNimbyFingerprint_.isEmpty() && fingerprint == dismissedNimbyFingerprint_) {
        return;
    }

    import::NimbyStationImportOptions stOpts;
    stOpts.defaultStationLevel = scene_->defaultNewStationLevel();
    stOpts.doubleTrackHandedness = AppSettings::instance().defaultDoubleTrackHandedness();
    import::NimbyTimetableImportOptions ttOpts;

    const auto plan = import::NimbySaveSyncDiff::buildSyncDiffPlan(
        bridge_->document(), bridge_->activeLayoutId(), *parsed, stOpts, ttOpts,
        QtSessionBridge::fromQString(savePath));
    if (plan.totalChangesCount() == 0) {
        if (nimbySyncBanner_) nimbySyncBanner_->hide();
        pendingParsedSave_.reset();
        pendingNimbySavePath_.clear();
        pendingNimbyFingerprint_.clear();
        return;
    }

    pendingParsedSave_ = std::move(parsed);
    pendingNimbySavePath_ = savePath;
    pendingNimbyFingerprint_ = fingerprint;

    const std::size_t addedSt = plan.addedStationCount;
    const std::size_t addedSec = plan.addedSectionPairCount + plan.splitProposalCount;
    const std::size_t addedLines = plan.addedLineCount;
    const std::size_t changedCnt = plan.modifiedStationCount + plan.modifiedLineCount +
                                   plan.removedStationCount + plan.removedLineCount;

    if (nimbySyncBannerLabel_) {
        nimbySyncBannerLabel_->setText(
            QStringLiteral("检测到 NIMBY 存档已更新（+%1 站 / +%2 区间 / +%3 新运行线 / %4 条变更）")
                .arg(addedSt)
                .arg(addedSec)
                .arg(addedLines)
                .arg(changedCnt));
    }
    if (nimbySyncBanner_) {
        nimbySyncBanner_->show();
    }
}

void MainWindow::openNimbySyncDiffDialog(
    const QString& savePath,
    std::shared_ptr<import::NimbySaveParseResult> preParsed) {
    if (!bridge_ || !scene_ || !view_ || savePath.isEmpty()) return;
    const bool wasEmpty = bridge_->document().railwayNetwork.stations().empty();
    const QPointF center = view_->viewport()
                               ? view_->mapToScene(view_->viewport()->rect().center())
                               : QPointF(0.0, 0.0);
    NimbySaveImportDialog dlg(bridge_, scene_->defaultNewStationLevel(), center, this,
                              AppSettings::instance().defaultDoubleTrackHandedness());
    QString err;
    if (!dlg.openInSyncDiffMode(savePath, std::move(preParsed), &err)) {
        QMessageBox::warning(
            this, QStringLiteral("检查 NIMBY 存档差异失败"),
            err.isEmpty() ? QStringLiteral("无法读取指定的 .nimbyrails5 存档文件。") : err);
        return;
    }
    if (dlg.exec() == QDialog::Accepted) {
        if (wasEmpty) {
            view_->fitToContent();
        }
        if (nimbySyncBanner_) nimbySyncBanner_->hide();
        pendingParsedSave_.reset();
        pendingNimbySavePath_.clear();
        pendingNimbyFingerprint_.clear();
        dismissedNimbyFingerprint_.clear();
        if (nimbySaveWatcher_) {
            nimbySaveWatcher_->updateKnownFingerprint(
                QtSessionBridge::toQString(bridge_->document().nimbySyncBinding.lastSyncFingerprint));
        }
        statusBar()->showMessage(QStringLiteral("已完成 NIMBY 存档增量差异同步"), 5000);
    }
}

void MainWindow::onBindNimbySave() {
    if (!bridge_) return;
    const QString currentPath =
        QtSessionBridge::toQString(bridge_->document().nimbySyncBinding.boundSavePath);
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择要绑定并监听的 NIMBY Rails 存档"), currentPath,
        QStringLiteral("NIMBY Rails 存档 (*.nimbyrails5);;所有文件 (*.*)"));
    if (path.isEmpty()) return;

    core::NimbySyncBinding binding = bridge_->document().nimbySyncBinding;
    binding.boundSavePath = QtSessionBridge::fromQString(path);
    binding.autoWatchSave = true;
    const auto res = bridge_->execute(
        std::make_unique<app::ModifyNimbySyncBindingCommand>(std::move(binding)), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("绑定 NIMBY 存档失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }
    dismissedNimbyFingerprint_.clear();
    statusBar()->showMessage(
        QStringLiteral("已绑定并开启后台监听：%1").arg(QFileInfo(path).fileName()), 5000);
    if (nimbySaveWatcher_) {
        nimbySaveWatcher_->triggerCheckNow();
    }
}

void MainWindow::onCheckNimbySyncDiff() {
    if (!bridge_) return;
    QString boundPath =
        QtSessionBridge::toQString(bridge_->document().nimbySyncBinding.boundSavePath);
    if (boundPath.isEmpty()) {
        const auto reply = QMessageBox::question(
            this, QStringLiteral("尚未绑定 NIMBY 存档"),
            QStringLiteral("当前工程尚未绑定 .nimbyrails5 存档，是否立即选择存档以检查差异并同步？"));
        if (reply != QMessageBox::Yes) return;
        boundPath = QFileDialog::getOpenFileName(
            this, QStringLiteral("选择 NIMBY Rails 存档"), QString(),
            QStringLiteral("NIMBY Rails 存档 (*.nimbyrails5);;所有文件 (*.*)"));
        if (boundPath.isEmpty()) return;
    }
    std::shared_ptr<import::NimbySaveParseResult> cached;
    if (pendingParsedSave_ &&
        QFileInfo(pendingNimbySavePath_).absoluteFilePath() ==
            QFileInfo(boundPath).absoluteFilePath()) {
        cached = pendingParsedSave_;
    }
    openNimbySyncDiffDialog(boundPath, std::move(cached));
}

void MainWindow::onExportNimbySave() {
    if (!bridge_) return;
    NimbySaveExportDialog dlg(bridge_, this);
    dlg.exec();
}

void MainWindow::onReviewNimbySyncDiff() {
    const QString targetPath =
        !pendingNimbySavePath_.isEmpty()
            ? pendingNimbySavePath_
            : QtSessionBridge::toQString(bridge_->document().nimbySyncBinding.boundSavePath);
    if (targetPath.isEmpty()) return;
    openNimbySyncDiffDialog(targetPath, pendingParsedSave_);
}

void MainWindow::onDismissNimbySyncBanner() {
    dismissedNimbyFingerprint_ = pendingNimbyFingerprint_;
    pendingParsedSave_.reset();
    if (nimbySyncBanner_) {
        nimbySyncBanner_->hide();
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
    // 同步当前默认停站/默认网格/默认引出区间类型与默认车站等级等参数
    if (scene_) {
        if (!bridge_ || !bridge_->document().hasSavedEditorDefaults) {
            scene_->setBranchSectionType(s.defaultBranchSectionType());
            scene_->setDefaultNewStationLevel(s.defaultNewStationLevel());
        }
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
    syncViewMenuFromRenderOptions();
}

void MainWindow::syncViewMenuFromRenderOptions() {
    if (!scene_) return;
    const RenderOptions& opts = scene_->renderOptions();
    auto syncAct = [](QAction* act, bool val) {
        if (!act) return;
        QSignalBlocker b(act);
        act->setChecked(val);
    };
    syncAct(actShowStationNames_, opts.showStationNames);
    syncAct(actShowLabelLeaderLines_, opts.showLabelLeaderLines);
    syncAct(actShowLineNames_, opts.showLineNames);
    syncAct(actShowSignalBoxes_, opts.showSignalBoxes);
    syncAct(actShowSignalBoxNames_, opts.showSignalBoxNames);
    syncAct(actAbbreviateSignalBoxNames_, opts.abbreviateSignalBoxNames);
    syncAct(actAdaptiveLod_, opts.adaptiveLod);
    syncAct(actScaleStationByLevel_, opts.scaleStationByLevel);
    syncAct(actColorByLine_, opts.coloringMode == RenderOptions::ColoringMode::ByLine);
    syncAct(actColorByNet_, opts.coloringMode == RenderOptions::ColoringMode::BySectionNet);
    syncAct(actColorUniform_, opts.coloringMode == RenderOptions::ColoringMode::Uniform);
}

void MainWindow::rebuildLineFilterMenu() {
    if (!lineFilterMenu_ || !bridge_ || !scene_) return;
    lineFilterMenu_->clear();

    const auto& lines = bridge_->document().railwayNetwork.lines();
    RenderOptions opts = scene_->renderOptions();
    bool pruned = false;
    for (auto it = opts.hiddenLines.begin(); it != opts.hiddenLines.end();) {
        if (lines.count(*it) == 0) {
            it = opts.hiddenLines.erase(it);
            pruned = true;
        } else {
            ++it;
        }
    }
    if (pruned) {
        scene_->setRenderOptions(opts);
    }

    if (lines.empty()) {
        QAction* emptyAct = lineFilterMenu_->addAction(QStringLiteral("(暂无逻辑线路)"));
        emptyAct->setEnabled(false);
        return;
    }

    QAction* actShowAll = lineFilterMenu_->addAction(QStringLiteral("全部显示"));
    actShowAll->setProperty("stayOpen", true);
    QAction* actHideAll = lineFilterMenu_->addAction(QStringLiteral("全部隐藏"));
    actHideAll->setProperty("stayOpen", true);
    lineFilterMenu_->addSeparator();

    std::vector<const core::Line*> sortedLines;
    sortedLines.reserve(lines.size());
    for (const auto& [lid, line] : lines) {
        (void)lid;
        sortedLines.push_back(&line);
    }
    std::sort(sortedLines.begin(), sortedLines.end(),
              [](const core::Line* a, const core::Line* b) {
                  if (a->name != b->name) return a->name < b->name;
                  return a->id < b->id;
              });

    const auto* activeLayout = bridge_->activeLayout();
    for (const core::Line* ln : sortedLines) {
        QColor swatchColor("#E60033");
        if (activeLayout) {
            const QColor c(QtSessionBridge::toQString(
                bridge_->document().getEffectiveLineColor(*activeLayout, ln->id)));
            if (c.isValid()) swatchColor = c;
        }
        QAction* lineAct = lineFilterMenu_->addAction(
            makeLineSwatchIcon(swatchColor), QtSessionBridge::toQString(ln->name));
        lineAct->setCheckable(true);
        lineAct->setChecked(opts.hiddenLines.count(ln->id) == 0);
        lineAct->setData(QtSessionBridge::toQString(ln->id));
        lineAct->setProperty("stayOpen", true);
        const core::LineID lid = ln->id;
        connect(lineAct, &QAction::toggled, this, [this, lid](bool checked) {
            if (!scene_) return;
            RenderOptions cur = scene_->renderOptions();
            if (checked) {
                cur.hiddenLines.erase(lid);
            } else {
                cur.hiddenLines.insert(lid);
            }
            scene_->setRenderOptions(cur);
            if (minimap_) minimap_->invalidateCache();
        });
    }

    auto setAllVisible = [this](bool visible) {
        if (!scene_ || !bridge_ || !lineFilterMenu_) return;
        RenderOptions cur = scene_->renderOptions();
        if (visible) {
            cur.hiddenLines.clear();
        } else {
            for (const auto& [lid, _] : bridge_->document().railwayNetwork.lines()) {
                cur.hiddenLines.insert(lid);
            }
        }
        scene_->setRenderOptions(cur);
        for (QAction* a : lineFilterMenu_->actions()) {
            if (!a->data().toString().isEmpty()) {
                QSignalBlocker b(a);
                a->setChecked(visible);
            }
        }
        if (minimap_) minimap_->invalidateCache();
    };
    connect(actShowAll, &QAction::triggered, this, [setAllVisible]() { setAllVisible(true); });
    connect(actHideAll, &QAction::triggered, this, [setAllVisible]() { setAllVisible(false); });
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

void MainWindow::openSignalBoxEditor(const core::StationID& stationId) {
    if (!bridge_ || stationId.empty()) return;
    if (!bridge_->document().railwayNetwork.getStation(stationId)) return;
    SignalBoxEditorDialog dlg(bridge_, stationId, this);
    dlg.exec();
}

void MainWindow::addRecentFile(const QString& filePath) {
    QSettings settings(QStringLiteral("NetDia"), QStringLiteral("NetDia"));
    QStringList files = settings.value(QStringLiteral("recentFiles")).toStringList();
    if (files.isEmpty()) {
        QSettings legacy(QStringLiteral("RailWeave"), QStringLiteral("RailWeaveEditor"));
        files = legacy.value(QStringLiteral("recentFiles")).toStringList();
    }
    files.removeAll(filePath);
    files.prepend(filePath);
    while (files.size() > 8) files.removeLast();
    settings.setValue(QStringLiteral("recentFiles"), files);
    updateRecentFilesMenu();
}

void MainWindow::updateRecentFilesMenu() {
    if (!recentFilesMenu_) return;
    recentFilesMenu_->clear();
    QSettings settings(QStringLiteral("NetDia"), QStringLiteral("NetDia"));
    QStringList files = settings.value(QStringLiteral("recentFiles")).toStringList();
    if (files.isEmpty()) {
        QSettings legacy(QStringLiteral("RailWeave"), QStringLiteral("RailWeaveEditor"));
        files = legacy.value(QStringLiteral("recentFiles")).toStringList();
    }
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
