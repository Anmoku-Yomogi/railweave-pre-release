#include "gui/SchedulingWorkbench.h"

#include "app/Commands.h"
#include "app/TrainCommands.h"
#include "gui/AppSettings.h"
#include "gui/AssistDialogs.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/QtSessionBridge.h"
#include "gui/RoutePanel.h"
#include "gui/StationSearchUtils.h"
#include "gui/TrainPanels.h"
#include "logic/RouteService.h"
#include "logic/TimetableService.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>

namespace railweave::gui {

namespace {

class ScopedBoolGuard {
public:
    explicit ScopedBoolGuard(bool& flag) : flag_(flag), prev_(flag) { flag_ = true; }
    ~ScopedBoolGuard() { flag_ = prev_; }

private:
    bool& flag_;
    bool prev_;
};

QIcon makeColorSwatchIcon(const QColor& color) {
    QPixmap pm(12, 12);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(color.isValid() ? color : QColor(QStringLiteral("#475569")));
    p.setPen(QColor(QStringLiteral("#CBD5E1")));
    p.drawRoundedRect(1, 1, 10, 10, 2, 2);
    return QIcon(pm);
}

QString formatCompactTime(const std::optional<core::ServiceTime>& t) {
    if (!t.has_value()) {
        return QString();
    }
    const bool needSec = (t->seconds % 60 != 0);
    return QtSessionBridge::toQString(
        logic::TimeFormatter::formatServiceTime(*t, needSec, logic::CrossMidnightStyle::Extended24));
}

void splitTrainNumberPrefix(const QString& src, QString& prefixOut, int& numberOut, int& widthOut) {
    const QRegularExpression re(QStringLiteral("^([^0-9]*)([0-9]+)$"));
    const auto match = re.match(src.trimmed());
    if (match.hasMatch()) {
        prefixOut = match.captured(1);
        const QString numStr = match.captured(2);
        numberOut = numStr.toInt();
        widthOut = numStr.length();
    } else {
        prefixOut = src.trimmed() + QStringLiteral("_");
        numberOut = 1;
        widthOut = 1;
    }
}

QString formatTrainNumberWithSeq(const QString& prefix, int num, int width) {
    return prefix + QStringLiteral("%1").arg(num, width, 10, QLatin1Char('0'));
}

std::optional<core::ServiceTime> findTrainLastTimedPoint(const core::Train& train) {
    for (auto it = train.schedule.records.rbegin(); it != train.schedule.records.rend(); ++it) {
        if (it->stopType == core::StopType::None) {
            continue;
        }
        if (it->arrivalTime.has_value()) {
            return it->arrivalTime;
        }
        if (it->departureTime.has_value()) {
            return it->departureTime;
        }
    }
    return std::nullopt;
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
    axisTrainCombo_ = new QComboBox(trainPage);
    axisTrainCombo_->setMinimumWidth(180);
    trainPageLayout->addWidget(axisTrainCombo_, 1);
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

    findCustomAxisBtn_ = new QPushButton(QStringLiteral("寻路"), customPage);
    customCandidateCombo_ = new QComboBox(customPage);
    customCandidateCombo_->setMinimumWidth(105);

    customLayout->addWidget(new QLabel(QStringLiteral("起:"), customPage));
    customLayout->addWidget(customOriginCombo_, 1);
    customLayout->addWidget(customOriginPickBtn_);
    customLayout->addWidget(new QLabel(QStringLiteral("终:"), customPage));
    customLayout->addWidget(customDestCombo_, 1);
    customLayout->addWidget(customDestPickBtn_);
    customLayout->addWidget(new QLabel(QStringLiteral("经:"), customPage));
    customLayout->addWidget(customViaCombo_);
    customLayout->addWidget(findCustomAxisBtn_);
    customLayout->addWidget(customCandidateCombo_);
    modeInputStack_->addWidget(customPage);

    axisRow->addWidget(modeInputStack_, 1);

    oppositeTrackCheck_ = new QCheckBox(QStringLiteral("含对向线"), topBarFrame);
    oppositeTrackCheck_->setChecked(true);
    oppositeTrackCheck_->setToolTip(QStringLiteral(
        "勾选后同时绘制复线区间的对向轨道列车；若区间为双向单线，则无论是否勾选均会绘制"));
    axisRow->addWidget(oppositeTrackCheck_);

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
    schedTrainCombo_ = new QComboBox(schedTab);
    schedTrainCombo_->setMinimumWidth(100);
    targetRow->addWidget(schedTrainCombo_, 1);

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
    planStationSearchEdit_->setPlaceholderText(QStringLiteral("搜索/筛选单站（站名/简称/Lv）..."));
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
    planTable_->setColumnCount(9);
    planTable_->setHorizontalHeaderLabels({
        QStringLiteral("序"),
        QStringLiteral("车站"),
        QStringLiteral("停站类型"),
        QStringLiteral("定制停站(s)"),
        QStringLiteral("区间时分(s)"),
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
    planTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    planTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(6, QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(7, QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(8, QHeaderView::ResizeToContents);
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
    connect(axisTrainCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &SchedulingWorkbench::onAxisTrainComboChanged);
    connect(findCustomAxisBtn_, &QPushButton::clicked,
            this, &SchedulingWorkbench::onFindCustomAxis);
    connect(customOriginPickBtn_, &QToolButton::clicked, this, [this]() {
        openCustomStationPicker(customOriginCombo_, QStringLiteral("选择自定义起点站"));
    });
    connect(customDestPickBtn_, &QToolButton::clicked, this, [this]() {
        openCustomStationPicker(customDestCombo_, QStringLiteral("选择自定义终点站"));
    });
    connect(customCandidateCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &SchedulingWorkbench::onCustomCandidateChanged);
    connect(oppositeTrackCheck_, &QCheckBox::toggled,
            this, &SchedulingWorkbench::onOppositeTrackToggled);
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
    connect(schedTrainCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &SchedulingWorkbench::onSchedTrainComboChanged);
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
        const QString tidQ = !currentTrainId_.empty()
                                 ? QtSessionBridge::toQString(currentTrainId_)
                                 : schedTrainCombo_->currentData().toString();
        emit requestPickRouteOnNetwork(tidQ);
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
        if (axisTrainCombo_) {
            const int idx = axisTrainCombo_->findData(trainId);
            if (idx >= 0) {
                axisTrainCombo_->setCurrentIndex(idx);
            }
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
                needAxisRefresh = true;
                needDisplayRefresh = true;
                needPlanTableRefresh = true;
                break;
            case core::DataChangedEvent::EntityType::Section:
            case core::DataChangedEvent::EntityType::SectionNet:
                needAxisRefresh = true;
                needDisplayRefresh = true;
                break;
            case core::DataChangedEvent::EntityType::Train:
                needTrainListRefresh = true;
                needAxisRefresh = true;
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
                break;
        }
    }

    if (needAxisRefresh) {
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
    if (needAxisRefresh || needDisplayRefresh) {
        rebuildAxisAndDisplay(false);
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
        const int trIdx = axisTrainCombo_->findData(QtSessionBridge::toQString(trainId));
        if (trIdx >= 0) {
            QSignalBlocker bTr(axisTrainCombo_);
            axisTrainCombo_->setCurrentIndex(trIdx);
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

void SchedulingWorkbench::selectTrainForScheduling(const core::TrainID& trainId) {
    if (currentTrainId_ == trainId && !trainId.empty()) {
        // 确保下拉框同步
        const int idx = schedTrainCombo_->findData(QtSessionBridge::toQString(trainId));
        if (idx >= 0 && schedTrainCombo_->currentIndex() != idx) {
            QSignalBlocker b(schedTrainCombo_);
            schedTrainCombo_->setCurrentIndex(idx);
        }
        syncTemplateControlsFromCurrentTrain();
        return;
    }

    cacheCurrentPlan();
    currentTrainId_ = trainId;
    {
        ScopedBoolGuard guard(populating_);
        const int idx = schedTrainCombo_->findData(QtSessionBridge::toQString(trainId));
        if (idx >= 0) {
            QSignalBlocker b(schedTrainCombo_);
            schedTrainCombo_->setCurrentIndex(idx);
        }
    }

    loadPlanForTrain(trainId);
    diagramCanvas_->setSelectedTrainId(trainId);
    if (trainsPage_ && !trainId.empty()) {
        ScopedBoolGuard guard(populating_);
        trainsPage_->selectTrain(trainId);
    }
}

void SchedulingWorkbench::setStationStopTypeInPlan(std::size_t row,
                                                  core::StopType stopType,
                                                  std::optional<int64_t> customDwellSec) {
    if (row >= currentPlan_.stationRules.size()) {
        return;
    }
    if (bridge_) {
        const core::Station* st =
            bridge_->document().railwayNetwork.getStation(currentPlan_.stationRules[row].stationId);
        if (st && st->isSignalBox()) {
            if (stopType == core::StopType::Stop) {
                stopType = core::StopType::Pass;
            }
            customDwellSec.reset();
        }
    }
    currentPlan_.stationRules[row].stopType = stopType;
    currentPlan_.stationRules[row].customDwellSeconds = customDwellSec;
    cacheCurrentPlan();
    setPlanDirty(true);

    ScopedBoolGuard guard(populating_);
    const int r = static_cast<int>(row);
    if (auto* combo = qobject_cast<QComboBox*>(planTable_->cellWidget(r, 2))) {
        QSignalBlocker b(combo);
        const int cIdx = combo->findData(static_cast<int>(stopType));
        if (cIdx >= 0) {
            combo->setCurrentIndex(cIdx);
        }
    }
    if (auto* dwellItem = planTable_->item(r, 3)) {
        dwellItem->setText(customDwellSec.has_value()
                               ? QString::number(*customDwellSec)
                               : QString());
    }
}

bool SchedulingWorkbench::applyCurrentSchedulePlan() {
    if (!bridge_ || currentTrainId_.empty()) {
        emit statusHintChanged(QStringLiteral("请先选择要排图的目标列车。"), true);
        return false;
    }
    const auto& doc = bridge_->document();
    auto trIt = doc.trains.find(currentTrainId_);
    if (trIt == doc.trains.end()) {
        emit statusHintChanged(QStringLiteral("未找到目标列车。"), true);
        return false;
    }
    const core::Train& train = trIt->second;
    if (train.route.occurrences.size() < 2) {
        emit statusHintChanged(QStringLiteral("该列车尚未配置完整路径（至少需 2 个车站），请先配置路径。"), true);
        QMessageBox::information(this, QStringLiteral("排图提示"),
                                 QStringLiteral("该列车尚未配置完整运行路径，请先配置路径后再生成时刻表。"));
        return false;
    }

    const auto parsedAnchor = logic::TimeParser::parseServiceTime(
        QtSessionBridge::fromQString(anchorTimeEdit_->text().trimmed()));
    if (!parsedAnchor.success) {
        emit statusHintChanged(QtSessionBridge::toQString(parsedAnchor.errorMessage), true);
        QMessageBox::warning(this, QStringLiteral("基准时刻格式错误"),
                             QtSessionBridge::toQString(parsedAnchor.errorMessage));
        return false;
    }

    syncCurrentPlanFromUiParams();
    currentPlan_.anchorTime = parsedAnchor.value;
    cacheCurrentPlan();

    auto schedRes = logic::DiagramService::generateScheduleFromPlan(doc, train, currentPlan_);
    if (!schedRes.success) {
        emit statusHintChanged(QtSessionBridge::toQString(schedRes.errorMessage), true);
        QMessageBox::warning(this, QStringLiteral("生成时刻表失败"),
                             QtSessionBridge::toQString(schedRes.errorMessage));
        return false;
    }

    auto cmd = std::make_unique<app::ModifyScheduleCommand>(
        train.id, std::move(schedRes.value), "应用自定义排图计划");
    auto execRes = bridge_->execute(std::move(cmd), false);
    if (!execRes.success) {
        emit statusHintChanged(QtSessionBridge::toQString(execRes.errorMessage), true);
        QMessageBox::warning(this, QStringLiteral("写入时刻表失败"),
                             QtSessionBridge::toQString(execRes.errorMessage));
        return false;
    }

    setPlanDirty(false);
    diagramCanvas_->setSelectedTrainId(train.id);
    emit statusHintChanged(
        QStringLiteral("已生成并写入车次 %1 的时刻表")
            .arg(QtSessionBridge::toQString(train.trainNumber)),
        false);
    return true;
}

void SchedulingWorkbench::applyDefaultDwellSetting(int seconds) {
    const int clamped = std::max(0, seconds);
    if (defaultDwellSpin_) {
        QSignalBlocker b(defaultDwellSpin_);
        defaultDwellSpin_->setValue(clamped);
    }
    currentPlan_.defaultDwellSeconds = clamped;
    if (!currentTrainId_.empty()) {
        cacheCurrentPlan();
    }
}

void SchedulingWorkbench::setParamSectionExpanded(bool expanded) {
    if (paramToggleBtn_) {
        QSignalBlocker b(paramToggleBtn_);
        paramToggleBtn_->setChecked(expanded);
        paramToggleBtn_->setText(expanded
                                     ? QStringLiteral("▾ 排图推算参数")
                                     : QStringLiteral("▸ 排图推算参数"));
    }
    if (paramContentWidget_) {
        paramContentWidget_->setVisible(expanded);
    }
}

void SchedulingWorkbench::setPlanDirty(bool dirty) {
    planDirty_ = dirty;
    if (applyPlanBtn_) {
        applyPlanBtn_->setText(planDirty_
                                   ? QStringLiteral("写入时刻表 *")
                                   : QStringLiteral("写入时刻表"));
    }
}

bool SchedulingWorkbench::confirmDiscardOrSavePlan(const QString& actionLabel) {
    if (!planDirty_ || currentTrainId_.empty()) {
        return true;
    }
    const QMessageBox::StandardButton choice = QMessageBox::question(
        this,
        QStringLiteral("未保存的排图修改"),
        QStringLiteral("当前车次的排图方案或停站设置尚未写入时刻表，是否在%1前先生成并写入？")
            .arg(actionLabel),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);
    if (choice == QMessageBox::Save) {
        return applyCurrentSchedulePlan();
    }
    if (choice == QMessageBox::Discard) {
        setPlanDirty(false);
        return true;
    }
    return false;
}

core::TrainID SchedulingWorkbench::duplicateTrain(const core::TrainID& srcId,
                                                   const std::string& newNumber,
                                                   int64_t shiftSeconds,
                                                   bool copySchedule) {
    if (!bridge_ || srcId.empty()) {
        return {};
    }
    const auto& doc = bridge_->document();
    auto srcIt = doc.trains.find(srcId);
    if (srcIt == doc.trains.end()) {
        emit statusHintChanged(QStringLiteral("未找到要复制的源列车。"), true);
        return {};
    }

    const core::TrainID newId = bridge_->session().generateId("tr");
    auto dupRes = app::buildDuplicatedTrain(
        srcIt->second, newId, newNumber, copySchedule ? shiftSeconds : 0);
    if (!dupRes.success) {
        emit statusHintChanged(QtSessionBridge::toQString(dupRes.errorMessage), true);
        QMessageBox::warning(this, QStringLiteral("复制车次失败"),
                             QtSessionBridge::toQString(dupRes.errorMessage));
        return {};
    }

    core::Train newTrain = std::move(dupRes.value);
    if (!copySchedule) {
        const core::ScheduleID schedId = "sched_" + newTrain.id;
        if (newTrain.route.occurrences.size() >= 2) {
            newTrain.schedule = logic::TimetableService::initializeSchedule(
                doc, newTrain.route, newTrain.trainTypeId,
                logic::ScheduleInitMode::Blank, schedId);
        } else {
            newTrain.schedule = core::Schedule{};
            newTrain.schedule.id = schedId;
        }
    }

    auto cmd = std::make_unique<app::CreateTrainCommand>(std::move(newTrain));
    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        QMessageBox::warning(this, QStringLiteral("复制车次失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return {};
    }

    selectTrainForScheduling(newId);
    emit statusHintChanged(
        QStringLiteral("已复制生成车次 %1").arg(QtSessionBridge::toQString(newNumber)),
        false);
    return newId;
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

void SchedulingWorkbench::onAxisTrainComboChanged(int index) {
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
    }

    if (origin.empty() || dest.empty()) {
        emit statusHintChanged(QStringLiteral("请选择自定义起终点车站。"), true);
        rebuildAxisAndDisplay(false);
        return;
    }

    logic::PathFinder::RouteRequest req;
    req.origin = origin;
    req.destination = dest;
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
            customCandidateCombo_->addItem(
                QStringLiteral("候选 #%1 (%2站)")
                    .arg(i + 1)
                    .arg(customAxes_[i].occurrences.size()),
                static_cast<int>(i));
        }
        if (customCandidateCombo_->count() > 0) {
            customCandidateCombo_->setCurrentIndex(0);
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

void SchedulingWorkbench::onExportPng() {
    const QString path = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("导出运行图 PNG"),
        QStringLiteral("train_diagram.png"),
        QStringLiteral("PNG 图片 (*.png)"));
    if (path.isEmpty()) {
        return;
    }
    const QImage img = diagramCanvas_->renderToImage(1800, 1000);
    if (img.isNull() || !img.save(path, "PNG")) {
        emit statusHintChanged(QStringLiteral("导出运行图 PNG 失败。"), true);
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法保存 PNG 图片文件。"));
        return;
    }
    emit statusHintChanged(QStringLiteral("已导出运行图至: %1").arg(path), false);
}

core::DiagramConfig SchedulingWorkbench::buildDiagramConfigSnapshot(const core::DiagramID& id,
                                                                      const std::string& name) const {
    core::DiagramConfig cfg;
    cfg.id = id;
    cfg.name = name;
    if (hasValidAxis_) {
        cfg.diagramRoute.occurrences = currentAxis_.occurrences;
        cfg.diagramRoute.sectionIds = currentAxis_.sectionIds;
    }
    if (diagramCanvas_) {
        cfg.timeStart = diagramCanvas_->timeStart();
        cfg.timeEnd = diagramCanvas_->timeEnd();
        cfg.viewState.zoomX = diagramCanvas_->zoomX();
        cfg.viewState.zoomY = diagramCanvas_->zoomY();
        cfg.viewState.scrollX = diagramCanvas_->horizontalScrollOffset();
        cfg.viewState.scrollY = diagramCanvas_->verticalScrollOffset();
    }
    return cfg;
}

void SchedulingWorkbench::repopulateDiagramConfigCombo() {
    if (!bridge_ || !diagramConfigCombo_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    const auto& doc = bridge_->document();
    {
        QSignalBlocker b(diagramConfigCombo_);
        diagramConfigCombo_->clear();
        diagramConfigCombo_->addItem(QStringLiteral("<未选择已保存视图>"), QString());

        std::vector<const core::DiagramConfig*> configs;
        configs.reserve(doc.diagramConfigs.size());
        for (const auto& [did, dc] : doc.diagramConfigs) {
            (void)did;
            configs.push_back(&dc);
        }
        std::sort(configs.begin(), configs.end(),
                  [](const core::DiagramConfig* a, const core::DiagramConfig* b) {
                      if (a->name != b->name) {
                          return a->name < b->name;
                      }
                      return a->id < b->id;
                  });
        for (const core::DiagramConfig* dc : configs) {
            diagramConfigCombo_->addItem(QtSessionBridge::toQString(dc->name),
                                         QtSessionBridge::toQString(dc->id));
        }

        if (!currentDiagramConfigId_.empty()) {
            const int idx = diagramConfigCombo_->findData(
                QtSessionBridge::toQString(currentDiagramConfigId_));
            if (idx >= 0) {
                diagramConfigCombo_->setCurrentIndex(idx);
            } else {
                currentDiagramConfigId_.clear();
                diagramConfigCombo_->setCurrentIndex(0);
            }
        } else {
            diagramConfigCombo_->setCurrentIndex(0);
        }
    }

    const bool hasActive = !currentDiagramConfigId_.empty() &&
                           doc.diagramConfigs.count(currentDiagramConfigId_) > 0;
    if (renameDiagramConfigBtn_) {
        renameDiagramConfigBtn_->setEnabled(hasActive);
    }
    if (deleteDiagramConfigBtn_) {
        deleteDiagramConfigBtn_->setEnabled(hasActive);
    }
}

void SchedulingWorkbench::clearActiveDiagramConfigSelection() {
    if (currentDiagramConfigId_.empty() &&
        (!diagramConfigCombo_ || diagramConfigCombo_->currentIndex() == 0)) {
        return;
    }
    currentDiagramConfigId_.clear();
    if (diagramConfigCombo_) {
        QSignalBlocker b(diagramConfigCombo_);
        if (diagramConfigCombo_->count() > 0) {
            diagramConfigCombo_->setCurrentIndex(0);
        }
    }
    if (renameDiagramConfigBtn_) {
        renameDiagramConfigBtn_->setEnabled(false);
    }
    if (deleteDiagramConfigBtn_) {
        deleteDiagramConfigBtn_->setEnabled(false);
    }
}

bool SchedulingWorkbench::applyDiagramConfig(const core::DiagramID& diagramId) {
    if (!bridge_ || diagramId.empty()) {
        return false;
    }
    const auto& doc = bridge_->document();
    auto it = doc.diagramConfigs.find(diagramId);
    if (it == doc.diagramConfigs.end()) {
        return false;
    }
    const core::DiagramConfig cfg = it->second;
    const auto& net = doc.railwayNetwork;

    currentDiagramConfigId_ = diagramId;
    repopulateDiagramConfigCombo();

    // 1. 恢复运行图纵轴（优先匹配既有 Line 正/倒置，否则切至自定义路径）
    bool appliedLine = false;
    const auto& occs = cfg.diagramRoute.occurrences;
    const auto& secIds = cfg.diagramRoute.sectionIds;
    if (occs.size() >= 2 && secIds.size() + 1 == occs.size()) {
        std::vector<core::LineID> lineIds;
        lineIds.reserve(net.lines().size());
        for (const auto& [lid, _] : net.lines()) {
            lineIds.push_back(lid);
        }
        std::sort(lineIds.begin(), lineIds.end());

        for (const core::LineID& lid : lineIds) {
            const core::Line* line = net.getLine(lid);
            if (!line || line->stationIds.size() != occs.size() ||
                line->sectionIds.size() != secIds.size()) {
                continue;
            }
            bool fwdMatch = (line->sectionIds == secIds);
            if (fwdMatch) {
                for (std::size_t i = 0; i < occs.size(); ++i) {
                    if (line->stationIds[i] != occs[i].stationId) {
                        fwdMatch = false;
                        break;
                    }
                }
            }
            if (fwdMatch) {
                axisInverted_ = false;
                {
                    QSignalBlocker bInv(invertAxisBtn_);
                    invertAxisBtn_->setChecked(false);
                }
                {
                    ScopedBoolGuard guard(populating_);
                    const int modeIdx = axisModeCombo_->findData(
                        static_cast<int>(logic::DiagramAxisMode::ByLine));
                    if (modeIdx >= 0) {
                        QSignalBlocker bMode(axisModeCombo_);
                        axisModeCombo_->setCurrentIndex(modeIdx);
                        modeInputStack_->setCurrentIndex(modeIdx);
                    }
                    const int lIdx = lineCombo_->findData(QtSessionBridge::toQString(lid));
                    if (lIdx >= 0) {
                        QSignalBlocker bLine(lineCombo_);
                        lineCombo_->setCurrentIndex(lIdx);
                    }
                }
                appliedLine = true;
                break;
            }

            auto lineAxisRes = logic::DiagramService::buildAxisFromLine(net, lid);
            if (lineAxisRes.success) {
                const logic::DiagramAxis inv =
                    logic::DiagramService::invertAxis(net, lineAxisRes.value);
                bool invMatch = (inv.sectionIds == secIds && inv.occurrences.size() == occs.size());
                if (invMatch) {
                    for (std::size_t i = 0; i < occs.size(); ++i) {
                        if (inv.occurrences[i].stationId != occs[i].stationId) {
                            invMatch = false;
                            break;
                        }
                    }
                }
                if (invMatch) {
                    axisInverted_ = true;
                    {
                        QSignalBlocker bInv(invertAxisBtn_);
                        invertAxisBtn_->setChecked(true);
                    }
                    {
                        ScopedBoolGuard guard(populating_);
                        const int modeIdx = axisModeCombo_->findData(
                            static_cast<int>(logic::DiagramAxisMode::ByLine));
                        if (modeIdx >= 0) {
                            QSignalBlocker bMode(axisModeCombo_);
                            axisModeCombo_->setCurrentIndex(modeIdx);
                            modeInputStack_->setCurrentIndex(modeIdx);
                        }
                        const int lIdx = lineCombo_->findData(QtSessionBridge::toQString(lid));
                        if (lIdx >= 0) {
                            QSignalBlocker bLine(lineCombo_);
                            lineCombo_->setCurrentIndex(lIdx);
                        }
                    }
                    appliedLine = true;
                    break;
                }
            }
        }
    }

    if (appliedLine) {
        rebuildAxisAndDisplay(false);
    } else if (occs.size() >= 2 && secIds.size() + 1 == occs.size()) {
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
            const int oIdx = customOriginCombo_->findData(
                QtSessionBridge::toQString(occs.front().stationId));
            if (oIdx >= 0) {
                QSignalBlocker bO(customOriginCombo_);
                customOriginCombo_->setCurrentIndex(oIdx);
            }
            const int dIdx = customDestCombo_->findData(
                QtSessionBridge::toQString(occs.back().stationId));
            if (dIdx >= 0) {
                QSignalBlocker bD(customDestCombo_);
                customDestCombo_->setCurrentIndex(dIdx);
            }
            if (customViaCombo_->count() > 0) {
                QSignalBlocker bV(customViaCombo_);
                customViaCombo_->setCurrentIndex(0);
            }
        }

        core::Train tempTrain;
        tempTrain.id = cfg.id;
        tempTrain.trainNumber = cfg.name;
        tempTrain.route.occurrences = occs;
        tempTrain.route.sectionIds = secIds;
        auto axisRes = logic::DiagramService::buildAxisFromTrain(net, tempTrain);
        customAxes_.clear();
        {
            QSignalBlocker bCand(customCandidateCombo_);
            customCandidateCombo_->clear();
            if (axisRes.success) {
                axisRes.value.mode = logic::DiagramAxisMode::CustomOriginDest;
                axisRes.value.title = cfg.name;
                customAxes_.push_back(std::move(axisRes.value));
                customCandidateCombo_->addItem(
                    QStringLiteral("视图路径 (%1站)").arg(occs.size()), 0);
                customCandidateCombo_->setCurrentIndex(0);
            }
        }
        rebuildAxisAndDisplay(false);
    }

    // 2. 恢复时间范围与画布视口状态
    {
        ScopedBoolGuard guard(populating_);
        QSignalBlocker bRange(timeRangeCombo_);
        if (cfg.timeStart.seconds == 0 && cfg.timeEnd.seconds == 86400) {
            timeRangeCombo_->setCurrentIndex(0);
        } else if (cfg.timeStart.seconds == 5 * 3600 && cfg.timeEnd.seconds == 25 * 3600) {
            timeRangeCombo_->setCurrentIndex(1);
        } else {
            timeRangeCombo_->setCurrentIndex(2);
        }
    }
    diagramCanvas_->setTimeRange(cfg.timeStart, cfg.timeEnd);
    diagramCanvas_->setZoomFactors(cfg.viewState.zoomX, cfg.viewState.zoomY);
    diagramCanvas_->setHorizontalScrollOffset(cfg.viewState.scrollX);
    diagramCanvas_->setVerticalScrollOffset(cfg.viewState.scrollY);

    emit statusHintChanged(
        QStringLiteral("已应用运行图视图: %1").arg(QtSessionBridge::toQString(cfg.name)),
        false);
    return true;
}

core::DiagramID SchedulingWorkbench::saveCurrentAsDiagramConfig(const QString& name) {
    if (!bridge_) {
        return {};
    }
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        emit statusHintChanged(QStringLiteral("视图名称不能为空。"), true);
        return {};
    }
    const core::DiagramID newId = bridge_->session().generateId("diag");
    core::DiagramConfig cfg =
        buildDiagramConfigSnapshot(newId, QtSessionBridge::fromQString(trimmed));
    auto cmd = std::make_unique<app::CreateDiagramConfigCommand>(std::move(cfg));
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return {};
    }
    currentDiagramConfigId_ = newId;
    repopulateDiagramConfigCombo();
    emit statusHintChanged(QStringLiteral("已保存新运行图视图: %1").arg(trimmed), false);
    return newId;
}

bool SchedulingWorkbench::renameDiagramConfig(const core::DiagramID& diagramId,
                                              const QString& newName) {
    if (!bridge_ || diagramId.empty()) {
        return false;
    }
    const QString trimmed = newName.trimmed();
    if (trimmed.isEmpty()) {
        emit statusHintChanged(QStringLiteral("视图名称不能为空。"), true);
        return false;
    }
    const auto& doc = bridge_->document();
    auto it = doc.diagramConfigs.find(diagramId);
    if (it == doc.diagramConfigs.end()) {
        return false;
    }
    core::DiagramConfig updated = it->second;
    updated.name = QtSessionBridge::fromQString(trimmed);
    auto cmd = std::make_unique<app::ModifyDiagramConfigCommand>(std::move(updated));
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return false;
    }
    repopulateDiagramConfigCombo();
    emit statusHintChanged(QStringLiteral("已重命名视图为: %1").arg(trimmed), false);
    return true;
}

bool SchedulingWorkbench::deleteDiagramConfig(const core::DiagramID& diagramId) {
    if (!bridge_ || diagramId.empty()) {
        return false;
    }
    if (bridge_->document().diagramConfigs.count(diagramId) == 0) {
        return false;
    }
    auto cmd = std::make_unique<app::DeleteDiagramConfigCommand>(diagramId);
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return false;
    }
    if (currentDiagramConfigId_ == diagramId) {
        currentDiagramConfigId_.clear();
    }
    repopulateDiagramConfigCombo();
    emit statusHintChanged(QStringLiteral("已删除运行图视图。"), false);
    return true;
}

void SchedulingWorkbench::onDiagramConfigComboChanged(int index) {
    if (populating_ || index < 0 || !diagramConfigCombo_) {
        return;
    }
    const core::DiagramID did = QtSessionBridge::fromQString(
        diagramConfigCombo_->itemData(index).toString());
    if (did.empty()) {
        currentDiagramConfigId_.clear();
        repopulateDiagramConfigCombo();
        return;
    }
    applyDiagramConfig(did);
}

void SchedulingWorkbench::onSaveDiagramConfig() {
    if (!bridge_) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.diagramConfigs.find(currentDiagramConfigId_);
    if (currentDiagramConfigId_.empty() || it == doc.diagramConfigs.end()) {
        onNewDiagramConfig();
        return;
    }
    core::DiagramConfig updated =
        buildDiagramConfigSnapshot(currentDiagramConfigId_, it->second.name);
    auto cmd = std::make_unique<app::ModifyDiagramConfigCommand>(std::move(updated));
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("保存视图失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }
    emit statusHintChanged(
        QStringLiteral("已更新运行图视图: %1")
            .arg(QtSessionBridge::toQString(it->second.name)),
        false);
}

void SchedulingWorkbench::onNewDiagramConfig() {
    if (!bridge_) {
        return;
    }
    const QString defaultName =
        hasValidAxis_ && !currentAxis_.title.empty()
            ? QtSessionBridge::toQString(currentAxis_.title)
            : QStringLiteral("运行图视图 %1").arg(bridge_->document().diagramConfigs.size() + 1);
    bool ok = false;
    const QString name = QInputDialog::getText(
        this,
        QStringLiteral("另存运行图视图"),
        QStringLiteral("视图名称:"),
        QLineEdit::Normal,
        defaultName,
        &ok);
    if (!ok) {
        return;
    }
    if (name.trimmed().isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("校验失败"), QStringLiteral("视图名称不能为空。"));
        return;
    }
    saveCurrentAsDiagramConfig(name);
}

void SchedulingWorkbench::onRenameDiagramConfig() {
    if (!bridge_ || currentDiagramConfigId_.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.diagramConfigs.find(currentDiagramConfigId_);
    if (it == doc.diagramConfigs.end()) {
        return;
    }
    bool ok = false;
    const QString newName = QInputDialog::getText(
        this,
        QStringLiteral("重命名运行图视图"),
        QStringLiteral("新视图名称:"),
        QLineEdit::Normal,
        QtSessionBridge::toQString(it->second.name),
        &ok);
    if (!ok) {
        return;
    }
    if (newName.trimmed().isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("校验失败"), QStringLiteral("视图名称不能为空。"));
        return;
    }
    renameDiagramConfig(currentDiagramConfigId_, newName);
}

void SchedulingWorkbench::onDeleteDiagramConfig() {
    if (currentDiagramConfigId_.empty()) {
        return;
    }
    deleteDiagramConfig(currentDiagramConfigId_);
}

void SchedulingWorkbench::onSchedTrainComboChanged(int index) {
    if (populating_ || index < 0) {
        return;
    }
    const core::TrainID tid = QtSessionBridge::fromQString(
        schedTrainCombo_->itemData(index).toString());
    if (tid != currentTrainId_ && !confirmDiscardOrSavePlan(QStringLiteral("切换目标列车"))) {
        QSignalBlocker b(schedTrainCombo_);
        const int curIdx = schedTrainCombo_->findData(
            QtSessionBridge::toQString(currentTrainId_));
        if (curIdx >= 0) {
            schedTrainCombo_->setCurrentIndex(curIdx);
        }
        return;
    }
    selectTrainForScheduling(tid);
}

void SchedulingWorkbench::onQuickNewTrain() {
    if (!bridge_) {
        return;
    }
    const auto& doc = bridge_->document();

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("快速新建列车"));
    dlg.setMinimumWidth(390);
    auto* form = new QFormLayout(&dlg);

    auto* useRangeCheck = new QCheckBox(QStringLiteral("从号段自动分配未占用车次号"), &dlg);
    auto* rangeRow = new QHBoxLayout();
    auto* rangeCombo = new QComboBox(&dlg);
    auto* manageRangesBtn = new QPushButton(QStringLiteral("管理号段..."), &dlg);
    rangeRow->addWidget(rangeCombo, 1);
    rangeRow->addWidget(manageRangesBtn);

    auto* numberEdit = new QLineEdit(&dlg);
    numberEdit->setPlaceholderText(QStringLiteral("如 G101 / K12"));
    auto* nameEdit = new QLineEdit(&dlg);
    auto* typeCombo = new QComboBox(&dlg);

    std::vector<const core::TrainType*> types;
    for (const auto& [id, tt] : doc.trainTypes) {
        (void)id;
        types.push_back(&tt);
    }
    std::sort(types.begin(), types.end(),
              [](const core::TrainType* a, const core::TrainType* b) { return a->level > b->level; });
    for (const core::TrainType* tt : types) {
        const QColor c(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tt->id)));
        typeCombo->addItem(makeColorSwatchIcon(c),
                           QtSessionBridge::toQString(tt->name),
                           QtSessionBridge::toQString(tt->id));
    }

    auto refillRanges = [&]() {
        const QString prev = rangeCombo->currentData().toString();
        QSignalBlocker b(rangeCombo);
        rangeCombo->clear();
        std::vector<const core::TrainNumberRange*> ranges;
        for (const auto& [rid, r] : bridge_->document().trainNumberRanges) {
            (void)rid;
            ranges.push_back(&r);
        }
        std::sort(ranges.begin(), ranges.end(),
                  [](const core::TrainNumberRange* a, const core::TrainNumberRange* b) {
                      if (a->prefix != b->prefix) return a->prefix < b->prefix;
                      return a->id < b->id;
                  });
        for (const core::TrainNumberRange* r : ranges) {
            rangeCombo->addItem(QtSessionBridge::toQString(app::formatTrainNumberRangeDisplay(*r)),
                                QtSessionBridge::toQString(r->id));
        }
        const int idx = rangeCombo->findData(prev);
        if (idx >= 0) {
            rangeCombo->setCurrentIndex(idx);
        }
        const bool hasRanges = rangeCombo->count() > 0;
        useRangeCheck->setEnabled(hasRanges);
        if (!hasRanges) {
            useRangeCheck->setChecked(false);
        }
        rangeCombo->setEnabled(hasRanges && useRangeCheck->isChecked());
    };

    auto applySelectedRange = [&]() {
        if (!useRangeCheck->isChecked()) {
            rangeCombo->setEnabled(false);
            return;
        }
        rangeCombo->setEnabled(rangeCombo->count() > 0);
        const core::NumberRangeID rangeId =
            QtSessionBridge::fromQString(rangeCombo->currentData().toString());
        if (rangeId.empty()) {
            return;
        }
        const auto& curDoc = bridge_->document();
        auto allocRes = app::allocateUnusedTrainNumbers(curDoc, rangeId, 1);
        if (allocRes.success && !allocRes.value.empty()) {
            numberEdit->setText(QtSessionBridge::toQString(allocRes.value.front()));
        } else {
            QMessageBox::warning(&dlg, QStringLiteral("号段分配失败"),
                                 QtSessionBridge::toQString(allocRes.errorMessage));
        }
        auto rIt = curDoc.trainNumberRanges.find(rangeId);
        if (rIt != curDoc.trainNumberRanges.end() && rIt->second.defaultTrainTypeId) {
            const int tIdx = typeCombo->findData(
                QtSessionBridge::toQString(*rIt->second.defaultTrainTypeId));
            if (tIdx >= 0) {
                typeCombo->setCurrentIndex(tIdx);
            }
        }
    };

    refillRanges();
    connect(useRangeCheck, &QCheckBox::toggled, &dlg, [&](bool) { applySelectedRange(); });
    connect(rangeCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            &dlg, [&](int) { applySelectedRange(); });
    connect(manageRangesBtn, &QPushButton::clicked, &dlg, [&]() {
        TrainNumberRangeDialog nrDlg(bridge_, &dlg);
        nrDlg.exec();
        refillRanges();
        if (useRangeCheck->isChecked()) {
            applySelectedRange();
        }
    });

    auto* dirCombo = new QComboBox(&dlg);
    dirCombo->setEditable(true);
    dirCombo->addItems({QString(), QStringLiteral("上行"), QStringLiteral("下行"),
                        QStringLiteral("顺向"), QStringLiteral("逆向")});

    auto* openRouteCheck = new QCheckBox(QStringLiteral("创建后立即进入路径构路"), &dlg);
    openRouteCheck->setChecked(true);

    form->addRow(QString(), useRangeCheck);
    form->addRow(QStringLiteral("选择号段:"), rangeRow);
    form->addRow(QStringLiteral("车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("列车名称:"), nameEdit);
    form->addRow(QStringLiteral("列车种别:"), typeCombo);
    form->addRow(QStringLiteral("方向标签:"), dirCombo);
    form->addRow(QString(), openRouteCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("车次号不能为空。"));
            return;
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    core::Train tr;
    tr.id = bridge_->session().generateId("tr");
    tr.trainNumber = QtSessionBridge::fromQString(numberEdit->text().trimmed());
    tr.trainName = QtSessionBridge::fromQString(nameEdit->text().trimmed());
    tr.trainTypeId = QtSessionBridge::fromQString(typeCombo->currentData().toString());
    tr.directionLabel = QtSessionBridge::fromQString(dirCombo->currentText().trimmed());
    tr.schedule.id = "sched_" + tr.id;

    const core::TrainID newId = tr.id;
    auto cmd = std::make_unique<app::CreateTrainCommand>(std::move(tr));
    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("新建列车失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }

    selectTrainForScheduling(newId);
    if (openRouteCheck->isChecked()) {
        leftTabs_->setCurrentWidget(routeTabWidget_);
        routePanel_->loadTrainForEditing(newId);
    }
}

void SchedulingWorkbench::onDuplicateCurrentTrain() {
    if (!bridge_ || currentTrainId_.empty()) {
        emit statusHintChanged(QStringLiteral("请先选择要复制的源列车。"), true);
        return;
    }
    const auto& doc = bridge_->document();
    auto srcIt = doc.trains.find(currentTrainId_);
    if (srcIt == doc.trains.end()) {
        emit statusHintChanged(QStringLiteral("未找到当前列车。"), true);
        return;
    }
    if (!confirmDiscardOrSavePlan(QStringLiteral("复制生成新车次"))) {
        return;
    }

    const core::Train& source = srcIt->second;
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("复制车次 (%1)")
                           .arg(QtSessionBridge::toQString(source.trainNumber)));
    dlg.setMinimumWidth(380);
    auto* form = new QFormLayout(&dlg);

    auto* useRangeCheck = new QCheckBox(QStringLiteral("使用自定义号段自动分配车次号"), &dlg);
    useRangeCheck->setChecked(false);

    auto* rangeRow = new QWidget(&dlg);
    auto* rangeLayout = new QHBoxLayout(rangeRow);
    rangeLayout->setContentsMargins(0, 0, 0, 0);
    auto* rangeCombo = new QComboBox(rangeRow);
    auto* manageRangesBtn = new QPushButton(QStringLiteral("管理号段..."), rangeRow);
    rangeLayout->addWidget(rangeCombo, 1);
    rangeLayout->addWidget(manageRangesBtn);

    auto* numberEdit = new QLineEdit(&dlg);
    auto suggestNext = [](const QString& raw) -> QString {
        const QString s = raw.trimmed();
        if (s.isEmpty()) {
            return QString();
        }
        int pos = s.size();
        while (pos > 0 && s.at(pos - 1).isDigit()) {
            --pos;
        }
        if (pos == s.size()) {
            return s + QStringLiteral("_copy");
        }
        bool ok = false;
        const qlonglong val = s.mid(pos).toLongLong(&ok);
        if (!ok) {
            return s + QStringLiteral("_copy");
        }
        QString nextDigits = QString::number(val + 1);
        const int width = s.size() - pos;
        if (nextDigits.size() < width) {
            nextDigits = nextDigits.rightJustified(width, QLatin1Char('0'));
        }
        return s.left(pos) + nextDigits;
    };
    const QString initialSuggestion = suggestNext(QtSessionBridge::toQString(source.trainNumber));
    numberEdit->setText(initialSuggestion);

    auto refillRanges = [&]() {
        const core::NumberRangeID prevId =
            QtSessionBridge::fromQString(rangeCombo->currentData().toString());
        QSignalBlocker b(rangeCombo);
        rangeCombo->clear();
        std::vector<const core::TrainNumberRange*> ranges;
        for (const auto& [rid, range] : bridge_->document().trainNumberRanges) {
            (void)rid;
            ranges.push_back(&range);
        }
        std::sort(ranges.begin(), ranges.end(),
                  [](const core::TrainNumberRange* a, const core::TrainNumberRange* b) {
                      if (a->prefix != b->prefix) return a->prefix < b->prefix;
                      return a->id < b->id;
                  });
        for (const core::TrainNumberRange* r : ranges) {
            rangeCombo->addItem(
                QtSessionBridge::toQString(app::formatTrainNumberRangeDisplay(*r)),
                QtSessionBridge::toQString(r->id));
        }
        if (!prevId.empty()) {
            const int idx = rangeCombo->findData(QtSessionBridge::toQString(prevId));
            if (idx >= 0) {
                rangeCombo->setCurrentIndex(idx);
            }
        }
        const bool hasRanges = rangeCombo->count() > 0;
        useRangeCheck->setEnabled(hasRanges);
        rangeCombo->setEnabled(hasRanges && useRangeCheck->isChecked());
        if (!hasRanges) {
            useRangeCheck->setChecked(false);
        }
    };

    auto applySelectedRange = [&]() {
        const bool on = useRangeCheck->isChecked() && rangeCombo->count() > 0;
        rangeCombo->setEnabled(on);
        if (!on) {
            return;
        }
        const core::NumberRangeID rid =
            QtSessionBridge::fromQString(rangeCombo->currentData().toString());
        auto allocRes = app::allocateUnusedTrainNumbers(bridge_->document(), rid, 1);
        if (allocRes.success && !allocRes.value.empty()) {
            numberEdit->setText(QtSessionBridge::toQString(allocRes.value.front()));
        } else if (!allocRes.success) {
            QMessageBox::information(&dlg, QStringLiteral("号段提示"),
                                     QtSessionBridge::toQString(allocRes.errorMessage));
        }
    };

    refillRanges();
    connect(useRangeCheck, &QCheckBox::toggled, &dlg, [&](bool) { applySelectedRange(); });
    connect(rangeCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            &dlg, [&](int) { applySelectedRange(); });
    connect(manageRangesBtn, &QPushButton::clicked, &dlg, [&]() {
        TrainNumberRangeDialog nrDlg(bridge_, &dlg);
        nrDlg.exec();
        refillRanges();
        if (useRangeCheck->isChecked()) {
            applySelectedRange();
        }
    });

    auto* shiftMinSpin = new QSpinBox(&dlg);
    shiftMinSpin->setRange(-720, 720);
    shiftMinSpin->setSingleStep(5);
    shiftMinSpin->setValue(0);
    shiftMinSpin->setSuffix(QStringLiteral(" 分钟"));

    auto* copyScheduleCheck = new QCheckBox(QStringLiteral("同时复制原时刻表与停站"), &dlg);
    copyScheduleCheck->setChecked(true);

    form->addRow(QString(), useRangeCheck);
    form->addRow(QStringLiteral("选择号段:"), rangeRow);
    form->addRow(QStringLiteral("新车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("时刻平移:"), shiftMinSpin);
    form->addRow(QString(), copyScheduleCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("新车次号不能为空。"));
            return;
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    duplicateTrain(currentTrainId_,
                   QtSessionBridge::fromQString(numberEdit->text().trimmed()),
                   static_cast<int64_t>(shiftMinSpin->value()) * 60,
                   copyScheduleCheck->isChecked());
}

void SchedulingWorkbench::onOpenCurrentTimetable() {
    if (currentTrainId_.empty()) {
        emit statusHintChanged(QStringLiteral("请先选择一趟列车。"), true);
        return;
    }
    emit openTimetableDialogRequested(QtSessionBridge::toQString(currentTrainId_), QString());
}

void SchedulingWorkbench::onOpenCurrentRouteConfig() {
    if (currentTrainId_.empty()) {
        emit statusHintChanged(QStringLiteral("请先选择一趟列车。"), true);
        return;
    }
    leftTabs_->setCurrentWidget(routeTabWidget_);
    routePanel_->loadTrainForEditing(currentTrainId_);
    emit requestPickRouteOnNetwork(QtSessionBridge::toQString(currentTrainId_));
}

void SchedulingWorkbench::onTemplateOnlyToggled(bool checked) {
    if (populating_ || !bridge_ || currentTrainId_.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end()) {
        return;
    }
    const core::Train& tr = it->second;
    if (tr.isTemplateOnly == checked) {
        return;
    }
    auto cmd = std::make_unique<app::SetTrainTemplateOptionsCommand>(
        tr.id, checked, tr.baseTrainId, tr.syncWithBase, tr.baseTimeOffsetSeconds);
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("更新模板状态失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        syncTemplateControlsFromCurrentTrain();
        return;
    }
    emit statusHintChanged(
        checked ? QStringLiteral("已设为仅作基底模板（不在运行图绘制）")
                : QStringLiteral("已取消仅作模板限制（恢复在运行图绘制）"),
        false);
}

void SchedulingWorkbench::onSyncWithBaseToggled(bool checked) {
    if (populating_ || !bridge_ || currentTrainId_.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end()) {
        return;
    }
    const core::Train& tr = it->second;
    if (!tr.baseTrainId.has_value() || tr.baseTrainId->empty()) {
        syncTemplateControlsFromCurrentTrain();
        return;
    }
    if (tr.syncWithBase == checked) {
        return;
    }
    auto cmd = std::make_unique<app::SetTrainTemplateOptionsCommand>(
        tr.id, tr.isTemplateOnly, tr.baseTrainId, checked, tr.baseTimeOffsetSeconds);
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("更新基底同步失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        syncTemplateControlsFromCurrentTrain();
        return;
    }
    emit statusHintChanged(
        checked ? QStringLiteral("已启用随基底停站变动同步")
                : QStringLiteral("已关闭随基底同步"),
        false);
}

void SchedulingWorkbench::onNumberRangeManager() {
    if (!bridge_) {
        return;
    }
    TrainNumberRangeDialog dlg(bridge_, this);
    dlg.exec();
}

void SchedulingWorkbench::syncTemplateControlsFromCurrentTrain() {
    if (!templateOnlyCheck_ || !syncWithBaseCheck_) {
        return;
    }
    QSignalBlocker b1(templateOnlyCheck_);
    QSignalBlocker b2(syncWithBaseCheck_);

    if (!bridge_ || currentTrainId_.empty()) {
        templateOnlyCheck_->setChecked(false);
        templateOnlyCheck_->setEnabled(false);
        syncWithBaseCheck_->setChecked(false);
        syncWithBaseCheck_->setEnabled(false);
        return;
    }

    const auto& doc = bridge_->document();
    auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end()) {
        templateOnlyCheck_->setChecked(false);
        templateOnlyCheck_->setEnabled(false);
        syncWithBaseCheck_->setChecked(false);
        syncWithBaseCheck_->setEnabled(false);
        return;
    }

    const core::Train& tr = it->second;
    templateOnlyCheck_->setEnabled(true);
    templateOnlyCheck_->setChecked(tr.isTemplateOnly);

    const bool hasBase = tr.baseTrainId.has_value() && !tr.baseTrainId->empty() &&
                         doc.trains.count(*tr.baseTrainId) > 0;
    syncWithBaseCheck_->setEnabled(hasBase);
    syncWithBaseCheck_->setChecked(hasBase && tr.syncWithBase);
    if (hasBase) {
        const QString baseNum = QtSessionBridge::toQString(doc.trains.at(*tr.baseTrainId).trainNumber);
        syncWithBaseCheck_->setToolTip(
            QStringLiteral("基底车次: %1（勾选后随基底停站与时刻变动同步）").arg(baseNum));
    } else {
        syncWithBaseCheck_->setToolTip(
            QStringLiteral("仅关联基底车次的子车次可启用随基底同步"));
    }
}

void SchedulingWorkbench::onPlanParamsChanged() {
    if (populating_) {
        return;
    }
    syncCurrentPlanFromUiParams();
    cacheCurrentPlan();
    setPlanDirty(true);
}

void SchedulingWorkbench::onPlanTableItemChanged(QTableWidgetItem* item) {
    if (populating_ || !item) {
        return;
    }
    const int rowInt = item->row();
    const int colInt = item->column();
    if (rowInt < 0 || static_cast<std::size_t>(rowInt) >= currentPlan_.stationRules.size()) {
        return;
    }
    const auto row = static_cast<std::size_t>(rowInt);
    auto& rule = currentPlan_.stationRules[row];
    const bool isSignalBoxRow =
        (bridge_ != nullptr &&
         bridge_->document().railwayNetwork.getStation(rule.stationId) != nullptr &&
         bridge_->document().railwayNetwork.getStation(rule.stationId)->isSignalBox());

    if (colInt == 3) {
        if (isSignalBoxRow) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            rule.customDwellSeconds.reset();
            item->setText(QString());
            return;
        }
        const QString txt = item->text().trimmed();
        if (txt.isEmpty()) {
            rule.customDwellSeconds.reset();
        } else {
            bool ok = false;
            const qlonglong val = txt.toLongLong(&ok);
            if (ok && val >= 0) {
                rule.customDwellSeconds = static_cast<int64_t>(val);
            } else {
                ScopedBoolGuard guard(populating_);
                QSignalBlocker b(planTable_);
                item->setText(rule.customDwellSeconds ? QString::number(*rule.customDwellSeconds) : QString());
                emit statusHintChanged(QStringLiteral("定制停站时长必须为非负整数（秒）。"), true);
                return;
            }
        }
    } else if (colInt == 4) {
        if (row == 0) {
            return;
        }
        const QString txt = item->text().trimmed();
        if (txt.isEmpty()) {
            rule.overrideRunTimeSeconds.reset();
        } else {
            bool ok = false;
            const qlonglong val = txt.toLongLong(&ok);
            if (ok && val > 0) {
                rule.overrideRunTimeSeconds = static_cast<int64_t>(val);
            } else {
                ScopedBoolGuard guard(populating_);
                QSignalBlocker b(planTable_);
                item->setText(rule.overrideRunTimeSeconds ? QString::number(*rule.overrideRunTimeSeconds) : QString());
                emit statusHintChanged(QStringLiteral("区间时分覆盖必须为正整数（秒）。"), true);
                return;
            }
        }
    } else if (colInt == 5) {
        rule.platform = QtSessionBridge::fromQString(item->text().trimmed());
    } else if (colInt == 6) {
        rule.lockExistingTimes = (item->checkState() == Qt::Checked);
    } else if ((colInt == 7 || colInt == 8) && bridge_ && !currentTrainId_.empty()) {
        if (isSignalBoxRow) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            item->setText(item->data(Qt::UserRole).toString());
            return;
        }
        const auto& doc = bridge_->document();
        auto trIt = doc.trains.find(currentTrainId_);
        if (trIt == doc.trains.end()) {
            return;
        }
        const core::Train& train = trIt->second;
        const std::size_t n = train.route.occurrences.size();
        if (row >= n) {
            return;
        }
        if ((colInt == 7 && row == 0) || (colInt == 8 && row + 1 == n)) {
            return;
        }

        const QString prevText = item->data(Qt::UserRole).toString();
        const QString txt = item->text().trimmed();
        if (txt.isEmpty()) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            item->setText(prevText);
            return;
        }

        const auto parsed = logic::TimeParser::parseServiceTime(QtSessionBridge::fromQString(txt));
        if (!parsed.success) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            item->setText(prevText);
            emit statusHintChanged(QtSessionBridge::toQString(parsed.errorMessage), true);
            return;
        }

        core::Schedule sched = train.schedule;
        if (sched.records.size() != n) {
            sched = logic::TimetableService::initializeSchedule(
                doc, train.route, train.trainTypeId, logic::ScheduleInitMode::Blank,
                sched.id.empty() ? ("sched_" + train.id) : sched.id);
        }

        const core::Duration defaultDwell{
            defaultDwellSpin_ ? defaultDwellSpin_->value()
                              : AppSettings::instance().defaultDwellSeconds()};
        auto quickRes =
            (colInt == 7)
                ? logic::TimetableService::applyQuickArrivalInput(
                      sched, row, parsed.value, true, defaultDwell, &doc.railwayNetwork)
                : logic::TimetableService::applyQuickDepartureInput(
                      sched, row, parsed.value, true, &doc.railwayNetwork);
        if (!quickRes.success) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            item->setText(prevText);
            emit statusHintChanged(QtSessionBridge::toQString(quickRes.errorMessage), true);
            return;
        }

        sched = std::move(quickRes.value);
        for (std::size_t k = 0; k < sched.records.size() && k < currentPlan_.stationRules.size(); ++k) {
            currentPlan_.stationRules[k].stopType = sched.records[k].stopType;
            ScopedBoolGuard guard(populating_);
            if (auto* combo = qobject_cast<QComboBox*>(planTable_->cellWidget(static_cast<int>(k), 2))) {
                QSignalBlocker b(combo);
                const int cIdx = combo->findData(static_cast<int>(sched.records[k].stopType));
                if (cIdx >= 0) {
                    combo->setCurrentIndex(cIdx);
                }
            }
        }
        cacheCurrentPlan();

        auto cmd = std::make_unique<app::ModifyScheduleCommand>(
            train.id, std::move(sched),
            colInt == 7 ? "直接编辑到达时刻" : "直接编辑出发时刻");
        const auto execRes = bridge_->execute(std::move(cmd), false);
        if (!execRes.success) {
            ScopedBoolGuard guard(populating_);
            QSignalBlocker b(planTable_);
            item->setText(prevText);
            emit statusHintChanged(QtSessionBridge::toQString(execRes.errorMessage), true);
            return;
        }
        refreshPlanTableTimesOnly();
        applyPlanTableFilter();
        return;
    }

    cacheCurrentPlan();
    setPlanDirty(true);
}

void SchedulingWorkbench::onPlanTableContextMenu(const QPoint& pos) {
    if (!planTable_ || currentPlan_.stationRules.size() < 3) {
        return;
    }
    const QModelIndex idx = planTable_->indexAt(pos);
    if (!idx.isValid()) {
        return;
    }
    const int rowInt = idx.row();
    const std::size_t n = currentPlan_.stationRules.size();
    if (rowInt <= 0 || static_cast<std::size_t>(rowInt) + 1 >= n) {
        return;
    }

    const auto row = static_cast<std::size_t>(rowInt);
    const core::StopType curType = currentPlan_.stationRules[row].stopType;
    const QString stName = stationDisplayName(currentPlan_.stationRules[row].stationId);
    const bool isSignalBoxRow =
        (bridge_ != nullptr &&
         bridge_->document().railwayNetwork.getStation(currentPlan_.stationRules[row].stationId) != nullptr &&
         bridge_->document().railwayNetwork.getStation(currentPlan_.stationRules[row].stationId)->isSignalBox());

    QMenu menu(planTable_);
    if (isSignalBoxRow) {
        if (curType != core::StopType::Pass) {
            QAction* toPassAct = menu.addAction(
                QStringLiteral("设为通过 (Pass) — %1").arg(stName));
            connect(toPassAct, &QAction::triggered, this, [this, row]() {
                setStationStopTypeInPlan(row, core::StopType::Pass, std::nullopt);
                applyPlanTableFilter();
            });
        }
        if (curType != core::StopType::None) {
            QAction* toNoneAct = menu.addAction(QStringLiteral("设为无 (None)"));
            connect(toNoneAct, &QAction::triggered, this, [this, row]() {
                setStationStopTypeInPlan(row, core::StopType::None, std::nullopt);
                applyPlanTableFilter();
            });
        }
    } else if (curType == core::StopType::Stop) {
        QAction* toPassAct = menu.addAction(
            QStringLiteral("设为通过 (Pass) — %1").arg(stName));
        connect(toPassAct, &QAction::triggered, this, [this, row]() {
            setStationStopTypeInPlan(row, core::StopType::Pass,
                                     currentPlan_.stationRules[row].customDwellSeconds);
            applyPlanTableFilter();
        });
        QAction* toNoneAct = menu.addAction(QStringLiteral("设为无 (None)"));
        connect(toNoneAct, &QAction::triggered, this, [this, row]() {
            setStationStopTypeInPlan(row, core::StopType::None, std::nullopt);
            applyPlanTableFilter();
        });
    } else {
        QAction* toStopAct = menu.addAction(
            QStringLiteral("设为停车 (Stop) — %1").arg(stName));
        connect(toStopAct, &QAction::triggered, this, [this, row]() {
            setStationStopTypeInPlan(row, core::StopType::Stop,
                                     currentPlan_.stationRules[row].customDwellSeconds);
            applyPlanTableFilter();
        });
        if (curType == core::StopType::None) {
            QAction* toPassAct = menu.addAction(QStringLiteral("设为通过 (Pass)"));
            connect(toPassAct, &QAction::triggered, this, [this, row]() {
                setStationStopTypeInPlan(row, core::StopType::Pass, std::nullopt);
                applyPlanTableFilter();
            });
        } else {
            QAction* toNoneAct = menu.addAction(QStringLiteral("设为无 (None)"));
            connect(toNoneAct, &QAction::triggered, this, [this, row]() {
                setStationStopTypeInPlan(row, core::StopType::None, std::nullopt);
                applyPlanTableFilter();
            });
        }
    }

    menu.exec(planTable_->viewport()->mapToGlobal(pos));
}

void SchedulingWorkbench::onApplyStopPreset(int presetMode) {
    if (!bridge_ || currentPlan_.stationRules.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    int minLv = minLevelSpin_->value();
    if (presetMode == 1) {
        auto trIt = doc.trains.find(currentTrainId_);
        if (trIt != doc.trains.end()) {
            auto ttIt = doc.trainTypes.find(trIt->second.trainTypeId);
            if (ttIt != doc.trainTypes.end()) {
                minLv = ttIt->second.defaultStopLevel;
            }
        }
    }

    logic::DiagramService::applyStopPresetToPlan(doc, currentPlan_, presetMode, minLv);
    cacheCurrentPlan();
    setPlanDirty(true);
    populatePlanTable();
}

void SchedulingWorkbench::onBatchScheduleDialog() {
    if (!bridge_) {
        return;
    }
    if (bridge_->document().trains.empty()) {
        emit statusHintChanged(QStringLiteral("请先创建至少一趟基准列车。"), true);
        return;
    }
    BatchGenerateTrainsDialog dlg(bridge_, currentTrainId_, this);
    if (dlg.exec() == QDialog::Accepted) {
        emit statusHintChanged(
            QStringLiteral("已批量生成 %1 趟周期子车次")
                .arg(dlg.generatedTrainIds().size()),
            false);
    }
}

void SchedulingWorkbench::onReverseReturnDialog() {
    if (!bridge_ || currentTrainId_.empty()) {
        emit statusHintChanged(QStringLiteral("请先选择一趟去程列车。"), true);
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end()) {
        return;
    }
    const core::Train& src = it->second;
    if (src.route.occurrences.size() < 2) {
        QMessageBox::information(this, QStringLiteral("生成对向回程"),
                                 QStringLiteral("原列车尚未配置完整运行路径，无法生成对向回程。"));
        return;
    }

    QString defPrefix;
    int defNum = 1;
    int defWidth = 1;
    splitTrainNumberPrefix(QtSessionBridge::toQString(src.trainNumber), defPrefix, defNum, defWidth);

    const std::optional<core::ServiceTime> lastTimed = findTrainLastTimedPoint(src);
    const core::ServiceTime baseReturnRef =
        lastTimed.has_value() ? *lastTimed : currentPlan_.anchorTime;

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("生成对向回程 - %1").arg(QtSessionBridge::toQString(src.trainNumber)));
    dlg.setMinimumWidth(360);
    auto* form = new QFormLayout(&dlg);

    auto* numberEdit = new QLineEdit(formatTrainNumberWithSeq(defPrefix, defNum + 1, defWidth), &dlg);
    auto* turnbackGapSpin = new QSpinBox(&dlg);
    turnbackGapSpin->setRange(0, 360);
    turnbackGapSpin->setValue(15);
    turnbackGapSpin->setSuffix(QStringLiteral(" 分钟"));

    auto* previewDepLabel = new QLabel(&dlg);
    auto updateDepPreview = [&]() {
        const core::ServiceTime retDep{baseReturnRef.seconds +
                                       static_cast<int64_t>(turnbackGapSpin->value()) * 60};
        previewDepLabel->setText(
            QStringLiteral("回程始发时刻: %1").arg(formatCompactTime(retDep)));
    };
    connect(turnbackGapSpin, qOverload<int>(&QSpinBox::valueChanged),
            &dlg, [&](int) { updateDepPreview(); });
    updateDepPreview();

    form->addRow(QStringLiteral("回程车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("折返间隔:"), turnbackGapSpin);
    form->addRow(QStringLiteral("推算预览:"), previewDepLabel);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("回程车次号不能为空。"));
            return;
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    const core::TrainID newTrainId = bridge_->session().generateId("tr");
    const std::string revTrainNumber = QtSessionBridge::fromQString(numberEdit->text().trimmed());

    auto revCmdRes = app::buildReverseDuplicateTrainCommand(
        doc, src, newTrainId, revTrainNumber, /*mirrorClearedSchedule=*/false);
    if (!revCmdRes.success) {
        QMessageBox::warning(this, QStringLiteral("生成对向回程失败"),
                             QtSessionBridge::toQString(revCmdRes.errorMessage));
        return;
    }

    auto revRouteRes = logic::RouteService::reverseRoute(doc.railwayNetwork, src.route);
    if (!revRouteRes.success) {
        QMessageBox::warning(this, QStringLiteral("生成对向回程失败"),
                             QtSessionBridge::toQString(revRouteRes.errorMessage));
        return;
    }

    core::Train tempRevTrain;
    tempRevTrain.id = newTrainId;
    tempRevTrain.trainNumber = revTrainNumber;
    tempRevTrain.trainTypeId = src.trainTypeId;
    tempRevTrain.schedule.id = "sched_" + newTrainId;
    for (std::size_t i = 0; i < revRouteRes.value.occurrences.size(); ++i) {
        revRouteRes.value.occurrences[i].occurrenceId =
            newTrainId + "_occ_" + std::to_string(i + 1);
    }
    tempRevTrain.route = std::move(revRouteRes.value);

    syncCurrentPlanFromUiParams();
    logic::TrainSchedulePlan revPlan = currentPlan_;
    revPlan.anchorByArrival = false;
    revPlan.anchorTime = core::ServiceTime{
        baseReturnRef.seconds + static_cast<int64_t>(turnbackGapSpin->value()) * 60};
    revPlan.stationRules.clear();

    const std::size_t n = tempRevTrain.route.occurrences.size();
    revPlan.stationRules.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t srcIdx = n - 1 - i;
        logic::StationStopRule rule;
        rule.occurrenceId = tempRevTrain.route.occurrences[i].occurrenceId;
        rule.stationId = tempRevTrain.route.occurrences[i].stationId;
        if (srcIdx < currentPlan_.stationRules.size()) {
            const auto& srcRule = currentPlan_.stationRules[srcIdx];
            rule.stopType = srcRule.stopType;
            rule.customDwellSeconds = srcRule.customDwellSeconds;
            rule.platform = srcRule.platform;
        } else if (srcIdx < src.schedule.records.size()) {
            const auto& srcRec = src.schedule.records[srcIdx];
            rule.stopType = (srcRec.stopType == core::StopType::None)
                                ? core::StopType::Stop
                                : srcRec.stopType;
            rule.platform = srcRec.platform;
        } else {
            rule.stopType = core::StopType::Stop;
        }
        if (const core::Station* revSt = doc.railwayNetwork.getStation(rule.stationId);
            revSt && revSt->isSignalBox()) {
            rule.stopType = core::StopType::Pass;
            rule.customDwellSeconds.reset();
        } else if (i == 0 || i + 1 == n) {
            rule.stopType = core::StopType::Stop;
        }
        revPlan.stationRules.push_back(std::move(rule));
    }

    auto schedRes = logic::DiagramService::generateScheduleFromPlan(doc, tempRevTrain, revPlan);
    if (!schedRes.success) {
        QMessageBox::warning(this, QStringLiteral("生成回程时刻失败"),
                             QtSessionBridge::toQString(schedRes.errorMessage));
        return;
    }

    auto macro = std::make_unique<app::MacroCommand>(
        "生成对向回程列车: " + revTrainNumber);
    macro->addCommand(std::move(revCmdRes.value));
    macro->addCommand(std::make_unique<app::ModifyScheduleCommand>(
        newTrainId, std::move(schedRes.value), "生成对向回程时刻表"));

    auto execRes = bridge_->execute(std::move(macro), false);
    if (!execRes.success) {
        QMessageBox::warning(this, QStringLiteral("生成对向回程失败"),
                             QtSessionBridge::toQString(execRes.errorMessage));
        return;
    }

    selectTrainForScheduling(newTrainId);
    emit statusHintChanged(
        QStringLiteral("已生成对向回程车次 %1 并写入时刻表")
            .arg(QtSessionBridge::toQString(revTrainNumber)),
        false);
}

void SchedulingWorkbench::onAxisTimetableCellDoubleClicked(int row, int col) {
    if (row < 0 || col < 0) {
        return;
    }
    auto* item = axisTimetableTable_->item(row, col);
    if (!item) {
        return;
    }
    if (item->data(Qt::UserRole + 2).toBool()) {
        return;
    }
    const QString tid = item->data(Qt::UserRole).toString();
    const QString occId = item->data(Qt::UserRole + 1).toString();
    if (!tid.isEmpty()) {
        emit openTimetableDialogRequested(tid, occId);
    }
}

void SchedulingWorkbench::onCanvasTrainClicked(const QString& trainId) {
    const core::TrainID tid = QtSessionBridge::fromQString(trainId);
    selectTrainForScheduling(tid);
}

void SchedulingWorkbench::onCanvasTrainDoubleClicked(const QString& trainId) {
    emit openTimetableDialogRequested(trainId, QString());
}

void SchedulingWorkbench::onCanvasStationClicked(const QString& stationId) {
    const core::StationID sid = QtSessionBridge::fromQString(stationId);
    if (bridge_ && !sid.empty()) {
        if (const core::Station* st = bridge_->document().railwayNetwork.getStation(sid);
            st && st->isSignalBox()) {
            emit statusHintChanged(
                QStringLiteral("[信] %1 为独立信号场，不办理客运停站，无车站时刻表")
                    .arg(QtSessionBridge::toQString(st->name)),
                false);
            return;
        }
    }
    if (stationTimetablePage_ && !sid.empty()) {
        stationTimetablePage_->selectStation(sid);
        bottomTabs_->setCurrentWidget(stationTimetablePage_);
        emit statusHintChanged(
            QStringLiteral("已切换至车站 %1 的单站时刻表").arg(stationDisplayName(sid)),
            false);
    }
}

void SchedulingWorkbench::onCanvasNodeTimeDragged(const QString& trainIdQ,
                                                  const QString& occIdQ,
                                                  bool isArrival,
                                                  qint64 deltaSeconds,
                                                  bool cascadeFollowing) {
    if (!bridge_ || deltaSeconds == 0) {
        return;
    }
    const core::TrainID trainId = QtSessionBridge::fromQString(trainIdQ);
    const core::OccurrenceID occId = QtSessionBridge::fromQString(occIdQ);
    const auto& doc = bridge_->document();
    auto trIt = doc.trains.find(trainId);
    if (trIt == doc.trains.end()) {
        return;
    }
    const core::Train& train = trIt->second;
    core::Schedule sched = train.schedule;

    std::optional<std::size_t> recIdxOpt;
    for (std::size_t i = 0; i < sched.records.size(); ++i) {
        if (sched.records[i].occurrenceId == occId) {
            recIdxOpt = i;
            break;
        }
    }
    if (!recIdxOpt.has_value()) {
        return;
    }
    const std::size_t recIdx = *recIdxOpt;

    if (cascadeFollowing) {
        auto shiftRes = logic::TimetableService::shiftSchedule(
            sched, static_cast<int64_t>(deltaSeconds), recIdx, sched.records.size() - 1);
        if (!shiftRes.success) {
            emit statusHintChanged(QtSessionBridge::toQString(shiftRes.errorMessage), true);
            return;
        }
        sched = std::move(shiftRes.value);
    } else {
        auto& rec = sched.records[recIdx];
        const bool isFirst = (recIdx == 0);
        const bool isLast = (recIdx + 1 == sched.records.size());
        if (isArrival) {
            if (rec.arrivalTime.has_value()) {
                const int64_t newArr = std::max<int64_t>(
                    0, rec.arrivalTime->seconds + static_cast<int64_t>(deltaSeconds));
                rec.arrivalTime = core::ServiceTime{newArr};
                if (rec.departureTime.has_value() && rec.departureTime->seconds < newArr) {
                    rec.departureTime = core::ServiceTime{newArr};
                }
            } else if (rec.departureTime.has_value()) {
                const int64_t newDep = std::max<int64_t>(
                    0, rec.departureTime->seconds + static_cast<int64_t>(deltaSeconds));
                rec.departureTime = core::ServiceTime{newDep};
            }
        } else {
            if (rec.departureTime.has_value()) {
                const int64_t newDep = std::max<int64_t>(
                    0, rec.departureTime->seconds + static_cast<int64_t>(deltaSeconds));
                rec.departureTime = core::ServiceTime{newDep};
                if (rec.arrivalTime.has_value() && rec.arrivalTime->seconds > newDep) {
                    rec.arrivalTime = core::ServiceTime{newDep};
                }
            } else if (rec.arrivalTime.has_value()) {
                const int64_t newArr = std::max<int64_t>(
                    0, rec.arrivalTime->seconds + static_cast<int64_t>(deltaSeconds));
                rec.arrivalTime = core::ServiceTime{newArr};
            }
        }
        logic::TimetableService::normalizeRecord(rec, isFirst, isLast);
    }

    auto cmd = std::make_unique<app::ModifyScheduleCommand>(
        trainId,
        std::move(sched),
        cascadeFollowing ? "运行图顺延拖拽调整时刻" : "运行图单站拖拽调整时刻");
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return;
    }

    emit statusHintChanged(
        QStringLiteral("已通过运行图拖拽更新车次 %1 时刻（%2 %3s）")
            .arg(QtSessionBridge::toQString(train.trainNumber))
            .arg(cascadeFollowing ? QStringLiteral("顺延") : QStringLiteral("单站"))
            .arg(deltaSeconds > 0 ? QStringLiteral("+%1").arg(deltaSeconds)
                                  : QString::number(deltaSeconds)),
        false);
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

    // 2. 按车次纵轴列表
    const QString prevAxisTrainId = axisTrainCombo_->currentData().toString();
    {
        QSignalBlocker b(axisTrainCombo_);
        axisTrainCombo_->clear();
        std::vector<const core::Train*> trains;
        for (const auto& [tid, tr] : doc.trains) {
            (void)tid;
            if (tr.route.occurrences.size() >= 2) {
                trains.push_back(&tr);
            }
        }
        std::sort(trains.begin(), trains.end(),
                  [](const core::Train* a, const core::Train* b) {
                      if (a->trainNumber != b->trainNumber) return a->trainNumber < b->trainNumber;
                      return a->id < b->id;
                  });
        for (const core::Train* tr : trains) {
            const QColor c(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tr->trainTypeId)));
            axisTrainCombo_->addItem(
                makeColorSwatchIcon(c),
                QStringLiteral("%1 (%2 → %3)")
                    .arg(QtSessionBridge::toQString(tr->trainNumber))
                    .arg(stationDisplayName(tr->route.occurrences.front().stationId))
                    .arg(stationDisplayName(tr->route.occurrences.back().stationId)),
                QtSessionBridge::toQString(tr->id));
        }
        const int idx = axisTrainCombo_->findData(prevAxisTrainId);
        if (idx >= 0) {
            axisTrainCombo_->setCurrentIndex(idx);
        }
    }

    // 3. 自定义起终点/途经点下拉框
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

void SchedulingWorkbench::repopulateSchedTrainCombo() {
    if (!bridge_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    const auto& doc = bridge_->document();

    std::vector<const core::Train*> trains;
    trains.reserve(doc.trains.size());
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        trains.push_back(&tr);
    }
    std::sort(trains.begin(), trains.end(),
              [](const core::Train* a, const core::Train* b) {
                  if (a->trainNumber != b->trainNumber) return a->trainNumber < b->trainNumber;
                  return a->id < b->id;
              });

    QSignalBlocker b(schedTrainCombo_);
    schedTrainCombo_->clear();
    for (const core::Train* tr : trains) {
        const QColor c(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tr->trainTypeId)));
        QString label = tr->trainName.empty()
                            ? QtSessionBridge::toQString(tr->trainNumber)
                            : QStringLiteral("%1 (%2)")
                                  .arg(QtSessionBridge::toQString(tr->trainNumber))
                                  .arg(QtSessionBridge::toQString(tr->trainName));
        if (tr->isTemplateOnly) {
            label += QStringLiteral(" [模板]");
        }
        schedTrainCombo_->addItem(makeColorSwatchIcon(c), label, QtSessionBridge::toQString(tr->id));
    }

    if (!currentTrainId_.empty()) {
        const int idx = schedTrainCombo_->findData(QtSessionBridge::toQString(currentTrainId_));
        if (idx >= 0) {
            schedTrainCombo_->setCurrentIndex(idx);
        } else {
            currentTrainId_.clear();
        }
    }
    if (currentTrainId_.empty() && schedTrainCombo_->count() > 0) {
        schedTrainCombo_->setCurrentIndex(0);
        currentTrainId_ = QtSessionBridge::fromQString(schedTrainCombo_->currentData().toString());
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
        const core::TrainID tid = QtSessionBridge::fromQString(
            axisTrainCombo_->currentData().toString());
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

void SchedulingWorkbench::populateAxisTimetableTable() {
    ScopedBoolGuard guard(populating_);
    const auto& rows = displayData_.stationRows;
    const auto& cols = displayData_.timetableColumns;
    const bool showSb = !showSignalBoxesCheck_ || showSignalBoxesCheck_->isChecked();

    bool hasTopOriginRow = false;
    bool hasBottomDestRow = false;
    for (const auto& col : cols) {
        for (const auto& sp : col.spans) {
            if (sp.startsOutsideAxis && sp.enterAxisRow == 0) {
                hasTopOriginRow = true;
            }
            if (sp.endsOutsideAxis && !rows.empty() && sp.exitAxisRow + 1 == rows.size()) {
                hasBottomDestRow = true;
            }
        }
    }

    const int rowOffset = hasTopOriginRow ? 1 : 0;
    const int totalRows =
        static_cast<int>(rows.size()) + rowOffset + (hasBottomDestRow ? 1 : 0);

    axisTimetableTable_->clear();
    axisTimetableTable_->setRowCount(totalRows);
    axisTimetableTable_->setColumnCount(static_cast<int>(cols.size()));

    if (hasTopOriginRow) {
        auto* topHdr = new QTableWidgetItem(QStringLiteral("始发站 (轴外)"));
        QFont f = topHdr->font();
        f.setItalic(true);
        topHdr->setFont(f);
        topHdr->setForeground(QColor(QStringLiteral("#475569")));
        axisTimetableTable_->setVerticalHeaderItem(0, topHdr);
        axisTimetableTable_->setRowHidden(0, false);
    }
    if (hasBottomDestRow) {
        auto* botHdr = new QTableWidgetItem(QStringLiteral("终到站 (轴外)"));
        QFont f = botHdr->font();
        f.setItalic(true);
        botHdr->setFont(f);
        botHdr->setForeground(QColor(QStringLiteral("#475569")));
        axisTimetableTable_->setVerticalHeaderItem(totalRows - 1, botHdr);
        axisTimetableTable_->setRowHidden(totalRows - 1, false);
    }

    for (std::size_t r = 0; r < rows.size(); ++r) {
        const auto& stRow = rows[r];
        const int vr = static_cast<int>(r) + rowOffset;
        QString label = QtSessionBridge::toQString(stRow.stationName);
        if (stRow.isSignalBox) {
            label = QStringLiteral("[信] ") + label;
        }
        if (stRow.nextHopBidirectionalSingle) {
            label += QStringLiteral(" [单]");
        }
        auto* vHeader = new QTableWidgetItem(label);
        vHeader->setData(Qt::UserRole, QtSessionBridge::toQString(stRow.stationId));
        if (stRow.isSignalBox) {
            vHeader->setForeground(QColor(QStringLiteral("#0F766E")));
            vHeader->setToolTip(
                QStringLiteral("[信] %1（独立信号场 · 禁止停站）")
                    .arg(QtSessionBridge::toQString(stRow.stationName)));
        } else {
            vHeader->setToolTip(
                stRow.nextHopBidirectionalSingle
                    ? QStringLiteral("%1（下一区间为双向单线）")
                          .arg(QtSessionBridge::toQString(stRow.stationName))
                    : QtSessionBridge::toQString(stRow.stationName));
        }
        axisTimetableTable_->setVerticalHeaderItem(vr, vHeader);
        axisTimetableTable_->setRowHidden(vr, stRow.isSignalBox && !showSb);
    }

    const QBrush signalBoxStripeBrush(QColor(QStringLiteral("#E2E8F0")), Qt::BDiagPattern);

    for (std::size_t c = 0; c < cols.size(); ++c) {
        const auto& col = cols[c];
        const QString trainNumQ = QtSessionBridge::toQString(col.trainNumber);
        const QString diaNameQ = col.trainTypeDiaName.empty()
                                     ? QStringLiteral("车")
                                     : QtSessionBridge::toQString(col.trainTypeDiaName);
        const QString origNameQ = QtSessionBridge::toQString(col.originStationName);
        const QString destNameQ = QtSessionBridge::toQString(col.destinationStationName);

        QString headerText =
            trainNumQ + (col.isOppositeDirection ? QStringLiteral(" ↓") : QStringLiteral(" ↑"));
        if (!col.trainTypeDiaName.empty()) {
            headerText += QStringLiteral("\n[%1]").arg(QtSessionBridge::toQString(col.trainTypeDiaName));
        }

        QString spanSummary;
        if (!col.spans.empty() && !rows.empty()) {
            const auto& firstSp = col.spans.front();
            const auto& lastSp = col.spans.back();
            const QString enterName =
                firstSp.enterAxisRow < rows.size()
                    ? QtSessionBridge::toQString(rows[firstSp.enterAxisRow].stationName)
                    : origNameQ;
            const QString exitName =
                lastSp.exitAxisRow < rows.size()
                    ? QtSessionBridge::toQString(rows[lastSp.exitAxisRow].stationName)
                    : destNameQ;
            spanSummary = QStringLiteral(" · 本表区段：%1 → %2").arg(enterName, exitName);
        }
        const QString fullTip = QStringLiteral("%1 [%2] · 全程：%3 → %4%5")
                                    .arg(trainNumQ, diaNameQ, origNameQ, destNameQ, spanSummary);

        auto* hHeader = new QTableWidgetItem(headerText);
        hHeader->setData(Qt::UserRole, QtSessionBridge::toQString(col.trainId));
        hHeader->setToolTip(fullTip);
        const QColor typeColor(QtSessionBridge::toQString(col.colorHex));
        if (typeColor.isValid()) {
            hHeader->setForeground(typeColor.darker(120));
        }
        axisTimetableTable_->setHorizontalHeaderItem(static_cast<int>(c), hHeader);

        QColor tintColor = typeColor.isValid() ? typeColor : QColor(QStringLiteral("#475569"));
        tintColor.setAlpha(col.isOppositeDirection ? 18 : 28);

        if (hasTopOriginRow) {
            QString topText = QStringLiteral("—");
            for (const auto& sp : col.spans) {
                if (sp.startsOutsideAxis && sp.enterAxisRow == 0) {
                    topText = QStringLiteral("自 %1发").arg(
                        QtSessionBridge::toQString(sp.originStationName));
                    break;
                }
            }
            auto* topItem = new QTableWidgetItem(topText);
            topItem->setTextAlignment(Qt::AlignCenter);
            topItem->setData(Qt::UserRole, QtSessionBridge::toQString(col.trainId));
            topItem->setData(Qt::UserRole + 1, QString());
            topItem->setData(Qt::UserRole + 2, false);
            topItem->setBackground(QColor(QStringLiteral("#F8FAFC")));
            if (topText != QStringLiteral("—")) {
                QFont f = topItem->font();
                f.setItalic(true);
                f.setPointSizeF(std::max(7.5, f.pointSizeF() - 1.0));
                topItem->setFont(f);
                topItem->setForeground(QColor(QStringLiteral("#0F766E")));
                topItem->setToolTip(fullTip);
            } else {
                topItem->setForeground(QColor(QStringLiteral("#94A3B8")));
            }
            axisTimetableTable_->setItem(0, static_cast<int>(c), topItem);
        }

        if (hasBottomDestRow) {
            QString botText = QStringLiteral("—");
            for (const auto& sp : col.spans) {
                if (sp.endsOutsideAxis && !rows.empty() && sp.exitAxisRow + 1 == rows.size()) {
                    botText = QStringLiteral("往 %1行").arg(
                        QtSessionBridge::toQString(sp.destinationStationName));
                    break;
                }
            }
            auto* botItem = new QTableWidgetItem(botText);
            botItem->setTextAlignment(Qt::AlignCenter);
            botItem->setData(Qt::UserRole, QtSessionBridge::toQString(col.trainId));
            botItem->setData(Qt::UserRole + 1, QString());
            botItem->setData(Qt::UserRole + 2, false);
            botItem->setBackground(QColor(QStringLiteral("#F8FAFC")));
            if (botText != QStringLiteral("—")) {
                QFont f = botItem->font();
                f.setItalic(true);
                f.setPointSizeF(std::max(7.5, f.pointSizeF() - 1.0));
                botItem->setFont(f);
                botItem->setForeground(QColor(QStringLiteral("#0F766E")));
                botItem->setToolTip(fullTip);
            } else {
                botItem->setForeground(QColor(QStringLiteral("#94A3B8")));
            }
            axisTimetableTable_->setItem(totalRows - 1, static_cast<int>(c), botItem);
        }

        for (std::size_t r = 0; r < rows.size(); ++r) {
            const auto& stRow = rows[r];
            const int vr = static_cast<int>(r) + rowOffset;
            QString text = QStringLiteral("—");
            QString occIdQ;
            if (r < col.cells.size()) {
                const auto& cell = col.cells[r];
                occIdQ = QtSessionBridge::toQString(cell.occurrenceId);
                if (stRow.isSignalBox) {
                    if (cell.stopType == core::StopType::Pass ||
                        cell.stopType == core::StopType::Stop) {
                        const QString tStr = formatCompactTime(
                            cell.departure.has_value() ? cell.departure : cell.arrival);
                        text = tStr.isEmpty() ? QStringLiteral("通") : (QStringLiteral("通 ") + tStr);
                    }
                } else if (cell.stopType == core::StopType::Pass) {
                    const QString tStr = formatCompactTime(
                        cell.departure.has_value() ? cell.departure : cell.arrival);
                    text = tStr.isEmpty() ? QStringLiteral("通") : (QStringLiteral("通 ") + tStr);
                } else if (cell.stopType == core::StopType::Stop) {
                    const QString arrStr = formatCompactTime(cell.arrival);
                    const QString depStr = formatCompactTime(cell.departure);
                    if (!arrStr.isEmpty() && !depStr.isEmpty()) {
                        text = (arrStr == depStr)
                                   ? arrStr
                                   : QStringLiteral("%1 / %2").arg(arrStr, depStr);
                    } else if (!depStr.isEmpty()) {
                        text = depStr;
                    } else if (!arrStr.isEmpty()) {
                        text = arrStr;
                    } else {
                        text = QStringLiteral("停");
                    }
                }
            }

            auto* item = new QTableWidgetItem(text);
            item->setTextAlignment(Qt::AlignCenter);
            item->setData(Qt::UserRole, QtSessionBridge::toQString(col.trainId));
            item->setData(Qt::UserRole + 1, occIdQ);
            item->setData(Qt::UserRole + 2, stRow.isSignalBox);
            if (stRow.isSignalBox) {
                item->setBackground(signalBoxStripeBrush);
                item->setForeground(QColor(QStringLiteral("#0F766E")));
                item->setToolTip(
                    QStringLiteral("[信] %1（独立信号场 · 仅通过）\n%2")
                        .arg(QtSessionBridge::toQString(stRow.stationName), fullTip));
            } else {
                item->setBackground(tintColor);
                item->setToolTip(fullTip);
            }
            if (!currentTrainId_.empty() && col.trainId == currentTrainId_) {
                QFont f = item->font();
                f.setBold(true);
                item->setFont(f);
            }
            axisTimetableTable_->setItem(vr, static_cast<int>(c), item);
        }

        // 轴内分支切入/分出徽章标注（↘ / ↗）
        auto findVisibleNeighbor = [&](std::size_t baseIdx, int step) -> std::optional<std::size_t> {
            int cur = static_cast<int>(baseIdx) + step;
            while (cur >= 0 && cur < static_cast<int>(rows.size())) {
                const std::size_t u = static_cast<std::size_t>(cur);
                if (showSb || !rows[u].isSignalBox) {
                    return u;
                }
                cur += step;
            }
            return std::nullopt;
        };

        auto applyBadgeToNeighborOrCell = [&](std::size_t anchorRow,
                                              int neighborStep,
                                              const QString& badgeText,
                                              bool prependOnAnchor) {
            if (auto nbrOpt = findVisibleNeighbor(anchorRow, neighborStep)) {
                const std::size_t nbr = *nbrOpt;
                if (nbr < col.cells.size() && col.cells[nbr].stopType == core::StopType::None) {
                    if (auto* nbrItem = axisTimetableTable_->item(
                            static_cast<int>(nbr) + rowOffset, static_cast<int>(c))) {
                        if (nbrItem->text() == QStringLiteral("—")) {
                            nbrItem->setText(badgeText);
                            QFont f = nbrItem->font();
                            f.setItalic(true);
                            f.setPointSizeF(std::max(7.5, f.pointSizeF() - 1.0));
                            nbrItem->setFont(f);
                            nbrItem->setForeground(QColor(QStringLiteral("#0F766E")));
                            nbrItem->setToolTip(fullTip);
                            return;
                        }
                    }
                }
            }
            if (auto* anchorItem = axisTimetableTable_->item(
                    static_cast<int>(anchorRow) + rowOffset, static_cast<int>(c))) {
                const QString curText = anchorItem->text();
                anchorItem->setText(prependOnAnchor ? (badgeText + QStringLiteral("\n") + curText)
                                                    : (curText + QStringLiteral("\n") + badgeText));
            }
        };

        for (const auto& sp : col.spans) {
            if (sp.startsOutsideAxis && sp.enterAxisRow > 0 && sp.enterAxisRow < rows.size()) {
                const bool goingDown = (sp.exitAxisRow >= sp.enterAxisRow) && !col.isOppositeDirection;
                const int preStep = goingDown ? -1 : 1;
                const QString arrow = goingDown ? QStringLiteral("↘") : QStringLiteral("↗");
                applyBadgeToNeighborOrCell(
                    sp.enterAxisRow, preStep,
                    QStringLiteral("%1 %2发").arg(
                        arrow, QtSessionBridge::toQString(sp.originStationName)),
                    true);
            }
            if (sp.endsOutsideAxis && !rows.empty() && sp.exitAxisRow + 1 < rows.size()) {
                const bool goingDown = (sp.exitAxisRow >= sp.enterAxisRow) && !col.isOppositeDirection;
                const int postStep = goingDown ? 1 : -1;
                const QString arrow = goingDown ? QStringLiteral("↘") : QStringLiteral("↗");
                applyBadgeToNeighborOrCell(
                    sp.exitAxisRow, postStep,
                    QStringLiteral("%1 往%2").arg(
                        arrow, QtSessionBridge::toQString(sp.destinationStationName)),
                    false);
            }
        }
    }

    axisTimetableTable_->resizeColumnsToContents();
    axisTimetableTable_->resizeRowsToContents();
}

void SchedulingWorkbench::loadPlanForTrain(const core::TrainID& trainId) {
    if (!bridge_ || trainId.empty()) {
        currentPlan_ = logic::TrainSchedulePlan{};
        syncTemplateControlsFromCurrentTrain();
        syncPlanUiFromCurrentPlan();
        populatePlanTable();
        return;
    }

    const auto& doc = bridge_->document();
    auto trIt = doc.trains.find(trainId);
    if (trIt == doc.trains.end()) {
        currentPlan_ = logic::TrainSchedulePlan{};
        syncTemplateControlsFromCurrentTrain();
        syncPlanUiFromCurrentPlan();
        populatePlanTable();
        return;
    }

    syncTemplateControlsFromCurrentTrain();
    const core::Train& train = trIt->second;
    auto cacheIt = planCache_.find(trainId);
    if (cacheIt != planCache_.end()) {
        const auto& cached = cacheIt->second;
        bool routeMatches = (cached.stationRules.size() == train.route.occurrences.size());
        if (routeMatches) {
            for (std::size_t i = 0; i < cached.stationRules.size(); ++i) {
                if (cached.stationRules[i].occurrenceId != train.route.occurrences[i].occurrenceId ||
                    cached.stationRules[i].stationId != train.route.occurrences[i].stationId) {
                    routeMatches = false;
                    break;
                }
            }
        }
        if (routeMatches) {
            currentPlan_ = cached;
            setPlanDirty(false);
            syncPlanUiFromCurrentPlan();
            populatePlanTable();
            return;
        }
    }

    currentPlan_ = logic::DiagramService::buildDefaultSchedulePlan(doc, train);
    cacheCurrentPlan();
    setPlanDirty(false);
    syncPlanUiFromCurrentPlan();
    populatePlanTable();
}

void SchedulingWorkbench::syncPlanUiFromCurrentPlan() {
    ScopedBoolGuard guard(populating_);

    {
        QSignalBlocker b(anchorModeCombo_);
        const int idx = anchorModeCombo_->findData(currentPlan_.anchorByArrival);
        if (idx >= 0) {
            anchorModeCombo_->setCurrentIndex(idx);
        }
    }
    {
        QSignalBlocker b(anchorTimeEdit_);
        anchorTimeEdit_->setText(formatCompactTime(currentPlan_.anchorTime));
    }
    {
        QSignalBlocker b(defaultDwellSpin_);
        defaultDwellSpin_->setValue(static_cast<int>(currentPlan_.defaultDwellSeconds));
    }
    {
        QSignalBlocker b(penaltySpin_);
        penaltySpin_->setValue(static_cast<int>(currentPlan_.stopAccelDecelPenaltySeconds));
    }
    {
        QSignalBlocker b(fallbackRunSpin_);
        fallbackRunSpin_->setValue(static_cast<int>(currentPlan_.fallbackSectionRunSeconds));
    }
    {
        QSignalBlocker b(factorOverrideSpin_);
        factorOverrideSpin_->setValue(currentPlan_.runTimeFactorOverride);
    }
    {
        QSignalBlocker b(roundingCombo_);
        const int idx = roundingCombo_->findData(static_cast<int>(currentPlan_.roundingSeconds));
        if (idx >= 0) {
            roundingCombo_->setCurrentIndex(idx);
        }
    }
}

void SchedulingWorkbench::syncCurrentPlanFromUiParams() {
    currentPlan_.anchorByArrival = anchorModeCombo_->currentData().toBool();
    const auto parsed = logic::TimeParser::parseServiceTime(
        QtSessionBridge::fromQString(anchorTimeEdit_->text().trimmed()));
    if (parsed.success) {
        currentPlan_.anchorTime = parsed.value;
    }
    currentPlan_.defaultDwellSeconds = defaultDwellSpin_->value();
    currentPlan_.stopAccelDecelPenaltySeconds = penaltySpin_->value();
    currentPlan_.fallbackSectionRunSeconds = fallbackRunSpin_->value();
    currentPlan_.runTimeFactorOverride = factorOverrideSpin_->value();
    currentPlan_.roundingSeconds = roundingCombo_->currentData().toInt();
}

void SchedulingWorkbench::populatePlanTable() {
    ScopedBoolGuard guard(populating_);
    QSignalBlocker bTable(planTable_);

    const std::size_t n = currentPlan_.stationRules.size();
    planTable_->clearContents();
    planTable_->setRowCount(static_cast<int>(n));

    if (!bridge_ || currentTrainId_.empty() || n == 0) {
        planSummaryLabel_->setText(
            currentTrainId_.empty()
                ? QStringLiteral("请选择一趟列车开始排图。")
                : QStringLiteral("当前列车尚未配置运行路径（需先通过“路径构路”或“配置路径”添加站序）。"));
        return;
    }

    const auto& doc = bridge_->document();
    const auto trIt = doc.trains.find(currentTrainId_);
    const core::Train* trainPtr = (trIt != doc.trains.end()) ? &trIt->second : nullptr;

    for (std::size_t i = 0; i < n; ++i) {
        const auto& rule = currentPlan_.stationRules[i];
        const int r = static_cast<int>(i);

        // Col 0: 序
        auto* seqItem = new QTableWidgetItem(QString::number(i + 1));
        seqItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        seqItem->setTextAlignment(Qt::AlignCenter);
        planTable_->setItem(r, 0, seqItem);

        // Col 1: 车站（同时显式标出车站等级或信号场）
        const core::Station* st = doc.railwayNetwork.getStation(rule.stationId);
        const bool isSb = (st != nullptr && st->isSignalBox());
        const QString stName = st ? QtSessionBridge::toQString(st->name)
                                  : QtSessionBridge::toQString(rule.stationId);
        QString stDisplay = stName;
        if (isSb) {
            stDisplay = QStringLiteral("[信] %1  [信号场]").arg(stName);
        } else if (st) {
            const QString levelName = QtSessionBridge::toQString(
                doc.railwayNetwork.stationLevelConfig().getName(st->level));
            stDisplay = QStringLiteral("%1  [L%2 %3]").arg(stName).arg(st->level).arg(levelName);
        }
        auto* stItem = new QTableWidgetItem(stDisplay);
        stItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        if (isSb) {
            stItem->setBackground(QColor(QStringLiteral("#F0FDFA")));
            stItem->setForeground(QColor(QStringLiteral("#0F766E")));
            stItem->setToolTip(QStringLiteral("[信] %1 (独立信号场 · 禁止停站)").arg(stName));
        } else if (st) {
            stItem->setToolTip(QStringLiteral("%1 (等级 L%2 %3)")
                                   .arg(stName)
                                   .arg(st->level)
                                   .arg(QtSessionBridge::toQString(
                                       doc.railwayNetwork.stationLevelConfig().getName(st->level))));
        }
        planTable_->setItem(r, 1, stItem);

        // Col 2: 停站类型
        auto* stopCombo = new QComboBox(planTable_);
        if (!isSb) {
            stopCombo->addItem(QStringLiteral("停车"), static_cast<int>(core::StopType::Stop));
        }
        stopCombo->addItem(QStringLiteral("通过"), static_cast<int>(core::StopType::Pass));
        stopCombo->addItem(QStringLiteral("无"), static_cast<int>(core::StopType::None));
        int stopIdx = stopCombo->findData(static_cast<int>(rule.stopType));
        if (stopIdx < 0 && isSb) {
            stopIdx = stopCombo->findData(static_cast<int>(core::StopType::Pass));
        }
        if (stopIdx >= 0) {
            stopCombo->setCurrentIndex(stopIdx);
        }
        connect(stopCombo, qOverload<int>(&QComboBox::currentIndexChanged),
                this, [this, i, stopCombo](int) {
                    if (populating_ || i >= currentPlan_.stationRules.size()) {
                        return;
                    }
                    currentPlan_.stationRules[i].stopType =
                        static_cast<core::StopType>(stopCombo->currentData().toInt());
                    cacheCurrentPlan();
                    setPlanDirty(true);
                    applyPlanTableFilter();
                });
        planTable_->setCellWidget(r, 2, stopCombo);

        // Col 3: 定制停站(s)
        auto* dwellItem = new QTableWidgetItem(
            (!isSb && rule.customDwellSeconds.has_value())
                ? QString::number(*rule.customDwellSeconds)
                : QString());
        dwellItem->setTextAlignment(Qt::AlignCenter);
        if (isSb || i == 0 || i + 1 == n) {
            dwellItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            dwellItem->setToolTip(isSb ? QStringLiteral("信号场不可停站")
                                       : QStringLiteral("首末站无中间停站时长"));
        } else {
            dwellItem->setToolTip(QStringLiteral("留空使用默认停站时长 (%1s)")
                                      .arg(currentPlan_.defaultDwellSeconds));
        }
        planTable_->setItem(r, 3, dwellItem);

        // Col 4: 区间时分(s)
        auto* runItem = new QTableWidgetItem(
            (i > 0 && rule.overrideRunTimeSeconds.has_value())
                ? QString::number(*rule.overrideRunTimeSeconds)
                : QString());
        runItem->setTextAlignment(Qt::AlignCenter);
        if (i == 0) {
            runItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            runItem->setToolTip(QStringLiteral("始发站无前序区间"));
        } else {
            QString hint = QStringLiteral("留空自动按区间基准时分 × 系数 + 起停附加计算");
            if (trainPtr && i - 1 < trainPtr->route.sectionIds.size()) {
                const core::Section* sec = doc.railwayNetwork.getSection(trainPtr->route.sectionIds[i - 1]);
                if (sec && sec->baseRunTime.has_value()) {
                    hint = QStringLiteral("上一站->本站基准运行时间: %1s（留空自动计算）")
                               .arg(sec->baseRunTime->seconds);
                }
            }
            runItem->setToolTip(hint);
        }
        planTable_->setItem(r, 4, runItem);

        // Col 5: 站台
        auto* platItem = new QTableWidgetItem(QtSessionBridge::toQString(rule.platform));
        platItem->setTextAlignment(Qt::AlignCenter);
        planTable_->setItem(r, 5, platItem);

        // Col 6: 锁定
        auto* lockItem = new QTableWidgetItem();
        lockItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        lockItem->setCheckState(rule.lockExistingTimes ? Qt::Checked : Qt::Unchecked);
        lockItem->setToolTip(QStringLiteral("勾选时保留该站已有时刻，不随重算覆盖"));
        planTable_->setItem(r, 6, lockItem);

        // Col 7 & 8: 到达 / 出发时刻（支持在非首站通过/无停站行直接填写到达时刻自动转为 Stop）
        const core::ScheduleRecord* recPtr =
            (trainPtr && i < trainPtr->schedule.records.size()) ? &trainPtr->schedule.records[i] : nullptr;

        const QString arrStr = (!isSb && recPtr) ? formatCompactTime(recPtr->arrivalTime) : QString();
        auto* arrItem = new QTableWidgetItem((isSb || i == 0) ? QStringLiteral("—") : arrStr);
        arrItem->setTextAlignment(Qt::AlignCenter);
        arrItem->setData(Qt::UserRole, (isSb || i == 0) ? QStringLiteral("—") : arrStr);
        if (isSb || i == 0) {
            arrItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            arrItem->setToolTip(isSb ? QStringLiteral("信号场不可停站")
                                     : QStringLiteral("始发站无到达时刻"));
        } else {
            arrItem->setToolTip(QStringLiteral("可直接输入到达时刻（若原为通过/无，将自动转为停车）"));
        }
        planTable_->setItem(r, 7, arrItem);

        const QString depStr = recPtr ? formatCompactTime(recPtr->departureTime) : QString();
        auto* depItem = new QTableWidgetItem((isSb || i + 1 == n) ? QStringLiteral("—") : depStr);
        depItem->setTextAlignment(Qt::AlignCenter);
        depItem->setData(Qt::UserRole, (isSb || i + 1 == n) ? QStringLiteral("—") : depStr);
        if (isSb || i + 1 == n) {
            depItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            depItem->setToolTip(isSb ? QStringLiteral("信号场不可停站")
                                     : QStringLiteral("终到站无出发时刻"));
        } else {
            depItem->setToolTip(QStringLiteral("可直接输入出发/通过时刻"));
        }
        planTable_->setItem(r, 8, depItem);
    }

    planSummaryLabel_->setText(
        QStringLiteral("共 %1 站（%2 个区间）。调整参数或单站停站后点击“生成并写入时刻表”。")
            .arg(n)
            .arg(n > 0 ? n - 1 : 0));
    applyPlanTableFilter();
}

void SchedulingWorkbench::refreshPlanTableTimesOnly() {
    if (!bridge_ || !planTable_ || currentTrainId_.empty()) {
        return;
    }
    const auto& trains = bridge_->document().trains;
    auto trIt = trains.find(currentTrainId_);
    if (trIt == trains.end()) {
        return;
    }
    const core::Train& train = trIt->second;
    const std::size_t n = currentPlan_.stationRules.size();

    ScopedBoolGuard guard(populating_);
    QSignalBlocker bTable(planTable_);
    for (std::size_t i = 0; i < n && i < static_cast<std::size_t>(planTable_->rowCount()); ++i) {
        const int r = static_cast<int>(i);
        const core::ScheduleRecord* recPtr =
            (i < train.schedule.records.size()) ? &train.schedule.records[i] : nullptr;
        if (QTableWidgetItem* arrItem = planTable_->item(r, 7)) {
            if (i > 0) {
                const QString arrStr = recPtr ? formatCompactTime(recPtr->arrivalTime) : QString();
                arrItem->setText(arrStr);
                arrItem->setData(Qt::UserRole, arrStr);
            }
        }
        if (QTableWidgetItem* depItem = planTable_->item(r, 8)) {
            if (i + 1 < n) {
                const QString depStr = recPtr ? formatCompactTime(recPtr->departureTime) : QString();
                depItem->setText(depStr);
                depItem->setData(Qt::UserRole, depStr);
            }
        }
    }
}

void SchedulingWorkbench::filterPlanStations(const QString& keyword, int stopFilterIndex) {
    if (planStationSearchEdit_) {
        QSignalBlocker b(planStationSearchEdit_);
        planStationSearchEdit_->setText(keyword);
    }
    if (planStopFilterCombo_ && stopFilterIndex >= 0 &&
        stopFilterIndex < planStopFilterCombo_->count()) {
        QSignalBlocker b(planStopFilterCombo_);
        planStopFilterCombo_->setCurrentIndex(stopFilterIndex);
    }
    applyPlanTableFilter();
}

int SchedulingWorkbench::visiblePlanRowCount() const {
    if (!planTable_) {
        return 0;
    }
    int visible = 0;
    for (int r = 0; r < planTable_->rowCount(); ++r) {
        if (!planTable_->isRowHidden(r)) {
            ++visible;
        }
    }
    return visible;
}

void SchedulingWorkbench::applyPlanTableFilter() {
    if (!planTable_ || !bridge_) {
        return;
    }
    const QString keyword =
        planStationSearchEdit_ ? planStationSearchEdit_->text().trimmed().toLower() : QString();
    const int filterMode = planStopFilterCombo_ ? planStopFilterCombo_->currentData().toInt() : 0;
    const auto& net = bridge_->document().railwayNetwork;

    for (int r = 0; r < planTable_->rowCount(); ++r) {
        bool show = true;
        const std::size_t idx = static_cast<std::size_t>(r);
        if (idx < currentPlan_.stationRules.size()) {
            const auto& rule = currentPlan_.stationRules[idx];
            const core::Station* st = net.getStation(rule.stationId);

            if (filterMode == 1 && rule.stopType != core::StopType::Stop) {
                show = false;
            } else if (filterMode == 2 && rule.stopType != core::StopType::Pass) {
                show = false;
            } else if (filterMode == 3 && rule.stopType != core::StopType::None) {
                show = false;
            } else if (filterMode == 4 && (!st || st->level < 3)) {
                show = false;
            }

            if (show && !keyword.isEmpty()) {
                const QString hay =
                    st ? formatStationSearchLabel(*st, &net.stationLevelConfig()).toLower()
                       : QtSessionBridge::toQString(rule.stationId).toLower();
                if (!hay.contains(keyword)) {
                    show = false;
                }
            }
        }
        planTable_->setRowHidden(r, !show);
    }
}

void SchedulingWorkbench::openCustomStationPicker(QComboBox* targetCombo, const QString& title) {
    if (!bridge_ || !targetCombo) {
        return;
    }
    const core::StationID initialId =
        QtSessionBridge::fromQString(targetCombo->currentData().toString());
    StationPickerDialog dlg(bridge_->document().railwayNetwork, title, initialId, this);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    const auto picked = dlg.selectedStationId();
    if (!picked.has_value()) {
        return;
    }
    const int idx = targetCombo->findData(QtSessionBridge::toQString(*picked));
    if (idx >= 0) {
        targetCombo->setCurrentIndex(idx);
    }
    if (static_cast<logic::DiagramAxisMode>(axisModeCombo_->currentData().toInt()) ==
            logic::DiagramAxisMode::CustomOriginDest &&
        !customOriginCombo_->currentData().toString().isEmpty() &&
        !customDestCombo_->currentData().toString().isEmpty()) {
        onFindCustomAxis();
    }
}

void SchedulingWorkbench::cacheCurrentPlan() {
    if (!currentTrainId_.empty()) {
        planCache_[currentTrainId_] = currentPlan_;
    }
}

QString SchedulingWorkbench::stationDisplayName(const core::StationID& id) const {
    if (!bridge_) {
        return QtSessionBridge::toQString(id);
    }
    const core::Station* st = bridge_->document().railwayNetwork.getStation(id);
    return st ? QtSessionBridge::toQString(st->name) : QtSessionBridge::toQString(id);
}

}  // namespace railweave::gui
