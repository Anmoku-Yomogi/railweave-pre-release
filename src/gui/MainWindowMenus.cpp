#include "gui/MainWindow.h"
#include "gui/AiMcpServer.h"
#include <QApplication>
#include <QClipboard>
#include "gui/TrainNumberRangeDialog.h"

#include "app/Commands.h"
#include "app/LayoutFormatter.h"
#include "gui/AppSettings.h"
#include "gui/GraphicsItems.h"
#include "gui/GuiUtils.h"
#include "gui/IconFactory.h"
#include "gui/MinimapWidget.h"
#include "gui/NetworkScene.h"
#include "gui/NetworkView.h"
#include "gui/QtSessionBridge.h"
#include "gui/SchedulingWorkbench.h"
#include "gui/SupportExtension.h"

#include <QAction>
#include <QActionGroup>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFrame>
#include <QGraphicsItem>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QMessageBox>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace topodia::gui {

namespace {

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
        (tool == EditorTool::AddStation || tool == EditorTool::AddSignalBox || tool == EditorTool::AddDepot ||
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
        if (tool == EditorTool::AddDepot) ic = IconId::AddDepot;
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
    setBtn(btnOverviewTrains_, activePage == DrawerPage::Trains);
    setBtn(btnOverviewValidation_, activePage == DrawerPage::Validation);
    const bool isMore = activePage.has_value() && *activePage != DrawerPage::Stations &&
                        *activePage != DrawerPage::Sections && *activePage != DrawerPage::Lines &&
                        *activePage != DrawerPage::Trains &&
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

void MainWindow::showAboutTopoDia() {
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("aboutTopoDiaDialog"));
    dialog.setWindowTitle(QStringLiteral("关于 TopoDia"));
    const auto icon = IconFactory::makeAppIcon();
    dialog.setWindowIcon(icon);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(24, 22, 24, 18);
    layout->setSpacing(16);

    auto* header = new QHBoxLayout;
    header->setSpacing(14);
    auto* logo = new QLabel(&dialog);
    logo->setObjectName(QStringLiteral("aboutLogo"));
    logo->setPixmap(icon.pixmap(QSize(64, 64), dialog.devicePixelRatioF()));
    header->addWidget(logo);
    auto* identity = new QVBoxLayout;
    auto* title = new QLabel(QStringLiteral("TopoDia"), &dialog);
    title->setStyleSheet(QStringLiteral("font-size: 24px; font-weight: bold;"));
    identity->addWidget(title);
    auto* versionRow = new QHBoxLayout;
    versionRow->addWidget(new QLabel(QStringLiteral(TOPODIA_APP_VERSION), &dialog));
    const bool support = isSupportEditionEnabled();
    auto* edition = new QLabel(support ? QStringLiteral("Support 版") : QStringLiteral("Free 版"),
                               &dialog);
    edition->setStyleSheet(QStringLiteral("border-radius: 5px; padding: 3px 9px; font-weight: bold; "
                                         "color: %1; background: %2;")
                               .arg(support ? QStringLiteral("#0F766E") : QStringLiteral("#0369A1"),
                                    support ? QStringLiteral("#CCFBF1") : QStringLiteral("#E0F2FE")));
    versionRow->addWidget(edition);
    versionRow->addStretch();
    identity->addLayout(versionRow);
    header->addLayout(identity, 1);
    layout->addLayout(header);

    auto* description = new QLabel(
        QStringLiteral("桌面端铁路网络拓扑规划、列车时刻表编排与运行图绘制编辑器。"), &dialog);
    description->setWordWrap(true);
    layout->addWidget(description);
    auto* licenses = new QLabel(QStringLiteral(
        "<b>开源组件与许可</b><br><br>"
        "界面与本地 AI 接口动态链接 <b>Qt 6（Widgets / Network，LGPLv3 / BSD 等开源许可）</b>；<br>"
        "运行时附带 <b>MinGW-w64 / GCC 运行库（GPLv3 含 GCC 运行库例外）</b> "
        "并动态加载 <b>Zstd（BSD-3-Clause）</b>。<br>"
        "完整开源许可文本、第三方声明与 Qt 6 对应源码获取说明随安装包存放于安装目录的 "
        "<code>licenses</code> 文件夹。"), &dialog);
    licenses->setWordWrap(true);
    licenses->setTextInteractionFlags(Qt::TextSelectableByMouse);
    licenses->setStyleSheet(QStringLiteral("background: palette(alternate-base); color: palette(text);"
                                          "border: 1px solid palette(midlight); border-radius: 8px;"
                                          "padding: 14px;"));
    layout->addWidget(licenses);
    auto* bottomRow = new QHBoxLayout;
    auto* btnOpenLicenses = new QPushButton(QStringLiteral("打开开源许可目录…"), &dialog);
    btnOpenLicenses->setObjectName(QStringLiteral("btnOpenLicensesDir"));
    connect(btnOpenLicenses, &QPushButton::clicked, &dialog, [&dialog]() {
        const QStringList candidates = {
            QDir::cleanPath(QCoreApplication::applicationDirPath() + QStringLiteral("/licenses")),
            QDir::cleanPath(QDir::currentPath() + QStringLiteral("/packaging/licenses")),
            QDir::cleanPath(QCoreApplication::applicationDirPath() + QStringLiteral("/../packaging/licenses")),
        };
        for (const QString& dirPath : candidates) {
            if (QDir(dirPath).exists()) {
                QDesktopServices::openUrl(QUrl::fromLocalFile(dirPath));
                return;
            }
        }
        QMessageBox::information(
            &dialog,
            QStringLiteral("开源许可目录"),
            QStringLiteral("当前开发调试环境中未找到 licenses 文件夹。\n\n"
                           "完整开源许可文本与第三方声明随安装包部署在程序目录下的 licenses 文件夹。"));
    });
    bottomRow->addWidget(btnOpenLicenses);
    bottomRow->addStretch();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    buttons->button(QDialogButtonBox::Close)->setText(QStringLiteral("关闭"));
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    bottomRow->addWidget(buttons);
    layout->addLayout(bottomRow);
    dialog.setMinimumWidth(460);
    dialog.exec();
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
    const bool supportActive = isSupportEditionEnabled();
    actBindNimbySave_->setVisible(supportActive);
    actCheckNimbySync_->setVisible(supportActive);
    actExportNimbySave_->setVisible(supportActive);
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
    manageMenu->addAction(tr("站内股道管理..."), this, [this]() {
        const auto& network = bridge_->document().railwayNetwork;
        const auto selected = scene_->selectedStationIds();
        if (selected.size() == 1) {
            const auto* station = network.getStation(selected.front());
            if (station && !station->isSignalBox()) {
                openSignalBoxEditor(station->id);
                return;
            }
        }
        QMap<QString, core::StationID> choices;
        for (const auto& [id, station] : network.stations()) {
            if (!station.isSignalBox())
                choices.insert(formatStationLabel(network, id, true) + QString::fromStdString("  [" + id + "]"), id);
        }
        if (choices.isEmpty()) {
            QMessageBox::information(this, tr("站内股道管理"), tr("请先创建普通车站或列车所。"));
            return;
        }
        bool ok = false;
        const auto choice = QInputDialog::getItem(this, tr("站内股道管理"), tr("选择车站"),
                                                   choices.keys(), 0, false, &ok);
        if (ok) openSignalBoxEditor(choices.value(choice));
    });
    auto* initYards = manageMenu->addAction(tr("按等级批量初始化空白站场…"), this, [this] {
        const auto title = tr("按等级批量初始化空白站场");
        const auto& ids = AppSettings::instance().defaultYardTemplateIdsByLevel();
        const auto templates = availableStationYardTemplates();
        std::unordered_map<int, const logic::StationYardTemplate*> byLevel;
        for (const auto& tpl : templates) {
            if (!logic::isTemplateApplicableToStation(tpl, core::StationKind::Station)) continue;
            const auto id = QString::fromStdString(tpl.id);
            for (int level = 0; level <= 10; ++level)
                if (ids[level] == id) byLevel.emplace(level, &tpl);
        }
        if (byLevel.empty()) {
            QMessageBox::information(this, title, tr("尚未配置任何等级的默认站场模板，请先在『设置 → 站场模板』中配置。"));
            return;
        }
        app::BatchApplyYardTemplatesSummary summary;
        auto cmd = app::buildBatchApplyStationYardTemplatesCommand(
            bridge_->document(), bridge_->activeLayoutId(), byLevel, &summary, isSupportEditionEnabled());
        if (!summary.updatedStationCount) {
            QMessageBox::information(this, title, tr("没有需要初始化的空白普通车站。已跳过 %1 座已有站场的车站和 %2 座未配置模板的车站。")
                .arg(summary.skippedExistingYardCount).arg(summary.skippedUnconfiguredLevelCount));
            return;
        }
        const auto message = tr("将为 %1 座空白普通车站套用默认站场模板（已跳过 %2 座已有站场的车站，不覆盖任何已有配置；执行后支持一步撤销）。继续吗？")
            .arg(summary.updatedStationCount).arg(summary.skippedExistingYardCount);
        if (QMessageBox::question(this, title, message, QMessageBox::Yes | QMessageBox::No,
                                  QMessageBox::No) != QMessageBox::Yes) return;
        const auto result = bridge_->execute(std::move(cmd));
        if (result.success)
            statusBar()->showMessage(tr("已初始化 %1 座车站的站场").arg(summary.updatedStationCount), 5000);
        else
            QMessageBox::warning(this, title, QString::fromStdString(result.errorMessage));
    });
    initYards->setObjectName("actBatchInitBlankYards");
    manageMenu->addAction(IconFactory::make(IconId::DrawerSections), QStringLiteral("区间管理"),
                          this, [this]() { openSecondaryDrawer(DrawerPage::Sections); });
    manageMenu->addAction(IconFactory::make(IconId::DrawerLines), QStringLiteral("逻辑线路管理"),
                          this, [this]() { openSecondaryDrawer(DrawerPage::Lines); });
    manageMenu->addAction(IconFactory::make(IconId::DrawerSectionNets),
                          QStringLiteral("平行线网管理"), this,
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
                          [this]() {
                              if (workspaceMode_ == WorkspaceMode::Scheduling && schedulingWorkbench_)
                                  schedulingWorkbench_->showTrainTypesPage();
                              else
                                  openSecondaryDrawer(DrawerPage::TrainTypes);
                          });
    manageMenu->addAction(QStringLiteral("车次号段管理..."), this, [this] {
        TrainNumberRangeDialog dialog(bridge_, this);
        dialog.exec();
    });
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
    actMeetingAnalysis_ = manageMenu->addAction(QStringLiteral("单线交会与待避分析..."), this,
                                                &MainWindow::onOpenMeetingAnalysis);
    actMeetingAnalysis_->setVisible(supportActive);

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

    actShowDepots_ = viewMenu_->addAction(QStringLiteral("显示列车所"));
    actShowDepots_->setCheckable(true);
    actShowDepots_->setChecked(true);
    actShowDepots_->setProperty("stayOpen", true);
    connect(actShowDepots_, &QAction::toggled, this, [updateRenderOpts](bool on) {
        updateRenderOpts([on](RenderOptions& opts) { opts.showDepots = on; });
    });

    actShowDepotNames_ = viewMenu_->addAction(QStringLiteral("显示列车所名"));
    actShowDepotNames_->setCheckable(true);
    actShowDepotNames_->setChecked(true);
    actShowDepotNames_->setProperty("stayOpen", true);
    connect(actShowDepotNames_, &QAction::toggled, this, [updateRenderOpts](bool on) {
        updateRenderOpts([on](RenderOptions& opts) { opts.showDepotNames = on; });
    });

    actAbbreviateDepotNames_ =
        viewMenu_->addAction(QStringLiteral("省略列车所名称 (仅显示 [库])"));
    actAbbreviateDepotNames_->setCheckable(true);
    actAbbreviateDepotNames_->setChecked(false);
    actAbbreviateDepotNames_->setProperty("stayOpen", true);
    connect(actAbbreviateDepotNames_, &QAction::toggled, this, [updateRenderOpts](bool on) {
        updateRenderOpts([on](RenderOptions& opts) { opts.abbreviateDepotNames = on; });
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

    aiMenu_ = menuBar()->addMenu(tr("AI 助手(&A)"));
    aiMenu_->setObjectName("menuAiAssistant");
    auto* aiSettings = aiMenu_->addAction(tr("AI 服务设置与连接指南…"),this,&MainWindow::openAiAssistantDialog);
    aiSettings->setObjectName("actAiSettings");
    aiMenu_->addAction(tr("一键复制给 AI 自动接入"),this,[this] {
        const auto prompt = aiMcpServer_->buildAutoInstallPrompt();
        if (prompt.isEmpty()) {
            statusBar()->showMessage(tr("请先开启本地 AI 服务以分配端口。"),4000);
            return;
        }
        QApplication::clipboard()->setText(prompt);
        statusBar()->showMessage(tr("已复制自动接入提示词。内容可能包含访问令牌，请勿公开分享。"),5000);
    })->setObjectName("actAiCopyAutoPrompt");
    auto* permissions = aiMenu_->addMenu(tr("权限设置"));
    permissions->setObjectName("menuAiPermissions");
    aiPermReadOnly_ = permissions->addAction(tr("仅只读查询"));
    aiPermReadOnly_->setObjectName("actAiPermReadOnly");
    aiPermPropose_ = permissions->addAction(isSupportEditionEnabled() ?
        tr("允许提交修改提案") : tr("允许提交单车次修改提案"));
    aiPermPropose_->setObjectName("actAiPermPropose");
    permissions->addSeparator()->setVisible(isSupportEditionEnabled());
    aiPermDangerous_ = permissions->addAction(tr("允许高危操作（解绑模板车次 / 批量删车）"));
    aiPermDangerous_->setObjectName("actAiPermDangerous");
    aiPermDangerous_->setVisible(isSupportEditionEnabled());
    for (auto* action : {aiPermReadOnly_,aiPermPropose_,aiPermDangerous_}) action->setCheckable(true);
    connect(aiPermReadOnly_,&QAction::triggered,this,[this] { aiMcpServer_->applyPermissionConfig(false,false); });
    connect(aiPermPropose_,&QAction::triggered,this,[this] {
        aiMcpServer_->applyPermissionConfig(true,aiPermDangerous_->isChecked());
    });
    connect(aiPermDangerous_,&QAction::triggered,this,[this](bool checked) {
        aiMcpServer_->applyPermissionConfig(aiMcpServer_->config().allowWriteProposals,checked);
    });
    aiToggle_ = aiMenu_->addAction(tr("开启本地 AI 服务"));
    aiToggle_->setObjectName("actAiToggleServer");
    aiToggle_->setCheckable(true);
    connect(aiToggle_,&QAction::triggered,this,[this](bool on) {
        if (!on) {
            AppSettings::instance().setAiServerEnabled(false);
            return aiMcpServer_->stop();
        }
        QString error;
        auto cfg = AiServerConfig::fromSettings();
        cfg.enabled = true;
        if (aiMcpServer_->start(cfg,&error)) AppSettings::instance().setAiServerEnabled(true);
        else {
            refreshAiStatus();
            QMessageBox::warning(this,tr("无法启动 AI 服务"),error);
        }
    });
    aiReview_ = aiMenu_->addAction(tr("查看待审 AI 修改总览 (0)…"),this,&MainWindow::openAiProposalReviewDialog);
    aiReview_->setObjectName("actAiReviewProposals");
    aiMenu_->addSeparator();
    aiMenu_->addAction(tr("一键复制精简 AI 上下文"),this,[this] {
        const auto context = aiMcpServer_->compactContext();
        QApplication::clipboard()->setText(context);
        statusBar()->showMessage(tr("已复制精简 AI 上下文，共 %1 字").arg(context.size()),4000);
    })->setObjectName("actAiCopyContext");

    // 独立一级菜单入口：点击直接弹出设置对话框（快捷键 Ctrl+,）
    actSettings_ = new QAction(QStringLiteral("设置(&S)"), this);
    actSettings_->setShortcut(QKeySequence(QStringLiteral("Ctrl+,")));
    actSettings_->setToolTip(QStringLiteral("打开偏好设置与快捷键 (Ctrl+,)"));
    connect(actSettings_, &QAction::triggered, this, &MainWindow::onOpenSettings);
    menuBar()->addAction(actSettings_);
    shortcutActions_.insert(QStringLiteral("edit.settings"), actSettings_);

    auto* helpMenu = menuBar()->addMenu(QStringLiteral("帮助(&H)"));
    auto* about = helpMenu->addAction(QStringLiteral("关于 TopoDia(&A)…"),
                                      this, &MainWindow::showAboutTopoDia);
    about->setObjectName(QStringLiteral("actionAboutTopoDia"));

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
    actAddDepot_ =
        makeTool(IconId::AddDepot, QStringLiteral("放置列车所"),
                 QStringLiteral("放置列车所 — 在画布单击放置列车所"),
                 EditorTool::AddDepot);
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
        {actAddStation_, actAddSignalBox_, actAddDepot_, actSplitSection_});
    btnSlotSection_ = makeGroupSlot(
        IconId::QuickSection, QStringLiteral("区间"),
        QStringLiteral("区间编辑工具 — 点击展开：快速区间、添加区间"),
        {actQuickSection_, actAddSection_});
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
    btnOverviewTrains_ = makeOverviewBtn(
        IconId::DrawerTrains, QStringLiteral("车次"),
        QStringLiteral("车次总览抽屉 — 浏览列车并在线路图上高亮查看运行路径"), DrawerPage::Trains);
    btnOverviewStations_->setObjectName("btnOverviewStations");
    btnOverviewSections_->setObjectName("btnOverviewSections");
    btnOverviewLines_->setObjectName("btnOverviewLines");
    btnOverviewTrains_->setObjectName(QStringLiteral("btnOverviewTrains"));
    btnOverviewValidation_ = makeOverviewBtn(
        IconId::DrawerValidation, QStringLiteral("校验"),
        QStringLiteral("工程校验抽屉 — 查看分级拓扑与规则检查结果"), DrawerPage::Validation);

    auto* moreMenu = new QMenu(overviewWell);
    auto addMorePage = [this, moreMenu](IconId ic, const QString& text, DrawerPage page) {
        moreMenu->addAction(IconFactory::make(ic), text, this,
                            [this, page]() { openSecondaryDrawer(page); });
    };
    addMorePage(IconId::DrawerSectionNets, QStringLiteral("平行线网管理"),
                DrawerPage::SectionNets);
    addMorePage(IconId::DrawerLayouts, QStringLiteral("多布局与视图显示"), DrawerPage::Layouts);
    addMorePage(IconId::DrawerHistory, QStringLiteral("撤销 / 重做历史"), DrawerPage::History);
    moreMenu->addSeparator();
    addMorePage(IconId::DrawerRoutes, QStringLiteral("列车路径管理"), DrawerPage::Routes);
    addMorePage(IconId::DrawerTrainTypes, QStringLiteral("列车种别管理"), DrawerPage::TrainTypes);
    addMorePage(IconId::DrawerStationTimetable, QStringLiteral("车站时刻表查询"),
                DrawerPage::StationTimetable);

    auto* moreBtn = new RailSlotButton(true, false, overviewWell);
    moreBtn->setFixedSize(50, 44);
    moreBtn->setIconSize(QSize(16, 16));
    moreBtn->setText(QStringLiteral("更多"));
    moreBtn->setIcon(IconFactory::make(IconId::DrawerLayouts, railNormal, railActive));
    moreBtn->setToolTip(QStringLiteral("更多管理抽屉 — 展开平行线网、多布局、历史与列车管理"));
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
        return btn;
    };
    btnModeNetwork_ = makeModeBtn(actModeNetwork_, QStringLiteral("切换到线路图拓扑与布局编辑工作台 (Ctrl+1)"));
    btnModeScheduling_ = makeModeBtn(actModeScheduling_, QStringLiteral("切换到独立列车排图与运行图工作台 (Ctrl+2)"));
    btnModeNetwork_->setObjectName("btnModeNetwork");
    btnModeScheduling_->setObjectName("btnModeScheduling");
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
    syncAct(actShowDepots_, opts.showDepots);
    syncAct(actShowDepotNames_, opts.showDepotNames);
    syncAct(actAbbreviateDepotNames_, opts.abbreviateDepotNames);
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
            makeColorSwatchIcon(swatchColor, 12), QtSessionBridge::toQString(ln->name));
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

}  // namespace topodia::gui
