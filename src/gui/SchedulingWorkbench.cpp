#include "gui/LineTimetableWidget.h"
#include "gui/SchedulingWorkbench.h"
#include "gui/AiProposalReviewDialog.h"
#include "gui/BatchGenerateTrainsDialog.h"

#include "gui/AppSettings.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/GlobalConflictPanel.h"
#include "gui/GuiUtils.h"
#include "gui/IconFactory.h"
#include "gui/NetworkScene.h"
#include "gui/QtSessionBridge.h"
#include "gui/RoutePanel.h"
#include "gui/RunTimeCalibrationDialog.h"
#include "gui/StationSearchUtils.h"
#include "gui/SupportExtension.h"
#include "gui/TrainPanels.h"
#include "gui/TrainPickerWidget.h"

#include <QAbstractItemView>
#include <QCoreApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QMenu>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QWidgetAction>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QTimer>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace topodia::gui {

namespace {

QString candidateLabel(const core::RailwayNetwork& net, const logic::DiagramAxis& axis, int index) {
    QStringList names;
    std::unordered_set<core::SectionNetID> seen;
    for (const auto& id : axis.sectionIds) {
        const auto* sec = net.getSection(id);
        if (!sec || !seen.insert(sec->sectionNetId).second) continue;
        const auto* sn = net.getSectionNet(sec->sectionNetId);
        names << QtSessionBridge::toQString(sn && !sn->name.empty() ? sn->name : sec->sectionNetId);
    }
    return QStringLiteral("候选 #%1 (%2站 · %3)")
        .arg(index + 1).arg(axis.occurrences.size()).arg(names.join(QLatin1Char('+')));
}

}  // namespace

SchedulingWorkbench::SchedulingWorkbench(QtSessionBridge* bridge, QWidget* parent)
    : QWidget(parent), bridge_(bridge) {
    buildUi();
    connectSignals();
    refreshWorkspace();
}

void SchedulingWorkbench::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    auto* topBarFrame = new QFrame(this);
    topBarFrame->setObjectName(QStringLiteral("diagramToolbar"));
    topBarFrame->setStyleSheet(QStringLiteral(
        "QFrame#diagramToolbar { background: white; border-bottom: 1px solid #E2E8F0; }"
        "QFrame#diagramToolbar QLabel { color: #334155; }"
        "QFrame#diagramToolbar QToolButton, QFrame#diagramToolbar QPushButton {"
        " color: #1E293B; background: white; border: 1px solid #CBD5E1; border-radius: 5px; padding: 4px 6px; }"
        "QFrame#diagramToolbar QToolButton[popupButton=true] { padding-right: 16px; }"
        "QFrame#diagramToolbar QToolButton:hover, QFrame#diagramToolbar QPushButton:hover { background: #F1F5F9; }"
        "QFrame#diagramToolbar QPushButton:checked { background: #FDE6EB; color: #E60033; }"
        "QFrame#diagramToolbar QPushButton:disabled { color: #94A3B8; }"));
    auto* topBarVBox = new QVBoxLayout(topBarFrame);
    topBarVBox->setContentsMargins(8, 5, 8, 5);
    topBarVBox->setSpacing(4);
    auto* axisRow = new QHBoxLayout();
    axisRow->setSpacing(5);
    topBarVBox->addLayout(axisRow);

    axisModeCombo_ = new QComboBox(topBarFrame);
    axisModeCombo_->addItem(QStringLiteral("按线路绘制"),
                            static_cast<int>(logic::DiagramAxisMode::ByLine));
    axisModeCombo_->addItem(QStringLiteral("按车次绘制"),
                            static_cast<int>(logic::DiagramAxisMode::ByTrain));
    axisModeCombo_->addItem(QStringLiteral("自定义起终点"),
                            static_cast<int>(logic::DiagramAxisMode::CustomOriginDest));
    axisModeCombo_->setMinimumWidth(115);
    axisRow->addWidget(axisModeCombo_);

    modeInputStack_ = new QStackedWidget(topBarFrame);
    modeInputStack_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    // Page 0: 按线路绘制
    auto* linePage = new QWidget(modeInputStack_);
    auto* linePageLayout = new QHBoxLayout(linePage);
    linePageLayout->setContentsMargins(0, 0, 0, 0);
    linePageLayout->setSpacing(6);
    lineCombo_ = new QComboBox(linePage);
    lineCombo_->setMinimumWidth(120);
    linePageLayout->addWidget(lineCombo_, 1);
    modeInputStack_->addWidget(linePage);

    // Page 1: 按车次绘制
    auto* trainPage = new QWidget(modeInputStack_);
    auto* trainPageLayout = new QHBoxLayout(trainPage);
    trainPageLayout->setContentsMargins(0, 0, 0, 0);
    trainPageLayout->setSpacing(6);
    axisTrainPicker_ = new TrainPickerWidget(bridge_, trainPage);
    axisTrainPicker_->setRequireValidRoute(true);
    axisTrainPicker_->setEmptyPlaceholder(QStringLiteral("选择基准车次"));
    axisTrainPicker_->setMinimumWidth(150);
    trainPageLayout->addWidget(axisTrainPicker_, 1);
    modeInputStack_->addWidget(trainPage);

    // Page 2: 自定义起终点
    auto* customPage = new QWidget(topBarFrame);
    auto* customLayout = new QHBoxLayout(customPage);
    customLayout->setContentsMargins(0, 0, 0, 0);
    customLayout->setSpacing(4);
    customOriginCombo_ = new QComboBox(customPage);
    customOriginCombo_->setMinimumWidth(85);
    configureSearchableStationCombo(customOriginCombo_, QStringLiteral("搜索起点站..."));
    customOriginPickBtn_ = new QToolButton(customPage);
    customOriginPickBtn_->setText(QStringLiteral("筛选"));
    customOriginPickBtn_->setToolTip(QStringLiteral("按关键字/线路/等级筛选起点站"));

    customDestCombo_ = new QComboBox(customPage);
    customDestCombo_->setMinimumWidth(85);
    configureSearchableStationCombo(customDestCombo_, QStringLiteral("搜索终点站..."));
    customDestPickBtn_ = new QToolButton(customPage);
    customDestPickBtn_->setText(QStringLiteral("筛选"));
    customDestPickBtn_->setToolTip(QStringLiteral("按关键字/线路/等级筛选终点站"));

    customViaCombo_ = new QComboBox(customPage);
    customViaCombo_->setMinimumWidth(80);
    configureSearchableStationCombo(customViaCombo_, QStringLiteral("搜索途经站..."));

    customNetCombo_ = new QComboBox(customPage);
    customNetCombo_->setMinimumWidth(80);
    customNetCombo_->setToolTip(QStringLiteral("优先沿所选线网寻路，无该网的区间可走其他线网"));
    findCustomAxisBtn_ = new QPushButton(QStringLiteral("寻路"), customPage);
    customCandidateCombo_ = new QComboBox(customPage);
    customCandidateCombo_->setMinimumWidth(165);
    customCandidateCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);

    customLayout->addWidget(new QLabel(QStringLiteral("起:"), customPage));
    customLayout->addWidget(customOriginCombo_, 1);
    customLayout->addWidget(customOriginPickBtn_);
    customLayout->addWidget(new QLabel(QStringLiteral("终:"), customPage));
    customLayout->addWidget(customDestCombo_, 1);
    customLayout->addWidget(customDestPickBtn_);
    customLayout->addWidget(new QLabel(QStringLiteral("经:"), customPage));
    customLayout->addWidget(customViaCombo_, 1);
    customLayout->addWidget(new QLabel(QStringLiteral("线网:"), customPage));
    customLayout->addWidget(customNetCombo_, 1);
    customLayout->addWidget(findCustomAxisBtn_);
    modeInputStack_->addWidget(customCandidateCombo_);
    axisRow->addWidget(modeInputStack_, 1);
    topBarVBox->addWidget(customPage);
    customPage->hide();
    connect(modeInputStack_, &QStackedWidget::currentChanged, customPage,
            [customPage](int index) { customPage->setVisible(index == 2); });

    timeRangeCombo_ = new QComboBox(topBarFrame);
    timeRangeCombo_->setObjectName(QStringLiteral("diagramTimeRange"));
    timeRangeCombo_->setAccessibleName(QStringLiteral("时间范围"));
    timeRangeCombo_->setToolTip(QStringLiteral(
        "全天 00:00–24:00 · 运营日 05:00–25:00\n车次时段只调整初始视野，按住 Ctrl 滚动滚轮可缩回全天。"));
    timeRangeCombo_->addItem(QStringLiteral("全天 00–24时"), 0);
    timeRangeCombo_->addItem(QStringLiteral("运营日 05–25时"), 1);
    timeRangeCombo_->addItem(QStringLiteral("适应列车"), 2);
    axisRow->addWidget(timeRangeCombo_);

    focusTrainBtn_ = new QPushButton(QStringLiteral("聚焦车次"), topBarFrame);
    focusTrainBtn_->setObjectName(QStringLiteral("focusTrainBtn"));
    axisRow->addWidget(focusTrainBtn_);
    focusModeCombo_ = new QComboBox(topBarFrame);
    focusModeCombo_->setObjectName(QStringLiteral("focusModeCombo"));
    focusModeCombo_->addItems({QStringLiteral("仅突出本车"), QStringLiteral("同时突出相关车次")});
    axisRow->addWidget(focusModeCombo_);
    connect(focusModeCombo_, &QComboBox::currentIndexChanged, this, &SchedulingWorkbench::syncFocusRelatedTrains);

    // QWidgetAction 保留已有控件及其信号，缩放与显示开关可连续操作。
    auto popup = [topBarFrame, axisRow](const QString& name, const QString& text, const QString& tip = {}) {
        auto* button = new QToolButton(topBarFrame);
        button->setProperty("popupButton", true);
        button->setObjectName(name);
        button->setText(text);
        if (!tip.isEmpty()) button->setToolTip(tip);
        button->setPopupMode(QToolButton::InstantPopup);
        auto* menu = new QMenu(button);
        button->setMenu(menu);
        auto* action = new QWidgetAction(menu);
        auto* content = new QWidget(menu);
        auto* layout = new QVBoxLayout(content);
        layout->setContentsMargins(10, 8, 10, 8);
        layout->setSpacing(6);
        action->setDefaultWidget(content);
        menu->addAction(action);
        axisRow->addWidget(button);
        return layout;
    };
    auto* display = popup(QStringLiteral("displayMenuBtn"), QStringLiteral("显示"));
    auto* views = popup(QStringLiteral("viewMenuBtn"), QStringLiteral("视图"));
    auto* tools = popup(QStringLiteral("zoomMenuBtn"), QStringLiteral("缩放/导出"),
                        QStringLiteral("滚轮上下滚动，Shift+滚轮水平平移，Ctrl+滚轮缩放时间轴，Alt+滚轮调整站距。"));

    oppositeTrackCheck_ = new QCheckBox(QStringLiteral("含对向线"), topBarFrame);
    oppositeTrackCheck_->setChecked(true);
    oppositeTrackCheck_->setToolTip(QStringLiteral(
        "勾选后同时绘制复线区间的对向轨道列车；若区间为双向单线，则无论是否勾选均会绘制"));

    parallelNetsCheck_ = new QCheckBox(QStringLiteral("含平行线网"), topBarFrame);
    parallelNetsCheck_->setChecked(false);
    parallelNetsCheck_->setToolTip(QStringLiteral(
        "合并显示同走廊其他平行复线网（如复复线快慢线）上的车次"));

    invertAxisBtn_ = new QPushButton(QStringLiteral("反转站序"), topBarFrame);
    invertAxisBtn_->setCheckable(true);
    invertAxisBtn_->setToolTip(QStringLiteral("上下倒置运行图站序纵轴与对齐时刻表行序"));

    backToNetworkBtn_ = new QPushButton(QStringLiteral("返回线路图"), topBarFrame);
    proportionalYCheck_ = new QCheckBox(QStringLiteral("按用时设站距"), topBarFrame);
    proportionalYCheck_->setToolTip(QStringLiteral("区间运行时间越长，图中两站间距越大"));
    proportionalYCheck_->setChecked(true);

    minuteLabelsCheck_ = new QCheckBox(QStringLiteral("分钟标注"), topBarFrame);
    minuteLabelsCheck_->setChecked(true);

    conflictCheck_ = new QCheckBox(QStringLiteral("冲突高亮"), topBarFrame);
    conflictCheck_->setChecked(true);

    showSignalBoxesCheck_ = new QCheckBox(QStringLiteral("显示信号场"), topBarFrame);
    showSignalBoxesCheck_->setChecked(true);
    showSignalBoxesCheck_->setToolTip(
        QStringLiteral("开启后在运行图与时刻表展示信号场位置；关闭后按客运站均分站距"));

    showExternalLabelsCheck_ = new QCheckBox(QStringLiteral("显示跨线始发、终到站"), topBarFrame);
    showExternalLabelsCheck_->setChecked(true);
    showExternalLabelsCheck_->setToolTip(
        QStringLiteral("在运行图进出轴端头显示车次真实始发/终到站标注（← 〇〇发 / 〇〇行 →）"));
    auto addSection = [display](const QString& text) {
        auto* label = new QLabel(text, display->parentWidget());
        label->setStyleSheet(QStringLiteral(
            "color: #334155; background: #F1F5F9; padding: 4px 6px; font-weight: 600; border-radius: 4px;"));
        display->addWidget(label);
    };
    auto addPair = [display](QWidget* left, QWidget* right) {
        auto* pair = new QHBoxLayout;
        pair->setSpacing(12);
        pair->addWidget(left, 1);
        pair->addWidget(right, 1);
        display->addLayout(pair);
    };
    addSection(QStringLiteral("线路与车站"));
    addPair(oppositeTrackCheck_, parallelNetsCheck_);
    addPair(proportionalYCheck_, showSignalBoxesCheck_);
    showDepotsAction_ = new QAction(tr("显示列车所"), this);
    showDepotsAction_->setCheckable(true);
    showDepotsAction_->setChecked(true);
    auto* depotCheck = new QCheckBox(showDepotsAction_->text(), topBarFrame);
    depotCheck->setChecked(true);
    connect(depotCheck, &QCheckBox::toggled, showDepotsAction_, &QAction::setChecked);
    connect(showDepotsAction_, &QAction::toggled, depotCheck, &QCheckBox::setChecked);
    addPair(depotCheck, invertAxisBtn_);
    addSection(QStringLiteral("运行图标注"));
    addPair(minuteLabelsCheck_, conflictCheck_);
    auto* trainMode = new QComboBox(display->parentWidget());
    trainLabelMode_ = trainMode;
    trainMode->setObjectName(QStringLiteral("trainLabelModeCombo"));
    trainMode->addItem(QStringLiteral("自动"), 0);
    trainMode->addItem(QStringLiteral("仅选中及悬停"), 1);
    trainMode->addItem(QStringLiteral("隐藏"), 2);
    auto* trainRows = new QSpinBox(display->parentWidget());
    trainLabelRows_ = trainRows;
    trainRows->setObjectName(QStringLiteral("trainLabelRowsSpin"));
    trainRows->setRange(0, 4);
    trainRows->setSpecialValueText(QStringLiteral("自动"));
    trainRows->setValue(0);
    trainRows->setToolTip(QStringLiteral("自动模式下按当前视口车次密集程度动态分配 1–4 层，也可手动固定每侧层数"));
    auto* stopNodeMode = new QComboBox(display->parentWidget());
    stopNodeMode_ = stopNodeMode;
    stopNodeMode->setObjectName(QStringLiteral("stopNodeModeCombo"));
    stopNodeMode->addItem(QStringLiteral("仅交互时显示"), 0);
    stopNodeMode->addItem(QStringLiteral("仅选中车次显示"), 1);
    stopNodeMode->addItem(QStringLiteral("全部显示"), 2);
    stopNodeMode->addItem(QStringLiteral("始终隐藏"), 3);
    auto* trainForm = new QFormLayout;
    trainForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    trainForm->addRow(QStringLiteral("车次号"), trainMode);
    trainForm->addRow(QStringLiteral("避让层数"), trainRows);
    trainForm->addRow(QStringLiteral("停车节点"), stopNodeMode);
    display->addLayout(trainForm);
    addSection(QStringLiteral("跨线标注"));
    display->addWidget(showExternalLabelsCheck_);
    auto* externalMode = new QComboBox(display->parentWidget());
    externalLabelMode_ = externalMode;
    externalMode->setObjectName(QStringLiteral("externalLabelModeCombo"));
    externalMode->setAccessibleName(QStringLiteral("跨线文字显示范围"));
    externalMode->addItem(QStringLiteral("仅选中及悬停"), 0);
    externalMode->addItem(QStringLiteral("全部"), 1);
    display->addWidget(externalMode);
    connect(showExternalLabelsCheck_, &QCheckBox::toggled, externalMode, &QWidget::setEnabled);

    zoomOutBtn_ = new QToolButton(topBarFrame);
    zoomOutBtn_->setText(QStringLiteral("时间-"));
    zoomOutBtn_->setToolTip(QStringLiteral("缩小时间轴比例 (Ctrl+滚轮)"));
    zoomInBtn_ = new QToolButton(topBarFrame);
    zoomInBtn_->setText(QStringLiteral("时间+"));
    zoomInBtn_->setToolTip(QStringLiteral("放大时间轴比例 (Ctrl+滚轮)"));
    zoomYOutBtn_ = new QToolButton(topBarFrame);
    zoomYOutBtn_->setText(QStringLiteral("站距-"));
    zoomYOutBtn_->setToolTip(QStringLiteral("缩小车站纵轴间距 (Alt+滚轮)"));
    zoomYInBtn_ = new QToolButton(topBarFrame);
    zoomYInBtn_->setText(QStringLiteral("站距+"));
    zoomYInBtn_->setToolTip(QStringLiteral("放大车站纵轴间距 (Alt+滚轮)"));
    fitAllBtn_ = new QToolButton(topBarFrame);
    fitAllBtn_->setText(QStringLiteral("适应全图"));
    exportPngBtn_ = new QPushButton(QStringLiteral("导出 PNG"), topBarFrame);
    exportPngBtn_->setToolTip(QStringLiteral("将当前运行图导出为 PNG 图片"));

    auto* zoomRow = new QHBoxLayout();
    zoomRow->addWidget(zoomOutBtn_);
    zoomRow->addWidget(zoomInBtn_);
    zoomRow->addWidget(zoomYOutBtn_);
    zoomRow->addWidget(zoomYInBtn_);
    tools->addLayout(zoomRow);
    tools->addWidget(fitAllBtn_);
    tools->addWidget(exportPngBtn_);
    tools->addWidget(backToNetworkBtn_);
    auto* tip = new QLabel(QStringLiteral("拖动时刻节点 · Shift 顺延后续站\nAlt 精调至秒"), topBarFrame);
    tools->addWidget(tip);

    diagramConfigCombo_ = new QComboBox(topBarFrame);
    diagramConfigCombo_->setMinimumWidth(160);
    diagramConfigCombo_->setMaximumWidth(260);
    diagramConfigCombo_->setToolTip(
        QStringLiteral("选择已保存的运行图视图配置（含纵轴路径、时间范围与缩放位置）"));

    saveDiagramConfigBtn_ = new QPushButton(QStringLiteral("保存视图"), topBarFrame);
    saveDiagramConfigBtn_->setToolTip(
        QStringLiteral("将当前纵轴、时间范围与缩放偏移更新到当前选中视图"));
    newDiagramConfigBtn_ = new QPushButton(QStringLiteral("另存视图"), topBarFrame);
    newDiagramConfigBtn_->setToolTip(
        QStringLiteral("将当前运行图纵轴、时间范围与缩放偏移另存为新视图"));
    renameDiagramConfigBtn_ = new QPushButton(QStringLiteral("重命名"), topBarFrame);
    renameDiagramConfigBtn_->setToolTip(QStringLiteral("重命名当前选中的运行图视图"));
    deleteDiagramConfigBtn_ = new QPushButton(QStringLiteral("删除"), topBarFrame);
    deleteDiagramConfigBtn_->setToolTip(QStringLiteral("删除当前选中的运行图视图"));

    views->addWidget(diagramConfigCombo_);
    views->addWidget(saveDiagramConfigBtn_);
    views->addWidget(newDiagramConfigBtn_);
    views->addWidget(renameDiagramConfigBtn_);
    views->addWidget(deleteDiagramConfigBtn_);
    for (auto* button : {saveDiagramConfigBtn_, newDiagramConfigBtn_, renameDiagramConfigBtn_,
                         deleteDiagramConfigBtn_, exportPngBtn_, backToNetworkBtn_}) {
        if (auto* menu = qobject_cast<QMenu*>(button->window())) {
            connect(button, &QPushButton::clicked, menu, &QWidget::hide);
        }
    }
    root->addWidget(topBarFrame);

    auto* body = new QHBoxLayout;
    root->addLayout(body, 1);

    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    auto* rail = new QFrame(this);
    auto* railLayout = new QVBoxLayout(rail);
    railLayout->setContentsMargins(0, 5, 0, 0);
    railLayout->setSpacing(2);
    body->addWidget(rail);
    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(false);
    body->addWidget(mainSplitter_, 1);

    // 每个编辑页独立滚动，避免内容最小宽度撑开分栏。
    editorPane_ = new QWidget(mainSplitter_);
    editorPane_->setObjectName(QStringLiteral("editorPane"));
    editorPane_->setMinimumWidth(220);
    mainSplitter_->addWidget(editorPane_);
    auto* editorLayout = new QVBoxLayout(editorPane_);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->setSpacing(0);
    auto* titleBar = new QFrame(editorPane_);
    titleBar->setObjectName(QStringLiteral("editorTitleBar"));
    titleBar->setStyleSheet(QStringLiteral(
        "QFrame#editorTitleBar { background: #F8FAFC; border-bottom: 1px solid #E2E8F0; }"
        "QLabel { color: #1E293B; font-weight: 600; }"
        "QToolButton { color: #475569; border: none; padding: 3px 6px; border-radius: 4px; }"
        "QToolButton:hover, QToolButton:focus { color: #E60033; background: #FDE6EB; }"));
    auto* titleLayout = new QHBoxLayout(titleBar);
    titleLayout->setContentsMargins(9, 2, 5, 2);
    editorTitle_ = new QLabel(titleBar);
    titleLayout->addWidget(editorTitle_, 1);
    editorMaximizeBtn_ = new QToolButton(titleBar);
    editorMaximizeBtn_->setObjectName(QStringLiteral("editorMaximizeBtn"));
    editorMaximizeBtn_->setText(QStringLiteral("最大化"));
    titleLayout->addWidget(editorMaximizeBtn_);
    connect(editorMaximizeBtn_, &QToolButton::clicked, this, [this] {
        setEditorMaximized(!editorMaximized_);
    });
    auto* editorCollapse = new QToolButton(titleBar);
    editorCollapse->setObjectName(QStringLiteral("editorCollapseBtn"));
    editorCollapse->setArrowType(Qt::LeftArrow);
    editorCollapse->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    editorCollapse->setText(QStringLiteral("收起"));
    editorCollapse->setToolTip(QStringLiteral("收起左侧编辑栏"));
    editorCollapse->setAccessibleName(editorCollapse->toolTip());
    editorCollapse->setFocusPolicy(Qt::StrongFocus);
    titleLayout->addWidget(editorCollapse);
    connect(editorCollapse, &QToolButton::clicked, this, &SchedulingWorkbench::collapseEditor);
    editorLayout->addWidget(titleBar);
    leftTabs_ = new QTabWidget(editorPane_);
    leftTabs_->setDocumentMode(true);
    leftTabs_->tabBar()->hide();
    editorLayout->addWidget(leftTabs_, 1);
    auto addEditor = [this](QWidget* page, const QString& title) {
        auto* scroll = new QScrollArea(leftTabs_);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(page);
        leftTabs_->addTab(scroll, title);
        return scroll;
    };

    diagramCanvas_ = new DiagramCanvasWidget(mainSplitter_);
    diagramCanvas_->setMinimumSize(180, 140);
    diagramCanvas_->installEventFilter(this);
    setupDiagramEmptyGuideCard();
    mainSplitter_->addWidget(diagramCanvas_);
    mainSplitter_->setStretchFactor(0, 0);
    mainSplitter_->setStretchFactor(1, 1);
    editorPane_->hide();

    lineTable_ = new LineTimetableWidget(diagramCanvas_, leftTabs_);
    axisTimetableTable_ = lineTable_->view();
    lineTabWidget_ = addEditor(lineTable_, QStringLiteral("时刻表"));
    connect(lineTable_, &LineTimetableWidget::clearPinnedRequested,
            this, &SchedulingWorkbench::clearCompareTrains);

    trainsPage_ = new TrainsPage(bridge_, leftTabs_, PanelMode::Managed);
    trainsTabWidget_ = addEditor(trainsPage_, QStringLiteral("车次"));
    trainTypesPage_ = new TrainTypesPage(bridge_, leftTabs_, PanelMode::Managed);
    trainTypesTabWidget_ = addEditor(trainTypesPage_, QStringLiteral("种别"));
    globalConflictPanel_ = new GlobalConflictPanel(bridge_, leftTabs_, PanelMode::Managed);
    conflictTabWidget_ = addEditor(globalConflictPanel_, QStringLiteral("冲突"));
    stationTimetablePage_ = new StationTimetablePage(bridge_, leftTabs_, PanelMode::Managed);
    stationTabWidget_ = addEditor(stationTimetablePage_, QStringLiteral("单站"));

    auto* schedTab = new QWidget(leftTabs_);
    schedTab->setObjectName(QStringLiteral("scheduleEditor"));
    schedTab->setStyleSheet(QStringLiteral(
        "QWidget#scheduleEditor { background: white; }"
        "QWidget#scheduleEditor > QPushButton { color: #334155; background: white;"
        " border: 1px solid #CBD5E1; border-radius: 4px; padding: 3px 4px; }"
        "QWidget#scheduleEditor > QPushButton:hover { background: #F1F5F9; }"
        "QWidget#scheduleEditor > QPushButton:disabled { color: #94A3B8; background: #F8FAFC; }"
        "QTableWidget#scheduleStops { border: 1px solid #E2E8F0; gridline-color: #E2E8F0;"
        " alternate-background-color: #F8FAFC; selection-background-color: #FDE6EB; selection-color: #1E293B; }"
        "QTableWidget#scheduleStops QHeaderView::section { background: #F1F5F9; color: #334155;"
        " border: none; border-right: 1px solid #E2E8F0; padding: 4px 3px; }"));
    auto* schedLayout = new QVBoxLayout(schedTab);
    schedLayout->setContentsMargins(6, 6, 6, 6);
    schedLayout->setSpacing(4);

    // 目标车次选择行
    auto* targetRow = new QHBoxLayout();
    targetRow->setSpacing(4);
    targetRow->addWidget(new QLabel(QStringLiteral("列车:"), schedTab));
    schedTrainPicker_ = new TrainPickerWidget(bridge_, schedTab);
    schedTrainPicker_->setEmptyPlaceholder(QStringLiteral("选择目标列车"));
    schedTrainPicker_->setMinimumWidth(140);
    targetRow->addWidget(schedTrainPicker_, 1);
    schedLayout->addLayout(targetRow);

    auto makeToggle = [schedTab](const QString& text) {
        auto* button = new QToolButton(schedTab);
        button->setText(text);
        button->setArrowType(Qt::RightArrow);
        button->setCheckable(true);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setAutoRaise(true);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setStyleSheet(QStringLiteral(
            "QToolButton { text-align: left; font-weight: 600; color: #334155; padding: 2px 4px; border: none; }"
            "QToolButton:hover, QToolButton:checked { color: #E60033; }"));
        return button;
    };
    trainPropsToggleBtn_ = makeToggle(QStringLiteral("车次属性"));
    trainPropsToggleBtn_->setObjectName("trainPropsToggleBtn");
    schedLayout->addWidget(trainPropsToggleBtn_);
    auto* properties = new QWidget(schedTab);
    auto* form = new QFormLayout(properties);
    form->setContentsMargins(4, 2, 4, 4);
    form->setSpacing(4);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    numberEdit_ = new QLineEdit(properties);
    nameEdit_ = new QLineEdit(properties);
    typeEdit_ = new QComboBox(properties);
    formationEdit_ = new QLineEdit(properties);
    directionEdit_ = new QLineEdit(properties);
    numberEdit_->setObjectName("trainNumberEdit");
    nameEdit_->setObjectName("trainNameEdit");
    typeEdit_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    form->addRow(QStringLiteral("车次号"), numberEdit_);
    form->addRow(QStringLiteral("列车名"), nameEdit_);
    form->addRow(QStringLiteral("种别"), typeEdit_);
    form->addRow(QStringLiteral("编组备注"), formationEdit_);
    form->addRow(QStringLiteral("方向标签"), directionEdit_);
    templateOnlyCheck_ = new QCheckBox(QStringLiteral("仅作模板"), properties);
    templateOnlyCheck_->setToolTip(
        QStringLiteral("勾选后该车次仅作基底模板，不在运行图与车站时刻表绘制"));
    syncWithBaseCheck_ = new QCheckBox(QStringLiteral("随基底同步"), properties);
    syncWithBaseCheck_->setToolTip(
        QStringLiteral("勾选后当基底列车停站或时刻变更时自动同步本车次"));
    auto* templateRow = new QHBoxLayout;
    templateRow->addWidget(templateOnlyCheck_);
    templateRow->addWidget(syncWithBaseCheck_);
    form->addRow(templateRow);
    const bool showTemplateUi = isTemplateTrainManualUiEnabled();
    templateOnlyCheck_->setVisible(showTemplateUi);
    syncWithBaseCheck_->setVisible(showTemplateUi);
    savePropertiesBtn_ = new QPushButton(QStringLiteral("保存属性"), properties);
    savePropertiesBtn_->setObjectName("savePropertiesBtn");
    form->addRow(savePropertiesBtn_);
    connect(savePropertiesBtn_, &QPushButton::clicked, this, &SchedulingWorkbench::saveTrainProperties);
    properties->hide();
    schedLayout->addWidget(properties);
    connect(trainPropsToggleBtn_, &QToolButton::toggled, this, [this, properties](bool expanded) {
        trainPropsToggleBtn_->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
        properties->setVisible(expanded);
    });

    paramToggleBtn_ = makeToggle(QStringLiteral("高级推算参数"));
    paramContentWidget_ = new QWidget(schedTab);
    auto* paramForm = new QFormLayout(paramContentWidget_);
    paramForm->setContentsMargins(4, 2, 4, 4);
    paramForm->setSpacing(4);

    auto* anchorRow = new QHBoxLayout;
    anchorRow->setSpacing(4);
    anchorModeCombo_ = new QComboBox(schedTab);
    anchorModeCombo_->addItem(QStringLiteral("按始发正向推算"), false);
    anchorModeCombo_->addItem(QStringLiteral("按终到反向倒推"), true);
    anchorTimeEdit_ = new QLineEdit(QStringLiteral("08:00"), schedTab);
    anchorTimeEdit_->setMaximumWidth(86);
    anchorTimeEdit_->setPlaceholderText(QStringLiteral("08:00"));
    anchorTimeEdit_->setObjectName("planAnchorTime");
    anchorTimeEdit_->setToolTip(QStringLiteral("基准时刻"));
    defaultDwellSpin_ = new QSpinBox(schedTab);
    defaultDwellSpin_->setToolTip(QStringLiteral("默认停站时长"));
    defaultDwellSpin_->setRange(0, 3600);
    defaultDwellSpin_->setSingleStep(15);
    defaultDwellSpin_->setValue(AppSettings::instance().defaultDwellSeconds());
    defaultDwellSpin_->setSuffix(QStringLiteral(" s"));

    penaltySpin_ = new QSpinBox(paramContentWidget_);
    penaltySpin_->setRange(0, 600);
    penaltySpin_->setSingleStep(5);
    penaltySpin_->setValue(30);
    penaltySpin_->setSuffix(QStringLiteral(" s"));

    defaultDwellSpin_->setObjectName("planDefaultDwell");
    anchorRow->addWidget(anchorModeCombo_, 1);
    anchorRow->addWidget(anchorTimeEdit_);
    anchorRow->addWidget(new QLabel(QStringLiteral("停站"), schedTab));
    anchorRow->addWidget(defaultDwellSpin_);
    schedLayout->addLayout(anchorRow);
    schedLayout->addWidget(paramToggleBtn_);
    paramForm->addRow(QStringLiteral("起停附加"), penaltySpin_);
    fallbackRunSpin_ = new QSpinBox(paramContentWidget_);
    fallbackRunSpin_->setRange(30, 7200);
    fallbackRunSpin_->setSingleStep(30);
    fallbackRunSpin_->setValue(180);
    fallbackRunSpin_->setSuffix(QStringLiteral(" s"));

    factorOverrideSpin_ = new QDoubleSpinBox(paramContentWidget_);
    factorOverrideSpin_->setRange(0.0, 5.0);
    factorOverrideSpin_->setSingleStep(0.05);
    factorOverrideSpin_->setDecimals(2);
    factorOverrideSpin_->setSpecialValueText(QStringLiteral("沿用种别"));
    factorOverrideSpin_->setValue(0.0);

    roundingCombo_ = new QComboBox(paramContentWidget_);
    roundingCombo_->addItem(QStringLiteral("1s"), 1);
    roundingCombo_->addItem(QStringLiteral("15s"), 15);
    roundingCombo_->addItem(QStringLiteral("30s"), 30);
    roundingCombo_->addItem(QStringLiteral("60s"), 60);
    roundingCombo_->setCurrentIndex(2);

    fallbackRunSpin_->setToolTip(QStringLiteral("区间缺少运行时分时采用此值"));
    paramForm->addRow(QStringLiteral("默认区间用时"), fallbackRunSpin_);
    paramForm->addRow(QStringLiteral("运行系数覆盖"), factorOverrideSpin_);
    paramForm->addRow(QStringLiteral("取整步长:"), roundingCombo_);

    schedLayout->addWidget(paramContentWidget_);
    paramContentWidget_->setVisible(false);

    connect(paramToggleBtn_, &QToolButton::toggled,
            this, &SchedulingWorkbench::setParamSectionExpanded);

    // 停站预设工具栏
    auto* presetRow = new QHBoxLayout();
    presetRow->setSpacing(4);
    auto* presetAllStopBtn = new QPushButton(QStringLiteral("全停"), schedTab);
    presetAllStopBtn->setToolTip(QStringLiteral("将全程各站均设为停车"));
    auto* presetByTypeBtn = new QPushButton(QStringLiteral("种别"), schedTab);
    presetByTypeBtn->setToolTip(QStringLiteral("按列车种别默认停站等级设定停站"));
    minLevelSpin_ = new QSpinBox(schedTab);
    minLevelSpin_->setRange(0, 10);
    minLevelSpin_->setValue(3);
    minLevelSpin_->setPrefix(QStringLiteral("Lv>="));
    auto* presetLevelApplyBtn = new QPushButton(QStringLiteral("应用"), schedTab);
    presetLevelApplyBtn->setToolTip(QStringLiteral("按设定车站等级阈值设定停站"));
    auto* presetEndpointsBtn = new QPushButton(QStringLiteral("首末停"), schedTab);
    presetEndpointsBtn->setToolTip(QStringLiteral("仅首末两站停车，中间站通过"));

    presetRow->addWidget(presetAllStopBtn);
    presetRow->addWidget(presetByTypeBtn);
    presetRow->addWidget(presetEndpointsBtn);
    presetRow->addWidget(minLevelSpin_);
    presetRow->addWidget(presetLevelApplyBtn);
    schedLayout->addLayout(presetRow);

    connect(presetAllStopBtn, &QPushButton::clicked, this, [this]() { onApplyStopPreset(0); });
    connect(presetByTypeBtn, &QPushButton::clicked, this, [this]() { onApplyStopPreset(1); });
    connect(presetLevelApplyBtn, &QPushButton::clicked, this, [this]() { onApplyStopPreset(2); });
    connect(presetEndpointsBtn, &QPushButton::clicked, this, [this]() { onApplyStopPreset(3); });

    // 单站停站表搜索与过滤栏
    auto* planFilterRow = new QHBoxLayout();
    planFilterRow->setSpacing(4);
    planStationSearchEdit_ = new QLineEdit(schedTab);
    planStationSearchEdit_->setPlaceholderText(QStringLiteral("搜索站名、副站名或等级"));
    planStationSearchEdit_->setClearButtonEnabled(true);
    planStopFilterCombo_ = new QComboBox(schedTab);
    planStopFilterCombo_->addItem(QStringLiteral("全部站"), 0);
    planStopFilterCombo_->addItem(QStringLiteral("仅停车"), 1);
    planStopFilterCombo_->addItem(QStringLiteral("仅通过"), 2);
    planStopFilterCombo_->addItem(QStringLiteral("仅无时刻"), 3);
    planStopFilterCombo_->addItem(QStringLiteral("仅 Lv>=3 大站"), 4);
    planFilterRow->addWidget(planStationSearchEdit_, 1);
    planFilterRow->addWidget(planStopFilterCombo_);
    schedLayout->addLayout(planFilterRow);

    // 仅调整可视列顺序，编辑及数据刷新仍使用 PlanColumn 逻辑索引。
    planTable_ = new QTableWidget(schedTab);
    planTable_->setObjectName(QStringLiteral("scheduleStops"));
    planTable_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    planTable_->setColumnCount(PlanColumnCount);
    planTable_->setHorizontalHeaderLabels({
        QStringLiteral("序"),
        QStringLiteral("车站"),
        QStringLiteral("停站类型"),
        QStringLiteral("停站(s)"),
        QStringLiteral("区间(s)"),
        QStringLiteral("线网"),
        QStringLiteral("站台"),
        QStringLiteral("锁定"),
        QStringLiteral("到达"),
        QStringLiteral("出发")
    });
    planTable_->verticalHeader()->setVisible(false);
    planTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    planTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    planTable_->setAlternatingRowColors(true);
    planTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    auto* planHeader = planTable_->horizontalHeader();
    planHeader->moveSection(planHeader->visualIndex(PlanArrival), 2);
    planHeader->moveSection(planHeader->visualIndex(PlanDeparture), 3);
    planHeader->setSectionResizeMode(QHeaderView::ResizeToContents);
    planHeader->setSectionResizeMode(PlanStation, QHeaderView::Interactive);
    planTable_->setColumnWidth(PlanStation, 106);
    planTable_->setMinimumHeight(220);
    schedLayout->addWidget(planTable_, 1);

    planPreviewDebounceTimer_ = new QTimer(this);
    planPreviewDebounceTimer_->setInterval(150);
    planPreviewDebounceTimer_->setSingleShot(true);
    connect(planPreviewDebounceTimer_, &QTimer::timeout, this, &SchedulingWorkbench::flushPlanPreviewNow);
    planPreviewBar_ = new QWidget(schedTab);
    planPreviewBar_->setObjectName("planPreviewBar");
    auto* previewRow = new QGridLayout(planPreviewBar_);
    previewRow->setContentsMargins(0, 0, 0, 0);
    previewRow->setSpacing(3);
    previewRow->setColumnStretch(0, 1);
    planPreviewStatusLabel_ = new QLabel(planPreviewBar_);
    planPreviewStatusLabel_->setObjectName("planPreviewStatusLabel");
    planPreviewStatusLabel_->setWordWrap(true);
    previewRow->addWidget(planPreviewStatusLabel_, 0, 0);
    planPreviewConflictList_ = new QListWidget(planPreviewBar_);
    planPreviewConflictList_->setObjectName("planPreviewConflictList");
    planPreviewConflictList_->setFixedHeight(56);
    planPreviewConflictList_->setMinimumWidth(0);
    planPreviewConflictList_->setTextElideMode(Qt::ElideRight);
    planPreviewConflictList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    previewRow->addWidget(planPreviewConflictList_, 1, 0, 1, 2);
    planPreviewRefreshBtn_ = new QPushButton(QStringLiteral("重新预览"), planPreviewBar_);
    planPreviewRefreshBtn_->setObjectName("planPreviewRefreshBtn");
    previewRow->addWidget(planPreviewRefreshBtn_, 0, 1);
    connect(planPreviewRefreshBtn_, &QPushButton::clicked, this, &SchedulingWorkbench::previewPlan);
    connect(planPreviewConflictList_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        auto index = static_cast<std::size_t>(planPreviewConflictList_->row(item));
        for (const auto* group : {&previewDiff_.resolved, &previewDiff_.introduced, &previewDiff_.persisting}) {
            if (index < group->size()) {
                const auto conflict = group->at(index);
                locateConflict(conflict);
                return;
            }
            index -= group->size();
        }
    });
    schedLayout->addWidget(planPreviewBar_);
    planPreviewBar_->hide();
    planTabWidget_ = addEditor(schedTab, QStringLiteral("自动推算排图"));

    // 摘要和写入操作固定在排图页滚动区之外。
    auto* footer = new QFrame(editorPane_);
    footer->setObjectName("planFooterBar");
    footer->setStyleSheet(QStringLiteral("QFrame#planFooterBar { background: white; border-top: 1px solid #E2E8F0; }"
                                         "QPushButton { padding: 4px 3px; }"));
    editorLayout->addWidget(footer);
    footer->hide();
    connect(leftTabs_, &QTabWidget::currentChanged, footer, [this, footer] {
        footer->setVisible(leftTabs_->currentWidget() == planTabWidget_);
    });
    auto* footerLayout = new QVBoxLayout(footer);
    footerLayout->setContentsMargins(6, 4, 6, 5);
    footerLayout->setSpacing(4);
    planSummaryLabel_ = new QLabel(QStringLiteral("请选择一趟已配置路径的列车。"), footer);
    planSummaryLabel_->setWordWrap(true);
    planSummaryLabel_->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));
    planSummaryLabel_->setObjectName("planSummaryLabel");
    footerLayout->addWidget(planSummaryLabel_);
    previewPlanBtn_ = new QPushButton(QStringLiteral("预览推算"), footer);
    previewPlanBtn_->setObjectName("previewPlanBtn");
    cancelPlanBtn_ = new QPushButton(QStringLiteral("取消修改"), footer);
    cancelPlanBtn_->setObjectName("cancelPlanBtn");
    cancelPlanBtn_->setEnabled(false);
    connect(previewPlanBtn_, &QPushButton::clicked, this, &SchedulingWorkbench::previewPlan);
    connect(cancelPlanBtn_, &QPushButton::clicked, this, [this] {
        clearSchedulePreview();
        planCache_.erase(currentTrainId_);
        setPlanDirty(false);
        repopulateSchedTrainCombo();
        loadPlanForTrain(currentTrainId_);
    });
    applyPlanBtn_ = new QPushButton(QStringLiteral("写入时刻表"), footer);
    applyPlanBtn_->setToolTip(QStringLiteral("按当前停站与参数推算并写入列车时刻表"));
    applyPlanBtn_->setStyleSheet(QStringLiteral(
        "QPushButton:enabled { font-weight: 600; color: white; background: #E60033; border-color: #E60033; }"
        "QPushButton:hover { background: #C9002C; }"));
    batchScheduleBtn_ = new QPushButton(QStringLiteral("批量排图"), footer);
    batchScheduleBtn_->setToolTip(QStringLiteral("按周期发车间隔批量排图"));
    reverseReturnBtn_ = new QPushButton(QStringLiteral("对向回程"), footer);
    reverseReturnBtn_->setToolTip(QStringLiteral("生成对向折返/回程车次与时刻表"));
    applyPlanBtn_->setObjectName("applyPlanBtn");
    auto* generateRow = new QHBoxLayout;
    generateRow->addWidget(batchScheduleBtn_);
    generateRow->addWidget(reverseReturnBtn_);
    footerLayout->addLayout(generateRow);
    auto* applyRow = new QHBoxLayout;
    applyRow->addWidget(previewPlanBtn_);
    applyRow->addWidget(applyPlanBtn_);
    applyRow->addWidget(cancelPlanBtn_);
    footerLayout->addLayout(applyRow);

    batchPanel_ = new BatchGeneratePanel(bridge_, {}, true, leftTabs_, PanelMode::Managed);
    batchRenumberBtn_ = batchPanel_->renumberButton();
    // 嵌入左栏时上下排列配置与预览，独立弹窗仍沿用双栏。
    if (auto* columns = qobject_cast<QBoxLayout*>(batchPanel_->layout())) {
        columns->setDirection(QBoxLayout::TopToBottom);
        if (auto* config = batchPanel_->findChild<QScrollArea*>(Qt::FindDirectChildrenOnly))
            config->setMinimumHeight(config->widget()->minimumSizeHint().height());
    }
    batchTabWidget_ = addEditor(batchPanel_, QStringLiteral("批量排图"));
    connect(batchPanel_, &BatchGeneratePanel::baseTrainSelected, this, [this](const core::TrainID& id) {
        if (!switchEditingTrain(id)) batchPanel_->setBaseTrainId(currentTrainId_);
    });
    connect(batchPanel_, &BatchGeneratePanel::reverseReturnRequested, this, [this] {
        if (switchEditingTrain(batchPanel_->currentBaseTrainId())) onReverseReturnDialog();
    });
    connect(batchPanel_, &BatchGeneratePanel::batchRenumberRequested, this, [this] {
        if (auto* ext = activeSupportExtension(); ext && bridge_)
            ext->openBatchRenumberDialog(bridge_, this);
    });
    connect(batchPanel_, &BatchGeneratePanel::trainsGenerated, this,
            [this](const std::vector<core::TrainID>& ids) {
        emit statusHintChanged(QStringLiteral("已批量生成 %1 趟车次（可一步撤销）").arg(ids.size()), false);
    });

    auto* routePage = new QWidget(leftTabs_);
    auto* routeTabLayout = new QVBoxLayout(routePage);
    routeTabLayout->setContentsMargins(4, 4, 4, 4);
    routeTabLayout->setSpacing(4);
    pickRouteOnNetworkBtn_ = new QPushButton(QStringLiteral("在线路图画布交互选点"), routePage);
    routePanel_ = new RoutePanel(bridge_, nullptr, routePage, PanelMode::Managed);
    routeTabLayout->addWidget(pickRouteOnNetworkBtn_);
    routeTabLayout->addWidget(routePanel_, 1);
    routeTabWidget_ = addEditor(routePage, QStringLiteral("路径"));

    const auto barStyle = QStringLiteral(
        "QFrame { background: white; }"
        "QToolButton { color: #334155; border: none; background: white; font-weight: 500; }"
        "QToolButton:hover { background: #F1F5F9; }"
        "QToolButton:checked { color: #E60033; background: #FDE6EB; font-weight: 600; }");
    rail->setStyleSheet(barStyle + QStringLiteral(
        "QFrame { border-right: 1px solid #E2E8F0; }"
        "QToolButton { padding: 4px 2px 3px 0; border-left: 3px solid transparent; font-size: 12px; color: #475569; }"
        "QToolButton:checked { border-left-color: #E60033; }"));

    auto addRailButton = [rail, railLayout](const QString& name, const QString& text, IconId icon) {
        auto* button = new QToolButton(rail);
        button->setObjectName(name);
        button->setText(text);
        button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        button->setIcon(IconFactory::make(icon, QColor("#475569"), QColor("#E60033")));
        button->setIconSize(QSize(18, 18));
        button->setFixedSize(56, 48);
        button->setCursor(Qt::PointingHandCursor);
        button->setToolTip(text);
        button->setCheckable(true);
        railLayout->addWidget(button);
        return button;
    };
    constexpr IconId editorIcons[]{IconId::WorkspaceScheduling, IconId::DrawerTrains,
                                   IconId::DrawerTrainTypes, IconId::DrawerValidation,
                                   IconId::DrawerStationTimetable};
    for (int i = 0; i < 5; ++i) {
        if (i == 3) railLayout->addStretch(1);
        auto* button = addRailButton(QStringLiteral("editorPage%1Btn").arg(i), leftTabs_->tabText(i), editorIcons[i]);
        editorButtons_.push_back(button);
        connect(button, &QToolButton::clicked, this, [this, i](bool checked) {
            if (checked && leftTabs_->widget(i) == conflictTabWidget_) showGlobalConflictTab();
            else if (checked) showEditorPage(i);
            else collapseEditor();
        });
    }
    editorMoreBtn_ = addRailButton("editorMoreBtn", QStringLiteral("更多"), IconId::DrawerRoutes);
    editorMoreBtn_->setPopupMode(QToolButton::InstantPopup);
    auto* more = new QMenu(editorMoreBtn_);
    editorMoreBtn_->setMenu(more);
    more->addAction(QStringLiteral("自动推算排图"), this, &SchedulingWorkbench::showSchedulePlanPage)
        ->setObjectName("moreSchedulePlanAction");
    more->addAction(QStringLiteral("批量排图"), this, &SchedulingWorkbench::showBatchGeneratePage)
        ->setObjectName("moreBatchGenerateAction");
    more->addAction(QStringLiteral("进阶路径配置"), this, &SchedulingWorkbench::showRouteConfigPage)
        ->setObjectName("moreRouteConfigAction");
    more->addSeparator();
    more->addAction(QStringLiteral("区间时分标定…"), this, [this] {
        RunTimeCalibrationDialog dialog(bridge_, this);
        dialog.exec();
    })->setObjectName("moreCalibrationAction");
    connect(leftTabs_, &QTabWidget::currentChanged, this, &SchedulingWorkbench::syncEditorButtons);

    const auto& layout = AppSettings::instance().workbenchLayout();
    editorWidth_ = layout.editorWidth;
    leftTabs_->setCurrentIndex(std::clamp(layout.editorPage, 0, leftTabs_->count() - 1));
    connect(mainSplitter_, &QSplitter::splitterMoved, this, [this] {
        updateStationAlignmentAvailability();
        editorWidth_ = editorPane_->width();
        rememberLayout();
    });
    connect(trainMode, &QComboBox::currentIndexChanged, diagramCanvas_, &DiagramCanvasWidget::setTrainLabelMode);
    connect(trainRows, &QSpinBox::valueChanged, diagramCanvas_, &DiagramCanvasWidget::setTrainLabelRows);
    connect(externalMode, &QComboBox::currentIndexChanged, diagramCanvas_, &DiagramCanvasWidget::setExternalLabelMode);
    connect(stopNodeMode, &QComboBox::currentIndexChanged, diagramCanvas_, &DiagramCanvasWidget::setStopNodeMode);
    diagramCanvas_->setTrainLabelMode(trainMode->currentIndex());
    diagramCanvas_->setTrainLabelRows(trainRows->value());
    diagramCanvas_->setExternalLabelMode(externalMode->currentIndex());
    diagramCanvas_->setStopNodeMode(stopNodeMode->currentIndex());
}

void SchedulingWorkbench::rememberLayout() {
    if (!focusSnapshot_ && !stationFullscreen_)
        AppSettings::instance().setWorkbenchLayout(
            {editorWidth_, leftTabs_->currentIndex()});
}

void SchedulingWorkbench::updateStationAlignmentAvailability() {
    if (!lineTable_->stationAlignEnabled()) return;
    if (editorPane_->isHidden() || editorMaximized_ || leftTabs_->currentWidget() != lineTabWidget_ ||
        diagramCanvas_->isHidden() || stationFullscreen_) {
        lineTable_->setStationAlignEnabled(false);
        return;
    }
    lineTable_->syncStationAlignment();
    QTimer::singleShot(0, lineTable_, [line = lineTable_] {
        if (line->stationAlignEnabled()) line->syncStationAlignment();
    });
}

void SchedulingWorkbench::enterStationFullscreen(const core::StationID& stationId) {
    ensureCurrent();
    if (stationFullscreen_) {
        if (!stationId.empty()) stationTimetablePage_->selectStation(stationId);
        return;
    }
    diagramCanvas_->cancelActiveDrag();
    lineTable_->setStationAlignEnabled(false);
    stationFullscreen_ = StationFullscreenSnapshot{
        !editorPane_->isHidden(), editorMaximized_, editorWidth_, leftTabs_->currentIndex(),
        mainSplitter_->sizes(),
        diagramCanvas_->horizontalScrollOffset(), diagramCanvas_->verticalScrollOffset(),
        axisTimetableTable_->currentIndex(), axisTimetableTable_->horizontalScrollBar()->value(),
        axisTimetableTable_->verticalScrollBar()->value(), stationTimetablePage_->viewState()};
    if (!stationId.empty()) stationTimetablePage_->selectStation(stationId);
    diagramCanvas_->hide();
    editorButtons_.front()->parentWidget()->hide();
    editorTitle_->parentWidget()->hide();
    leftTabs_->setCurrentWidget(stationTabWidget_);
    editorPane_->show();
    stationTimetablePage_->setFullscreenMode(true);
    exitFocusShortcut_->setEnabled(true);
    stationTimetablePage_->fullscreenButton()->setFocus();
    updateStationAlignmentAvailability();
}

void SchedulingWorkbench::leaveStationFullscreen() {
    finishStationFullscreen(true);
    updateStationAlignmentAvailability();
}

void SchedulingWorkbench::finishStationFullscreen(bool restoreContent) {
    if (!stationFullscreen_) return;
    auto view = std::move(*stationFullscreen_);
    stationFullscreen_.reset();
    exitFocusShortcut_->setEnabled(focusSnapshot_.has_value());
    stationTimetablePage_->setFullscreenMode(false);
    editorButtons_.front()->parentWidget()->show();
    editorTitle_->parentWidget()->show();
    editorWidth_ = view.editorWidth;
    editorMaximized_ = view.editorMaximized;
    leftTabs_->setCurrentIndex(view.editorTab);
    editorPane_->setVisible(view.editorVisible);
    syncEditorButtons();
    diagramCanvas_->setVisible(!view.editorMaximized);
    layout()->activate();
    syncConflictAnalysis();
    QCoreApplication::sendPostedEvents(mainSplitter_, QEvent::LayoutRequest);
    mainSplitter_->setSizes(view.horizontalSizes);
    if (!restoreContent) return;
    stationTimetablePage_->restoreViewState(view.station);
    if (axisTimetableTable_->currentIndex() != view.currentIndex)
        axisTimetableTable_->setCurrentIndex(view.currentIndex);
    axisTimetableTable_->horizontalScrollBar()->setValue(view.scrollX);
    axisTimetableTable_->verticalScrollBar()->setValue(view.scrollY);
    diagramCanvas_->setHorizontalScrollOffset(view.panX);
    diagramCanvas_->setVerticalScrollOffset(view.panY);
}

void SchedulingWorkbench::setEditorMaximized(bool maximized) {
    if (maximized) lineTable_->setStationAlignEnabled(false);
    const double savedPanX = diagramCanvas_->horizontalScrollOffset();
    const double savedPanY = diagramCanvas_->verticalScrollOffset();
    editorMaximized_ = maximized;
    lineTable_->setMaximized(maximized);
    diagramCanvas_->setVisible(!maximized);
    editorMaximizeBtn_->setText(maximized ? QStringLiteral("还原") : QStringLiteral("最大化"));
    if (!maximized && !editorPane_->isHidden()) {
        QCoreApplication::sendPostedEvents(mainSplitter_, QEvent::LayoutRequest);
        const int total = mainSplitter_->width() > 300
                              ? mainSplitter_->width()
                              : std::max(this->width() - 60, 900);
        const int available = std::max(1, total - mainSplitter_->handleWidth());
        const int baseWidth = this->width() > 360 ? this->width() : total;
        const int maxWidth = std::max(220, available - 180);
        const int defaultWidth = std::min(maxWidth, std::clamp(baseWidth * 31 / 100, 360, 900));
        const int width = editorWidth_ > 0 ? std::clamp(editorWidth_, 220, maxWidth) : defaultWidth;
        mainSplitter_->setSizes({width, std::max(180, available - width)});
        diagramCanvas_->setHorizontalScrollOffset(savedPanX);
        diagramCanvas_->setVerticalScrollOffset(savedPanY);
    }
    updateStationAlignmentAvailability();
}

void SchedulingWorkbench::collapseEditor() {
    const double panX = diagramCanvas_->horizontalScrollOffset();
    const double panY = diagramCanvas_->verticalScrollOffset();
    setEditorMaximized(false);
    const int index = leftTabs_->currentIndex();
    auto* button = index >= 0 && index < static_cast<int>(editorButtons_.size())
                       ? editorButtons_[index] : editorMoreBtn_;
    editorPane_->hide();
    syncEditorButtons();
    syncConflictAnalysis();
    diagramCanvas_->setHorizontalScrollOffset(panX);
    diagramCanvas_->setVerticalScrollOffset(panY);
    button->setFocus();
    updateStationAlignmentAvailability();
}

void SchedulingWorkbench::syncEditorButtons() {
    const int current = leftTabs_->currentIndex();
    const bool open = !editorPane_->isHidden();
    editorTitle_->setText(leftTabs_->tabText(current));
    for (int i = 0; i < static_cast<int>(editorButtons_.size()); ++i)
        editorButtons_[i]->setChecked(open && current == i);
    editorMoreBtn_->setChecked(open && (leftTabs_->currentWidget() == planTabWidget_ ||
                                       leftTabs_->currentWidget() == batchTabWidget_ ||
                                       leftTabs_->currentWidget() == routeTabWidget_));
}

void SchedulingWorkbench::showSchedulePlanPage() {
    showEditorPage(leftTabs_->indexOf(planTabWidget_));
}

void SchedulingWorkbench::showBatchGeneratePage() {
    showEditorPage(leftTabs_->indexOf(batchTabWidget_));
}

void SchedulingWorkbench::showRouteConfigPage() {
    showEditorPage(leftTabs_->indexOf(routeTabWidget_));
}

void SchedulingWorkbench::setAiDraftBadges(const app::AiDraftBadgeSummary& badges) {
    setAiDraftDot(editorButtons_[0],badges.timetableEntry);
    setAiDraftDot(editorButtons_[1],badges.trainsEntry);
    setAiDraftDot(editorButtons_[2],badges.typesEntry);
    setAiDraftDot(editorButtons_[3],badges.conflictsEntry);
}

void SchedulingWorkbench::focusAiDeparture(core::ServiceTime departure) {
    const core::ServiceTime start{std::max<int64_t>(0,departure.seconds-600)};
    const core::ServiceTime end{departure.seconds+1800};
    QSignalBlocker blocker(timeRangeCombo_);
    if (timeRangeCombo_->findData(3) < 0)
        timeRangeCombo_->addItem(QStringLiteral("车次时段"),3);
    timeRangeCombo_->setCurrentIndex(timeRangeCombo_->findData(3));
    diagramCanvas_->setTimeRange(core::ServiceTime{0},core::ServiceTime{
        std::max<int64_t>({86400,diagramCanvas_->timeEnd().seconds,displayData_.maxDataTimeSeconds,end.seconds})});
    diagramCanvas_->fitTimeWindow(start,end);
}

void SchedulingWorkbench::showTrainInTimetable(const core::TrainID& trainId) {
    ensureCurrent();
    if (!bridge_ || trainId.empty() || bridge_->document().trains.count(trainId) == 0) {
        return;
    }
    planCache_.erase(trainId);
    selectTrainForScheduling(trainId);
    selectTrainAxis(trainId);
    showEditorPage(leftTabs_->indexOf(lineTabWidget_));
    if (lineTable_) {
        if (!lineTable_->scrollToTrain(trainId)) {
            emit statusHintChanged(QStringLiteral("该车次已被当前线路表筛选隐藏"), false);
        }
    }
    if (diagramCanvas_) {
        diagramCanvas_->setSelectedTrainId(trainId);
    }
}

void SchedulingWorkbench::showTrainTypesPage() {
    showEditorPage(leftTabs_->indexOf(trainTypesTabWidget_));
}

void SchedulingWorkbench::showEditorPage(int index) {
    ensureCurrent();
    if (index < 0 || index >= leftTabs_->count()) return;
    if (isStationFullscreenActive()) leaveStationFullscreen();
    leftTabs_->setCurrentIndex(index);
    // 宿主窗口尚未显示时，程序跳转同样需要可读的页面。
    if (!isVisible()) {
        auto* page = leftTabs_->currentWidget();
        if (page == trainsTabWidget_) trainsPage_->ensureCurrent();
        else if (page == trainTypesTabWidget_) trainTypesPage_->ensureCurrent();
        else if (page == stationTabWidget_) stationTimetablePage_->ensureCurrent();
        else if (page == batchTabWidget_) batchPanel_->ensureCurrent();
        else if (page == routeTabWidget_) routePanel_->ensureCurrent();
    }
    if (editorPane_->isHidden()) {
        editorPane_->show();
        setEditorMaximized(false);
    }
    syncEditorButtons();
    syncConflictAnalysis();
    rememberLayout();
    updateStationAlignmentAvailability();
}

void SchedulingWorkbench::connectSignals() {
    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, &SchedulingWorkbench::onDataChanged);
        connect(bridge_, &QtSessionBridge::documentReset,
                this, &SchedulingWorkbench::onDocumentReset);
    }

    // 顶部控制栏
    connect(axisModeCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &SchedulingWorkbench::onAxisModeComboChanged);
    connect(lineCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &SchedulingWorkbench::onLineComboChanged);
    connect(axisTrainPicker_, &TrainPickerWidget::currentTrainChanged,
            this, &SchedulingWorkbench::onAxisTrainChanged);
    connect(findCustomAxisBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onFindCustomAxis);
    connect(customNetCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (!populating_ && !customOriginCombo_->currentData().toString().isEmpty() &&
            !customDestCombo_->currentData().toString().isEmpty()) {
            onFindCustomAxis();
        }
    });
    connect(customOriginPickBtn_, &QToolButton::clicked, this, [this]() {
        openCustomStationPicker(customOriginCombo_, QStringLiteral("选择自定义起点站"));
    });
    connect(customDestPickBtn_, &QToolButton::clicked, this, [this]() {
        openCustomStationPicker(customDestCombo_, QStringLiteral("选择自定义终点站"));
    });
    connect(customCandidateCombo_, &QComboBox::currentTextChanged,
            customCandidateCombo_, &QWidget::setToolTip);
    connect(customCandidateCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &SchedulingWorkbench::onCustomCandidateChanged);
    connect(oppositeTrackCheck_, &QCheckBox::toggled,
            this, &SchedulingWorkbench::onOppositeTrackToggled);
    connect(parallelNetsCheck_, &QCheckBox::toggled,
            this, &SchedulingWorkbench::onParallelNetsToggled);
    connect(invertAxisBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onInvertAxisClicked);
    exitFocusShortcut_ = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    exitFocusShortcut_->setContext(Qt::WindowShortcut);
    connect(exitFocusShortcut_, &QShortcut::activated, this, [this]() {
        if (diagramCanvas_->isDraggingNode()) return diagramCanvas_->cancelActiveDrag();
        if (lineTable_ && lineTable_->isEditing()) {
            if (auto* editor = lineTable_->view()->findChild<QLineEdit*>("axisTimeEditor")) editor->close();
            return;
        }
        if (stationFullscreen_) return leaveStationFullscreen();
        leaveTrainFocus(true);
    });
    connect(focusTrainBtn_, &QPushButton::clicked, this, [this]() {
        if (focusSnapshot_) leaveTrainFocus(true);
        else focusCurrentTrain(false);
    });
    updateTrainFocusControls();
    connect(timeRangeCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &SchedulingWorkbench::onTimeRangeChanged);
    connect(proportionalYCheck_, &QCheckBox::toggled,
            this, &SchedulingWorkbench::onProportionalYToggled);
    connect(minuteLabelsCheck_, &QCheckBox::toggled,
            this, &SchedulingWorkbench::onMinuteLabelsToggled);
    connect(conflictCheck_, &QCheckBox::toggled,
            this, &SchedulingWorkbench::onConflictToggled);
    connect(showDepotsAction_, &QAction::toggled, this, [this]() { rebuildDisplayData(false); });
    connect(showSignalBoxesCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        if (diagramCanvas_) {
            diagramCanvas_->setShowSignalBoxes(checked);
        }
        rebuildDisplayData(false);
    });
    connect(showExternalLabelsCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        if (diagramCanvas_) {
            diagramCanvas_->setShowExternalLabels(checked);
        }
    });

    connect(zoomOutBtn_, &QToolButton::clicked, this, [this]() {
        diagramCanvas_->zoomXBy(0.8);
    });
    connect(zoomInBtn_, &QToolButton::clicked, this, [this]() {
        diagramCanvas_->zoomXBy(1.25);
    });
    connect(zoomYOutBtn_, &QToolButton::clicked, this, [this]() {
        diagramCanvas_->zoomYBy(0.8);
    });
    connect(zoomYInBtn_, &QToolButton::clicked, this, [this]() {
        diagramCanvas_->zoomYBy(1.25);
    });
    connect(fitAllBtn_, &QToolButton::clicked, this, [this]() {
        QSignalBlocker blocker(timeRangeCombo_);
        timeRangeCombo_->setCurrentIndex(timeRangeCombo_->findData(2));
        timeRangeCombo_->removeItem(timeRangeCombo_->findData(3));
        diagramCanvas_->resetZoom();
        diagramCanvas_->fitToTrains();
    });
    connect(exportPngBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onExportPng);
    connect(diagramConfigCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &SchedulingWorkbench::onDiagramConfigComboChanged);
    connect(diagramConfigCombo_, qOverload<int>(&QComboBox::activated),
            this, [this](int index) {
                if (populating_ || index < 0 || !diagramConfigCombo_) {
                    return;
                }
                const core::DiagramID did = QtSessionBridge::fromQString(
                    diagramConfigCombo_->itemData(index).toString());
                if (!did.empty() && did == currentDiagramConfigId_) {
                    applyDiagramConfig(did);
                }
            });
    connect(saveDiagramConfigBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onSaveDiagramConfig);
    connect(newDiagramConfigBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onNewDiagramConfig);
    connect(renameDiagramConfigBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onRenameDiagramConfig);
    connect(deleteDiagramConfigBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onDeleteDiagramConfig);
    connect(backToNetworkBtn_, &QPushButton::clicked, this, [this]() {
        if (confirmDiscardOrSavePlan(QStringLiteral("返回线路图工作台"))) {
            emit switchToNetworkRequested();
        }
    });

    // 排图面板
    connect(schedTrainPicker_, &TrainPickerWidget::currentTrainChanged,
            this, &SchedulingWorkbench::onSchedTrainChanged);
    connect(templateOnlyCheck_, &QCheckBox::toggled,
            this, &SchedulingWorkbench::onTemplateOnlyToggled);
    connect(syncWithBaseCheck_, &QCheckBox::toggled,
            this, &SchedulingWorkbench::onSyncWithBaseToggled);

    connect(anchorModeCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) { onPlanParamsChanged(); });
    connect(anchorTimeEdit_, &QLineEdit::textChanged,
            this, &SchedulingWorkbench::onPlanParamsChanged);
    connect(defaultDwellSpin_, qOverload<int>(&QSpinBox::valueChanged),
            this, [this](int) { onPlanParamsChanged(); });
    connect(penaltySpin_, qOverload<int>(&QSpinBox::valueChanged),
            this, [this](int) { onPlanParamsChanged(); });
    connect(fallbackRunSpin_, qOverload<int>(&QSpinBox::valueChanged),
            this, [this](int) { onPlanParamsChanged(); });
    connect(factorOverrideSpin_, qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { onPlanParamsChanged(); });
    connect(roundingCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) { onPlanParamsChanged(); });

    connect(planTable_, &QTableWidget::itemChanged,
            this, &SchedulingWorkbench::onPlanTableItemChanged);
    connect(planTable_, &QTableWidget::customContextMenuRequested,
            this, &SchedulingWorkbench::onPlanTableContextMenu);
    connect(planStationSearchEdit_, &QLineEdit::textChanged,
            this, [this](const QString&) { applyPlanTableFilter(); });
    connect(planStopFilterCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) { applyPlanTableFilter(); });

    connect(applyPlanBtn_, &QPushButton::clicked,
            this, [this]() { applyCurrentSchedulePlan(); });
    connect(batchScheduleBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::showBatchGeneratePage);
    connect(reverseReturnBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onReverseReturnDialog);

    // 嵌入列车列表、构路面板联动
    connect(trainsPage_, &TrainsPage::trainSelected,
            this, [this](const QString& trainIdQ) {
                const core::TrainID tid = QtSessionBridge::fromQString(trainIdQ);
                if (populating_ || tid.empty()) return;
                if (switchEditingTrain(tid)) {
                    if (!focusSnapshot_) focusCurrentTrain(true);
                } else {
                    ScopedBoolGuard guard(populating_);
                    trainsPage_->selectTrain(currentTrainId_);
                }
            });
    connect(trainsPage_, &TrainsPage::editTimetableRequested,
            this, [this](const QString& trainIdQ) {
                emit openTimetableDialogRequested(trainIdQ, QString());
            });
    connect(trainsPage_, &TrainsPage::showOnNetworkMapRequested,
            this, &SchedulingWorkbench::showTrainRouteOnNetworkRequested);
    connect(trainsPage_, &TrainsPage::editTrainRouteRequested,
            this, [this](const QString& trainIdQ) {
                showRouteConfigPage();
                routePanel_->loadTrainForEditing(QtSessionBridge::fromQString(trainIdQ));
            });

    connect(pickRouteOnNetworkBtn_, &QPushButton::clicked, this, [this]() {
        const core::TrainID tid =
            !currentTrainId_.empty() ? currentTrainId_ : schedTrainPicker_->currentTrainId();
        emit requestPickRouteOnNetwork(QtSessionBridge::toQString(tid));
    });
    connect(routePanel_, &RoutePanel::routeCommitted,
            this, [this](const QString& trainIdQ) {
                showTrainInTimetable(QtSessionBridge::fromQString(trainIdQ));
            });

    // 运行图画布与时刻表联动
    connect(diagramCanvas_, &DiagramCanvasWidget::trainCompareToggleRequested, this,
            [this](const QString& id) { toggleTrainComparePin(id.toStdString()); });
    connect(diagramCanvas_, &DiagramCanvasWidget::trainClicked,
            this, &SchedulingWorkbench::onCanvasTrainClicked);
    connect(diagramCanvas_, &DiagramCanvasWidget::trainLocationClicked, this,
            [this](const QString& train, const QString& occ, const QString& station, int field) {
        if (QtSessionBridge::fromQString(train) != currentTrainId_) return;
        if (syncingTrainSelection_ || !lineTable_->syncWithDiagramEnabled() || lineTable_->isEditing()) return;
        ScopedBoolGuard guard(syncingTrainSelection_);
        const auto tid = QtSessionBridge::fromQString(train);
        if (!lineTable_->scrollToCell(tid, QtSessionBridge::fromQString(occ),
                                      QtSessionBridge::fromQString(station), field) &&
            std::any_of(displayData_.timetableColumns.begin(), displayData_.timetableColumns.end(),
                        [&](const auto& column) { return column.trainId == tid; }))
            emit statusHintChanged(QStringLiteral("该车次已被当前线路表筛选隐藏"), false);
    });
    connect(diagramCanvas_, &DiagramCanvasWidget::trainDoubleClicked,
            this, &SchedulingWorkbench::onCanvasTrainDoubleClicked);
    connect(diagramCanvas_, &DiagramCanvasWidget::trainContextMenuRequested, this,
            [this](const QString& trainIdQ, const QPoint& globalPos) {
                if (!bridge_ || trainIdQ.isEmpty()) return;
                const core::TrainID tid = QtSessionBridge::fromQString(trainIdQ);
                if (bridge_->document().trains.count(tid) == 0) return;
                auto* menu = new QMenu(this);
                menu->setObjectName(QStringLiteral("diagramTrainContextMenu"));
                menu->setAttribute(Qt::WA_DeleteOnClose);
                menu->addAction(QStringLiteral("在线路图查看路径"), this, [this, trainIdQ] {
                    emit showTrainRouteOnNetworkRequested(trainIdQ);
                });
                menu->addAction(QStringLiteral("打开完整时刻表编辑器…"), this, [this, trainIdQ] {
                    emit openTimetableDialogRequested(trainIdQ, QString());
                });
                menu->addAction(QStringLiteral("自动推算排图…"), this, [this, tid] {
                    if (switchEditingTrain(tid)) showSchedulePlanPage();
                });
                menu->addSeparator();
                menu->addAction(
                    isTrainPinnedForCompare(tid) ? QStringLiteral("取消图上高亮")
                                                 : QStringLiteral("加入图上高亮"),
                    this, [this, tid] { toggleTrainComparePin(tid); });
                menu->popup(globalPos);
            });
    connect(stationTimetablePage_, &StationTimetablePage::fullscreenToggleRequested, this,
            [this](bool enabled) {
        if (enabled) enterStationFullscreen();
        else leaveStationFullscreen();
    });
    connect(diagramCanvas_, &DiagramCanvasWidget::stationContextMenuRequested, this,
            [this](const QString& id, const QPoint& pos) {
        auto* menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->addAction(QStringLiteral("单站全屏时刻表…"), this, [this, id] {
            enterStationFullscreen(QtSessionBridge::fromQString(id));
        });
        menu->addAction(QStringLiteral("在左侧查看单站时刻表"), this, [this, id] {
            onCanvasStationClicked(id);
        });
        menu->popup(pos);
    });
    connect(diagramCanvas_, &DiagramCanvasWidget::trainNodeDragPreviewChanged, this,
            [this](const QString& id, const QString& occ, bool arrival, qint64 delta, bool cascade) {
        applyCanvasDrag(id, occ, arrival, delta, cascade, true);
    });
    connect(diagramCanvas_, &DiagramCanvasWidget::trainNodeDragPreviewEnded,
            lineTable_, &LineTimetableWidget::clearDragPreview);
    connect(lineTable_, &LineTimetableWidget::cellLocationSelected, this,
            [this](const core::TrainID& id, const core::OccurrenceID& occ, const core::StationID&, int field) {
        if (!lineTable_->syncWithDiagramEnabled()) return;
        if (occ.empty()) diagramCanvas_->clearHighlightedOccurrence();
        else diagramCanvas_->setHighlightedOccurrence(id, occ, field);
    });
    connect(lineTable_, &LineTimetableWidget::syncWithDiagramToggled, this, [this](bool enabled) {
        if (!enabled) diagramCanvas_->clearHighlightedOccurrence();
    });
    connect(diagramCanvas_, &DiagramCanvasWidget::stationClicked,
            this, &SchedulingWorkbench::onCanvasStationClicked);
    connect(diagramCanvas_, &DiagramCanvasWidget::axisHopNetClicked,
            this, &SchedulingWorkbench::onCanvasAxisHopNetClicked);
    connect(diagramCanvas_, &DiagramCanvasWidget::hoveredInfoChanged, this,
            [this](const QString& text) { emit statusHintChanged(text, false); });
    connect(diagramCanvas_, &DiagramCanvasWidget::trainNodeTimeDragged,
            this, &SchedulingWorkbench::onCanvasNodeTimeDragged);

    auto& settings = AppSettings::instance();
    connect(&settings, &AppSettings::settingsChanged, this,
            [this, level = settings.effectiveConflictLevel(),
             seconds = settings.conflictSafetyHeadwaySeconds()]() mutable {
        const auto& current = AppSettings::instance();
        if (level == current.effectiveConflictLevel() &&
            seconds == current.conflictSafetyHeadwaySeconds()) return;
        level = current.effectiveConflictLevel();
        seconds = current.conflictSafetyHeadwaySeconds();
        if (workspaceActive_) rebuildDisplayData(false);
        else pending_.display = true;
    });
    connect(lineTable_, &LineTimetableWidget::trainSelectedInTable, this,
            [this](const core::TrainID& tid) {
        if (populating_ || syncingTrainSelection_ || !lineTable_->syncWithDiagramEnabled()) return;
        ScopedBoolGuard guard(syncingTrainSelection_);
        diagramCanvas_->setSelectedTrainId(tid);
    });
    connect(leftTabs_, &QTabWidget::currentChanged, this, &SchedulingWorkbench::updateStationAlignmentAvailability);
    connect(lineTable_, &LineTimetableWidget::stationAlignToggled, this, [this](bool enabled) {
        if (!enabled) {
            emit statusHintChanged(QStringLiteral("已关闭站序对齐，恢复比例纵轴"), false);
            return;
        }
        updateStationAlignmentAvailability();
        if (!lineTable_->stationAlignEnabled())
            emit statusHintChanged(QStringLiteral("请并排显示时刻表和运行图后再开启站序对齐"), false);
    });
    connect(lineTable_, &LineTimetableWidget::hint, this, &SchedulingWorkbench::statusHintChanged);
    connect(lineTable_, &LineTimetableWidget::editRequested, this,
            &SchedulingWorkbench::onAxisTimetableCellDoubleClicked);
    connect(lineTable_, &LineTimetableWidget::copyTrainRequested, this, &SchedulingWorkbench::copyAxisTrain);
    connect(lineTable_, &LineTimetableWidget::pasteTrainRequested, this, &SchedulingWorkbench::pasteAxisTrain);
    connect(lineTable_, &LineTimetableWidget::trainHeaderMenuRequested, this,
            &SchedulingWorkbench::onAxisHeaderMenu);
    connect(lineTable_, &LineTimetableWidget::addEmptyTrainRequested, this,
            [this](bool oppositeDirection) { insertEmptyTrainOnAxis(oppositeDirection); });
    connect(axisTimetableTable_, &QTableView::clicked, this, [this](const QModelIndex& x) {
        const auto id = QtSessionBridge::fromQString(x.data(Qt::UserRole).toString());
        if (!id.empty()) diagramCanvas_->setSelectedTrainId(id);
    });
    axisTimetableTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(axisTimetableTable_, &QTableView::customContextMenuRequested, this,
            &SchedulingWorkbench::onAxisTrackMenu);
    connect(axisTimetableTable_->horizontalHeader(), &QHeaderView::sectionDoubleClicked,
            this, [this](int col) {
        const auto id = lineTable_->model()->headerData(col, Qt::Horizontal, Qt::UserRole).toString();
        if (!id.isEmpty()) openEditTrainInfoDialog(QtSessionBridge::fromQString(id));
    });
    connect(stationTimetablePage_, &StationTimetablePage::openTrainTimetableRequested,
            this, &SchedulingWorkbench::openTimetableDialogRequested);
    if (globalConflictPanel_) {
        connect(globalConflictPanel_, &GlobalConflictPanel::jumpToConflictRequested,
                this, &SchedulingWorkbench::jumpToConflict);
        connect(leftTabs_, &QTabWidget::currentChanged, this, &SchedulingWorkbench::syncConflictAnalysis);
        connect(globalConflictPanel_, &GlobalConflictPanel::filteredConflictsChanged,
                this, &SchedulingWorkbench::refreshConflictCanvas);
        connect(diagramCanvas_, &DiagramCanvasWidget::conflictViewportChanged,
                this, &SchedulingWorkbench::syncConflictVisibility);
        connect(globalConflictPanel_, &GlobalConflictPanel::selectedConflictChanged, this,
                [this](const QString& key) {
            if (conflictAnalysisActive_) diagramCanvas_->setSelectedConflictKey(key);
        });
        connect(globalConflictPanel_, &GlobalConflictPanel::locateConflictRequested,
                this, &SchedulingWorkbench::locateConflict);
        connect(globalConflictPanel_, &GlobalConflictPanel::assistFixRequested, this,
                [this](const logic::GlobalConflict& conflict, const logic::ConflictCheckOptions& options) {
            auto* ext = activeSupportExtension();
            if (!ext || !bridge_) return;
            SupportAssistFixHost host;
            host.bridge = bridge_;
            host.parentWindow = window();
            const QPointer<SchedulingWorkbench> self(this);
            host.applyPreview = [self](const auto& overrides, const auto& diff, const QString& title) {
                if (!self) return;
                if (self->isPlanPreviewActive()) self->clearSchedulePreview();
                self->applySchedulePreview(overrides, diff, title);
            };
            host.clearPreview = [self] {
                if (self && self->previewSource_ == PreviewSource::ExternalAssist)
                    self->clearSchedulePreview();
            };
            host.locateConflict = [self](const auto& c) { if (self) self->locateConflict(c); };
            host.onProposalApplied = [self](const std::string& key) {
                if (!self) return;
                self->clearSchedulePreview();
                auto* panel = self->globalConflictPanel_;
                panel->refreshAll();
                if (panel->selectNextUnresolvedConflictAfter(key)) {
                    if (auto next = panel->selectedConflict()) self->locateConflict(*next);
                }
            };
            ext->openNonModalConflictAssistFix(host, conflict, options);
        });
        connect(globalConflictPanel_, &GlobalConflictPanel::returnOriginRequested,
                this, &SchedulingWorkbench::returnFromConflictOrigin);
        connect(globalConflictPanel_, &GlobalConflictPanel::adjustTrainRequested,
                this, &SchedulingWorkbench::adjustConflictTrain);
        connect(globalConflictPanel_, &GlobalConflictPanel::compareConflictRequested,
                this, &SchedulingWorkbench::enterConflictCompare);
        connect(globalConflictPanel_, &GlobalConflictPanel::exitCompareRequested,
                this, &SchedulingWorkbench::exitConflictCompare);
        connect(diagramCanvas_, &DiagramCanvasWidget::conflictClicked, this, [this](const QString& key) {
            if (conflictAnalysisActive_) globalConflictPanel_->selectConflictByKey(key);
        });
    }
}

QString SchedulingWorkbench::diagramToolHint() const {
    return conflictAnalysisActive_
        ? QStringLiteral("单击冲突区域或徽标查看原因（重叠处可拆开选择），选中后可定位、调整或对比双方")
        : QStringLiteral("单击运行线选车，双击编辑时刻表，拖动选中车次的节点调时");
}

void SchedulingWorkbench::syncConflictAnalysis() {
    const bool active = !editorPane_->isHidden() && leftTabs_->currentWidget() == conflictTabWidget_;
    if (conflictAnalysisActive_ == active) return;
    conflictAnalysisActive_ = active;
    globalConflictPanel_->setCanvasActive(active && workspaceActive_);
    if (active) refreshConflictCanvas();
    else diagramCanvas_->setConflictAnalysis(false, {});
    emit statusHintChanged(QString(), false);
    emit diagramToolHintChanged(diagramToolHint());
}

void SchedulingWorkbench::syncConflictVisibility() {
    if (!conflictAnalysisActive_ || (!workspaceActive_ && !syncingConflictCanvas_)) return;
    globalConflictPanel_->setCanvasVisibility(diagramCanvas_->axisVisibleConflictKeys(),
                                              diagramCanvas_->viewportVisibleConflictKeys());
}

void SchedulingWorkbench::refreshConflictCanvas() {
    if (!conflictAnalysisActive_ || syncingConflictCanvas_) return;
    ScopedBoolGuard guard(syncingConflictCanvas_);
    // setConflictAnalysis 同步发出 conflictViewportChanged，先更新可见集合再取选中行。
    diagramCanvas_->setConflictAnalysis(true, globalConflictPanel_->canvasConflicts());
    const auto c = globalConflictPanel_->selectedConflict();
    diagramCanvas_->setSelectedConflictKey(c ? QtSessionBridge::toQString(c->conflictKey) : QString{});
}

void SchedulingWorkbench::rememberConflictOrigin() {
    if (conflictOriginSnapshot_) return;
    saveAxisView(conflictOriginSnapshot_.emplace());
    globalConflictPanel_->setCanReturnOrigin(true, QtSessionBridge::toQString(currentAxis_.title));
}

void SchedulingWorkbench::locateConflict(const logic::GlobalConflict& c) {
    if (editorMaximized_) setEditorMaximized(false);
    const auto start = diagramCanvas_->timeStart().seconds;
    const auto end = diagramCanvas_->timeEnd().seconds;
    auto onCurrentAxis = [&] {
        if (diagramCanvas_->axisVisibleConflictKeys().count(c.conflictKey)) return true;
        // 新增冲突没有已保存的冲突图元，按实物区间或车站定位，避免无谓换轴。
        if (previewSource_ == PreviewSource::None || !hasValidAxis_) return false;
        if (!c.stationId.empty())
            return std::any_of(currentAxis_.occurrences.begin(), currentAxis_.occurrences.end(),
                               [&](const auto& occ) { return occ.stationId == c.stationId; });
        auto contains = [&](const auto& ids) {
            return !c.sectionId.empty() && std::find(ids.begin(), ids.end(), c.sectionId) != ids.end();
        };
        return contains(currentAxis_.sectionIds) ||
               (oppositeTrackCheck_->isChecked() &&
                std::any_of(currentAxis_.oppositeSectionIds.begin(),
                            currentAxis_.oppositeSectionIds.end(), contains));
    };
    if (!onCurrentAxis()) {
        rememberConflictOrigin();
        if (const auto* line = globalConflictPanel_->targetLine(c)) selectLineAxis(line->id);
        if (!onCurrentAxis())
            selectTrainAxis(bridge_->document().trains.count(c.trainA) ? c.trainA : c.trainB);
    }
    const core::ServiceTime until{c.endSeconds + 600};
    diagramCanvas_->setTimeRange(core::ServiceTime{std::min<int64_t>(0, start)},
        core::ServiceTime{std::max<int64_t>({86400, end, diagramCanvas_->timeEnd().seconds,
                                             displayData_.maxDataTimeSeconds, until.seconds})});
    diagramCanvas_->fitTimeWindow(core::ServiceTime{std::max<int64_t>(0, c.startSeconds - 600)}, until);
    refreshConflictCanvas();
    globalConflictPanel_->selectConflictByKey(QtSessionBridge::toQString(c.conflictKey));
}

void SchedulingWorkbench::returnFromConflictOrigin() {
    if (!conflictOriginSnapshot_) return;
    const auto view = std::move(*conflictOriginSnapshot_);
    conflictOriginSnapshot_.reset();
    globalConflictPanel_->setCanReturnOrigin(false);
    restoreAxisControls(view);
    restoreAxisView(view);
}

void SchedulingWorkbench::adjustConflictTrain(const QString& trainId, const QString& occId,
                                               const QString& stationId) {
    const auto tid = QtSessionBridge::fromQString(trainId);
    const auto oid = QtSessionBridge::fromQString(occId);
    if (!switchEditingTrain(tid)) return;
    showEditorPage(leftTabs_->indexOf(lineTabWidget_));
    if (editorMaximized_) setEditorMaximized(false);
    auto* table = lineTable_->view();
    if (lineTable_->scrollToCell(tid, oid, QtSessionBridge::fromQString(stationId)) &&
        (oid.empty() || table->currentIndex().data(LineTimetableModel::Occurrence).toString() == occId)) {
        diagramCanvas_->setHighlightedOccurrence(tid, oid);
        table->setFocus();
    } else {
        emit openTimetableDialogRequested(trainId, occId);
    }
}

void SchedulingWorkbench::enterConflictCompare(const logic::GlobalConflict& c) {
    if (!conflictCompareSnapshot_) {
        auto& view = conflictCompareSnapshot_.emplace();
        saveAxisView(view);
        view.pinnedTrains = pinnedCompareTrains_;
        view.pinnedOnly = lineTable_->pinnedOnlyEnabled();
        view.currentTrainId = currentTrainId_;
        view.editorVisible = !editorPane_->isHidden();
        view.editorTab = leftTabs_->currentIndex();
        view.editorMaximized = editorMaximized_;
        view.horizontalSizes = mainSplitter_->sizes();
        view.originBeforeCompare = conflictOriginSnapshot_;
    }
    pinnedCompareTrains_.clear();
    pinTrainsForCompare({c.trainA, c.trainB});
    if (conflictAnalysisActive_) locateConflict(c);
    showEditorPage(leftTabs_->indexOf(lineTabWidget_));
    if (editorMaximized_) setEditorMaximized(false);

    lineTable_->setPinnedOnlyEnabled(true);
    lineTable_->scrollToCell(c.trainA, c.occA, c.stationId);
    globalConflictPanel_->setCompareActive(true);
}

void SchedulingWorkbench::exitConflictCompare() {
    if (!conflictCompareSnapshot_) return;
    const auto target = conflictCompareSnapshot_->currentTrainId;
    if (target != currentTrainId_ && bridge_->document().trains.count(target) && !switchEditingTrain(target)) return;
    if (!conflictCompareSnapshot_) return;
    auto view = std::move(*conflictCompareSnapshot_);
    conflictCompareSnapshot_.reset();
    globalConflictPanel_->setCompareActive(false);
    conflictOriginSnapshot_ = std::move(view.originBeforeCompare);
    globalConflictPanel_->setCanReturnOrigin(conflictOriginSnapshot_.has_value(),
        conflictOriginSnapshot_ ? QtSessionBridge::toQString(conflictOriginSnapshot_->axis.title) : QString{});
    pinnedCompareTrains_ = std::move(view.pinnedTrains);
    refreshCompare();
    lineTable_->setPinnedOnlyEnabled(view.pinnedOnly);
    showEditorPage(view.editorTab);
    if (!view.editorVisible) collapseEditor();
    setEditorMaximized(view.editorMaximized);
    if (view.editorVisible) mainSplitter_->setSizes(view.horizontalSizes);
    restoreAxisControls(view);
    restoreAxisView(view);
}

void SchedulingWorkbench::showGlobalConflictTab() {
    if (isStationFullscreenActive()) leaveStationFullscreen();
    if (editorMaximized_) setEditorMaximized(false);
    showEditorPage(leftTabs_->indexOf(conflictTabWidget_));
    syncConflictAnalysis();
}

void SchedulingWorkbench::jumpToConflict(const QString& trainId,
                                         const QString& sectionId,
                                         const QString& occurrenceId) {
    ensureCurrent();
    if (!bridge_ || trainId.isEmpty()) {
        return;
    }
    const core::TrainID tid = QtSessionBridge::fromQString(trainId);
    if (bridge_->document().trains.count(tid) == 0) {
        return;
    }

    const auto section = QtSessionBridge::fromQString(sectionId);
    const bool outside = !section.empty()
        ? std::find(currentAxis_.sectionIds.begin(), currentAxis_.sectionIds.end(), section) == currentAxis_.sectionIds.end()
        : std::none_of(displayData_.timetableColumns.begin(), displayData_.timetableColumns.end(),
                       [&](const auto& column) { return column.trainId == tid; });
    if (!switchEditingTrain(tid)) return;
    if (outside) rememberConflictOrigin();
    showGlobalConflictTab();

    if (outside) {
        selectTrainAxis(tid);
        fitTrainTimeWindow();
    } else if (!focusSnapshot_) focusCurrentTrain(true);

    if (!occurrenceId.isEmpty()) {
        emit openTimetableDialogRequested(trainId, occurrenceId);
    }
}

bool SchedulingWorkbench::initializeDiagramAxis() {
    if (!bridge_ || !initialAxisPending_ || !currentDiagramConfigId_.empty()) return false;

    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;
    for (int i = 0; i < lineCombo_->count(); ++i) {
        const auto id = QtSessionBridge::fromQString(lineCombo_->itemData(i).toString());
        if (!logic::DiagramService::buildAxisFromLine(net, id).success) continue;
        QSignalBlocker blocker(timeRangeCombo_);
        timeRangeCombo_->setCurrentIndex(timeRangeCombo_->findData(2));
        selectLineAxis(id);
        return true;
    }

    // 空文档可能分批收到列车和路径。保留首次选轴机会，直到有可用路径。
    std::vector<const core::Train*> candidates;
    for (const auto& [id, train] : doc.trains) {
        if (!train.isTemplateOnly && train.route.occurrences.size() >= 2)
            candidates.push_back(&train);
    }
    std::sort(candidates.begin(), candidates.end(), [this](const auto* a, const auto* b) {
        if ((a->id == currentTrainId_) != (b->id == currentTrainId_))
            return a->id == currentTrainId_;
        return std::tie(a->trainNumber, a->id) < std::tie(b->trainNumber, b->id);
    });
    for (const auto* train : candidates) {
        if (!logic::DiagramService::buildAxisFromTrain(net, *train).success) continue;
        currentTrainId_ = train->id;
        schedTrainPicker_->setCurrentTrainId(currentTrainId_, false);
        selectTrainAxis(currentTrainId_);
        fitTrainTimeWindow();
        return true;
    }
    return false;
}

void SchedulingWorkbench::syncFocusRelatedTrains() {
    if (!focusSnapshot_ || !focusModeCombo_ || focusModeCombo_->currentIndex() != 1 ||
        !bridge_ || currentTrainId_.empty()) {
        diagramCanvas_->clearRelatedTrains();
        return;
    }
    diagramCanvas_->setRelatedTrains(logic::DiagramService::analyzeRelatedTrains(
        bridge_->document(), displayData_, currentTrainId_));
}

void SchedulingWorkbench::updateTrainFocusControls() {
    const bool active = focusSnapshot_.has_value();
    exitFocusShortcut_->setEnabled(active || isStationFullscreenActive());
    diagramCanvas_->setTrainFocusActive(active);
    focusModeCombo_->setVisible(active);
    if (!active) focusModeCombo_->setCurrentIndex(0);
    syncFocusRelatedTrains();
    focusTrainBtn_->setText(active ? QStringLiteral("退出聚焦") : QStringLiteral("聚焦车次"));
    focusTrainBtn_->setToolTip(active ? QStringLiteral("恢复聚焦前的视图 (Esc)")
                                      : QStringLiteral("显示当前车次的完整路径和运行时段"));
    focusTrainBtn_->setStyleSheet(active ? QStringLiteral(
        "QPushButton { background: #C90032; color: white; border: 1px solid #B0002C; "
        "border-radius: 4px; padding: 4px 9px; } QPushButton:hover { background: #AF002B; }")
        : QString{});
}

void SchedulingWorkbench::saveAxisView(ConflictOriginSnapshot& view) const {
    // 保存实际投影，按线路或车次重建会丢失逐段切换的线网。
    view.axis = currentAxis_;
    view.valid = hasValidAxis_;
    view.inverted = axisInverted_;
    view.mode = axisModeCombo_->currentIndex();
    view.line = lineCombo_->currentData();
    view.axisTrain = axisTrainPicker_->currentTrainId();
    view.origin = customOriginCombo_->currentData();
    view.destination = customDestCombo_->currentData();
    view.via = customViaCombo_->currentData();
    view.net = customNetCombo_->currentData();
    view.candidate = customCandidateCombo_->currentIndex();
    view.diagram = currentDiagramConfigId_;
    view.range = timeRangeCombo_->currentData().toInt();
    view.start = diagramCanvas_->timeStart();
    view.end = diagramCanvas_->timeEnd();
    view.zoomX = diagramCanvas_->zoomX();
    view.zoomY = diagramCanvas_->zoomY();
    view.panX = diagramCanvas_->horizontalScrollOffset();
    view.panY = diagramCanvas_->verticalScrollOffset();
}

void SchedulingWorkbench::enterTrainFocus() {
    auto& view = focusSnapshot_.emplace();
    saveAxisView(view);
    for (auto* option : {oppositeTrackCheck_, parallelNetsCheck_, proportionalYCheck_,
                         minuteLabelsCheck_, conflictCheck_, showSignalBoxesCheck_, showExternalLabelsCheck_})
        view.displayOptions.emplace_back(option, option->isChecked());
    view.showDepots = showDepotsAction_->isChecked();
    view.trainLabelMode = trainLabelMode_->currentIndex();
    view.trainLabelRows = trainLabelRows_->value();
    view.externalLabelMode = externalLabelMode_->currentIndex();
    view.stopNodeMode = stopNodeMode_->currentIndex();
    view.axisFilter = axisTrainPicker_->filterCriteria();
    view.scheduleFilter = schedTrainPicker_->filterCriteria();
    view.stationSearch = planStationSearchEdit_->text();
    view.stopFilter = planStopFilterCombo_->currentIndex();
    view.editorTab = leftTabs_->currentIndex();
    view.editorVisible = !editorPane_->isHidden();
    view.editorMaximized = editorMaximized_;
    view.editorWidth = editorWidth_;
    view.horizontalSizes = mainSplitter_->sizes();
    updateTrainFocusControls();
}

void SchedulingWorkbench::restoreAxisControls(const ConflictOriginSnapshot& view) {
    ScopedBoolGuard guard(populating_);
    QSignalBlocker mode(axisModeCombo_), candidate(customCandidateCombo_), invert(invertAxisBtn_);
    QSignalBlocker range(timeRangeCombo_);
    axisModeCombo_->setCurrentIndex(view.mode);
    modeInputStack_->setCurrentIndex(view.mode);
    const auto restoreChoice = [](QComboBox* combo, const QVariant& id) {
        QSignalBlocker blocker(combo);
        const int index = combo->findData(id);
        if (index >= 0) combo->setCurrentIndex(index);
    };
    restoreChoice(lineCombo_, view.line);
    restoreChoice(customOriginCombo_, view.origin);
    restoreChoice(customDestCombo_, view.destination);
    restoreChoice(customViaCombo_, view.via);
    restoreChoice(customNetCombo_, view.net);
    customCandidateCombo_->setCurrentIndex(view.candidate);
    axisInverted_ = view.inverted;
    invertAxisBtn_->setChecked(axisInverted_);
    currentDiagramConfigId_ = view.diagram;
    repopulateDiagramConfigCombo();
    const auto& doc = bridge_->document();
    previousAxisTrainId_ = doc.trains.count(view.axisTrain) ? view.axisTrain : core::TrainID{};
    axisTrainPicker_->setCurrentTrainId(previousAxisTrainId_, false);
    if (view.range == 3 && timeRangeCombo_->findData(3) < 0)
        timeRangeCombo_->addItem(QStringLiteral("车次时段"), 3);
    if (view.range != 3) timeRangeCombo_->removeItem(timeRangeCombo_->findData(3));
    timeRangeCombo_->setCurrentIndex(timeRangeCombo_->findData(view.range));
}

void SchedulingWorkbench::leaveTrainFocus(bool restore) {
    if (!focusSnapshot_) return;
    auto view = std::move(*focusSnapshot_);
    focusSnapshot_.reset();
    updateTrainFocusControls();
    if (!restore || !bridge_) return;

    ScopedBoolGuard guard(populating_);
    restoreAxisControls(view);
    axisTrainPicker_->setFilterCriteria(view.axisFilter);
    schedTrainPicker_->setFilterCriteria(view.scheduleFilter);
    filterPlanStations(view.stationSearch, view.stopFilter);
    showDepotsAction_->setChecked(view.showDepots);
    for (const auto& [option, checked] : view.displayOptions) {
        QSignalBlocker blocker(option);
        option->setChecked(checked);
    }
    trainLabelMode_->setCurrentIndex(view.trainLabelMode);
    trainLabelRows_->setValue(view.trainLabelRows);
    externalLabelMode_->setCurrentIndex(view.externalLabelMode);
    stopNodeMode_->setCurrentIndex(view.stopNodeMode);
    externalLabelMode_->setEnabled(showExternalLabelsCheck_->isChecked());

    // 恢复控件尺寸后再还原视口，以免缩放和平移量被临时尺寸截断。
    editorWidth_ = view.editorWidth;
    leftTabs_->setCurrentIndex(view.editorTab);
    editorPane_->setVisible(view.editorVisible);
    syncEditorButtons();
    syncConflictAnalysis();
    setEditorMaximized(view.editorMaximized);
    if (view.editorVisible) mainSplitter_->setSizes(view.horizontalSizes);

    restoreAxisView(view);
}

void SchedulingWorkbench::restoreAxisView(const ConflictOriginSnapshot& view) {
    ScopedBoolGuard guard(populating_);
    const auto& net = bridge_->document().railwayNetwork;
    const bool missingSource =
        (view.axis.mode == logic::DiagramAxisMode::ByLine && lineCombo_->currentData() != view.line) ||
        (view.axis.mode == logic::DiagramAxisMode::ByTrain && previousAxisTrainId_.empty()) ||
        std::any_of(view.axis.sectionIds.begin(), view.axis.sectionIds.end(),
                    [&net](const auto& id) { return !net.getSection(id); });
    if (missingSource) {
        if (view.axis.mode == logic::DiagramAxisMode::ByTrain)
            axisTrainPicker_->setCurrentTrainId(currentTrainId_, false);
        if (view.axis.mode == logic::DiagramAxisMode::CustomOriginDest) {
            customCandidateCombo_->clear();
            customAxes_.clear();
        }
        rebuildAxisAndDisplay(false);
    } else {
        currentAxis_ = view.axis;
        hasValidAxis_ = view.valid;
        rebuildDisplayData(false);
    }
    diagramCanvas_->setTimeRange(view.start, view.end);
    diagramCanvas_->setZoomFactors(view.zoomX, view.zoomY);
    diagramCanvas_->setHorizontalScrollOffset(view.panX);
    diagramCanvas_->setVerticalScrollOffset(view.panY);
    syncConflictVisibility();
}

void SchedulingWorkbench::focusCurrentTrain(bool onlyIfOutsideAxis) {
    if (!bridge_) return;
    if (onlyIfOutsideAxis && lineTable_->syncWithDiagramEnabled()) {
        if (focusSnapshot_) syncFocusRelatedTrains();
        if (!syncingTrainSelection_) {
            ScopedBoolGuard guard(syncingTrainSelection_);
            diagramCanvas_->setSelectedTrainId(currentTrainId_);
        }
        return;
    }
    const auto& columns = displayData_.timetableColumns;
    if (!focusSnapshot_ && onlyIfOutsideAxis && std::any_of(columns.begin(), columns.end(), [this](const auto& col) {
            return col.trainId == currentTrainId_;
        })) {
        if (timeRangeCombo_->currentData().toInt() == 3) fitTrainTimeWindow();
        return;
    }
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end() || it->second.isTemplateOnly ||
        !logic::DiagramService::buildAxisFromTrain(doc.railwayNetwork, it->second).success) {
        if (focusSnapshot_) leaveTrainFocus(true);
        if (!onlyIfOutsideAxis)
            emit statusHintChanged(QStringLiteral("请先选择有完整路径的非模板列车。"), true);
        return;
    }
    if (!onlyIfOutsideAxis && !focusSnapshot_) enterTrainFocus();
    if (editorMaximized_) setEditorMaximized(false);
    setTrainAxisControls(currentTrainId_);
    fitTrainTimeWindow();
}

void SchedulingWorkbench::fitTrainTimeWindow() {
    // 使用运行图投影后的运营日秒数，跨午夜时保留次日的 24+ 小时。
    std::optional<int64_t> first, last;
    for (const auto& run : displayData_.trainRuns) {
        if (run.trainId != currentTrainId_) continue;
        for (const auto& segment : run.segments) {
            for (const auto& point : segment.points) {
                if (!first || point.timeSeconds < *first) first = point.timeSeconds;
                if (!last || point.timeSeconds > *last) last = point.timeSeconds;
            }
        }
    }
    diagramCanvas_->resetZoom();
    if (!first) {
        diagramCanvas_->fitAllStations();
        emit statusHintChanged(QStringLiteral("已显示列车路径，暂无可聚焦的运行时刻。"), false);
        return;
    }
    const auto padding = std::max<int64_t>(600, (*last - *first) / 10);
    const core::ServiceTime windowStart{std::max<int64_t>(0, *first - padding)};
    const core::ServiceTime windowEnd{*last + padding};
    // 车次时段仅用于取景。保留全天、原运营日和同轴其他车次的跨日时刻。
    const auto axisEnd = std::max<int64_t>({86400, diagramCanvas_->timeEnd().seconds,
                                            displayData_.maxDataTimeSeconds, windowEnd.seconds});
    QSignalBlocker blocker(timeRangeCombo_);
    if (timeRangeCombo_->findData(3) < 0)
        timeRangeCombo_->addItem(QStringLiteral("车次时段"), 3);
    timeRangeCombo_->setCurrentIndex(timeRangeCombo_->findData(3));
    diagramCanvas_->setTimeRange(core::ServiceTime{0}, core::ServiceTime{axisEnd});
    diagramCanvas_->fitTimeWindow(windowStart, windowEnd);
    diagramCanvas_->fitAllStations();
}

void SchedulingWorkbench::setWorkspaceActive(bool active) {
    if (workspaceActive_ == active) return;
    workspaceActive_ = active;
    globalConflictPanel_->setCanvasActive(active && conflictAnalysisActive_);
    if (active) {
        ensureCurrent();
        if (conflictAnalysisActive_) globalConflictPanel_->ensureCurrent();
    }
}

void SchedulingWorkbench::refreshAll() {
    refreshWorkspace();
    trainsPage_->refresh();
    routePanel_->refresh();
    stationTimetablePage_->refresh();
}

void SchedulingWorkbench::refreshWorkspace() {
    pending_ = {};
    const auto previousTrain = currentTrainId_;
    repopulateAxisSelectors();
    repopulateDiagramConfigCombo();
    repopulateSchedTrainCombo();
    const bool initialized = initializeDiagramAxis();
    loadPlanForTrain(currentTrainId_);
    if (focusSnapshot_ && previousTrain != currentTrainId_) leaveTrainFocus(true);
    else if (!initialized) rebuildAxisAndDisplay(false);
}

void SchedulingWorkbench::refreshCompare() {
    if (!bridge_ || !lineTable_) return;
    auto& ids = pinnedCompareTrains_;
    const auto& trains = bridge_->document().trains;
    ids.erase(std::remove_if(ids.begin(), ids.end(), [&](const auto& id) { return !trains.count(id); }), ids.end());
    if (ids.empty() && conflictCompareSnapshot_) {
        conflictCompareSnapshot_.reset();
        globalConflictPanel_->setCompareActive(false);
    }
    diagramCanvas_->setPinnedCompareTrains(ids);
    lineTable_->setPinnedTrains(ids);
}

bool SchedulingWorkbench::isTrainPinnedForCompare(const core::TrainID& id) const {
    const auto& ids = pinnedCompareTrains_;
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

void SchedulingWorkbench::pinTrainForCompare(const core::TrainID& id) {
    pinTrainsForCompare({id});
}

void SchedulingWorkbench::pinTrainsForCompare(const std::vector<core::TrainID>& ids) {
    if (!bridge_) return;
    for (const auto& id : ids)
        if (bridge_->document().trains.count(id) && !isTrainPinnedForCompare(id)) pinnedCompareTrains_.push_back(id);
    refreshCompare();
}

void SchedulingWorkbench::unpinTrainForCompare(const core::TrainID& id) {
    auto& ids = pinnedCompareTrains_;
    auto it = std::find(ids.begin(), ids.end(), id);
    if (it != ids.end()) ids.erase(it);
    refreshCompare();
}

void SchedulingWorkbench::toggleTrainComparePin(const core::TrainID& id) {
    if (isTrainPinnedForCompare(id)) unpinTrainForCompare(id);
    else pinTrainForCompare(id);
}

void SchedulingWorkbench::clearCompareTrains() {
    pinnedCompareTrains_.clear();
    refreshCompare();
}

void SchedulingWorkbench::onDocumentReset() {
    copiedAxisTrainId_.reset();
    clearSchedulePreview();
    setPlanDirty(false);
    conflictOriginSnapshot_.reset();
    conflictCompareSnapshot_.reset();
    globalConflictPanel_->setCanReturnOrigin(false);
    globalConflictPanel_->setCompareActive(false);
    lineTable_->setStationAlignEnabled(false);
    updateStationAlignmentAvailability();
    finishStationFullscreen(false);
    diagramCanvas_->cancelActiveDrag();
    diagramCanvas_->clearHighlightedOccurrence();
    clearCompareTrains();
    leaveTrainFocus(false);
    planCache_.clear();
    customAxes_.clear();
    {
        QSignalBlocker blocker(customCandidateCombo_);
        customCandidateCombo_->clear();
        customCandidateCombo_->setToolTip({});
    }
    currentTrainId_.clear();
    currentDiagramConfigId_.clear();
    initialAxisPending_ = true;
    {
        QSignalBlocker modeBlock(axisModeCombo_), rangeBlock(timeRangeCombo_);
        axisModeCombo_->setCurrentIndex(0);
        modeInputStack_->setCurrentIndex(0);
        timeRangeCombo_->setCurrentIndex(0);
        timeRangeCombo_->removeItem(timeRangeCombo_->findData(3));
        diagramCanvas_->resetZoom();
    }
    axisInverted_ = false;
    hasValidAxis_ = false;
    {
        QSignalBlocker blocker(invertAxisBtn_);
        invertAxisBtn_->setChecked(false);
    }
    pending_ = {};
    pending_.full = true;
    if (workspaceActive_) ensureCurrent();
}

void SchedulingWorkbench::onDataChanged(const std::vector<core::DataChangedEvent>& events) {
    if (!bridge_) {
        return;
    }
    bool needAxisRefresh = false;
    bool needDiagramConfigRefresh = false;
    bool needTrainListRefresh = false;
    bool needDisplayRefresh = false;
    bool currentTrainRouteOrDeleted = false;
    bool needPlanTimesRefresh = false;
    bool needNetworkRefresh = false;

    for (const auto& ev : events) {
        switch (ev.entity) {
            case core::DataChangedEvent::EntityType::Line:
            case core::DataChangedEvent::EntityType::Station:
            case core::DataChangedEvent::EntityType::Section:
            case core::DataChangedEvent::EntityType::SectionNet:
                needAxisRefresh = true;
                needDisplayRefresh = true;
                needNetworkRefresh = true;
                break;
            case core::DataChangedEvent::EntityType::Train:
                needTrainListRefresh = true;
                if (axisModeCombo_->currentData().toInt() == static_cast<int>(logic::DiagramAxisMode::ByTrain)) {
                    needAxisRefresh = true;
                }
                needDisplayRefresh = true;
                if (ev.change == core::DataChangedEvent::ChangeType::Deleted) {
                    planCache_.erase(ev.entityId);
                    if (ev.entityId == currentTrainId_) {
                        currentTrainRouteOrDeleted = true;
                    }
                } else if (ev.entityId == currentTrainId_) {
                    currentTrainRouteOrDeleted = true;
                }
                break;
            case core::DataChangedEvent::EntityType::Schedule:
                needDisplayRefresh = true;
                if (ev.entityId == currentTrainId_) {
                    // 外部（如详细时刻表对话框）可能更新了既有时刻，若尚未缓存或路径变动则刷新
                    if (planCache_.find(currentTrainId_) == planCache_.end()) {
                        currentTrainRouteOrDeleted = true;
                    } else {
                        needPlanTimesRefresh = true;
                    }
                }
                break;
            case core::DataChangedEvent::EntityType::TrainType:
                needTrainListRefresh = true;
                needDisplayRefresh = true;
                break;
            case core::DataChangedEvent::EntityType::StationLevelConfig:
                needAxisRefresh = true;
                needNetworkRefresh = true;
                break;
            case core::DataChangedEvent::EntityType::DiagramConfig:
                needDiagramConfigRefresh = true;
                if (ev.change == core::DataChangedEvent::ChangeType::Deleted &&
                    ev.entityId == currentDiagramConfigId_) {
                    currentDiagramConfigId_.clear();
                }
                break;
            case core::DataChangedEvent::EntityType::TrainNumberRange:
            case core::DataChangedEvent::EntityType::Layout:
            case core::DataChangedEvent::EntityType::ProjectDefaults:
            case core::DataChangedEvent::EntityType::NimbySyncBinding:
                break;
        }
    }

    if (!applyingPlan_ && previewSource_ != PreviewSource::None) {
        bool affected = needNetworkRefresh;
        for (const auto& ev : events) {
            using Entity = core::DataChangedEvent::EntityType;
            if (ev.entity == Entity::TrainType) affected = true;
            if (ev.entity != Entity::Train && ev.entity != Entity::Schedule) continue;
            const auto& trains = bridge_->document().trains;
            auto it = trains.find(ev.entityId);
            if (ev.entityId == currentTrainId_ ||
                (it != trains.end() && it->second.syncWithBase && it->second.baseTrainId == currentTrainId_) ||
                std::any_of(previewOverrides_.begin(), previewOverrides_.end(),
                    [&](const auto& item) { return item.trainId == ev.entityId; })) affected = true;
        }
        if (isPlanPreviewActive()) {
            if (affected) invalidatePlanPreview();
            else if (needDisplayRefresh && !planPreviewStale_) planPreviewDebounceTimer_->start();
        } else if (needDisplayRefresh || affected) {
            clearSchedulePreview();
        }
    }
    pending_.axis |= needAxisRefresh;
    pending_.configs |= needDiagramConfigRefresh;
    pending_.trains |= needTrainListRefresh;
    pending_.display |= needDisplayRefresh;
    pending_.currentTrain |= currentTrainRouteOrDeleted;
    pending_.times |= needPlanTimesRefresh;
    pending_.network |= needNetworkRefresh;
    if (workspaceActive_) ensureCurrent();
}

void SchedulingWorkbench::ensureCurrent() {
    const auto [full, needAxisRefresh, needDiagramConfigRefresh, needTrainListRefresh,
                needDisplayRefresh, currentTrainRouteOrDeleted, needPlanTimesRefresh,
                needNetworkRefresh] = std::exchange(pending_, {});
    if (full) {
        refreshWorkspace();
        return;
    }
    if (needNetworkRefresh) {
        repopulateAxisSelectors();
    } else if (needTrainListRefresh) {
        refreshAxisTrainPicker();
    }
    if (needDiagramConfigRefresh) {
        repopulateDiagramConfigCombo();
    }
    const auto previousTrain = currentTrainId_;
    if (needTrainListRefresh) {
        repopulateSchedTrainCombo();
    }
    const bool initialized = (needAxisRefresh || needTrainListRefresh) && initializeDiagramAxis();
    if (currentTrainRouteOrDeleted || previousTrain != currentTrainId_) {
        loadPlanForTrain(currentTrainId_);
    } else if (needNetworkRefresh) {
        populatePlanTable();
    } else if (needPlanTimesRefresh) {
        refreshPlanTableTimesOnly();
    }
    if (needTrainListRefresh) updatePlanSummary();
    if (!currentTrainRouteOrDeleted && previousTrain == currentTrainId_ &&
        (needDisplayRefresh || needTrainListRefresh)) syncTemplateControlsFromCurrentTrain();
    if (initialized) return;
    if (focusSnapshot_ && (currentTrainRouteOrDeleted || previousTrain != currentTrainId_)) {
        if (previousTrain != currentTrainId_) leaveTrainFocus(true);
        else focusCurrentTrain(true);
        return;
    }
    if (needAxisRefresh) {
        rebuildAxisAndDisplay(false);
    } else if (needDisplayRefresh) {
        rebuildDisplayData(false);
    }
}

void SchedulingWorkbench::setAxisMode(logic::DiagramAxisMode mode) {
    ensureCurrent();
    clearActiveDiagramConfigSelection();
    const int idx = axisModeCombo_->findData(static_cast<int>(mode));
    if (idx >= 0) {
        ScopedBoolGuard guard(populating_);
        QSignalBlocker b(axisModeCombo_);
        axisModeCombo_->setCurrentIndex(idx);
        modeInputStack_->setCurrentIndex(idx);
    }
    rebuildAxisAndDisplay(true);
}

void SchedulingWorkbench::selectLineAxis(const core::LineID& lineId) {
    ensureCurrent();
    clearActiveDiagramConfigSelection();
    axisInverted_ = false;
    {
        QSignalBlocker bInv(invertAxisBtn_);
        invertAxisBtn_->setChecked(false);
    }
    {
        ScopedBoolGuard guard(populating_);
        const int modeIdx = axisModeCombo_->findData(static_cast<int>(logic::DiagramAxisMode::ByLine));
        if (modeIdx >= 0) {
            QSignalBlocker bMode(axisModeCombo_);
            axisModeCombo_->setCurrentIndex(modeIdx);
            modeInputStack_->setCurrentIndex(modeIdx);
        }
        const int lineIdx = lineCombo_->findData(QtSessionBridge::toQString(lineId));
        if (lineIdx >= 0) {
            QSignalBlocker bLine(lineCombo_);
            lineCombo_->setCurrentIndex(lineIdx);
        }
    }
    rebuildAxisAndDisplay(true);
}

void SchedulingWorkbench::selectTrainAxis(const core::TrainID& trainId) {
    ensureCurrent();
    leaveTrainFocus(false);
    setTrainAxisControls(trainId);
}

void SchedulingWorkbench::setTrainAxisControls(const core::TrainID& trainId) {
    clearActiveDiagramConfigSelection(true);
    axisInverted_ = false;
    {
        QSignalBlocker bInv(invertAxisBtn_);
        invertAxisBtn_->setChecked(false);
    }
    {
        ScopedBoolGuard guard(populating_);
        const int modeIdx = axisModeCombo_->findData(static_cast<int>(logic::DiagramAxisMode::ByTrain));
        if (modeIdx >= 0) {
            QSignalBlocker bMode(axisModeCombo_);
            axisModeCombo_->setCurrentIndex(modeIdx);
            modeInputStack_->setCurrentIndex(modeIdx);
        }
        if (axisTrainPicker_) {
            axisTrainPicker_->setCurrentTrainId(trainId, false);
        }
    }
    rebuildAxisAndDisplay(true);
}

void SchedulingWorkbench::setCustomEndpoints(const core::StationID& origin,
                                             const core::StationID& dest) {
    ensureCurrent();
    clearActiveDiagramConfigSelection();
    axisInverted_ = false;
    {
        QSignalBlocker bInv(invertAxisBtn_);
        invertAxisBtn_->setChecked(false);
    }
    {
        ScopedBoolGuard guard(populating_);
        const int modeIdx = axisModeCombo_->findData(
            static_cast<int>(logic::DiagramAxisMode::CustomOriginDest));
        if (modeIdx >= 0) {
            QSignalBlocker bMode(axisModeCombo_);
            axisModeCombo_->setCurrentIndex(modeIdx);
            modeInputStack_->setCurrentIndex(modeIdx);
        }
        const int oIdx = customOriginCombo_->findData(QtSessionBridge::toQString(origin));
        if (oIdx >= 0) {
            QSignalBlocker bO(customOriginCombo_);
            customOriginCombo_->setCurrentIndex(oIdx);
        }
        const int dIdx = customDestCombo_->findData(QtSessionBridge::toQString(dest));
        if (dIdx >= 0) {
            QSignalBlocker bD(customDestCombo_);
            customDestCombo_->setCurrentIndex(dIdx);
        }
        if (customViaCombo_->count() > 0) {
            QSignalBlocker bV(customViaCombo_);
            customViaCombo_->setCurrentIndex(0);
        }
    }
    onFindCustomAxis();
}

void SchedulingWorkbench::setIncludeOppositeTrack(bool include) {
    if (oppositeTrackCheck_->isChecked() == include) {
        return;
    }
    oppositeTrackCheck_->setChecked(include);
}

bool SchedulingWorkbench::includeOppositeTrack() const {
    return oppositeTrackCheck_->isChecked();
}

void SchedulingWorkbench::toggleInvertAxis() {
    leaveTrainFocus(false);
    axisInverted_ = !axisInverted_;
    {
        QSignalBlocker b(invertAxisBtn_);
        invertAxisBtn_->setChecked(axisInverted_);
    }
    if (bridge_ && hasValidAxis_) {
        currentAxis_ = logic::DiagramService::invertAxis(bridge_->document().railwayNetwork, currentAxis_);
        rebuildDisplayData(false);
    } else {
        rebuildAxisAndDisplay(false);
    }
}

bool SchedulingWorkbench::isAxisInverted() const {
    return axisInverted_;
}

bool SchedulingWorkbench::switchAxisHopSectionNet(std::size_t hopIndex,
                                                  const core::SectionNetID& targetNetId) {
    if (!bridge_ || !hasValidAxis_ ||
        !logic::DiagramService::switchAxisHopSectionNet(
            bridge_->document().railwayNetwork, currentAxis_, hopIndex, targetNetId)) {
        return false;
    }
    refreshSwitchedAxis(targetNetId, 1);
    return true;
}

std::size_t SchedulingWorkbench::switchAxisAllParallelHopsToNet(const core::SectionNetID& targetNetId) {
    if (!bridge_ || !hasValidAxis_) return 0;
    const auto changed = logic::DiagramService::switchAxisAllParallelHopsToNet(
        bridge_->document().railwayNetwork, currentAxis_, targetNetId);
    if (changed > 0) refreshSwitchedAxis(targetNetId, changed);
    return changed;
}

void SchedulingWorkbench::refreshSwitchedAxis(const core::SectionNetID& targetNetId, std::size_t changed) {
    leaveTrainFocus(false);
    const auto& net = bridge_->document().railwayNetwork;
    const auto* sn = net.getSectionNet(targetNetId);
    const QString name = QtSessionBridge::toQString(sn && !sn->name.empty() ? sn->name : targetNetId);
    // 自定义候选始终按寻路时的站序保存，避免再次加载时重复倒置。
    const int index = customCandidateCombo_->currentIndex();
    if (currentAxis_.mode == logic::DiagramAxisMode::CustomOriginDest && index >= 0 &&
        static_cast<std::size_t>(index) < customAxes_.size()) {
        auto& candidate = customAxes_[index];
        candidate = axisInverted_ ? logic::DiagramService::invertAxis(net, currentAxis_) : currentAxis_;
        const QString label = candidateLabel(net, candidate, index);
        customCandidateCombo_->setItemText(index, label);
        customCandidateCombo_->setItemData(index, label, Qt::ToolTipRole);
        customCandidateCombo_->view()->setMinimumWidth(customCandidateCombo_->view()->sizeHintForColumn(0) + 20);
    }
    rebuildDisplayData(false);
    emit statusHintChanged(QStringLiteral("纵轴已将 %1 个区间切换至 %2").arg(changed).arg(name), false);
}

void SchedulingWorkbench::onCanvasAxisHopNetClicked(int displayRowIndex, const QPoint& globalPos) {
    if (!bridge_ || !hasValidAxis_ || displayRowIndex < 0 ||
        static_cast<std::size_t>(displayRowIndex) >= displayData_.stationRows.size()) return;
    const auto& rows = displayData_.stationRows;
    const auto& row = rows[displayRowIndex];
    if (!row.nextHopHasParallelNets) return;

    // currentAxis_ 已是画布站序。仅在本行跨过的信号场范围内定位，避免匹配到折返后的同一区间。
    std::size_t hop = row.index;
    while (hop < currentAxis_.sectionIds.size() && currentAxis_.sectionIds[hop] != row.nextHopSectionId) {
        ++hop;
        if (hop >= rows.size() || !((rows[hop].isSignalBox && !showSignalBoxesCheck_->isChecked()) ||
            (rows[hop].isDepot && !showDepotsAction_->isChecked()))) return;
    }
    if (hop >= currentAxis_.sectionIds.size()) return;
    const auto& net = bridge_->document().railwayNetwork;
    const auto& u = currentAxis_.occurrences[hop].stationId;
    const auto& v = currentAxis_.occurrences[hop + 1].stationId;
    std::unordered_set<core::SectionNetID> available;
    for (const auto* sec : net.getSectionsBetween(u, v)) available.insert(sec->sectionNetId);
    if (available.size() < 2) return;

    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    auto* all = new QMenu(QStringLiteral("整条纵轴复复线段全部切至"), menu);
    // 与顶栏共用默认网优先的排序、名称和色标，跳过“自动”。
    for (int i = 1; i < customNetCombo_->count(); ++i) {
        const auto id = QtSessionBridge::fromQString(customNetCombo_->itemData(i).toString());
        if (!available.count(id)) continue;
        const auto icon = customNetCombo_->itemIcon(i);
        const auto label = customNetCombo_->itemText(i);
        auto* action = menu->addAction(icon, label);
        action->setCheckable(true);
        const bool current = id == row.nextHopSectionNetId;
        action->setChecked(current);
        action->setEnabled(!current);
        if (!current) {
            connect(action, &QAction::triggered, this, [this, hop, id]() {
                switchAxisHopSectionNet(hop, id);
            });
            all->addAction(icon, label, this, [this, id]() { switchAxisAllParallelHopsToNet(id); });
        }
    }
    menu->addSeparator();
    menu->addMenu(all);
    menu->popup(globalPos);
}

void SchedulingWorkbench::onAxisModeComboChanged(int index) {
    if (index < 0) {
        return;
    }
    modeInputStack_->setCurrentIndex(index);
    if (populating_) {
        return;
    }
    clearActiveDiagramConfigSelection();
    axisInverted_ = false;
    {
        QSignalBlocker b(invertAxisBtn_);
        invertAxisBtn_->setChecked(false);
    }
    rebuildAxisAndDisplay(true);
}

void SchedulingWorkbench::onLineComboChanged(int index) {
    (void)index;
    if (populating_) {
        return;
    }
    clearActiveDiagramConfigSelection();
    axisInverted_ = false;
    {
        QSignalBlocker b(invertAxisBtn_);
        invertAxisBtn_->setChecked(false);
    }
    rebuildAxisAndDisplay(true);
}

void SchedulingWorkbench::onAxisTrainChanged(const core::TrainID& trainId) {
    if (populating_ || trainId.empty()) return;
    if (!switchEditingTrain(trainId)) {
        axisTrainPicker_->setCurrentTrainId(previousAxisTrainId_, false);
        return;
    }
    if (focusSnapshot_) return;
    clearActiveDiagramConfigSelection();
    axisInverted_ = false;
    {
        QSignalBlocker b(invertAxisBtn_);
        invertAxisBtn_->setChecked(false);
    }
    rebuildAxisAndDisplay(true);
}

void SchedulingWorkbench::onFindCustomAxis() {
    if (!bridge_) {
        return;
    }
    clearActiveDiagramConfigSelection();
    const core::StationID origin = QtSessionBridge::fromQString(
        customOriginCombo_->currentData().toString());
    const core::StationID dest = QtSessionBridge::fromQString(
        customDestCombo_->currentData().toString());
    const core::StationID via = QtSessionBridge::fromQString(
        customViaCombo_->currentData().toString());

    customAxes_.clear();
    {
        QSignalBlocker b(customCandidateCombo_);
        customCandidateCombo_->clear();
        customCandidateCombo_->setToolTip({});
    }

    if (origin.empty() || dest.empty()) {
        emit statusHintChanged(QStringLiteral("请选择自定义起终点车站。"), true);
        rebuildAxisAndDisplay(false);
        return;
    }

    logic::PathFinder::RouteRequest req;
    req.origin = origin;
    req.destination = dest;
    const auto selectedNetId = QtSessionBridge::fromQString(customNetCombo_->currentData().toString());
    if (!selectedNetId.empty()) {
        req.constraints.preferredNets.push_back(selectedNetId);
    }
    if (!via.empty()) {
        logic::WaypointItem wp;
        wp.stationId = via;
        wp.kind = logic::ViaKind::Mandatory;
        req.vias.push_back(std::move(wp));
    }
    req.maxCandidates = 5;

    auto res = logic::DiagramService::buildAxesFromCustomEndpoints(
        bridge_->document().railwayNetwork, req);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        hasValidAxis_ = false;
        currentAxis_ = logic::DiagramAxis{};
        rebuildDisplayData(false);
        return;
    }

    customAxes_ = std::move(res.value);
    {
        QSignalBlocker b(customCandidateCombo_);
        for (std::size_t i = 0; i < customAxes_.size(); ++i) {
            const int index = static_cast<int>(i);
            const auto label = candidateLabel(bridge_->document().railwayNetwork, customAxes_[i], index);
            customCandidateCombo_->addItem(label, index);
            customCandidateCombo_->setItemData(index, label, Qt::ToolTipRole);
        }
        if (customCandidateCombo_->count() > 0) {
            customCandidateCombo_->setCurrentIndex(0);
            customCandidateCombo_->setToolTip(customCandidateCombo_->currentText());
            auto* view = customCandidateCombo_->view();
            view->setMinimumWidth(view->sizeHintForColumn(0) + 20);
        }
    }

    emit statusHintChanged(
        QStringLiteral("已找到 %1 条自定义运行图纵轴候选路径").arg(customAxes_.size()), false);
    rebuildAxisAndDisplay(true);
}

void SchedulingWorkbench::onCustomCandidateChanged(int index) {
    (void)index;
    if (populating_) {
        return;
    }
    clearActiveDiagramConfigSelection();
    axisInverted_ = false;
    {
        QSignalBlocker b(invertAxisBtn_);
        invertAxisBtn_->setChecked(false);
    }
    rebuildAxisAndDisplay(true);
}

void SchedulingWorkbench::onOppositeTrackToggled(bool checked) {
    (void)checked;
    rebuildDisplayData(false);
}

void SchedulingWorkbench::onParallelNetsToggled(bool checked) {
    (void)checked;
    rebuildDisplayData(false);
}

void SchedulingWorkbench::onInvertAxisClicked() {
    toggleInvertAxis();
}

void SchedulingWorkbench::onTimeRangeChanged(int index) {
    const int mode = timeRangeCombo_->itemData(index).toInt();
    if (mode == 3) return;
    diagramCanvas_->resetZoom();
    rebuildDisplayData(true);
    if (mode == 0 || mode == 1) diagramCanvas_->setZoomFactors(0, 1);
}

void SchedulingWorkbench::onProportionalYToggled(bool checked) {
    (void)checked;
    rebuildDisplayData(false);
}

void SchedulingWorkbench::onMinuteLabelsToggled(bool checked) {
    diagramCanvas_->setShowMinuteLabels(checked);
}

void SchedulingWorkbench::onConflictToggled(bool checked) {
    diagramCanvas_->setShowConflicts(checked);
}

void SchedulingWorkbench::refreshAxisTrainPicker() {
    if (!axisTrainPicker_ || !bridge_) return;
    axisTrainPicker_->refresh();
    if (!axisTrainPicker_->currentTrainId().empty()) return;
    const core::Train* first = nullptr;
    for (const auto& [id, train] : bridge_->document().trains) {
        if (train.route.occurrences.size() < 2) continue;
        if (!first || std::tie(train.trainNumber, train.id) < std::tie(first->trainNumber, first->id))
            first = &train;
    }
    if (first) axisTrainPicker_->setCurrentTrainId(first->id, false);
}

void SchedulingWorkbench::repopulateAxisSelectors() {
    if (!bridge_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;

    // 1. 线路列表
    const QString prevLineId = lineCombo_->currentData().toString();
    {
        QSignalBlocker b(lineCombo_);
        lineCombo_->clear();
        std::vector<const core::Line*> lines;
        for (const auto& [lid, line] : net.lines()) {
            (void)lid;
            lines.push_back(&line);
        }
        std::sort(lines.begin(), lines.end(),
                  [](const core::Line* a, const core::Line* b) { return a->name < b->name; });
        for (const core::Line* line : lines) {
            lineCombo_->addItem(
                QStringLiteral("%1 (%2站)")
                    .arg(QtSessionBridge::toQString(line->name))
                    .arg(line->stationIds.size()),
                QtSessionBridge::toQString(line->id));
        }
        const int idx = lineCombo_->findData(prevLineId);
        if (idx >= 0) {
            lineCombo_->setCurrentIndex(idx);
        }
    }

    // 2. 按车次纵轴选择器
    refreshAxisTrainPicker();

    // 3. 保留偏好线网；已删除的线网回退到自动。
    {
        QSignalBlocker blocker(customNetCombo_);
        const auto previous = customNetCombo_->currentData();
        customNetCombo_->clear();
        customNetCombo_->addItem(QStringLiteral("自动"), QString());
        std::vector<const core::SectionNet*> nets;
        for (const auto& entry : net.sectionNets()) nets.push_back(&entry.second);
        std::sort(nets.begin(), nets.end(), [](const auto* a, const auto* b) {
            const bool aDefault = a->id == core::RailwayNetwork::kDefaultNetId;
            const bool bDefault = b->id == core::RailwayNetwork::kDefaultNetId;
            if (aDefault != bDefault) return aDefault;
            return std::tie(a->name, a->id) < std::tie(b->name, b->id);
        });
        for (const auto* sn : nets) {
            customNetCombo_->addItem(makeColorSwatchIcon(deterministicNetColor(sn->id)),
                                     QtSessionBridge::toQString(sn->name.empty() ? sn->id : sn->name),
                                     QtSessionBridge::toQString(sn->id));
        }
        customNetCombo_->setCurrentIndex(std::max(0, customNetCombo_->findData(previous)));
    }

    // 4. 自定义起终点/途经点下拉框
    const QString prevOrigin = customOriginCombo_->currentData().toString();
    const QString prevDest = customDestCombo_->currentData().toString();
    const QString prevVia = customViaCombo_->currentData().toString();

    std::vector<const core::Station*> stations;
    for (const auto& [sid, st] : net.stations()) {
        (void)sid;
        stations.push_back(&st);
    }
    std::sort(stations.begin(), stations.end(),
              [](const core::Station* a, const core::Station* b) { return a->name < b->name; });

    {
        QSignalBlocker bO(customOriginCombo_);
        QSignalBlocker bD(customDestCombo_);
        QSignalBlocker bV(customViaCombo_);
        customOriginCombo_->clear();
        customDestCombo_->clear();
        customViaCombo_->clear();
        customViaCombo_->addItem(QStringLiteral("<无>"), QString());

        for (auto* combo : {customOriginCombo_, customDestCombo_, customViaCombo_})
            appendStationRows(combo, stations, net.stationLevelConfig());

        if (const int idx = customOriginCombo_->findData(prevOrigin); idx >= 0) {
            customOriginCombo_->setCurrentIndex(idx);
        }
        if (const int idx = customDestCombo_->findData(prevDest); idx >= 0) {
            customDestCombo_->setCurrentIndex(idx);
        } else if (customDestCombo_->count() > 1) {
            customDestCombo_->setCurrentIndex(customDestCombo_->count() - 1);
        }
        if (const int idx = customViaCombo_->findData(prevVia); idx >= 0) {
            customViaCombo_->setCurrentIndex(idx);
        }
    }
}

void SchedulingWorkbench::rebuildAxisAndDisplay(bool fitTimeRangeIfAuto) {
    if (!bridge_) {
        return;
    }
    previousAxisTrainId_ = axisTrainPicker_->currentTrainId();
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;

    const auto mode = static_cast<logic::DiagramAxisMode>(
        axisModeCombo_->currentData().toInt());

    hasValidAxis_ = false;
    currentAxis_ = logic::DiagramAxis{};

    if (mode == logic::DiagramAxisMode::ByLine) {
        const core::LineID lineId = QtSessionBridge::fromQString(
            lineCombo_->currentData().toString());
        if (!lineId.empty()) {
            auto res = logic::DiagramService::buildAxisFromLine(net, lineId);
            if (res.success) {
                currentAxis_ = std::move(res.value);
                hasValidAxis_ = true;
            }
        }
    } else if (mode == logic::DiagramAxisMode::ByTrain) {
        const core::TrainID tid =
            axisTrainPicker_ ? axisTrainPicker_->currentTrainId() : core::TrainID{};
        auto it = doc.trains.find(tid);
        if (it != doc.trains.end()) {
            auto res = logic::DiagramService::buildAxisFromTrain(net, it->second);
            if (res.success) {
                currentAxis_ = std::move(res.value);
                hasValidAxis_ = true;
            }
        }
    } else if (mode == logic::DiagramAxisMode::CustomOriginDest) {
        const int candIdx = customCandidateCombo_->currentData().toInt();
        if (candIdx >= 0 && static_cast<std::size_t>(candIdx) < customAxes_.size()) {
            currentAxis_ = customAxes_[static_cast<std::size_t>(candIdx)];
            hasValidAxis_ = true;
        }
    }

    if (hasValidAxis_ && axisInverted_) {
        currentAxis_ = logic::DiagramService::invertAxis(net, currentAxis_);
    }

    rebuildDisplayData(fitTimeRangeIfAuto);
}

void SchedulingWorkbench::applySchedulePreview(
    const std::vector<logic::SchedulePreviewOverride>& overrides,
    const logic::ScheduleConflictDiff& diff, const QString& label) {
    if (!isPlanPreviewActive()) previewSource_ = PreviewSource::ExternalAssist;
    previewOverrides_ = overrides;
    previewDiff_ = diff;
    projectSchedulePreview();
    if (isPlanPreviewActive()) updatePreviewBar();
    if (!label.isEmpty()) emit statusHintChanged(label, false);
}

void SchedulingWorkbench::setAiDraftOverlay(const app::AiDraftVisualOverlay& overlay) {
    aiDraftOverlay_ = overlay;
    syncAiDraftRunsToCanvas();
}

void SchedulingWorkbench::clearAiDraftOverlay() {
    aiDraftOverlay_ = {};
    diagramCanvas_->clearAiDraftRuns();
}

void SchedulingWorkbench::syncAiDraftRunsToCanvas() {
    if (!hasValidAxis_ || !aiDraftOverlay_.hasAny || aiDraftOverlay_.trains.empty()) {
        diagramCanvas_->clearAiDraftRuns();
        return;
    }
    const auto& doc = aiDraftOverlay_.effectiveDoc;
    std::unordered_map<core::TrainID, const app::AiDraftTrainDiffEntry*> changes;
    std::vector<logic::SchedulePreviewOverride> schedules;
    for (const auto& change : aiDraftOverlay_.trains) {
        changes.emplace(change.trainId, &change);
        if (!doc || change.isDeleted) continue;
        auto it = doc->trains.find(change.trainId);
        if (it != doc->trains.end()) schedules.push_back({change.trainId, it->second.schedule});
    }
    std::vector<AiDraftDiagramRun> runs;
    auto collect = [&](const auto& projected, bool deleted) {
        for (const auto& run : projected) {
            auto it = changes.find(run.trainId);
            if (it == changes.end() || it->second->isDeleted != deleted) continue;
            const auto& diff = *it->second;
            runs.push_back({run, diff.isNew, diff.isModified, deleted, diff.isFocused,
                            diff.isHighRisk, diff.proposalId});
        }
    };
    // Project only changed trains against the draft network, keeping the live axis.
    if (!schedules.empty())
        collect(logic::DiagramService::buildPreviewTrainRuns(*doc, currentAxis_, schedules, buildRenderOptions()), false);
    if (schedules.size() < changes.size()) collect(diagramCanvas_->displayData().trainRuns, true);
    diagramCanvas_->setAiDraftRuns(runs);
}

void SchedulingWorkbench::projectSchedulePreview() {
    if (!bridge_ || !hasValidAxis_ || previewOverrides_.empty()) {
        diagramCanvas_->clearSchedulePreviewRuns();
        lineTable_->clearSchedulePreview();
        return;
    }
    const auto& doc = bridge_->document();
    diagramCanvas_->setSchedulePreviewRuns(logic::DiagramService::buildPreviewTrainRuns(
        doc, currentAxis_, previewOverrides_, buildRenderOptions()));
    LineTimetableModel::MultiPreviewMap changed;
    for (const auto& item : previewOverrides_) {
        const auto it = doc.trains.find(item.trainId);
        if (it == doc.trains.end() || it->second.isTemplateOnly) continue;
        std::unordered_map<core::OccurrenceID, const core::ScheduleRecord*> saved;
        for (const auto& rec : it->second.schedule.records) saved[rec.occurrenceId] = &rec;
        for (const auto& rec : item.schedule.records) {
            const auto old = saved.find(rec.occurrenceId);
            if (old != saved.end() && old->second->arrivalTime == rec.arrivalTime &&
                old->second->departureTime == rec.departureTime && old->second->stopType == rec.stopType) continue;
            changed[item.trainId][rec.occurrenceId] = {rec.arrivalTime, rec.departureTime, rec.stopType};
        }
    }
    lineTable_->setSchedulePreview(changed);
}

void SchedulingWorkbench::resetPreviewResults() {
    planPreviewDebounceTimer_->stop();
    previewOverrides_.clear();
    previewDiff_ = {};
    planPreviewConflictList_->clear();
    diagramCanvas_->clearSchedulePreviewRuns();
    lineTable_->clearSchedulePreview();
    if (previewSchedule_) {
        previewSchedule_.reset();
        refreshPlanTableTimesOnly();
    }
}

void SchedulingWorkbench::clearSchedulePreview() {
    previewSource_ = PreviewSource::None;
    planPreviewStale_ = false;
    draftTimes_.clear();
    resetPreviewResults();
    planPreviewBar_->hide();
    updatePlanSummary();
}

void SchedulingWorkbench::rebuildDisplayData(bool fitTimeRangeIfAuto) {
    if (!bridge_) {
        return;
    }

    if (!hasValidAxis_) {
        displayData_ = logic::DiagramDisplayData{};
    } else {
        displayData_ = logic::DiagramService::buildDisplayData(
            bridge_->document(), currentAxis_, buildRenderOptions());
    }

    const bool showSb = !showSignalBoxesCheck_ || showSignalBoxesCheck_->isChecked();
    const bool showExt = !showExternalLabelsCheck_ || showExternalLabelsCheck_->isChecked();
    refreshCompare();
    diagramCanvas_->setDisplayData(displayData_);
    syncAiDraftRunsToCanvas();
    if (focusSnapshot_) syncFocusRelatedTrains();
    diagramCanvas_->setShowMinuteLabels(minuteLabelsCheck_->isChecked());
    diagramCanvas_->setShowConflicts(conflictCheck_->isChecked());
    diagramCanvas_->setShowSignalBoxes(showSb);
    diagramCanvas_->setShowDepots(showDepotsAction_->isChecked());
    diagramCanvas_->setShowExternalLabels(showExt);
    diagramCanvas_->setSelectedTrainId(currentTrainId_);

    if (fitTimeRangeIfAuto && timeRangeCombo_->findData(3) >= 0) {
        QSignalBlocker blocker(timeRangeCombo_);
        if (timeRangeCombo_->currentData().toInt() == 3)
            timeRangeCombo_->setCurrentIndex(timeRangeCombo_->findData(2));
        timeRangeCombo_->removeItem(timeRangeCombo_->findData(3));
    }
    const int rangeMode = timeRangeCombo_->currentData().toInt();
    if (rangeMode == 0) {
        diagramCanvas_->setTimeRange(core::ServiceTime{0}, core::ServiceTime{86400});
    } else if (rangeMode == 1) {
        diagramCanvas_->setTimeRange(core::ServiceTime{5 * 3600}, core::ServiceTime{25 * 3600});
    } else if (rangeMode == 3 && displayData_.maxDataTimeSeconds > diagramCanvas_->timeEnd().seconds) {
        // 改点后仅扩展可滚动范围，不重新聚焦或重置用户缩放。
        diagramCanvas_->setTimeRange(core::ServiceTime{0}, core::ServiceTime{displayData_.maxDataTimeSeconds});
    } else if (fitTimeRangeIfAuto) {
        diagramCanvas_->fitToTrains();
    }

    populateAxisTimetableTable();
    if (previewSource_ != PreviewSource::None) projectSchedulePreview();
    refreshConflictCanvas();
    refreshDiagramEmptyGuideCard();
}

void SchedulingWorkbench::setupDiagramEmptyGuideCard() {
    if (!diagramCanvas_) return;
    diagramEmptyGuideCard_ = new QFrame(diagramCanvas_);
    diagramEmptyGuideCard_->setObjectName(QStringLiteral("diagramEmptyGuideCard"));
    diagramEmptyGuideCard_->setStyleSheet(QStringLiteral(
        "QFrame#diagramEmptyGuideCard {"
        "  background: rgba(255, 255, 255, 248); border: 1px solid #E2E8F0; border-radius: 14px;"
        "}"
        "QFrame#diagramEmptyGuideCard QLabel#diagramEmptyTitleLabel {"
        "  color: #0F172A; font-size: 15px; font-weight: 700; background: transparent; border: none;"
        "}"
        "QFrame#diagramEmptyGuideCard QLabel#diagramEmptyDescLabel {"
        "  color: #475569; font-size: 12px; background: transparent; border: none;"
        "}"
        "QFrame#diagramEmptyGuideCard QPushButton {"
        "  background: #E60033; color: #FFFFFF; border: none; border-radius: 7px;"
        "  padding: 7px 16px; font-size: 12px; font-weight: 600;"
        "}"
        "QFrame#diagramEmptyGuideCard QPushButton:hover { background: #C8002C; }"));
    auto* shadow = new QGraphicsDropShadowEffect(diagramEmptyGuideCard_);
    shadow->setBlurRadius(20.0);
    shadow->setOffset(0.0, 5.0);
    shadow->setColor(QColor(15, 23, 42, 28));
    diagramEmptyGuideCard_->setGraphicsEffect(shadow);

    auto* layout = new QVBoxLayout(diagramEmptyGuideCard_);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->setSpacing(10);

    diagramEmptyTitleLabel_ = new QLabel(diagramEmptyGuideCard_);
    diagramEmptyTitleLabel_->setObjectName(QStringLiteral("diagramEmptyTitleLabel"));
    diagramEmptyTitleLabel_->setAlignment(Qt::AlignCenter);
    layout->addWidget(diagramEmptyTitleLabel_);

    diagramEmptyDescLabel_ = new QLabel(diagramEmptyGuideCard_);
    diagramEmptyDescLabel_->setObjectName(QStringLiteral("diagramEmptyDescLabel"));
    diagramEmptyDescLabel_->setWordWrap(true);
    diagramEmptyDescLabel_->setAlignment(Qt::AlignCenter);
    layout->addWidget(diagramEmptyDescLabel_);

    auto* btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 4, 0, 0);
    btnRow->addStretch(1);
    diagramEmptyActionBtn_ = new QPushButton(diagramEmptyGuideCard_);
    diagramEmptyActionBtn_->setObjectName(QStringLiteral("btnEmptyGoBuildLine"));
    diagramEmptyActionBtn_->setCursor(Qt::PointingHandCursor);
    connect(diagramEmptyActionBtn_, &QPushButton::clicked, this, [this]() {
        if (confirmDiscardOrSavePlan(QStringLiteral("返回线路图工作台"))) {
            emit switchToNetworkWithToolRequested(diagramEmptyTargetTool_);
        }
    });
    btnRow->addWidget(diagramEmptyActionBtn_);
    btnRow->addStretch(1);
    layout->addLayout(btnRow);

    diagramEmptyGuideCard_->setFixedWidth(380);
    diagramEmptyGuideCard_->hide();
}

void SchedulingWorkbench::positionDiagramEmptyGuideCard() {
    if (!diagramEmptyGuideCard_ || !diagramCanvas_) return;
    const int availW = std::max(220, diagramCanvas_->width() - 32);
    const int targetW = std::min(380, availW);
    if (diagramEmptyGuideCard_->width() != targetW) {
        diagramEmptyGuideCard_->setFixedWidth(targetW);
    }
    diagramEmptyGuideCard_->adjustSize();
    const int x = std::max(16, (diagramCanvas_->width() - diagramEmptyGuideCard_->width()) / 2);
    const int y = std::max(16, (diagramCanvas_->height() - diagramEmptyGuideCard_->height()) / 2);
    diagramEmptyGuideCard_->move(x, y);
    if (diagramEmptyGuideCard_->isVisible()) {
        diagramEmptyGuideCard_->raise();
    }
}

void SchedulingWorkbench::refreshDiagramEmptyGuideCard() {
    if (!diagramEmptyGuideCard_ || !diagramEmptyTitleLabel_ || !diagramEmptyDescLabel_ ||
        !diagramEmptyActionBtn_ || !bridge_) {
        return;
    }
    if (hasValidAxis_) {
        diagramEmptyGuideCard_->hide();
        return;
    }

    const auto& net = bridge_->document().railwayNetwork;
    if (net.stations().size() < 2) {
        diagramEmptyTitleLabel_->setText(QStringLiteral("尚未建立足够车站"));
        diagramEmptyDescLabel_->setText(
            QStringLiteral("排图前需要至少 2 座车站、连接区间及 1 条逻辑线路。"));
        diagramEmptyActionBtn_->setText(QStringLiteral("去线路图放站"));
        diagramEmptyActionBtn_->setObjectName(QStringLiteral("btnEmptyGoAddStation"));
        diagramEmptyTargetTool_ = static_cast<int>(EditorTool::AddStation);
    } else if (net.sections().empty()) {
        diagramEmptyTitleLabel_->setText(QStringLiteral("尚未连接车站区间"));
        diagramEmptyDescLabel_->setText(
            QStringLiteral("已有车站，但还缺少连接区段。请先在线路图连接区间并构建逻辑线路。"));
        diagramEmptyActionBtn_->setText(QStringLiteral("去线路图连区间"));
        diagramEmptyActionBtn_->setObjectName(QStringLiteral("btnEmptyGoQuickSection"));
        diagramEmptyTargetTool_ = static_cast<int>(EditorTool::QuickSection);
    } else if (net.lines().empty()) {
        diagramEmptyTitleLabel_->setText(QStringLiteral("尚未构建逻辑线路"));
        diagramEmptyDescLabel_->setText(
            QStringLiteral("已有车站与区间，排图前还需先构建至少 1 条逻辑线路以确定运行图站序。"));
        diagramEmptyActionBtn_->setText(QStringLiteral("去线路图构建线路"));
        diagramEmptyActionBtn_->setObjectName(QStringLiteral("btnEmptyGoBuildLine"));
        diagramEmptyTargetTool_ = static_cast<int>(EditorTool::BuildLine);
    } else {
        diagramEmptyTitleLabel_->setText(QStringLiteral("当前无有效运行图纵轴"));
        diagramEmptyDescLabel_->setText(
            QStringLiteral("请在顶部选择包含至少 2 座车站的逻辑线路，或返回线路图完善线路站序。"));
        diagramEmptyActionBtn_->setText(QStringLiteral("返回线路图"));
        diagramEmptyActionBtn_->setObjectName(QStringLiteral("btnEmptyGoSelect"));
        diagramEmptyTargetTool_ = static_cast<int>(EditorTool::Select);
    }

    diagramEmptyGuideCard_->show();
    positionDiagramEmptyGuideCard();
}

bool SchedulingWorkbench::eventFilter(QObject* watched, QEvent* event) {
    if (watched == diagramCanvas_ &&
        (event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
        positionDiagramEmptyGuideCard();
    }
    return QWidget::eventFilter(watched, event);
}

logic::DiagramRenderOptions SchedulingWorkbench::buildRenderOptions() const {
    logic::DiagramRenderOptions opts;
    const auto conflicts = AppSettings::instance().conflictOptions();
    opts.checkHeadway = conflicts.checkHeadway;
    opts.checkPlatformOverlap = conflicts.checkPlatformOverlap;
    opts.safetyHeadwaySeconds = conflicts.defaultMinHeadwaySeconds;
    opts.includeOppositeTrack = oppositeTrackCheck_->isChecked();
    opts.includeOtherParallelNets = parallelNetsCheck_ && parallelNetsCheck_->isChecked();
    opts.proportionalY = proportionalYCheck_->isChecked();
    opts.showDepots = !showDepotsAction_ || showDepotsAction_->isChecked();
    opts.showSignalBoxes = !showSignalBoxesCheck_ || showSignalBoxesCheck_->isChecked();
    const int rangeMode = timeRangeCombo_->currentData().toInt();
    if (rangeMode == 1) {
        opts.timeStart = core::ServiceTime{5 * 3600};
        opts.timeEnd = core::ServiceTime{25 * 3600};
    } else {
        opts.timeStart = core::ServiceTime{0};
        opts.timeEnd = core::ServiceTime{86400};
    }
    return opts;
}

QString SchedulingWorkbench::stationDisplayName(const core::StationID& id) const {
    if (!bridge_) {
        return QtSessionBridge::toQString(id);
    }
    return formatStationLabel(bridge_->document().railwayNetwork, id, true);
}

}  // namespace topodia::gui
