#include "gui/SchedulingWorkbench.h"

#include "gui/AppSettings.h"
#include "gui/AssistDialogs.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/RoutePanel.h"
#include "gui/StationSearchUtils.h"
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
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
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
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    // =========================================================================
    // 1. 顶部运行图控制栏（纵轴选择 + 视图/显示开关 + 操作按钮）
    // =========================================================================
    auto* topBarFrame = new QFrame(this);
    topBarFrame->setFrameShape(QFrame::StyledPanel);
    auto* topBarVBox = new QVBoxLayout(topBarFrame);
    topBarVBox->setContentsMargins(8, 6, 8, 6);
    topBarVBox->setSpacing(4);

    auto* axisRow = new QHBoxLayout();
    axisRow->setSpacing(6);

    axisRow->addWidget(new QLabel(QStringLiteral("运行图纵轴:"), topBarFrame));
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
    linePageLayout->addWidget(new QLabel(QStringLiteral("逻辑线路:"), linePage));
    lineCombo_ = new QComboBox(linePage);
    lineCombo_->setMinimumWidth(180);
    linePageLayout->addWidget(lineCombo_, 1);
    modeInputStack_->addWidget(linePage);

    // Page 1: 按车次绘制
    auto* trainPage = new QWidget(modeInputStack_);
    auto* trainPageLayout = new QHBoxLayout(trainPage);
    trainPageLayout->setContentsMargins(0, 0, 0, 0);
    trainPageLayout->setSpacing(6);
    trainPageLayout->addWidget(new QLabel(QStringLiteral("基准车次:"), trainPage));
    axisTrainPicker_ = new TrainPickerWidget(bridge_, trainPage);
    axisTrainPicker_->setRequireValidRoute(true);
    axisTrainPicker_->setEmptyPlaceholder(QStringLiteral("选择基准车次"));
    axisTrainPicker_->setMinimumWidth(210);
    trainPageLayout->addWidget(axisTrainPicker_, 1);
    modeInputStack_->addWidget(trainPage);

    // Page 2: 自定义起终点
    auto* customPage = new QWidget(modeInputStack_);
    auto* customLayout = new QHBoxLayout(customPage);
    customLayout->setContentsMargins(0, 0, 0, 0);
    customLayout->setSpacing(4);
    customOriginCombo_ = new QComboBox(customPage);
    customOriginCombo_->setMinimumWidth(110);
    configureSearchableStationCombo(customOriginCombo_, QStringLiteral("搜索起点站..."));
    customOriginPickBtn_ = new QToolButton(customPage);
    customOriginPickBtn_->setText(QStringLiteral("筛选"));
    customOriginPickBtn_->setToolTip(QStringLiteral("按关键字/线路/等级筛选起点站"));

    customDestCombo_ = new QComboBox(customPage);
    customDestCombo_->setMinimumWidth(110);
    configureSearchableStationCombo(customDestCombo_, QStringLiteral("搜索终点站..."));
    customDestPickBtn_ = new QToolButton(customPage);
    customDestPickBtn_->setText(QStringLiteral("筛选"));
    customDestPickBtn_->setToolTip(QStringLiteral("按关键字/线路/等级筛选终点站"));

    customViaCombo_ = new QComboBox(customPage);
    customViaCombo_->setMinimumWidth(100);
    configureSearchableStationCombo(customViaCombo_, QStringLiteral("搜索途经站..."));

    customNetCombo_ = new QComboBox(customPage);
    customNetCombo_->setMinimumWidth(105);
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
    customLayout->addWidget(customViaCombo_);
    customLayout->addWidget(new QLabel(QStringLiteral("线网:"), customPage));
    customLayout->addWidget(customNetCombo_);
    customLayout->addWidget(findCustomAxisBtn_);
    customLayout->addWidget(customCandidateCombo_, 1);
    modeInputStack_->addWidget(customPage);

    axisRow->addWidget(modeInputStack_, 1);

    oppositeTrackCheck_ = new QCheckBox(QStringLiteral("含对向线"), topBarFrame);
    oppositeTrackCheck_->setChecked(true);
    oppositeTrackCheck_->setToolTip(QStringLiteral(
        "勾选后同时绘制复线区间的对向轨道列车；若区间为双向单线，则无论是否勾选均会绘制"));
    axisRow->addWidget(oppositeTrackCheck_);

    parallelNetsCheck_ = new QCheckBox(QStringLiteral("含平行线网"), topBarFrame);
    parallelNetsCheck_->setChecked(false);
    parallelNetsCheck_->setToolTip(QStringLiteral(
        "合并显示同走廊其他平行复线网（如复复线快慢线）上的车次"));
    axisRow->addWidget(parallelNetsCheck_);

    invertAxisBtn_ = new QPushButton(QStringLiteral("倒置线路"), topBarFrame);
    invertAxisBtn_->setCheckable(true);
    invertAxisBtn_->setToolTip(QStringLiteral("上下倒置运行图站序纵轴与对齐时刻表行序"));
    axisRow->addWidget(invertAxisBtn_);

    backToNetworkBtn_ = new QPushButton(QStringLiteral("返回线路图"), topBarFrame);
    axisRow->addWidget(backToNetworkBtn_);

    topBarVBox->addLayout(axisRow);

    auto* viewRow = new QHBoxLayout();
    viewRow->setSpacing(8);

    viewRow->addWidget(new QLabel(QStringLiteral("时间范围:"), topBarFrame));
    timeRangeCombo_ = new QComboBox(topBarFrame);
    timeRangeCombo_->addItem(QStringLiteral("全天 00:00–24:00"), 0);
    timeRangeCombo_->addItem(QStringLiteral("运营日 05:00–25:00"), 1);
    timeRangeCombo_->addItem(QStringLiteral("自动适应列车"), 2);
    viewRow->addWidget(timeRangeCombo_);

    proportionalYCheck_ = new QCheckBox(QStringLiteral("按时分站距"), topBarFrame);
    proportionalYCheck_->setChecked(true);
    viewRow->addWidget(proportionalYCheck_);

    minuteLabelsCheck_ = new QCheckBox(QStringLiteral("分钟标注"), topBarFrame);
    minuteLabelsCheck_->setChecked(true);
    viewRow->addWidget(minuteLabelsCheck_);

    conflictCheck_ = new QCheckBox(QStringLiteral("冲突高亮"), topBarFrame);
    conflictCheck_->setChecked(true);
    viewRow->addWidget(conflictCheck_);

    showSignalBoxesCheck_ = new QCheckBox(QStringLiteral("显示信号场"), topBarFrame);
    showSignalBoxesCheck_->setChecked(true);
    showSignalBoxesCheck_->setToolTip(
        QStringLiteral("开启后在运行图与时刻表展示信号场位置；关闭后按客运站均分站距"));
    viewRow->addWidget(showSignalBoxesCheck_);

    showExternalLabelsCheck_ = new QCheckBox(QStringLiteral("显示外线始发终到标注"), topBarFrame);
    showExternalLabelsCheck_->setChecked(true);
    showExternalLabelsCheck_->setToolTip(
        QStringLiteral("在运行图进出轴端头显示车次真实始发/终到站标注（← 〇〇发 / 〇〇行 →）"));
    viewRow->addWidget(showExternalLabelsCheck_);

    viewRow->addStretch(1);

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

    viewRow->addWidget(zoomOutBtn_);
    viewRow->addWidget(zoomInBtn_);
    viewRow->addWidget(zoomYOutBtn_);
    viewRow->addWidget(zoomYInBtn_);
    viewRow->addWidget(fitAllBtn_);
    viewRow->addWidget(exportPngBtn_);

    topBarVBox->addLayout(viewRow);

    auto* configRow = new QHBoxLayout();
    configRow->setSpacing(6);
    configRow->addWidget(new QLabel(QStringLiteral("保存视图:"), topBarFrame));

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

    configRow->addWidget(diagramConfigCombo_);
    configRow->addWidget(saveDiagramConfigBtn_);
    configRow->addWidget(newDiagramConfigBtn_);
    configRow->addWidget(renameDiagramConfigBtn_);
    configRow->addWidget(deleteDiagramConfigBtn_);
    configRow->addStretch(1);

    auto* dragTipLabel = new QLabel(
        QStringLiteral("提示: 选中列车后可水平拖拽时刻节点（Shift 顺延后续站 / Alt 1s 精调）"),
        topBarFrame);
    dragTipLabel->setStyleSheet(QStringLiteral("color: #64748B; font-size: 11px;"));
    configRow->addWidget(dragTipLabel);

    topBarVBox->addLayout(configRow);
    root->addWidget(topBarFrame);

    // =========================================================================
    // 2. 主水平分割区：左侧排图/管理区 (~390px) + 右侧画布/时刻表工作区
    // =========================================================================
    mainSplitter_ = new QSplitter(Qt::Horizontal, this);

    // 左侧选项卡
    leftTabs_ = new QTabWidget(mainSplitter_);
    leftTabs_->setMinimumWidth(340);

    // -------------------------------------------------------------------------
    // Tab 0: 列车排图与单站停站
    // -------------------------------------------------------------------------
    auto* schedTab = new QWidget(leftTabs_);
    auto* schedLayout = new QVBoxLayout(schedTab);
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
    templateRow->addWidget(templateOnlyCheck_);
    templateRow->addWidget(syncWithBaseCheck_);
    templateRow->addStretch(1);
    templateRow->addWidget(duplicateTrainBtn_);
    templateRow->addWidget(numberRangeBtn_);
    schedLayout->addLayout(templateRow);

    // 可折叠自定义排图参数区（默认收起，保持排图区简洁）
    auto* paramBox = new QFrame(schedTab);
    paramBox->setFrameShape(QFrame::StyledPanel);
    paramBox->setStyleSheet(QStringLiteral(
        "QFrame { border: 1px solid #E2E8F0; border-radius: 6px; background: #F8FAFC; }"));
    auto* paramBoxLayout = new QVBoxLayout(paramBox);
    paramBoxLayout->setContentsMargins(6, 4, 6, 4);
    paramBoxLayout->setSpacing(4);

    paramToggleBtn_ = new QToolButton(paramBox);
    paramToggleBtn_->setText(QStringLiteral("▸ 排图推算参数"));
    paramToggleBtn_->setCheckable(true);
    paramToggleBtn_->setChecked(false);
    paramToggleBtn_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    paramToggleBtn_->setAutoRaise(true);
    paramToggleBtn_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    paramToggleBtn_->setStyleSheet(QStringLiteral(
        "QToolButton { text-align: left; font-weight: 600; color: #334155; padding: 2px 4px; border: none; }"
        "QToolButton:hover { color: #1D4ED8; }"));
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

    dwellPenaltyRow->addWidget(new QLabel(QStringLiteral("默认停站:"), paramContentWidget_));
    dwellPenaltyRow->addWidget(defaultDwellSpin_, 1);
    dwellPenaltyRow->addWidget(new QLabel(QStringLiteral("起停附加:"), paramContentWidget_));
    dwellPenaltyRow->addWidget(penaltySpin_, 1);
    paramForm->addRow(QStringLiteral("停站时分:"), dwellPenaltyRow);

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
    runFactorRow->addWidget(new QLabel(QStringLiteral("取整:"), paramContentWidget_));
    runFactorRow->addWidget(roundingCombo_);
    paramForm->addRow(QStringLiteral("兜底区间:"), runFactorRow);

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

    presetRow->addWidget(presetAllStopBtn);
    presetRow->addWidget(presetByTypeBtn);
    presetRow->addWidget(minLevelSpin_);
    presetRow->addWidget(presetLevelApplyBtn);
    presetRow->addWidget(presetEndpointsBtn);
    schedLayout->addLayout(presetRow);

    connect(presetAllStopBtn, &QPushButton::clicked, this, [this]() { onApplyStopPreset(0); });
    connect(presetByTypeBtn, &QPushButton::clicked, this, [this]() { onApplyStopPreset(1); });
    connect(presetLevelApplyBtn, &QPushButton::clicked, this, [this]() { onApplyStopPreset(2); });
    connect(presetEndpointsBtn, &QPushButton::clicked, this, [this]() { onApplyStopPreset(3); });

    // 单站停站表搜索与过滤栏
    auto* planFilterRow = new QHBoxLayout();
    planFilterRow->setSpacing(4);
    planStationSearchEdit_ = new QLineEdit(schedTab);
    planStationSearchEdit_->setPlaceholderText(QStringLiteral("搜索/筛选单站（站名/副站名/Lv）..."));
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

    // 单站定制停站表 (9 列：保留 0..6 索引，新增 7=到达 / 8=出发 快捷编辑)
    planTable_ = new QTableWidget(schedTab);
    planTable_->setColumnCount(PlanColumnCount);
    planTable_->setHorizontalHeaderLabels({
        QStringLiteral("序"),
        QStringLiteral("车站"),
        QStringLiteral("停站类型"),
        QStringLiteral("定制停站(s)"),
        QStringLiteral("区间时分(s)"),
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
    planTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(PlanStation, QHeaderView::Interactive);
    planTable_->setColumnWidth(PlanStation, 128);
    schedLayout->addWidget(planTable_, 1);

    planSummaryLabel_ = new QLabel(QStringLiteral("请选择一趟已配置路径的列车。"), schedTab);
    planSummaryLabel_->setWordWrap(true);
    planSummaryLabel_->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));
    schedLayout->addWidget(planSummaryLabel_);

    // 底部操作栏
    auto* bottomBtnRow = new QHBoxLayout();
    bottomBtnRow->setSpacing(6);
    applyPlanBtn_ = new QPushButton(QStringLiteral("写入时刻表"), schedTab);
    applyPlanBtn_->setToolTip(QStringLiteral("按当前停站与参数推算并写入列车时刻表"));
    applyPlanBtn_->setStyleSheet(QStringLiteral("font-weight: bold;"));
    batchScheduleBtn_ = new QPushButton(QStringLiteral("批量排图"), schedTab);
    batchScheduleBtn_->setToolTip(QStringLiteral("按周期发车间隔批量排图"));
    reverseReturnBtn_ = new QPushButton(QStringLiteral("对向回程"), schedTab);
    reverseReturnBtn_->setToolTip(QStringLiteral("生成对向折返/回程车次与时刻表"));
    bottomBtnRow->addWidget(applyPlanBtn_, 1);
    bottomBtnRow->addWidget(batchScheduleBtn_);
    bottomBtnRow->addWidget(reverseReturnBtn_);
    schedLayout->addLayout(bottomBtnRow);

    leftTabs_->addTab(schedTab, QStringLiteral("排图与停站"));

    // -------------------------------------------------------------------------
    // Tab 1: 列车列表
    // -------------------------------------------------------------------------
    trainsPage_ = new TrainsPage(bridge_, leftTabs_);
    leftTabs_->addTab(trainsPage_, QStringLiteral("列车列表"));

    // -------------------------------------------------------------------------
    // Tab 2: 列车种别
    // -------------------------------------------------------------------------
    trainTypesPage_ = new TrainTypesPage(bridge_, leftTabs_);
    leftTabs_->addTab(trainTypesPage_, QStringLiteral("列车种别"));

    // -------------------------------------------------------------------------
    // Tab 3: 路径构路
    // -------------------------------------------------------------------------
    routeTabWidget_ = new QWidget(leftTabs_);
    auto* routeTabLayout = new QVBoxLayout(routeTabWidget_);
    routeTabLayout->setContentsMargins(4, 4, 4, 4);
    routeTabLayout->setSpacing(4);
    pickRouteOnNetworkBtn_ = new QPushButton(QStringLiteral("在线路图画布交互选点"), routeTabWidget_);
    routePanel_ = new RoutePanel(bridge_, nullptr, routeTabWidget_);
    routeTabLayout->addWidget(pickRouteOnNetworkBtn_);
    routeTabLayout->addWidget(routePanel_, 1);
    leftTabs_->addTab(routeTabWidget_, QStringLiteral("路径构路"));

    mainSplitter_->addWidget(leftTabs_);

    // =========================================================================
    // 3. 右侧上下分割区：运行图画布 + 对齐/单站时刻表
    // =========================================================================
    rightSplitter_ = new QSplitter(Qt::Vertical, mainSplitter_);

    diagramCanvas_ = new DiagramCanvasWidget(rightSplitter_);
    diagramCanvas_->setMinimumHeight(260);
    rightSplitter_->addWidget(diagramCanvas_);

    bottomTabs_ = new QTabWidget(rightSplitter_);

    axisTimetableTable_ = new QTableWidget(bottomTabs_);
    axisTimetableTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    axisTimetableTable_->setSelectionBehavior(QAbstractItemView::SelectItems);
    axisTimetableTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    axisTimetableTable_->setAlternatingRowColors(true);
    axisTimetableTable_->horizontalHeader()->setDefaultAlignment(Qt::AlignCenter);
    axisTimetableTable_->verticalHeader()->setDefaultAlignment(Qt::AlignRight | Qt::AlignVCenter);
    bottomTabs_->addTab(axisTimetableTable_, QStringLiteral("线路时刻表"));

    stationTimetablePage_ = new StationTimetablePage(bridge_, bottomTabs_);
    bottomTabs_->addTab(stationTimetablePage_, QStringLiteral("单站时刻表"));

    globalConflictPanel_ = new GlobalConflictPanel(bridge_, bottomTabs_);
    bottomTabs_->addTab(globalConflictPanel_, QStringLiteral("全网冲突"));

    rightSplitter_->addWidget(bottomTabs_);
    rightSplitter_->setStretchFactor(0, 2);
    rightSplitter_->setStretchFactor(1, 1);

    mainSplitter_->addWidget(rightSplitter_);
    mainSplitter_->setStretchFactor(0, 0);
    mainSplitter_->setStretchFactor(1, 1);
    mainSplitter_->setSizes({395, 860});

    root->addWidget(mainSplitter_, 1);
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
                diagramCanvas_->setSelectedTrainId(tid);
                if (!populating_ && tid != currentTrainId_) {
                    selectTrainForScheduling(tid);
                }
            });
    connect(trainsPage_, &TrainsPage::editTimetableRequested,
            this, [this](const QString& trainIdQ) {
                emit openTimetableDialogRequested(trainIdQ, QString());
            });
    connect(trainsPage_, &TrainsPage::editTrainRouteRequested,
            this, [this](const QString& trainIdQ) {
                leftTabs_->setCurrentWidget(routeTabWidget_);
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
                rebuildAxisAndDisplay(true);
            });

    // 运行图画布与时刻表联动
    connect(diagramCanvas_, &DiagramCanvasWidget::trainClicked,
            this, &SchedulingWorkbench::onCanvasTrainClicked);
    connect(diagramCanvas_, &DiagramCanvasWidget::trainDoubleClicked,
            this, &SchedulingWorkbench::onCanvasTrainDoubleClicked);
    connect(diagramCanvas_, &DiagramCanvasWidget::stationClicked,
            this, &SchedulingWorkbench::onCanvasStationClicked);
    connect(diagramCanvas_, &DiagramCanvasWidget::axisHopNetClicked,
            this, &SchedulingWorkbench::onCanvasAxisHopNetClicked);
    connect(diagramCanvas_, &DiagramCanvasWidget::hoveredInfoChanged, this,
            [this](const QString& text) { emit statusHintChanged(text, false); });
    connect(diagramCanvas_, &DiagramCanvasWidget::trainNodeTimeDragged,
            this, &SchedulingWorkbench::onCanvasNodeTimeDragged);

    connect(axisTimetableTable_, &QTableWidget::cellDoubleClicked,
            this, &SchedulingWorkbench::onAxisTimetableCellDoubleClicked);
    connect(stationTimetablePage_, &StationTimetablePage::openTrainTimetableRequested,
            this, &SchedulingWorkbench::openTimetableDialogRequested);
    if (globalConflictPanel_) {
        connect(globalConflictPanel_, &GlobalConflictPanel::jumpToConflictRequested,
                this, &SchedulingWorkbench::jumpToConflict);
    }
}

void SchedulingWorkbench::showGlobalConflictTab() {
    if (bottomTabs_ && globalConflictPanel_) {
        bottomTabs_->setCurrentWidget(globalConflictPanel_);
        globalConflictPanel_->refreshAll();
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

    selectTrainForScheduling(tid);
    diagramCanvas_->setSelectedTrainId(tid);

    bool visibleInCurrentAxis = false;
    for (const auto& run : displayData_.trainRuns) {
        if (run.trainId == tid && !run.segments.empty()) {
            visibleInCurrentAxis = true;
            break;
        }
    }
    if (!visibleInCurrentAxis && axisModeCombo_) {
        axisModeCombo_->setCurrentIndex(static_cast<int>(logic::DiagramAxisMode::ByTrain));
        if (axisTrainPicker_) {
            axisTrainPicker_->setCurrentTrainId(tid, true);
        }
    }

    if (!occurrenceId.isEmpty()) {
        emit openTimetableDialogRequested(trainId, occurrenceId);
    }
}

void SchedulingWorkbench::refreshAll() {
    repopulateAxisSelectors();
    repopulateDiagramConfigCombo();
    repopulateSchedTrainCombo();
    loadPlanForTrain(currentTrainId_);
    rebuildAxisAndDisplay(true);

    if (trainsPage_) {
        trainsPage_->refresh();
    }
    if (trainTypesPage_) {
        trainTypesPage_->refresh();
    }
    if (routePanel_) {
        routePanel_->refresh();
    }
    if (stationTimetablePage_) {
        stationTimetablePage_->refresh();
    }
}

void SchedulingWorkbench::onDocumentReset() {
    planCache_.clear();
    customAxes_.clear();
    {
        QSignalBlocker blocker(customCandidateCombo_);
        customCandidateCombo_->clear();
        customCandidateCombo_->setToolTip({});
    }
    currentTrainId_.clear();
    currentDiagramConfigId_.clear();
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
    if (needTrainListRefresh) {
        repopulateSchedTrainCombo();
        syncTemplateControlsFromCurrentTrain();
    }
    if (currentTrainRouteOrDeleted) {
        loadPlanForTrain(currentTrainId_);
    } else if (needPlanTableRefresh) {
        populatePlanTable();
    } else if (needPlanTimesRefresh) {
        refreshPlanTableTimesOnly();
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
    clearActiveDiagramConfigSelection();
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
    (void)trainId;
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
    (void)index;
    rebuildDisplayData(true);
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
    diagramCanvas_->setDisplayData(displayData_);
    diagramCanvas_->setShowMinuteLabels(minuteLabelsCheck_->isChecked());
    diagramCanvas_->setShowConflicts(conflictCheck_->isChecked());
    diagramCanvas_->setShowSignalBoxes(showSb);
    diagramCanvas_->setShowExternalLabels(showExt);
    diagramCanvas_->setSelectedTrainId(currentTrainId_);

    const int rangeMode = timeRangeCombo_->currentData().toInt();
    if (rangeMode == 0) {
        diagramCanvas_->setTimeRange(core::ServiceTime{0}, core::ServiceTime{86400});
    } else if (rangeMode == 1) {
        diagramCanvas_->setTimeRange(core::ServiceTime{5 * 3600}, core::ServiceTime{25 * 3600});
    } else if (fitTimeRangeIfAuto) {
        diagramCanvas_->fitToTrains();
    }

    populateAxisTimetableTable();
}

logic::DiagramRenderOptions SchedulingWorkbench::buildRenderOptions() const {
    logic::DiagramRenderOptions opts;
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
