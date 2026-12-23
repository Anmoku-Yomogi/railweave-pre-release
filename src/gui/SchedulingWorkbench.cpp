#include "gui/LineTimetableWidget.h"
#include "gui/SchedulingWorkbench.h"

#include "gui/AppSettings.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/GlobalConflictPanel.h"
#include "gui/GuiUtils.h"
#include "gui/IconFactory.h"
#include "gui/QtSessionBridge.h"
#include "gui/RoutePanel.h"
#include "gui/StationSearchUtils.h"
#include "gui/SupportExtension.h"
#include "gui/TrainPanels.h"
#include "gui/TrainPickerWidget.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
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

namespace railweave::gui {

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
    refreshAll();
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
    display->addWidget(invertAxisBtn_);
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
    trainRows->setRange(1, 4);
    trainRows->setValue(2);
    trainRows->setToolTip(QStringLiteral("车次号重叠时，图上、下两侧各可排布的行数"));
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

    verticalSplitter_ = new QSplitter(Qt::Vertical, this);
    root->addWidget(verticalSplitter_, 1);
    upperPane_ = new QWidget(verticalSplitter_);
    verticalSplitter_->addWidget(upperPane_);
    auto* body = new QHBoxLayout(upperPane_);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    auto* rail = new QFrame(upperPane_);
    auto* railLayout = new QVBoxLayout(rail);
    railLayout->setContentsMargins(0, 5, 0, 0);
    railLayout->setSpacing(2);
    body->addWidget(rail);
    mainSplitter_ = new QSplitter(Qt::Horizontal, upperPane_);
    mainSplitter_->setChildrenCollapsible(false);
    body->addWidget(mainSplitter_, 1);

    // 保留各页自身最小尺寸，小窗口或参数展开时允许滚动。
    auto makePane = [](QSplitter* splitter, QTabWidget* tabs, const QString& name) {
        tabs->setDocumentMode(true);
        tabs->tabBar()->hide();
        auto* pane = new QScrollArea(splitter);
        pane->setObjectName(name);
        pane->setFrameShape(QFrame::NoFrame);
        pane->setWidgetResizable(true);
        pane->setWidget(tabs);
        pane->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        splitter->addWidget(pane);
        return pane;
    };
    // 各页独立滚动，路径编辑器的最小高度不再撑开排图表。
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
        setEditorMaximized(!diagramCanvas_->isHidden());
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

    // -------------------------------------------------------------------------
    // Tab 0: 列车排图与单站停站
    // -------------------------------------------------------------------------
    bottomTabs_ = new QTabWidget();
    auto* schedTab = new QWidget(bottomTabs_);
    schedTab->setObjectName(QStringLiteral("scheduleEditor"));
    schedTab->setStyleSheet(QStringLiteral(
        "QWidget#scheduleEditor { background: white; }"
        "QWidget#scheduleEditor > QPushButton { color: #334155; background: white;"
        " border: 1px solid #CBD5E1; border-radius: 4px; padding: 4px 8px; }"
        "QWidget#scheduleEditor > QPushButton:hover { background: #F1F5F9; }"
        "QWidget#scheduleEditor > QPushButton:disabled { color: #94A3B8; background: #F8FAFC; }"
        "QTableWidget#scheduleStops { border: 1px solid #E2E8F0; gridline-color: #E2E8F0;"
        " alternate-background-color: #F8FAFC; selection-background-color: #FDE6EB; selection-color: #1E293B; }"
        "QTableWidget#scheduleStops QHeaderView::section { background: #F1F5F9; color: #334155;"
        " border: none; border-right: 1px solid #E2E8F0; padding: 4px 3px; }"));
    auto* scheduleColumns = new QHBoxLayout(schedTab);
    scheduleColumns->setContentsMargins(0, 0, 0, 0);
    auto* schedLayout = new QVBoxLayout();
    scheduleColumns->addLayout(schedLayout);
    auto* stopsLayout = new QVBoxLayout();
    stopsLayout->setContentsMargins(4, 6, 6, 6);
    scheduleColumns->addLayout(stopsLayout, 1);
    schedLayout->setContentsMargins(6, 6, 6, 6);
    schedLayout->setSpacing(6);

    // 目标车次选择行
    auto* targetRow = new QHBoxLayout();
    targetRow->setSpacing(4);
    targetRow->addWidget(new QLabel(QStringLiteral("列车:"), schedTab));
    schedTrainPicker_ = new TrainPickerWidget(bridge_, schedTab);
    schedTrainPicker_->setEmptyPlaceholder(QStringLiteral("选择目标列车"));
    schedTrainPicker_->setMinimumWidth(140);
    targetRow->addWidget(schedTrainPicker_, 1);

    quickNewTrainBtn_ = new QPushButton(QStringLiteral("新建"), schedTab);
    quickNewTrainBtn_->setToolTip(QStringLiteral("快速新建列车"));
    detailTimetableBtn_ = new QPushButton(QStringLiteral("时刻表"), schedTab);
    detailTimetableBtn_->setToolTip(QStringLiteral("打开详细时刻表编辑器"));
    configRouteBtn_ = new QPushButton(QStringLiteral("路径"), schedTab);
    configRouteBtn_->setToolTip(QStringLiteral("配置当前列车运行路径"));
    targetRow->addWidget(quickNewTrainBtn_);
    targetRow->addWidget(detailTimetableBtn_);
    targetRow->addWidget(configRouteBtn_);
    schedLayout->addLayout(targetRow);

    // 模板选项、复制车次与号段管理快捷行
    auto* templateRow = new QHBoxLayout();
    templateRow->setSpacing(4);
    templateOnlyCheck_ = new QCheckBox(QStringLiteral("仅作模板"), schedTab);
    templateOnlyCheck_->setToolTip(
        QStringLiteral("勾选后该车次仅作基底模板，不在运行图与车站时刻表绘制"));
    syncWithBaseCheck_ = new QCheckBox(QStringLiteral("随基底同步"), schedTab);
    syncWithBaseCheck_->setToolTip(
        QStringLiteral("勾选后当基底列车停站或时刻变更时自动同步本车次"));
    duplicateTrainBtn_ = new QPushButton(QStringLiteral("复制"), schedTab);
    duplicateTrainBtn_->setToolTip(QStringLiteral("复制当前车次生成新车次"));
    numberRangeBtn_ = new QPushButton(QStringLiteral("号段"), schedTab);
    numberRangeBtn_->setToolTip(QStringLiteral("管理自定义车次号段"));
    templateRow->addStretch(1);
    templateRow->addWidget(duplicateTrainBtn_);
    templateRow->addWidget(numberRangeBtn_);
    batchRenumberBtn_ = new QPushButton(QStringLiteral("批量重新分配号段..."), schedTab);
    batchRenumberBtn_->setVisible(isSupportEditionEnabled());

    connect(batchRenumberBtn_, &QPushButton::clicked, this, [this] {
        if (auto* ext = activeSupportExtension(); ext && bridge_) {
            ext->openBatchRenumberDialog(bridge_, this);
        }
    });
    schedLayout->addLayout(templateRow);

    // 可折叠自定义排图参数区（默认收起，保持排图区简洁）
    auto* paramBox = new QFrame(schedTab);
    paramBox->setObjectName(QStringLiteral("scheduleParams"));
    paramBox->setStyleSheet(QStringLiteral(
        "QFrame#scheduleParams { border: 1px solid #E2E8F0; border-radius: 5px; background: #F8FAFC; }"
        "QLabel { color: #475569; }"));
    auto* paramBoxLayout = new QVBoxLayout(paramBox);
    paramBoxLayout->setContentsMargins(6, 4, 6, 4);
    paramBoxLayout->setSpacing(4);

    paramToggleBtn_ = new QToolButton(paramBox);
    paramToggleBtn_->setText(QStringLiteral("排图推算参数"));
    paramToggleBtn_->setArrowType(Qt::RightArrow);
    paramToggleBtn_->setCheckable(true);
    paramToggleBtn_->setChecked(false);
    paramToggleBtn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    paramToggleBtn_->setAutoRaise(true);
    paramToggleBtn_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    paramToggleBtn_->setStyleSheet(QStringLiteral(
        "QToolButton { text-align: left; font-weight: 600; color: #334155; padding: 2px 4px; border: none; }"
        "QToolButton:hover, QToolButton:checked { color: #E60033; }"));
    paramBoxLayout->addWidget(paramToggleBtn_);

    paramContentWidget_ = new QWidget(paramBox);
    auto* paramForm = new QFormLayout(paramContentWidget_);
    paramForm->setContentsMargins(4, 2, 4, 4);
    paramForm->setSpacing(4);

    auto* anchorRow = new QHBoxLayout();
    anchorRow->setSpacing(4);
    anchorModeCombo_ = new QComboBox(paramContentWidget_);
    anchorModeCombo_->addItem(QStringLiteral("按始发正向推算"), false);
    anchorModeCombo_->addItem(QStringLiteral("按终到反向倒推"), true);
    anchorTimeEdit_ = new QLineEdit(QStringLiteral("08:00"), paramContentWidget_);
    anchorTimeEdit_->setMaximumWidth(86);
    anchorTimeEdit_->setPlaceholderText(QStringLiteral("08:00"));
    anchorRow->addWidget(anchorModeCombo_, 1);
    anchorRow->addWidget(anchorTimeEdit_);
    paramForm->addRow(QStringLiteral("推算基准:"), anchorRow);

    auto* dwellPenaltyRow = new QHBoxLayout();
    dwellPenaltyRow->setSpacing(4);
    defaultDwellSpin_ = new QSpinBox(paramContentWidget_);
    defaultDwellSpin_->setRange(0, 3600);
    defaultDwellSpin_->setSingleStep(15);
    defaultDwellSpin_->setValue(AppSettings::instance().defaultDwellSeconds());
    defaultDwellSpin_->setSuffix(QStringLiteral(" s"));

    penaltySpin_ = new QSpinBox(paramContentWidget_);
    penaltySpin_->setRange(0, 600);
    penaltySpin_->setSingleStep(5);
    penaltySpin_->setValue(30);
    penaltySpin_->setSuffix(QStringLiteral(" s"));

    dwellPenaltyRow->addWidget(defaultDwellSpin_, 1);
    dwellPenaltyRow->addWidget(new QLabel(QStringLiteral("起停附加:"), paramContentWidget_));
    dwellPenaltyRow->addWidget(penaltySpin_, 1);
    paramForm->addRow(QStringLiteral("默认停站:"), dwellPenaltyRow);

    auto* runFactorRow = new QHBoxLayout();
    runFactorRow->setSpacing(4);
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

    runFactorRow->addWidget(fallbackRunSpin_, 1);
    runFactorRow->addWidget(new QLabel(QStringLiteral("系数:"), paramContentWidget_));
    runFactorRow->addWidget(factorOverrideSpin_, 1);
    fallbackRunSpin_->setToolTip(QStringLiteral("区间缺少运行时分时采用此值"));
    paramForm->addRow(QStringLiteral("默认用时:"), runFactorRow);
    paramForm->addRow(QStringLiteral("取整步长:"), roundingCombo_);

    paramContentWidget_->setVisible(false);
    paramBoxLayout->addWidget(paramContentWidget_);
    schedLayout->addWidget(paramBox);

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

    auto* presetLabel = new QLabel(QStringLiteral("停站预设"), schedTab);
    presetLabel->setStyleSheet(QStringLiteral("font-weight: 600; color: #334155;"));
    presetRow->addWidget(presetLabel);
    presetRow->addWidget(presetAllStopBtn);
    presetRow->addWidget(presetByTypeBtn);
    presetRow->addWidget(presetEndpointsBtn);
    presetRow->addStretch(1);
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
    stopsLayout->addLayout(planFilterRow);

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
    stopsLayout->addWidget(planTable_, 1);

    planSummaryLabel_ = new QLabel(QStringLiteral("请选择一趟已配置路径的列车。"), schedTab);
    planSummaryLabel_->setWordWrap(true);
    planSummaryLabel_->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));
    schedLayout->addWidget(planSummaryLabel_);

    // 底部操作栏
    auto* bottomBtnRow = new QHBoxLayout();
    bottomBtnRow->setSpacing(6);
    applyPlanBtn_ = new QPushButton(QStringLiteral("写入时刻表"), schedTab);
    applyPlanBtn_->setToolTip(QStringLiteral("按当前停站与参数推算并写入列车时刻表"));
    applyPlanBtn_->setStyleSheet(QStringLiteral(
        "QPushButton:enabled { font-weight: 600; color: white; background: #E60033; border-color: #E60033; }"
        "QPushButton:hover { background: #C9002C; }"));
    batchScheduleBtn_ = new QPushButton(QStringLiteral("批量排图"), schedTab);
    batchScheduleBtn_->setToolTip(QStringLiteral("按周期发车间隔批量排图"));
    reverseReturnBtn_ = new QPushButton(QStringLiteral("对向回程"), schedTab);
    reverseReturnBtn_->setToolTip(QStringLiteral("生成对向折返/回程车次与时刻表"));
    bottomBtnRow->addWidget(applyPlanBtn_, 1);
    bottomBtnRow->addWidget(batchScheduleBtn_);
    bottomBtnRow->addWidget(reverseReturnBtn_);
    schedLayout->addLayout(bottomBtnRow);

    bottomTabs_->addTab(schedTab, QStringLiteral("排图推算"));
    auto* batch = new QWidget(bottomTabs_);
    auto* batchRow = new QHBoxLayout(batch);
    batchRow->addWidget(new QLabel(QStringLiteral("基准车次"), batch));
    batchPicker_ = new TrainPickerWidget(bridge_, batch);
    batchRow->addWidget(batchPicker_, 1);
    connect(batchPicker_, &TrainPickerWidget::currentTrainChanged, this, [this](const core::TrainID& id) {
        onSchedTrainChanged(id);
        batchPicker_->setCurrentTrainId(currentTrainId_, false);
    });
    auto* generate = new QPushButton(QStringLiteral("批量排图..."), batch);
    auto* reverse = new QPushButton(QStringLiteral("对向回程..."), batch);
    batchRow->addWidget(generate);
    batchRow->addWidget(reverse);
    batchRow->addWidget(batchRenumberBtn_);
    connect(generate, &QPushButton::clicked, this, &SchedulingWorkbench::onBatchScheduleDialog);
    connect(reverse, &QPushButton::clicked, this, &SchedulingWorkbench::onReverseReturnDialog);
    bottomTabs_->addTab(batch, QStringLiteral("批量排图"));

    diagramCanvas_ = new DiagramCanvasWidget(mainSplitter_);
    diagramCanvas_->setMinimumSize(180, 140);
    mainSplitter_->addWidget(diagramCanvas_);

    lineTable_ = new LineTimetableWidget(diagramCanvas_, leftTabs_);
    axisTimetableTable_ = lineTable_->view();
    lineTabWidget_ = addEditor(lineTable_, QStringLiteral("时刻表"));
    connect(lineTable_, &LineTimetableWidget::clearPinnedRequested,
            this, &SchedulingWorkbench::clearCompareTrains);
    trainsPage_ = new TrainsPage(bridge_, leftTabs_);
    addEditor(trainsPage_, QStringLiteral("车次"));
    trainTypesPage_ = new TrainTypesPage(bridge_, leftTabs_);
    trainTypesTabWidget_ = addEditor(trainTypesPage_, QStringLiteral("种别"));
    stationTimetablePage_ = new StationTimetablePage(bridge_, leftTabs_);
    stationTabWidget_ = addEditor(stationTimetablePage_, QStringLiteral("单站"));

    auto* routePage = new QWidget(leftTabs_);
    auto* routeTabLayout = new QVBoxLayout(routePage);
    routeTabLayout->setContentsMargins(4, 4, 4, 4);
    routeTabLayout->setSpacing(4);
    pickRouteOnNetworkBtn_ = new QPushButton(QStringLiteral("在线路图画布交互选点"), routePage);
    routePanel_ = new RoutePanel(bridge_, nullptr, routePage);
    routeTabLayout->addWidget(pickRouteOnNetworkBtn_);
    routeTabLayout->addWidget(routePanel_, 1);
    routeTabWidget_ = addEditor(routePage, QStringLiteral("路径"));


    auto* properties = new QWidget(leftTabs_);
    auto* form = new QFormLayout(properties);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    numberEdit_ = new QLineEdit(properties);
    nameEdit_ = new QLineEdit(properties);
    typeEdit_ = new QComboBox(properties);
    formationEdit_ = new QLineEdit(properties);
    directionEdit_ = new QLineEdit(properties);
    form->addRow(QStringLiteral("车次号"), numberEdit_);
    form->addRow(QStringLiteral("列车名"), nameEdit_);
    form->addRow(QStringLiteral("种别"), typeEdit_);
    form->addRow(QStringLiteral("编组备注"), formationEdit_);
    form->addRow(QStringLiteral("方向标签"), directionEdit_);
    savePropertiesBtn_ = new QPushButton(QStringLiteral("保存属性"), properties);
    form->addRow(savePropertiesBtn_);
    connect(savePropertiesBtn_, &QPushButton::clicked, this, &SchedulingWorkbench::saveTrainProperties);
    form->addRow(templateOnlyCheck_);
    form->addRow(syncWithBaseCheck_);
    const bool showTemplateUi = isTemplateTrainManualUiEnabled();
    templateOnlyCheck_->setVisible(showTemplateUi);
    syncWithBaseCheck_->setVisible(showTemplateUi);
    addEditor(properties, QStringLiteral("属性"));

    globalConflictPanel_ = new GlobalConflictPanel(bridge_, bottomTabs_);
    bottomTabs_->addTab(globalConflictPanel_, QStringLiteral("全网冲突"));

    if (isSupportEditionEnabled()) {
        auto* meeting = new QWidget(bottomTabs_);
        auto* row = new QHBoxLayout(meeting);
        auto* launch = new QPushButton(QStringLiteral("单线交会与待避分析..."), meeting);
        row->addWidget(launch, 0, Qt::AlignCenter);
        connect(launch, &QPushButton::clicked, this, [this] {
            if (auto* ext = activeSupportExtension(); ext && bridge_)
                ext->openMeetingAnalysisDialog(bridge_, this, [this](const QString& train,
                        const QString& section, const QString& occurrence) {
                    jumpToConflict(train, section, occurrence);
                });
        });
        bottomTabs_->addTab(meeting, QStringLiteral("交会分析"));
    }
    bottomPane_ = makePane(verticalSplitter_, bottomTabs_, QStringLiteral("bottomPane"));
    bottomPane_->setMinimumHeight(100);
    verticalSplitter_->setChildrenCollapsible(false);
    verticalSplitter_->setStretchFactor(0, 1);
    verticalSplitter_->setStretchFactor(1, 0);

    mainSplitter_->setStretchFactor(0, 0);
    mainSplitter_->setStretchFactor(1, 1);
    editorPane_->hide();
    bottomPane_->hide();

    auto* strip = new QFrame(this);
    auto* stripLayout = new QHBoxLayout(strip);
    stripLayout->setContentsMargins(5, 0, 5, 0);
    stripLayout->setSpacing(2);
    root->addWidget(strip);

    const auto barStyle = QStringLiteral(
        "QFrame { background: white; }"
        "QToolButton { color: #334155; border: none; background: white; font-weight: 500; }"
        "QToolButton:hover { background: #F1F5F9; }"
        "QToolButton:checked { color: #E60033; background: #FDE6EB; font-weight: 600; }");
    rail->setStyleSheet(barStyle + QStringLiteral(
        "QFrame { border-right: 1px solid #E2E8F0; }"
        "QToolButton { padding: 4px 2px 3px 0; border-left: 3px solid transparent; font-size: 11px; color: #475569; }"
        "QToolButton:checked { border-left-color: #E60033; }"));
    strip->setStyleSheet(barStyle + QStringLiteral(
        "QFrame { border-top: 1px solid #E2E8F0; }"
        "QToolButton { padding: 4px 10px 6px; border-top: 2px solid transparent; }"
        "QToolButton:checked { border-top-color: #E60033; }"));

    constexpr IconId editorIcons[]{IconId::WorkspaceScheduling, IconId::DrawerTrains,
                                   IconId::DrawerTrainTypes, IconId::DrawerStationTimetable,
                                   IconId::DrawerRoutes, IconId::Rename};
    for (int i = 0; i < leftTabs_->count(); ++i) {
        auto* button = new QToolButton(rail);
        button->setObjectName(QStringLiteral("editorPage%1Btn").arg(i));
        button->setText(leftTabs_->tabText(i));
        button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        button->setIcon(IconFactory::make(editorIcons[i], QColor("#475569"), QColor("#E60033")));
        button->setIconSize(QSize(18, 18));
        button->setFixedSize(56, 48);
        button->setCursor(Qt::PointingHandCursor);
        button->setToolTip(leftTabs_->tabText(i));
        button->setCheckable(true);
        railLayout->addWidget(button);
        editorButtons_.push_back(button);
        connect(button, &QToolButton::clicked, this, [this, i](bool checked) {
            if (checked) showEditorPage(i);
            else collapseEditor();
        });
    }
    railLayout->addStretch();
    for (int i = 0; i < bottomTabs_->count(); ++i) {
        auto* button = new QToolButton(strip);
        button->setObjectName(QStringLiteral("bottomPage%1Btn").arg(i));
        button->setText(bottomTabs_->tabText(i));
        button->setCheckable(true);
        stripLayout->addWidget(button);
        bottomButtons_.push_back(button);
        connect(button, &QToolButton::clicked, this, [this, i](bool checked) {
            if (checked) showBottomPage(i);
            else collapseBottom();
        });
    }
    stripLayout->addStretch();
    bottomMaximizeBtn_ = new QToolButton(strip);
    bottomMaximizeBtn_->setObjectName(QStringLiteral("bottomMaximizeBtn"));
    bottomMaximizeBtn_->setText(QStringLiteral("最大化"));
    bottomMaximizeBtn_->setToolTip(QStringLiteral("最大化底部面板"));
    stripLayout->addWidget(bottomMaximizeBtn_);
    connect(bottomMaximizeBtn_, &QToolButton::clicked, this, [this] {
        if (bottomPane_->isHidden()) showBottomPage(bottomTabs_->currentIndex());
        setBottomMaximized(!upperPane_->isHidden());
    });
    bottomCollapseBtn_ = new QToolButton(strip);
    bottomCollapseBtn_->setObjectName(QStringLiteral("bottomCollapseBtn"));
    bottomCollapseBtn_->setArrowType(Qt::DownArrow);
    bottomCollapseBtn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    bottomCollapseBtn_->setText(QStringLiteral("收起"));
    bottomCollapseBtn_->setToolTip(QStringLiteral("收起底部面板并显示运行图"));
    bottomCollapseBtn_->setAccessibleName(bottomCollapseBtn_->toolTip());
    bottomCollapseBtn_->setFocusPolicy(Qt::StrongFocus);
    bottomCollapseBtn_->setStyleSheet(QStringLiteral(
        "QToolButton:disabled { color: #94A3B8; } QToolButton:focus { background: #FDE6EB; }"));
    bottomCollapseBtn_->setEnabled(false);
    stripLayout->addWidget(bottomCollapseBtn_);
    connect(bottomCollapseBtn_, &QToolButton::clicked, this, &SchedulingWorkbench::collapseBottom);

    const auto& layout = AppSettings::instance().workbenchLayout();
    editorWidth_ = layout.editorWidth;
    bottomHeight_ = layout.bottomHeight;
    leftTabs_->setCurrentIndex(std::clamp(layout.editorPage, 0, leftTabs_->count() - 1));
    bottomTabs_->setCurrentIndex(layout.bottomPage < bottomTabs_->count() ? layout.bottomPage : 0);
    connect(mainSplitter_, &QSplitter::splitterMoved, this, [this] {
        updateStationAlignmentAvailability();
        editorWidth_ = editorPane_->width();
        rememberLayout();
    });
    connect(verticalSplitter_, &QSplitter::splitterMoved, this, [this] {
        updateStationAlignmentAvailability();
        bottomHeight_ = bottomPane_->height();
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
            {editorWidth_, leftTabs_->currentIndex(), bottomHeight_, bottomTabs_->currentIndex()});
}

void SchedulingWorkbench::updateStationAlignmentAvailability() {
    if (!lineTable_->stationAlignEnabled()) return;
    if (editorPane_->isHidden() || editorMaximized_ || leftTabs_->currentWidget() != lineTabWidget_ ||
        diagramCanvas_->isHidden() || stationFullscreen_ || upperPane_->isHidden()) {
        lineTable_->setStationAlignEnabled(false);
        return;
    }
    lineTable_->syncStationAlignment();
    QTimer::singleShot(0, lineTable_, [line = lineTable_] {
        if (line->stationAlignEnabled()) line->syncStationAlignment();
    });
}

void SchedulingWorkbench::enterStationFullscreen(const core::StationID& stationId) {
    if (stationFullscreen_) {
        if (!stationId.empty()) stationTimetablePage_->selectStation(stationId);
        return;
    }
    diagramCanvas_->cancelActiveDrag();
    lineTable_->setStationAlignEnabled(false);
    stationFullscreen_ = StationFullscreenSnapshot{
        !editorPane_->isHidden(), editorMaximized_, !bottomPane_->isHidden(), upperPane_->isHidden(),
        editorWidth_, leftTabs_->currentIndex(), bottomHeight_, bottomTabs_->currentIndex(),
        mainSplitter_->sizes(), verticalSplitter_->sizes(),
        diagramCanvas_->horizontalScrollOffset(), diagramCanvas_->verticalScrollOffset(),
        axisTimetableTable_->currentIndex(), axisTimetableTable_->horizontalScrollBar()->value(),
        axisTimetableTable_->verticalScrollBar()->value(), stationTimetablePage_->viewState()};
    if (!stationId.empty()) stationTimetablePage_->selectStation(stationId);
    diagramCanvas_->hide();
    bottomPane_->hide();
    editorButtons_.front()->parentWidget()->hide();
    bottomButtons_.front()->parentWidget()->hide();
    editorTitle_->parentWidget()->hide();
    leftTabs_->setCurrentWidget(stationTabWidget_);
    editorPane_->show();
    upperPane_->show();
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
    bottomButtons_.front()->parentWidget()->show();
    editorTitle_->parentWidget()->show();
    editorWidth_ = view.editorWidth;
    bottomHeight_ = view.bottomHeight;
    editorMaximized_ = view.editorMaximized;
    leftTabs_->setCurrentIndex(view.editorTab);
    bottomTabs_->setCurrentIndex(view.bottomTab);
    upperPane_->setVisible(!view.bottomMaximized);
    bottomPane_->setVisible(view.bottomVisible);
    editorPane_->setVisible(view.editorVisible);
    diagramCanvas_->setVisible(!view.editorMaximized && !view.bottomMaximized);
    layout()->activate();
    upperPane_->layout()->activate();
    verticalSplitter_->setSizes(view.verticalSizes);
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
    diagramCanvas_->setVisible(!maximized && !upperPane_->isHidden());
    editorMaximizeBtn_->setText(maximized ? QStringLiteral("还原") : QStringLiteral("最大化"));
    if (!maximized && !editorPane_->isHidden()) {
        const int available = mainSplitter_->width() - mainSplitter_->handleWidth();
        const int width = editorWidth_ ? editorWidth_ : std::clamp(this->width() * 3 / 10, 220, 900);
        mainSplitter_->setSizes({width, std::max(1, available - width)});
        diagramCanvas_->setHorizontalScrollOffset(savedPanX);
        diagramCanvas_->setVerticalScrollOffset(savedPanY);
    }
    updateStationAlignmentAvailability();
}

void SchedulingWorkbench::collapseEditor() {
    setEditorMaximized(false);
    auto* button = editorButtons_[leftTabs_->currentIndex()];
    button->setChecked(false);
    editorPane_->hide();
    button->setFocus();
    updateStationAlignmentAvailability();
}

void SchedulingWorkbench::collapseBottom() {
    auto* button = bottomButtons_[bottomTabs_->currentIndex()];
    button->setChecked(false);
    setBottomMaximized(false);
    bottomPane_->hide();
    syncConflictAnalysis();
    bottomCollapseBtn_->setEnabled(false);
    button->setFocus();
}

void SchedulingWorkbench::showTrainTypesPage() {
    if (isStationFullscreenActive()) leaveStationFullscreen();
    showEditorPage(leftTabs_->indexOf(trainTypesTabWidget_));
}

void SchedulingWorkbench::showEditorPage(int index) {
    if (index < 0 || index >= leftTabs_->count()) return;
    leftTabs_->setCurrentIndex(index);
    editorTitle_->setText(leftTabs_->tabText(index));
    for (int i = 0; i < leftTabs_->count(); ++i) editorButtons_[i]->setChecked(i == index);
    if (upperPane_->isHidden()) setBottomMaximized(false);
    if (editorPane_->isHidden()) {
        editorPane_->show();
        setEditorMaximized(false);
    }
    rememberLayout();
    updateStationAlignmentAvailability();
}

void SchedulingWorkbench::showBottomPage(int index) {
    if (index < 0 || index >= bottomTabs_->count()) return;
    bottomTabs_->setCurrentIndex(index);
    bottomCollapseBtn_->setEnabled(true);
    for (int i = 0; i < bottomTabs_->count(); ++i) bottomButtons_[i]->setChecked(i == index);
    if (bottomPane_->isHidden() || index == 2) {
        bottomPane_->show();
        if (index == 2 && editorMaximized_) setEditorMaximized(false);
        setBottomMaximized(false);
    }
    rememberLayout();
    syncConflictAnalysis();
}

void SchedulingWorkbench::setBottomMaximized(bool maximized) {
    if (maximized) lineTable_->setStationAlignEnabled(false);
    const double savedPanX = diagramCanvas_->horizontalScrollOffset();
    const double savedPanY = diagramCanvas_->verticalScrollOffset();
    if (maximized) {
        upperPane_->setVisible(false);
        diagramCanvas_->setVisible(false);
    } else {
        diagramCanvas_->setVisible(!editorMaximized_);
        upperPane_->setVisible(true);
    }
    bottomMaximizeBtn_->setText(maximized ? QStringLiteral("还原") : QStringLiteral("最大化"));
    bottomMaximizeBtn_->setToolTip(maximized ? QStringLiteral("还原运行图和底部面板")
                                            : QStringLiteral("最大化底部面板"));
    if (!maximized) {
        const int total = verticalSplitter_->height() > 160
                              ? verticalSplitter_->height()
                              : std::max(height(), 640);
        const int avail = std::max(1, total - verticalSplitter_->handleWidth());
        const int bottom = std::min(bottomHeight_, std::max(100, avail / 2));
        verticalSplitter_->setSizes({std::max(140, avail - bottom), bottom});
        if (!editorMaximized_) {
            if (!editorPane_->isHidden()) {
                setEditorMaximized(false);
            } else {
                const int w = std::max(mainSplitter_->width(), std::max(width() - 60, 180));
                mainSplitter_->setSizes({0, w});
            }
            diagramCanvas_->setHorizontalScrollOffset(savedPanX);
            diagramCanvas_->setVerticalScrollOffset(savedPanY);
        }
    }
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
    connect(quickNewTrainBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onQuickNewTrain);
    connect(duplicateTrainBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onDuplicateCurrentTrain);
    connect(detailTimetableBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onOpenCurrentTimetable);
    connect(configRouteBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onOpenCurrentRouteConfig);
    connect(templateOnlyCheck_, &QCheckBox::toggled,
            this, &SchedulingWorkbench::onTemplateOnlyToggled);
    connect(syncWithBaseCheck_, &QCheckBox::toggled,
            this, &SchedulingWorkbench::onSyncWithBaseToggled);
    connect(numberRangeBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onNumberRangeManager);

    connect(anchorModeCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) { onPlanParamsChanged(); });
    connect(anchorTimeEdit_, &QLineEdit::editingFinished,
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
            this, &SchedulingWorkbench::onBatchScheduleDialog);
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
    connect(trainsPage_, &TrainsPage::editTrainRouteRequested,
            this, [this](const QString& trainIdQ) {
                showEditorPage(leftTabs_->indexOf(routeTabWidget_));
                routePanel_->loadTrainForEditing(QtSessionBridge::fromQString(trainIdQ));
            });

    connect(pickRouteOnNetworkBtn_, &QPushButton::clicked, this, [this]() {
        const core::TrainID tid =
            !currentTrainId_.empty() ? currentTrainId_ : schedTrainPicker_->currentTrainId();
        emit requestPickRouteOnNetwork(QtSessionBridge::toQString(tid));
    });
    connect(routePanel_, &RoutePanel::routeCommitted,
            this, [this](const QString& trainIdQ) {
                const core::TrainID tid = QtSessionBridge::fromQString(trainIdQ);
                planCache_.erase(tid);
                selectTrainForScheduling(tid);
                if (focusSnapshot_) focusCurrentTrain(true);
                else rebuildAxisAndDisplay(true);
            });

    // 运行图画布与时刻表联动
    connect(diagramCanvas_, &DiagramCanvasWidget::trainCompareToggleRequested, this,
            [this](const QString& id) { toggleTrainComparePin(id.toStdString()); });
    connect(globalConflictPanel_, &GlobalConflictPanel::addTrainsToCompareRequested, this,
            [this](const QStringList& list) {
        std::vector<core::TrainID> ids;
        for (const auto& id : list) ids.push_back(id.toStdString());
        pinTrainsForCompare(ids);
    });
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
        rebuildDisplayData(false);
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
        if (!id.isEmpty()) emit openTimetableDialogRequested(id, QString());
    });
    connect(stationTimetablePage_, &StationTimetablePage::openTrainTimetableRequested,
            this, &SchedulingWorkbench::openTimetableDialogRequested);
    if (globalConflictPanel_) {
        connect(globalConflictPanel_, &GlobalConflictPanel::jumpToConflictRequested,
                this, &SchedulingWorkbench::jumpToConflict);
        connect(bottomTabs_, &QTabWidget::currentChanged, this, &SchedulingWorkbench::syncConflictAnalysis);
        connect(globalConflictPanel_, &GlobalConflictPanel::filteredConflictsChanged, this, [this]() {
            if (conflictAnalysisActive_)
                diagramCanvas_->setConflictAnalysis(true, globalConflictPanel_->filteredConflicts());
        });
        connect(diagramCanvas_, &DiagramCanvasWidget::conflictClicked, this, [this](const QString& key) {
            if (conflictAnalysisActive_) globalConflictPanel_->selectConflictByKey(key);
        });
    }
}

QString SchedulingWorkbench::diagramToolHint() const {
    return conflictAnalysisActive_
        ? QStringLiteral("单击红色区段查看冲突原因，选中后可用“智能消解”预览方案")
        : QStringLiteral("单击运行线选车，双击编辑时刻表，拖动选中车次的节点调时");
}

void SchedulingWorkbench::syncConflictAnalysis() {
    const bool active = !bottomPane_->isHidden() && bottomTabs_->currentWidget() == globalConflictPanel_;
    if (conflictAnalysisActive_ == active) return;
    conflictAnalysisActive_ = active;
    if (active) globalConflictPanel_->refreshAll();
    else diagramCanvas_->setConflictAnalysis(false, {});
    emit statusHintChanged(QString(), false);
    emit diagramToolHintChanged(diagramToolHint());
}

void SchedulingWorkbench::showGlobalConflictTab() {
    if (bottomTabs_ && globalConflictPanel_) {
        showBottomPage(2);
    }
}

void SchedulingWorkbench::jumpToConflict(const QString& trainId,
                                         const QString& sectionId,
                                         const QString& occurrenceId) {
    (void)sectionId;
    if (!bridge_ || trainId.isEmpty()) {
        return;
    }
    const core::TrainID tid = QtSessionBridge::fromQString(trainId);
    if (bridge_->document().trains.count(tid) == 0) {
        return;
    }

    if (!switchEditingTrain(tid)) return;
    showBottomPage(2);
    if (upperPane_->isHidden()) setBottomMaximized(false);
    if (editorMaximized_) setEditorMaximized(false);
    if (!focusSnapshot_) focusCurrentTrain(true);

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

void SchedulingWorkbench::enterTrainFocus() {
    auto& view = focusSnapshot_.emplace();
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
    for (auto* option : {oppositeTrackCheck_, parallelNetsCheck_, proportionalYCheck_,
                         minuteLabelsCheck_, conflictCheck_, showSignalBoxesCheck_, showExternalLabelsCheck_})
        view.displayOptions.emplace_back(option, option->isChecked());
    view.trainLabelMode = trainLabelMode_->currentIndex();
    view.trainLabelRows = trainLabelRows_->value();
    view.externalLabelMode = externalLabelMode_->currentIndex();
    view.stopNodeMode = stopNodeMode_->currentIndex();
    view.axisFilter = axisTrainPicker_->filterCriteria();
    view.scheduleFilter = schedTrainPicker_->filterCriteria();
    view.stationSearch = planStationSearchEdit_->text();
    view.stopFilter = planStopFilterCombo_->currentIndex();
    view.editorTab = leftTabs_->currentIndex();
    view.bottomTab = bottomTabs_->currentIndex();
    view.editorVisible = !editorPane_->isHidden();
    view.bottomVisible = !bottomPane_->isHidden();
    view.maximized = upperPane_->isHidden();
    view.editorMaximized = editorMaximized_;
    view.editorWidth = editorWidth_;
    view.bottomHeight = bottomHeight_;
    view.horizontalSizes = mainSplitter_->sizes();
    view.verticalSizes = verticalSplitter_->sizes();
    updateTrainFocusControls();
}

void SchedulingWorkbench::leaveTrainFocus(bool restore) {
    if (!focusSnapshot_) return;
    auto view = std::move(*focusSnapshot_);
    focusSnapshot_.reset();
    updateTrainFocusControls();
    if (!restore || !bridge_) return;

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
    axisTrainPicker_->setFilterCriteria(view.axisFilter);
    schedTrainPicker_->setFilterCriteria(view.scheduleFilter);
    filterPlanStations(view.stationSearch, view.stopFilter);
    for (const auto& [option, checked] : view.displayOptions) {
        QSignalBlocker blocker(option);
        option->setChecked(checked);
    }
    trainLabelMode_->setCurrentIndex(view.trainLabelMode);
    trainLabelRows_->setValue(view.trainLabelRows);
    externalLabelMode_->setCurrentIndex(view.externalLabelMode);
    stopNodeMode_->setCurrentIndex(view.stopNodeMode);
    externalLabelMode_->setEnabled(showExternalLabelsCheck_->isChecked());
    if (view.range == 3 && timeRangeCombo_->findData(3) < 0)
        timeRangeCombo_->addItem(QStringLiteral("车次时段"), 3);
    if (view.range != 3) timeRangeCombo_->removeItem(timeRangeCombo_->findData(3));
    timeRangeCombo_->setCurrentIndex(timeRangeCombo_->findData(view.range));

    // 恢复控件尺寸后再还原视口，以免缩放和平移量被临时尺寸截断。
    editorWidth_ = view.editorWidth;
    bottomHeight_ = view.bottomHeight;
    leftTabs_->setCurrentIndex(view.editorTab);
    editorTitle_->setText(leftTabs_->tabText(view.editorTab));
    bottomTabs_->setCurrentIndex(view.bottomTab);
    bottomCollapseBtn_->setEnabled(view.bottomVisible);
    editorPane_->setVisible(view.editorVisible);
    bottomPane_->setVisible(view.bottomVisible);
    syncConflictAnalysis();
    for (int i = 0; i < leftTabs_->count(); ++i)
        editorButtons_[i]->setChecked(view.editorVisible && i == view.editorTab);
    for (int i = 0; i < bottomTabs_->count(); ++i)
        bottomButtons_[i]->setChecked(view.bottomVisible && i == view.bottomTab);
    setEditorMaximized(view.editorMaximized);
    setBottomMaximized(view.maximized);
    if (view.editorVisible) mainSplitter_->setSizes(view.horizontalSizes);
    if (view.bottomVisible && !view.maximized) verticalSplitter_->setSizes(view.verticalSizes);

    const auto& net = doc.railwayNetwork;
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
        currentAxis_ = std::move(view.axis);
        hasValidAxis_ = view.valid;
        rebuildDisplayData(false);
    }
    diagramCanvas_->setTimeRange(view.start, view.end);
    diagramCanvas_->setZoomFactors(view.zoomX, view.zoomY);
    diagramCanvas_->setHorizontalScrollOffset(view.panX);
    diagramCanvas_->setVerticalScrollOffset(view.panY);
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
    if (upperPane_->isHidden()) setBottomMaximized(false);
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

void SchedulingWorkbench::refreshAll() {
    const auto previousTrain = currentTrainId_;
    repopulateAxisSelectors();
    repopulateDiagramConfigCombo();
    repopulateSchedTrainCombo();
    const bool initialized = initializeDiagramAxis();
    loadPlanForTrain(currentTrainId_);
    if (focusSnapshot_ && previousTrain != currentTrainId_) leaveTrainFocus(true);
    else if (!initialized) rebuildAxisAndDisplay(false);

    if (trainsPage_) {
        trainsPage_->refresh();
    }
    if (routePanel_) {
        routePanel_->refresh();
    }
    if (stationTimetablePage_) {
        stationTimetablePage_->refresh();
    }
}

void SchedulingWorkbench::refreshCompare() {
    if (!bridge_ || !lineTable_) return;
    auto& ids = pinnedCompareTrains_;
    const auto& trains = bridge_->document().trains;
    ids.erase(std::remove_if(ids.begin(), ids.end(), [&](const auto& id) { return !trains.count(id); }), ids.end());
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
    refreshAll();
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
    bool needPlanTableRefresh = false;

    for (const auto& ev : events) {
        switch (ev.entity) {
            case core::DataChangedEvent::EntityType::Line:
            case core::DataChangedEvent::EntityType::Station:
            case core::DataChangedEvent::EntityType::Section:
            case core::DataChangedEvent::EntityType::SectionNet:
                needAxisRefresh = true;
                needDisplayRefresh = true;
                needPlanTableRefresh = true;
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
                needPlanTableRefresh = true;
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

    if (needAxisRefresh || needTrainListRefresh) {
        repopulateAxisSelectors();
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
    } else if (needPlanTableRefresh) {
        populatePlanTable();
    } else if (needPlanTimesRefresh) {
        refreshPlanTableTimesOnly();
    }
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
        if (hop >= rows.size() || !rows[hop].isSignalBox || showSignalBoxesCheck_->isChecked()) return;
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

    // 2. 按车次纵轴选择器（分级折叠 + 漏斗筛选）
    if (axisTrainPicker_) {
        axisTrainPicker_->refresh();
        if (axisTrainPicker_->currentTrainId().empty()) {
            std::vector<const core::Train*> validTrains;
            for (const auto& [tid, tr] : doc.trains) {
                (void)tid;
                if (tr.route.occurrences.size() >= 2) {
                    validTrains.push_back(&tr);
                }
            }
            if (!validTrains.empty()) {
                auto firstIt = std::min_element(
                    validTrains.begin(), validTrains.end(),
                    [](const core::Train* a, const core::Train* b) {
                        if (a->trainNumber != b->trainNumber) return a->trainNumber < b->trainNumber;
                        return a->id < b->id;
                    });
                axisTrainPicker_->setCurrentTrainId((*firstIt)->id, false);
            }
        }
    }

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

        for (const core::Station* st : stations) {
            const QString nameQ = formatStationSearchLabel(*st, &net.stationLevelConfig());
            const QString idQ = QtSessionBridge::toQString(st->id);
            customOriginCombo_->addItem(nameQ, idQ);
            customDestCombo_->addItem(nameQ, idQ);
            customViaCombo_->addItem(nameQ, idQ);
        }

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
    if (focusSnapshot_) syncFocusRelatedTrains();
    diagramCanvas_->setShowMinuteLabels(minuteLabelsCheck_->isChecked());
    diagramCanvas_->setShowConflicts(conflictCheck_->isChecked());
    diagramCanvas_->setShowSignalBoxes(showSb);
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
    return formatStationLabel(bridge_->document().railwayNetwork, id);
}

}  // namespace railweave::gui
