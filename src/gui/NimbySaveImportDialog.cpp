#include "gui/NimbySaveImportDialog.h"
#include "gui/QtSessionBridge.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace railweave::gui {

namespace {

class ScopedWaitCursor {
public:
    ScopedWaitCursor() { QApplication::setOverrideCursor(Qt::WaitCursor); }
    ~ScopedWaitCursor() { QApplication::restoreOverrideCursor(); }
    ScopedWaitCursor(const ScopedWaitCursor&) = delete;
    ScopedWaitCursor& operator=(const ScopedWaitCursor&) = delete;
};

bool isDepotLikeStationName(const QString& text) {
    static const QStringList kDepotKeywords = {
        QStringLiteral("車両基地"),
        QStringLiteral("车辆基地"),
        QStringLiteral("車両センター"),
        QStringLiteral("车辆中心"),
        QStringLiteral("列車所"),
        QStringLiteral("列车所"),
        QStringLiteral("列車区"),
        QStringLiteral("車庫"),
        QStringLiteral("车库"),
        QStringLiteral("検車区"),
        QStringLiteral("检修库"),
        QStringLiteral("Depot"),
        QStringLiteral("Yard"),
        QStringLiteral("Siding"),
    };
    for (const QString& kw : kDepotKeywords) {
        if (text.contains(kw, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

}  // namespace

NimbySaveImportDialog::NimbySaveImportDialog(QtSessionBridge* bridge,
                                             int defaultStationLevel,
                                             const QPointF& fallbackCenter,
                                             QWidget* parent,
                                             app::DoubleTrackHandedness defaultHandedness)
    : QDialog(parent),
      bridge_(bridge),
      defaultStationLevel_(defaultStationLevel),
      fallbackCenter_(fallbackCenter),
      defaultHandedness_(defaultHandedness) {
    setWindowTitle(QStringLiteral("导入NimbyRails存档"));
    setAcceptDrops(true);
    resize(1080, 740);
    buildUi();
}

void NimbySaveImportDialog::setDropHighlight(bool active) {
    if (!lblSummary_) return;
    if (active) {
        lblSummary_->setStyleSheet(QStringLiteral(
            "QLabel { background: #F0F9FF; border: 2px dashed #0EA5E9; border-radius: 6px; padding: 7px 9px; color: #0369A1; font-size: 12px; font-weight: 600; }"));
    } else {
        lblSummary_->setStyleSheet(QStringLiteral(
            "QLabel { background: #F8FAFC; border: 1px solid #E2E8F0; border-radius: 6px; padding: 8px 10px; color: #334155; font-size: 12px; }"));
    }
}

void NimbySaveImportDialog::dragEnterEvent(QDragEnterEvent* event) {
    if (event && event->mimeData() && event->mimeData()->hasUrls()) {
        for (const QUrl& url : event->mimeData()->urls()) {
            if (url.isLocalFile()) {
                setDropHighlight(true);
                event->acceptProposedAction();
                return;
            }
        }
    }
    QDialog::dragEnterEvent(event);
}

void NimbySaveImportDialog::dragLeaveEvent(QDragLeaveEvent* event) {
    setDropHighlight(false);
    if (event) event->accept();
}

void NimbySaveImportDialog::dropEvent(QDropEvent* event) {
    setDropHighlight(false);
    if (!event || !event->mimeData() || !event->mimeData()->hasUrls()) {
        QDialog::dropEvent(event);
        return;
    }
    QString localPath;
    for (const QUrl& url : event->mimeData()->urls()) {
        if (url.isLocalFile()) {
            localPath = url.toLocalFile();
            break;
        }
    }
    if (localPath.isEmpty()) {
        return;
    }
    if (!localPath.endsWith(QStringLiteral(".nimbyrails5"), Qt::CaseInsensitive)) {
        QMessageBox::warning(
            this, QStringLiteral("不支持的文件格式"),
            QStringLiteral("请拖入 .nimbyrails5 格式的 NIMBY Rails 存档文件。\n当前文件：%1")
                .arg(QFileInfo(localPath).fileName()));
        return;
    }
    event->acceptProposedAction();
    QString err;
    if (!loadSaveFile(localPath, &err)) {
        QMessageBox::warning(this, QStringLiteral("读取 NIMBY 存档失败"), err);
    }
}

void NimbySaveImportDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    // 1. 文件选择行
    auto* fileRow = new QHBoxLayout();
    fileRow->setSpacing(8);
    fileRow->addWidget(new QLabel(QStringLiteral("NIMBY 存档:"), this));
    editPath_ = new QLineEdit(this);
    editPath_->setReadOnly(true);
    editPath_->setAcceptDrops(false);
    editPath_->setPlaceholderText(QStringLiteral("可直接拖入 .nimbyrails5 存档文件到此窗口，或点击右侧按钮选择"));
    auto* btnBrowse = new QPushButton(QStringLiteral("选择 .nimbyrails5 存档..."), this);
    connect(btnBrowse, &QPushButton::clicked, this, &NimbySaveImportDialog::onBrowseSaveClicked);
    fileRow->addWidget(editPath_, 1);
    fileRow->addWidget(btnBrowse);
    root->addLayout(fileRow);

    // 2. 摘要横幅
    lblSummary_ = new QLabel(
        QStringLiteral("可将 .nimbyrails5 存档直接拖入此窗口，或点击上方按钮选择。支持车站/轨道拓扑建线与信号场联锁，以及列车种别与时刻表全天班次展开。"),
        this);
    lblSummary_->setWordWrap(true);
    setDropHighlight(false);
    root->addWidget(lblSummary_);

    // 3. 分页选项卡：Tab 1 车站与轨道拓扑 / Tab 2 列车种别与时刻表
    tabs_ = new QTabWidget(this);
    root->addWidget(tabs_, 1);

    auto* tabNet = new QWidget(tabs_);
    auto* netLayout = new QVBoxLayout(tabNet);
    netLayout->setContentsMargins(8, 8, 8, 8);
    netLayout->setSpacing(8);

    // 3a. 统一放大倍率、最小间距与规则参数卡片
    auto* optsFrame = new QFrame(tabNet);
    optsFrame->setStyleSheet(QStringLiteral(
        "QFrame { background: #FFFFFF; border: 1px solid #E2E8F0; border-radius: 6px; }"));
    auto* optsGrid = new QGridLayout(optsFrame);
    optsGrid->setContentsMargins(10, 8, 10, 8);
    optsGrid->setHorizontalSpacing(14);
    optsGrid->setVerticalSpacing(6);

    spnScaleMultiplier_ = new QDoubleSpinBox(optsFrame);
    spnScaleMultiplier_->setRange(0.10, 10.00);
    spnScaleMultiplier_->setSingleStep(0.10);
    spnScaleMultiplier_->setDecimals(2);
    spnScaleMultiplier_->setValue(1.00);
    spnScaleMultiplier_->setSuffix(QStringLiteral(" x"));
    spnScaleMultiplier_->setToolTip(
        QStringLiteral("保持纵横同比例的整体放大倍率；增大可让整张线网更舒展"));

    spnTargetSpacing_ = new QDoubleSpinBox(optsFrame);
    spnTargetSpacing_->setRange(40.0, 600.0);
    spnTargetSpacing_->setSingleStep(20.0);
    spnTargetSpacing_->setDecimals(0);
    spnTargetSpacing_->setValue(120.0);
    spnTargetSpacing_->setSuffix(QStringLiteral(" px"));
    spnTargetSpacing_->setToolTip(
        QStringLiteral("新建空白工程或单锚点导入时，典型相邻站距自动缩放的目标画布距离"));

    spnMinSpacing_ = new QDoubleSpinBox(optsFrame);
    spnMinSpacing_->setRange(0.0, 200.0);
    spnMinSpacing_->setSingleStep(6.0);
    spnMinSpacing_->setDecimals(0);
    spnMinSpacing_->setValue(42.0);
    spnMinSpacing_->setSuffix(QStringLiteral(" px"));
    spnMinSpacing_->setToolTip(
        QStringLiteral("防止密集车站坐标重叠的最小画布间距（0 表示保持原始比例尺精确位置不推开）"));

    chkAutoSplitAlias_ = new QCheckBox(
        QStringLiteral("自动拆分主站名与副站名 (XXX/XXX 与 XXX - XXX)"), optsFrame);
    chkAutoSplitAlias_->setChecked(true);

    chkAutoAlignExisting_ = new QCheckBox(
        QStringLiteral("自动对齐既有线路图并启用增量去重"), optsFrame);
    chkAutoAlignExisting_->setChecked(true);

    chkSkipUnnamed_ = new QCheckBox(
        QStringLiteral("默认跳过未命名占位站"), optsFrame);
    chkSkipUnnamed_->setChecked(true);

    chkAutoInferLevel_ = new QCheckBox(
        QStringLiteral("按站台轨数自动推算车站等级 (股道数-1)"), optsFrame);
    chkAutoInferLevel_->setChecked(true);
    chkAutoInferLevel_->setToolTip(
        QStringLiteral("依据 NIMBY 车站站台节点数/2 计算股道数，并按 股道数 - 1 自动设置导入车站等级 (0–10)"));

    chkImportTrackSections_ = new QCheckBox(
        QStringLiteral("由物理轨道图自动生成站间区间（方案 A）"), optsFrame);
    chkImportTrackSections_->setChecked(true);
    chkImportTrackSections_->setToolTip(
        QStringLiteral("解析全部轨道与道岔连接，按最近站归属划分识别单线/双线（多股道自动归并为标准复线）并增量补全区间"));

    chkIncludePlannedTracks_ = new QCheckBox(
        QStringLiteral("包含蓝图规划轨道"), optsFrame);
    chkIncludePlannedTracks_->setChecked(false);
    chkIncludePlannedTracks_->setToolTip(
        QStringLiteral("勾选后将游戏内尚未施工的蓝图规划轨道（state=1）也纳入连线生成"));

    chkImportTrackWaypoints_ = new QCheckBox(
        QStringLiteral("保留轨道线形路径点（平滑折线）"), optsFrame);
    chkImportTrackWaypoints_->setChecked(true);
    chkImportTrackWaypoints_->setToolTip(
        QStringLiteral("沿存档物理轨道中轴线自动抽稀生成 Section 路径点，以平滑折线还原真实线形走势"));

    chkAutoCreateSignalBoxes_ = new QCheckBox(
        QStringLiteral("自动识别野外分叉信号场并写入通行限制"), optsFrame);
    chkAutoCreateSignalBoxes_->setChecked(true);
    chkAutoCreateSignalBoxes_->setToolTip(
        QStringLiteral("依双端口道岔朝向识别 3 站及以上的野外分叉口，创建独立信号场（单站命名）并自动填充非顺向禁止进路"));

    optsGrid->addWidget(new QLabel(QStringLiteral("整体放大倍率:"), optsFrame), 0, 0);
    optsGrid->addWidget(spnScaleMultiplier_, 0, 1);
    optsGrid->addWidget(new QLabel(QStringLiteral("基准相邻站距:"), optsFrame), 0, 2);
    optsGrid->addWidget(spnTargetSpacing_, 0, 3);
    optsGrid->addWidget(new QLabel(QStringLiteral("最小车站间隔:"), optsFrame), 0, 4);
    optsGrid->addWidget(spnMinSpacing_, 0, 5);
    optsGrid->addWidget(chkAutoSplitAlias_, 1, 0, 1, 2);
    optsGrid->addWidget(chkAutoAlignExisting_, 1, 2, 1, 2);
    optsGrid->addWidget(chkSkipUnnamed_, 1, 4, 1, 2);
    optsGrid->addWidget(chkAutoInferLevel_, 2, 0, 1, 2);
    optsGrid->addWidget(chkImportTrackSections_, 2, 2, 1, 2);
    optsGrid->addWidget(chkIncludePlannedTracks_, 2, 4, 1, 1);
    optsGrid->addWidget(chkImportTrackWaypoints_, 2, 5, 1, 1);
    optsGrid->addWidget(chkAutoCreateSignalBoxes_, 3, 0, 1, 4);
    optsGrid->setColumnStretch(6, 1);
    netLayout->addWidget(optsFrame);

    connect(spnScaleMultiplier_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(spnTargetSpacing_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(spnMinSpacing_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkAutoSplitAlias_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkAutoAlignExisting_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkSkipUnnamed_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkAutoInferLevel_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkImportTrackSections_, &QCheckBox::toggled, this,
            [this](bool enabled) {
                chkIncludePlannedTracks_->setEnabled(enabled);
                chkImportTrackWaypoints_->setEnabled(enabled);
                chkAutoCreateSignalBoxes_->setEnabled(enabled);
                onTrackOptionsChanged();
            });
    connect(chkIncludePlannedTracks_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onTrackOptionsChanged);
    connect(chkImportTrackWaypoints_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onTrackOptionsChanged);
    connect(chkAutoCreateSignalBoxes_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onTrackOptionsChanged);

    // 4. 筛选与批量勾选栏
    auto* filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);
    editSearch_ = new QLineEdit(tabNet);
    editSearch_->setPlaceholderText(QStringLiteral("筛选主站名 / 副站名 / 原始站名 / NIMBY ID..."));
    chkOnlyIncremental_ = new QCheckBox(QStringLiteral("仅显示增量新增"), tabNet);
    btnSelectVisible_ = new QPushButton(QStringLiteral("全选可见新增"), tabNet);
    btnUnselectVisible_ = new QPushButton(QStringLiteral("取消全选"), tabNet);
    btnUnselectDepots_ = new QPushButton(QStringLiteral("取消勾选基地/车库"), tabNet);
    filterRow->addWidget(editSearch_, 1);
    filterRow->addWidget(chkOnlyIncremental_);
    filterRow->addWidget(btnSelectVisible_);
    filterRow->addWidget(btnUnselectVisible_);
    filterRow->addWidget(btnUnselectDepots_);
    netLayout->addLayout(filterRow);

    connect(editSearch_, &QLineEdit::textChanged, this, &NimbySaveImportDialog::onFilterChanged);
    connect(chkOnlyIncremental_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onFilterChanged);
    connect(btnSelectVisible_, &QPushButton::clicked, this,
            &NimbySaveImportDialog::onSelectAllVisibleNew);
    connect(btnUnselectVisible_, &QPushButton::clicked, this,
            &NimbySaveImportDialog::onUnselectAllVisibleNew);
    connect(btnUnselectDepots_, &QPushButton::clicked, this,
            &NimbySaveImportDialog::onUnselectDepots);

    // 5. 车站预览表
    table_ = new QTableWidget(tabNet);
    table_->setAcceptDrops(false);
    table_->setColumnCount(7);
    table_->setHorizontalHeaderLabels({
        QStringLiteral("导入"),
        QStringLiteral("状态"),
        QStringLiteral("主站名"),
        QStringLiteral("副站名"),
        QStringLiteral("等级 (股道)"),
        QStringLiteral("画布坐标 (X, Y)"),
        QStringLiteral("原始站名"),
    });
    table_->verticalHeader()->setVisible(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    auto* hdr = table_->horizontalHeader();
    hdr->setSectionResizeMode(0, QHeaderView::Interactive);
    hdr->setSectionResizeMode(1, QHeaderView::Interactive);
    hdr->setSectionResizeMode(2, QHeaderView::Interactive);
    hdr->setSectionResizeMode(3, QHeaderView::Interactive);
    hdr->setSectionResizeMode(4, QHeaderView::Interactive);
    hdr->setSectionResizeMode(5, QHeaderView::Interactive);
    hdr->setSectionResizeMode(6, QHeaderView::Stretch);
    table_->setColumnWidth(0, 46);
    table_->setColumnWidth(1, 128);
    table_->setColumnWidth(2, 165);
    table_->setColumnWidth(3, 165);
    table_->setColumnWidth(4, 102);
    table_->setColumnWidth(5, 136);
    connect(table_, &QTableWidget::itemChanged, this, &NimbySaveImportDialog::onTableItemChanged);
    netLayout->addWidget(table_, 1);
    tabs_->addTab(tabNet, QStringLiteral("车站与轨道拓扑"));

    // --- 选项卡 2：列车种别与时刻表 ---
    auto* tabTt = new QWidget(tabs_);
    auto* ttLayout = new QVBoxLayout(tabTt);
    ttLayout->setContentsMargins(8, 8, 8, 8);
    ttLayout->setSpacing(8);

    auto* ttOptsFrame = new QFrame(tabTt);
    ttOptsFrame->setStyleSheet(QStringLiteral(
        "QFrame { background: #FFFFFF; border: 1px solid #E2E8F0; border-radius: 6px; }"));
    auto* ttOptsGrid = new QGridLayout(ttOptsFrame);
    ttOptsGrid->setContentsMargins(10, 8, 10, 8);
    ttOptsGrid->setHorizontalSpacing(14);
    ttOptsGrid->setVerticalSpacing(6);

    chkImportTimetables_ = new QCheckBox(
        QStringLiteral("导入列车种别与时刻表"), ttOptsFrame);
    chkImportTimetables_->setChecked(true);
    chkImportTimetables_->setToolTip(
        QStringLiteral("将 NIMBY 运行线映射为软件的“列车种别 + 列车运行模板/班次”，不自动创建逻辑线路"));

    chkSplitRoundTrips_ = new QCheckBox(
        QStringLiteral("按拓扑折返点自动拆分为单程"), ttOptsFrame);
    chkSplitRoundTrips_->setChecked(true);
    chkSplitRoundTrips_->setToolTip(
        QStringLiteral("不依赖线名习惯，纯依据停站折返拓扑将往返线自动拆分为去程与回程列车；纯环线保持整圈"));

    chkExpandDispatches_ = new QCheckBox(
        QStringLiteral("按排班指令展开全天班次（基底模板 + 派生车次）"), ttOptsFrame);
    chkExpandDispatches_->setChecked(true);

    cmbOperatingDay_ = new QComboBox(ttOptsFrame);
    cmbOperatingDay_->addItem(QStringLiteral("周一"), 0);
    cmbOperatingDay_->addItem(QStringLiteral("周二"), 1);
    cmbOperatingDay_->addItem(QStringLiteral("周三"), 2);
    cmbOperatingDay_->addItem(QStringLiteral("周四"), 3);
    cmbOperatingDay_->addItem(QStringLiteral("周五"), 4);
    cmbOperatingDay_->addItem(QStringLiteral("周六"), 5);
    cmbOperatingDay_->addItem(QStringLiteral("周日"), 6);
    cmbOperatingDay_->addItem(QStringLiteral("全部运行日(去重)"), -1);

    chkAllowDirFallback_ = new QCheckBox(
        QStringLiteral("严格单向不可达时允许忽略方向回退"), ttOptsFrame);
    chkAllowDirFallback_->setChecked(true);

    ttOptsGrid->addWidget(chkImportTimetables_, 0, 0, 1, 2);
    ttOptsGrid->addWidget(chkSplitRoundTrips_, 0, 2, 1, 2);
    ttOptsGrid->addWidget(chkAllowDirFallback_, 0, 4, 1, 2);
    ttOptsGrid->addWidget(chkExpandDispatches_, 1, 0, 1, 3);
    ttOptsGrid->addWidget(new QLabel(QStringLiteral("展开星期规则:"), ttOptsFrame), 1, 3);
    ttOptsGrid->addWidget(cmbOperatingDay_, 1, 4, 1, 1);
    ttOptsGrid->setColumnStretch(5, 1);
    ttLayout->addWidget(ttOptsFrame);

    connect(chkImportTimetables_, &QCheckBox::toggled, this, [this](bool enabled) {
        chkSplitRoundTrips_->setEnabled(enabled);
        chkExpandDispatches_->setEnabled(enabled);
        cmbOperatingDay_->setEnabled(enabled && chkExpandDispatches_->isChecked());
        chkAllowDirFallback_->setEnabled(enabled);
        if (enabled && hasLoadedSave_ && !hasEffectiveNetwork_) {
            refreshEffectiveNetworkAndTimetables();
        } else {
            onTimetableOptionsChanged();
        }
    });
    connect(chkSplitRoundTrips_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onTimetableOptionsChanged);
    connect(chkExpandDispatches_, &QCheckBox::toggled, this, [this](bool enabled) {
        cmbOperatingDay_->setEnabled(enabled && chkImportTimetables_->isChecked());
        onTimetableOptionsChanged();
    });
    connect(cmbOperatingDay_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &NimbySaveImportDialog::onTimetableOptionsChanged);
    connect(chkAllowDirFallback_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onTimetableOptionsChanged);

    auto* ttFilterRow = new QHBoxLayout();
    ttFilterRow->setSpacing(8);
    editTtSearch_ = new QLineEdit(tabTt);
    editTtSearch_->setPlaceholderText(QStringLiteral("筛选运行线名 / 简称代码 / 目标种别..."));
    btnTtSelectAll_ = new QPushButton(QStringLiteral("全选可见可导入"), tabTt);
    btnTtSelectAll_->setToolTip(
        QStringLiteral("全选当前筛选下有模拟时刻的可导入运行线（自动跳过存档中耗时全为 0 的未运行线）"));
    btnTtUnselectAll_ = new QPushButton(QStringLiteral("取消全选"), tabTt);
    btnTtSelectScheduled_ = new QPushButton(QStringLiteral("仅选有排班"), tabTt);
    btnTtBatchTrainType_ = new QPushButton(QStringLiteral("批量设置目标种别..."), tabTt);
    ttFilterRow->addWidget(editTtSearch_, 1);
    ttFilterRow->addWidget(btnTtSelectAll_);
    ttFilterRow->addWidget(btnTtUnselectAll_);
    ttFilterRow->addWidget(btnTtSelectScheduled_);
    ttFilterRow->addWidget(btnTtBatchTrainType_);
    ttLayout->addLayout(ttFilterRow);

    connect(editTtSearch_, &QLineEdit::textChanged, this,
            &NimbySaveImportDialog::onTimetableFilterChanged);
    connect(btnTtSelectAll_, &QPushButton::clicked, this,
            &NimbySaveImportDialog::onTtSelectAllVisible);
    connect(btnTtUnselectAll_, &QPushButton::clicked, this,
            &NimbySaveImportDialog::onTtUnselectAllVisible);
    connect(btnTtSelectScheduled_, &QPushButton::clicked, this,
            &NimbySaveImportDialog::onTtSelectScheduledOnly);
    connect(btnTtBatchTrainType_, &QPushButton::clicked, this,
            &NimbySaveImportDialog::onTtBatchSetTrainType);

    ttTable_ = new QTableWidget(tabTt);
    ttTable_->setAcceptDrops(false);
    ttTable_->setColumnCount(8);
    ttTable_->setHorizontalHeaderLabels({
        QStringLiteral("导入"),
        QStringLiteral("运行线名称"),
        QStringLiteral("简称代码"),
        QStringLiteral("目标列车种别 (可编辑)"),
        QStringLiteral("拓扑形态"),
        QStringLiteral("匹配停站"),
        QStringLiteral("模板 / 班次"),
        QStringLiteral("路网重映射状态"),
    });
    ttTable_->verticalHeader()->setVisible(false);
    ttTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    ttTable_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    ttTable_->setAlternatingRowColors(true);
    auto* ttHdr = ttTable_->horizontalHeader();
    ttHdr->setSectionResizeMode(0, QHeaderView::Interactive);
    ttHdr->setSectionResizeMode(1, QHeaderView::Interactive);
    ttHdr->setSectionResizeMode(2, QHeaderView::Interactive);
    ttHdr->setSectionResizeMode(3, QHeaderView::Interactive);
    ttHdr->setSectionResizeMode(4, QHeaderView::Interactive);
    ttHdr->setSectionResizeMode(5, QHeaderView::Interactive);
    ttHdr->setSectionResizeMode(6, QHeaderView::Interactive);
    ttHdr->setSectionResizeMode(7, QHeaderView::Stretch);
    ttTable_->setColumnWidth(0, 46);
    ttTable_->setColumnWidth(1, 175);
    ttTable_->setColumnWidth(2, 96);
    ttTable_->setColumnWidth(3, 175);
    ttTable_->setColumnWidth(4, 102);
    ttTable_->setColumnWidth(5, 86);
    ttTable_->setColumnWidth(6, 108);
    connect(ttTable_, &QTableWidget::itemChanged, this,
            &NimbySaveImportDialog::onTtTableItemChanged);
    ttLayout->addWidget(ttTable_, 1);
    tabs_->addTab(tabTt, QStringLiteral("列车种别与时刻表"));

    // 6. 底部按钮栏
    auto* footer = new QHBoxLayout();
    lblSelectionFooter_ = new QLabel(QStringLiteral("尚未加载存档"), this);
    lblSelectionFooter_->setWordWrap(true);
    lblSelectionFooter_->setStyleSheet(QStringLiteral("color: #475569; font-weight: 600;"));
    auto* btnCancel = new QPushButton(QStringLiteral("取消"), this);
    btnImport_ = new QPushButton(QStringLiteral("确认导入车站"), this);
    btnImport_->setDefault(true);
    btnImport_->setEnabled(false);
    btnImport_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #E60033; color: #FFFFFF; border-radius: 6px; padding: 6px 16px; font-weight: 600; }"
        "QPushButton:hover { background: #C8002C; }"
        "QPushButton:disabled { background: #CBD5E1; color: #64748B; }"));
    connect(btnCancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(btnImport_, &QPushButton::clicked, this, &NimbySaveImportDialog::acceptImportNow);
    footer->addWidget(lblSelectionFooter_, 1);
    footer->addWidget(btnCancel);
    footer->addWidget(btnImport_);
    root->addLayout(footer);
}

void NimbySaveImportDialog::onBrowseSaveClicked() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择 NIMBY Rails 存档"), QString(),
        QStringLiteral("NIMBY Rails 存档 (*.nimbyrails5);;所有文件 (*.*)"));
    if (path.isEmpty()) return;

    QString err;
    if (!loadSaveFile(path, &err)) {
        QMessageBox::warning(this, QStringLiteral("读取 NIMBY 存档失败"), err);
    }
}

bool NimbySaveImportDialog::loadSaveFile(const QString& filePath, QString* outError) {
    ScopedWaitCursor waitCursor;
    auto res = import::NimbySaveStationImporter::parseSaveFile(
        QtSessionBridge::fromQString(filePath));
    if (!res.success) {
        if (outError) {
            *outError = QtSessionBridge::toQString(res.errorMessage);
        }
        return false;
    }

    parseResult_ = std::move(res.value);
    hasLoadedSave_ = true;
    hasEffectiveNetwork_ = false;
    manualCheckOverrides_.clear();
    ttSelectionOverrides_.clear();
    ttTrainTypeOverrides_.clear();
    editPath_->setText(filePath);
    if (chkImportTimetables_) {
        const QSignalBlocker blocker(chkImportTimetables_);
        const bool hasTt = !parseResult_.timetables.lineTimetables.empty();
        chkImportTimetables_->setChecked(hasTt);
        chkSplitRoundTrips_->setEnabled(hasTt);
        chkExpandDispatches_->setEnabled(hasTt);
        cmbOperatingDay_->setEnabled(hasTt && chkExpandDispatches_->isChecked());
        chkAllowDirFallback_->setEnabled(hasTt);
    }
    rebuildPlan();
    return true;
}

void NimbySaveImportDialog::onTimetableOptionsChanged() {
    if (!hasLoadedSave_) return;
    if (!hasEffectiveNetwork_ && chkImportTimetables_ && chkImportTimetables_->isChecked()) {
        refreshEffectiveNetworkAndTimetables();
    } else {
        rebuildTimetablesOnly();
    }
}

void NimbySaveImportDialog::onTimetableFilterChanged() {
    refreshTimetableTable();
}

import::NimbyTimetableImportOptions NimbySaveImportDialog::currentTimetableOptions() const {
    import::NimbyTimetableImportOptions opts;
    opts.importTimetables = chkImportTimetables_ && chkImportTimetables_->isChecked();
    opts.splitRoundTripsAtTurnback = !chkSplitRoundTrips_ || chkSplitRoundTrips_->isChecked();
    opts.expandScheduledDispatches = !chkExpandDispatches_ || chkExpandDispatches_->isChecked();
    opts.operatingDayBit =
        cmbOperatingDay_ ? cmbOperatingDay_->currentData().toInt() : 0;
    opts.allowIgnoreDirectionFallback =
        !chkAllowDirFallback_ || chkAllowDirFallback_->isChecked();
    return opts;
}

void NimbySaveImportDialog::onOptionsChanged() {
    if (!hasLoadedSave_) return;
    rebuildPlan();
}

void NimbySaveImportDialog::onTrackOptionsChanged() {
    if (!hasLoadedSave_) return;
    rebuildSectionsOnly();
}

void NimbySaveImportDialog::onFilterChanged() {
    refreshTable();
}

import::NimbyStationImportOptions NimbySaveImportDialog::currentOptions() const {
    import::NimbyStationImportOptions opts;
    opts.autoSplitAlias = chkAutoSplitAlias_->isChecked();
    opts.skipUnnamedPlaceholders = chkSkipUnnamed_->isChecked();
    opts.autoAlignToExisting = chkAutoAlignExisting_->isChecked();
    opts.uniformScaleMultiplier = spnScaleMultiplier_->value();
    opts.targetMedianSpacingPx = spnTargetSpacing_->value();
    opts.minStationSpacingPx = spnMinSpacing_->value();
    opts.fallbackCenter = core::Point2D{fallbackCenter_.x(), fallbackCenter_.y()};
    opts.defaultStationLevel = defaultStationLevel_;
    opts.autoInferLevelFromPlatforms = !chkAutoInferLevel_ || chkAutoInferLevel_->isChecked();
    opts.importTrackSections = !chkImportTrackSections_ || chkImportTrackSections_->isChecked();
    opts.includePlannedTracks = chkIncludePlannedTracks_ && chkIncludePlannedTracks_->isChecked();
    opts.importTrackWaypoints = !chkImportTrackWaypoints_ || chkImportTrackWaypoints_->isChecked();
    opts.autoCreateSignalBoxes = !chkAutoCreateSignalBoxes_ || chkAutoCreateSignalBoxes_->isChecked();
    opts.doubleTrackHandedness = defaultHandedness_;
    return opts;
}

void NimbySaveImportDialog::rebuildSectionsOnly() {
    if (!bridge_ || !hasLoadedSave_) return;
    ScopedWaitCursor waitCursor;
    import::NimbySaveStationImporter::rebuildPlannedSections(
        bridge_->document(), bridge_->activeLayoutId(), parseResult_.trackNodes, currentOptions(),
        plan_);
    hasEffectiveNetwork_ = false;
    if (chkImportTimetables_ && chkImportTimetables_->isChecked()) {
        refreshEffectiveNetworkAndTimetables();
    } else {
        ttPlan_ = import::NimbyTimetableImportPlan{};
        refreshTimetableTable();
        updateSummaryLabels();
    }
}

void NimbySaveImportDialog::rebuildPlan() {
    if (!bridge_ || !hasLoadedSave_) return;
    ScopedWaitCursor waitCursor;

    const auto opts = currentOptions();
    plan_ = import::NimbySaveStationImporter::buildImportPlan(
        bridge_->document(), bridge_->activeLayoutId(), parseResult_.stations, opts);

    std::size_t selectedCnt = 0;
    for (auto& item : plan_.items) {
        if (item.alreadyExists) {
            item.selectedForImport = false;
            continue;
        }
        const QString key = QtSessionBridge::toQString(item.nimbyId);
        if (manualCheckOverrides_.contains(key)) {
            item.selectedForImport = manualCheckOverrides_.value(key);
        }
        if (item.selectedForImport) {
            ++selectedCnt;
        }
    }
    plan_.selectedImportCount = selectedCnt;
    import::NimbySaveStationImporter::rebuildPlannedSections(
        bridge_->document(), bridge_->activeLayoutId(), parseResult_.trackNodes, opts, plan_);

    refreshTable();
    hasEffectiveNetwork_ = false;
    if (chkImportTimetables_ && chkImportTimetables_->isChecked()) {
        refreshEffectiveNetworkAndTimetables();
    } else {
        ttPlan_ = import::NimbyTimetableImportPlan{};
        refreshTimetableTable();
        updateSummaryLabels();
    }
}

void NimbySaveImportDialog::refreshEffectiveNetworkAndTimetables() {
    if (!bridge_ || !hasLoadedSave_) return;
    ScopedWaitCursor waitCursor;
    effectiveNetwork_ = import::NimbySaveStationImporter::buildEffectiveNetworkPreview(
        bridge_->document(), bridge_->activeLayoutId(), plan_, currentOptions());
    hasEffectiveNetwork_ = true;
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::rebuildTimetablesOnly() {
    if (!bridge_ || !hasLoadedSave_) return;
    const auto ttOpts = currentTimetableOptions();
    if (!ttOpts.importTimetables || parseResult_.timetables.lineTimetables.empty()) {
        ttPlan_ = import::NimbyTimetableImportPlan{};
        refreshTimetableTable();
        updateSummaryLabels();
        return;
    }
    ScopedWaitCursor waitCursor;
    if (!hasEffectiveNetwork_) {
        effectiveNetwork_ = import::NimbySaveStationImporter::buildEffectiveNetworkPreview(
            bridge_->document(), bridge_->activeLayoutId(), plan_, currentOptions());
        hasEffectiveNetwork_ = true;
    }

    std::unordered_map<std::string, std::string> ttOvStd;
    ttOvStd.reserve(static_cast<std::size_t>(ttTrainTypeOverrides_.size()));
    for (auto it = ttTrainTypeOverrides_.cbegin(); it != ttTrainTypeOverrides_.cend(); ++it) {
        ttOvStd.emplace(QtSessionBridge::fromQString(it.key()),
                        QtSessionBridge::fromQString(it.value()));
    }
    std::unordered_map<std::string, bool> selOvStd;
    selOvStd.reserve(static_cast<std::size_t>(ttSelectionOverrides_.size()));
    for (auto it = ttSelectionOverrides_.cbegin(); it != ttSelectionOverrides_.cend(); ++it) {
        selOvStd.emplace(QtSessionBridge::fromQString(it.key()), it.value());
    }

    ttPlan_ = import::NimbySaveTimetableImporter::buildTimetablePlan(
        bridge_->document(), effectiveNetwork_, parseResult_.timetables, ttOpts, ttOvStd,
        selOvStd);
    refreshTimetableTable();
    updateSummaryLabels();
}

void NimbySaveImportDialog::refreshTable() {
    if (!table_) return;
    const QString keyword = editSearch_ ? editSearch_->text().trimmed() : QString();
    const bool onlyInc = chkOnlyIncremental_ && chkOnlyIncremental_->isChecked();

    std::vector<std::size_t> visibleIndices;
    visibleIndices.reserve(plan_.items.size());
    for (std::size_t i = 0; i < plan_.items.size(); ++i) {
        const auto& item = plan_.items[i];
        if (onlyInc && item.alreadyExists) continue;
        if (!keyword.isEmpty()) {
            const QString mainNm = QtSessionBridge::toQString(item.mainName);
            const QString shortNm = QtSessionBridge::toQString(item.shortName);
            const QString rawNm = QtSessionBridge::toQString(item.rawName);
            const QString nid = QtSessionBridge::toQString(item.nimbyId);
            if (!mainNm.contains(keyword, Qt::CaseInsensitive) &&
                !shortNm.contains(keyword, Qt::CaseInsensitive) &&
                !rawNm.contains(keyword, Qt::CaseInsensitive) &&
                !nid.contains(keyword, Qt::CaseInsensitive)) {
                continue;
            }
        }
        visibleIndices.push_back(i);
    }

    const QSignalBlocker blocker(table_);
    table_->setUpdatesEnabled(false);
    table_->setRowCount(static_cast<int>(visibleIndices.size()));

    for (int row = 0; row < static_cast<int>(visibleIndices.size()); ++row) {
        const std::size_t idx = visibleIndices[static_cast<std::size_t>(row)];
        const auto& item = plan_.items[idx];

        auto* chkItem = new QTableWidgetItem();
        chkItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
        if (item.alreadyExists) {
            chkItem->setFlags(Qt::ItemIsSelectable);
            chkItem->setCheckState(Qt::Unchecked);
        } else {
            chkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
            chkItem->setCheckState(item.selectedForImport ? Qt::Checked : Qt::Unchecked);
        }
        table_->setItem(row, 0, chkItem);

        QString statusText;
        QColor statusColor("#059669");
        if (item.alreadyExists) {
            statusText = QStringLiteral("已存在 (%1)")
                             .arg(QtSessionBridge::toQString(item.matchReason));
            statusColor = QColor("#64748B");
        } else if (item.isUnnamedPlaceholder) {
            statusText = QStringLiteral("新增 (未命名占位)");
            statusColor = QColor("#D97706");
        } else {
            statusText = QStringLiteral("增量新增");
        }
        auto* statusItem = new QTableWidgetItem(statusText);
        statusItem->setForeground(statusColor);
        table_->setItem(row, 1, statusItem);

        auto* mainItem = new QTableWidgetItem(QtSessionBridge::toQString(item.mainName));
        auto* shortItem = new QTableWidgetItem(QtSessionBridge::toQString(item.shortName));
        const bool usePlatText =
            (!chkAutoInferLevel_ || chkAutoInferLevel_->isChecked()) && item.platformCount > 0;
        const QString levelText =
            usePlatText
                ? QStringLiteral("Lv.%1 (%2轨)").arg(item.targetLevel).arg(item.platformCount)
                : QStringLiteral("Lv.%1 (默认)").arg(item.targetLevel);
        auto* levelItem = new QTableWidgetItem(levelText);
        auto* coordItem = new QTableWidgetItem(
            QStringLiteral("(%1, %2)")
                .arg(item.finalPos.x, 0, 'f', 1)
                .arg(item.finalPos.y, 0, 'f', 1));
        auto* rawItem = new QTableWidgetItem(QtSessionBridge::toQString(item.rawName));

        if (item.alreadyExists) {
            const QColor dim("#94A3B8");
            mainItem->setForeground(dim);
            shortItem->setForeground(dim);
            levelItem->setForeground(dim);
            coordItem->setForeground(dim);
            rawItem->setForeground(dim);
        }

        table_->setItem(row, 2, mainItem);
        table_->setItem(row, 3, shortItem);
        table_->setItem(row, 4, levelItem);
        table_->setItem(row, 5, coordItem);
        table_->setItem(row, 6, rawItem);
    }

    table_->setUpdatesEnabled(true);
}

void NimbySaveImportDialog::onTableItemChanged(QTableWidgetItem* item) {
    if (!item || item->column() != 0) return;
    const std::size_t idx = static_cast<std::size_t>(item->data(Qt::UserRole).toULongLong());
    if (idx >= plan_.items.size()) return;
    auto& planned = plan_.items[idx];
    if (planned.alreadyExists) return;

    const bool checked = (item->checkState() == Qt::Checked);
    planned.selectedForImport = checked;
    manualCheckOverrides_.insert(QtSessionBridge::toQString(planned.nimbyId), checked);

    std::size_t selectedCnt = 0;
    for (const auto& p : plan_.items) {
        if (!p.alreadyExists && p.selectedForImport) {
            ++selectedCnt;
        }
    }
    plan_.selectedImportCount = selectedCnt;
    if (bridge_ && hasLoadedSave_) {
        import::NimbySaveStationImporter::rebuildPlannedSections(
            bridge_->document(), bridge_->activeLayoutId(), parseResult_.trackNodes,
            currentOptions(), plan_);
        hasEffectiveNetwork_ = false;
        if (chkImportTimetables_ && chkImportTimetables_->isChecked()) {
            refreshEffectiveNetworkAndTimetables();
            return;
        }
    }
    updateSummaryLabels();
}

void NimbySaveImportDialog::refreshTimetableTable() {
    if (!ttTable_) return;
    const QString keyword = editTtSearch_ ? editTtSearch_->text().trimmed() : QString();

    std::vector<std::size_t> visibleIndices;
    visibleIndices.reserve(ttPlan_.items.size());
    for (std::size_t i = 0; i < ttPlan_.items.size(); ++i) {
        const auto& item = ttPlan_.items[i];
        if (!keyword.isEmpty()) {
            const QString nm = QtSessionBridge::toQString(item.name);
            const QString cd = QtSessionBridge::toQString(item.code);
            const QString ttNm = QtSessionBridge::toQString(item.targetTrainTypeName);
            if (!nm.contains(keyword, Qt::CaseInsensitive) &&
                !cd.contains(keyword, Qt::CaseInsensitive) &&
                !ttNm.contains(keyword, Qt::CaseInsensitive)) {
                continue;
            }
        }
        visibleIndices.push_back(i);
    }

    const QSignalBlocker blocker(ttTable_);
    ttTable_->setUpdatesEnabled(false);
    ttTable_->setRowCount(static_cast<int>(visibleIndices.size()));

    for (int row = 0; row < static_cast<int>(visibleIndices.size()); ++row) {
        const std::size_t idx = visibleIndices[static_cast<std::size_t>(row)];
        const auto& item = ttPlan_.items[idx];

        auto* chkItem = new QTableWidgetItem();
        chkItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
        if (!item.routeValid) {
            chkItem->setFlags(Qt::ItemIsSelectable);
            chkItem->setCheckState(Qt::Unchecked);
        } else {
            chkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
            chkItem->setCheckState(item.selectedForImport ? Qt::Checked : Qt::Unchecked);
        }
        ttTable_->setItem(row, 0, chkItem);

        auto* nameItem = new QTableWidgetItem(QtSessionBridge::toQString(item.name));
        nameItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        ttTable_->setItem(row, 1, nameItem);

        auto* codeItem = new QTableWidgetItem(QtSessionBridge::toQString(item.code));
        codeItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        ttTable_->setItem(row, 2, codeItem);

        auto* typeItem =
            new QTableWidgetItem(QtSessionBridge::toQString(item.targetTrainTypeName));
        typeItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
        typeItem->setFlags(item.routeValid
                               ? (Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable)
                               : Qt::ItemIsSelectable);
        if (!item.targetTrainTypeColor.empty()) {
            QPixmap swatch(12, 12);
            swatch.fill(QColor(QtSessionBridge::toQString(item.targetTrainTypeColor)));
            typeItem->setIcon(QIcon(swatch));
        }
        ttTable_->setItem(row, 3, typeItem);

        QString topoText;
        switch (item.topologyKind) {
            case import::NimbyLineTopologyKind::OneWay:
                topoText = QStringLiteral("单程");
                break;
            case import::NimbyLineTopologyKind::RoundTripSplit:
                topoText = QStringLiteral("折返拆为%1程").arg(item.legs.size());
                break;
            case import::NimbyLineTopologyKind::Circular:
                topoText = QStringLiteral("闭环单程");
                break;
            case import::NimbyLineTopologyKind::Incomplete:
                topoText = QStringLiteral("不可用");
                break;
        }
        auto* topoItem = new QTableWidgetItem(topoText);
        topoItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        ttTable_->setItem(row, 4, topoItem);

        auto* stopItem = new QTableWidgetItem(
            QStringLiteral("%1 / %2 站").arg(item.matchedStopCount).arg(item.rawStopCount));
        stopItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        ttTable_->setItem(row, 5, stopItem);

        std::size_t legDispatches = 0;
        for (const auto& lg : item.legs) {
            legDispatches += lg.dispatchOffsetsSec.size();
        }
        QString countText;
        if (!item.routeValid) {
            countText = QStringLiteral("-");
        } else if (!item.hasSimulatedTimings) {
            countText = QStringLiteral("%1 骨架模板").arg(item.legs.size());
        } else {
            countText = QStringLiteral("%1 模板 / %2 班次")
                            .arg(item.legs.size())
                            .arg(chkExpandDispatches_->isChecked() ? legDispatches : 0);
        }
        auto* countItem = new QTableWidgetItem(countText);
        countItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        ttTable_->setItem(row, 6, countItem);

        auto* statusItem = new QTableWidgetItem(QtSessionBridge::toQString(item.statusText));
        statusItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        if (!item.routeValid) {
            statusItem->setForeground(QColor("#DC2626"));
        } else if (!item.hasSimulatedTimings) {
            statusItem->setForeground(QColor("#D97706"));
        } else {
            statusItem->setForeground(QColor("#059669"));
        }
        ttTable_->setItem(row, 7, statusItem);
    }

    ttTable_->setUpdatesEnabled(true);
}

void NimbySaveImportDialog::onTtTableItemChanged(QTableWidgetItem* item) {
    if (!item) return;
    const std::size_t idx = static_cast<std::size_t>(item->data(Qt::UserRole).toULongLong());
    if (idx >= ttPlan_.items.size()) return;
    auto& planned = ttPlan_.items[idx];
    const QString key = QtSessionBridge::toQString(planned.scheduleId);

    if (item->column() == 0) {
        if (!planned.routeValid) return;
        const bool checked = (item->checkState() == Qt::Checked);
        ttSelectionOverrides_.insert(key, checked);
        rebuildTimetablesOnly();
    } else if (item->column() == 3) {
        const QString newTypeName = item->text().trimmed();
        if (newTypeName.isEmpty()) {
            ttTrainTypeOverrides_.remove(key);
        } else {
            ttTrainTypeOverrides_.insert(key, newTypeName);
        }
        rebuildTimetablesOnly();
    }
}

void NimbySaveImportDialog::onTtSelectAllVisible() {
    if (!ttTable_) return;
    for (int row = 0; row < ttTable_->rowCount(); ++row) {
        auto* chk = ttTable_->item(row, 0);
        if (!chk) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= ttPlan_.items.size() || !ttPlan_.items[idx].routeValid ||
            !ttPlan_.items[idx].hasSimulatedTimings) {
            continue;
        }
        ttSelectionOverrides_.insert(QtSessionBridge::toQString(ttPlan_.items[idx].scheduleId), true);
    }
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::onTtUnselectAllVisible() {
    if (!ttTable_) return;
    for (int row = 0; row < ttTable_->rowCount(); ++row) {
        auto* chk = ttTable_->item(row, 0);
        if (!chk) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= ttPlan_.items.size() || !ttPlan_.items[idx].routeValid) continue;
        ttSelectionOverrides_.insert(QtSessionBridge::toQString(ttPlan_.items[idx].scheduleId), false);
    }
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::onTtSelectScheduledOnly() {
    for (const auto& item : ttPlan_.items) {
        if (!item.routeValid) continue;
        ttSelectionOverrides_.insert(QtSessionBridge::toQString(item.scheduleId),
                                     item.hasScheduledDispatches);
    }
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::onTtBatchSetTrainType() {
    if (!bridge_ || !ttTable_) return;
    std::vector<std::size_t> targetIndices;
    for (int row = 0; row < ttTable_->rowCount(); ++row) {
        auto* chk = ttTable_->item(row, 0);
        if (!chk) continue;
        if (chk->checkState() == Qt::Checked || chk->isSelected()) {
            const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
            if (idx < ttPlan_.items.size() && ttPlan_.items[idx].routeValid) {
                targetIndices.push_back(idx);
            }
        }
    }
    if (targetIndices.empty()) {
        QMessageBox::information(this, QStringLiteral("批量设置目标种别"),
                                 QStringLiteral("请先勾选或选中需要统一设置目标列车种别的运行线。"));
        return;
    }

    QStringList choices;
    for (const auto& [_, tt] : bridge_->document().trainTypes) {
        if (!tt.name.empty()) {
            choices << QtSessionBridge::toQString(tt.name);
        }
    }
    choices.removeDuplicates();
    choices.sort();
    const QString firstCur =
        QtSessionBridge::toQString(ttPlan_.items[targetIndices.front()].targetTrainTypeName);
    if (!firstCur.isEmpty() && !choices.contains(firstCur)) {
        choices.prepend(firstCur);
    }

    bool ok = false;
    const QString chosen = QInputDialog::getItem(
        this, QStringLiteral("批量设置目标种别"),
        QStringLiteral("将已选 %1 条运行线统一归入列车种别（可直接输入新种别名称）：")
            .arg(targetIndices.size()),
        choices, 0, true, &ok);
    if (!ok || chosen.trimmed().isEmpty()) {
        return;
    }
    const QString trimmed = chosen.trimmed();
    for (std::size_t idx : targetIndices) {
        ttTrainTypeOverrides_.insert(QtSessionBridge::toQString(ttPlan_.items[idx].scheduleId),
                                     trimmed);
    }
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::onSelectAllVisibleNew() {
    for (int row = 0; row < table_->rowCount(); ++row) {
        auto* chk = table_->item(row, 0);
        if (!chk) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= plan_.items.size() || plan_.items[idx].alreadyExists) continue;
        manualCheckOverrides_.insert(QtSessionBridge::toQString(plan_.items[idx].nimbyId), true);
    }
    rebuildPlan();
}

void NimbySaveImportDialog::onUnselectAllVisibleNew() {
    for (int row = 0; row < table_->rowCount(); ++row) {
        auto* chk = table_->item(row, 0);
        if (!chk) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= plan_.items.size() || plan_.items[idx].alreadyExists) continue;
        manualCheckOverrides_.insert(QtSessionBridge::toQString(plan_.items[idx].nimbyId), false);
    }
    rebuildPlan();
}

void NimbySaveImportDialog::onUnselectDepots() {
    for (auto& item : plan_.items) {
        if (item.alreadyExists) continue;
        const QString rawNm = QtSessionBridge::toQString(item.rawName);
        if (isDepotLikeStationName(rawNm)) {
            manualCheckOverrides_.insert(QtSessionBridge::toQString(item.nimbyId), false);
        }
    }
    rebuildPlan();
}

void NimbySaveImportDialog::updateSummaryLabels() {
    if (!hasLoadedSave_) {
        lblSelectionFooter_->setText(QStringLiteral("尚未加载存档"));
        btnImport_->setEnabled(false);
        return;
    }

    const QString relText = parseResult_.saveRelease.empty()
                                ? QStringLiteral("未知版本")
                                : QtSessionBridge::toQString(parseResult_.saveRelease);
    const QString alignText =
        plan_.alignedToExisting
            ? QStringLiteral("已按 %1 座既有锚点站对齐").arg(plan_.alignmentAnchorCount)
            : QStringLiteral("新建工程全局比例尺定位");
    const double pxPerKm = plan_.effectivePixelsPerMeter * 1000.0;

    lblSummary_->setText(
        QStringLiteral(
            "版本：%1（%2） · 车站 %3（既有 %4 / 增量 %5） · 轨道 已建 %6 / 蓝图 %7 · 运行线 %8（可路由 %9 / 排班组 %10） · %11（比例约 %12 px/km）")
            .arg(relText,
                 parseResult_.verifiedRegistry ? QStringLiteral("注册表精确校验")
                                               : QStringLiteral("启发式兼容解析"))
            .arg(plan_.totalParsed)
            .arg(plan_.existingMatchedCount)
            .arg(plan_.incrementalNewCount)
            .arg(parseResult_.builtTrackNodeCount)
            .arg(parseResult_.plannedTrackNodeCount)
            .arg(parseResult_.timetables.lineTimetables.size())
            .arg(ttPlan_.routableLineCount)
            .arg(parseResult_.timetables.operatingGroups.size())
            .arg(alignText)
            .arg(pxPerKm, 0, 'f', 1));

    const QString levelSummary =
        (chkAutoInferLevel_ && chkAutoInferLevel_->isChecked())
            ? QStringLiteral("按股道-1自动定级(默认 Lv.%1)").arg(defaultStationLevel_)
            : QStringLiteral("统一 Lv.%1").arg(defaultStationLevel_);
    QString sectionSummary;
    if (chkImportTrackSections_ && !chkImportTrackSections_->isChecked()) {
        sectionSummary = QStringLiteral("不生成区间");
    } else if (plan_.plannedNewSectionEntityCount > 0) {
        QString sbText;
        if (plan_.plannedSignalBoxCount > 0 || plan_.plannedForbiddenTransitionPairCount > 0) {
            sbText = QStringLiteral(" · 信号场 %1（进路限制 %2 对）")
                         .arg(plan_.plannedSignalBoxCount)
                         .arg(plan_.plannedForbiddenTransitionPairCount);
        }
        sectionSummary = QStringLiteral("区间 %1 对/%2 条（单线 %3 / 双线 %4）%5")
                             .arg(plan_.plannedNewSectionPairCount)
                             .arg(plan_.plannedNewSectionEntityCount)
                             .arg(plan_.plannedSingleTrackPairs)
                             .arg(plan_.plannedDoubleTrackPairs)
                             .arg(sbText);
    } else {
        sectionSummary = QStringLiteral("区间无新增(已跳过既有 %1 对)")
                             .arg(plan_.skippedExistingSectionPairs);
    }

    QString ttSummary;
    if (!chkImportTimetables_ || !chkImportTimetables_->isChecked()) {
        ttSummary = QStringLiteral("时刻表未勾选");
    } else if (ttPlan_.selectedLineCount > 0) {
        ttSummary = QStringLiteral("运行线 %1 条 → 新建种别 %2 / 模板 %3 / 班次 %4")
                        .arg(ttPlan_.selectedLineCount)
                        .arg(ttPlan_.plannedNewTrainTypeCount)
                        .arg(ttPlan_.plannedTemplateTrainCount)
                        .arg(ttPlan_.plannedDispatchedTrainCount);
    } else {
        ttSummary = QStringLiteral("时刻表 0 条选中");
    }

    lblSelectionFooter_->setText(
        QStringLiteral("将导入 %1 站（%2） · %3 · %4")
            .arg(plan_.selectedImportCount)
            .arg(levelSummary, sectionSummary, ttSummary));

    const bool hasTtWork = chkImportTimetables_ && chkImportTimetables_->isChecked() &&
                           ttPlan_.selectedLineCount > 0 && ttPlan_.plannedTemplateTrainCount > 0;
    const bool hasWork = (plan_.selectedImportCount > 0) ||
                         (plan_.plannedSignalBoxCount > 0) ||
                         (plan_.plannedNewSectionEntityCount > 0) ||
                         hasTtWork;
    btnImport_->setText(QStringLiteral("确认导入 NimbyRails 存档"));
    btnImport_->setEnabled(hasWork);
}

bool NimbySaveImportDialog::acceptImportNow() {
    const auto opts = currentOptions();
    const auto ttOpts = currentTimetableOptions();
    const bool hasTtWork = ttOpts.importTimetables && ttPlan_.selectedLineCount > 0 &&
                           ttPlan_.plannedTemplateTrainCount > 0;
    if (!bridge_ || !hasLoadedSave_ ||
        (plan_.selectedImportCount == 0 && plan_.plannedSignalBoxCount == 0 &&
         plan_.plannedNewSectionEntityCount == 0 && !hasTtWork)) {
        return false;
    }
    ScopedWaitCursor waitCursor;

    auto cmd = import::NimbySaveStationImporter::buildImportCommand(
        bridge_->document(), bridge_->activeLayoutId(), plan_, opts);
    if (!cmd) {
        cmd = std::make_unique<app::MacroCommand>("导入NimbyRails存档");
    }

    int createdTypes = 0;
    int createdTemplates = 0;
    int createdDispatched = 0;
    if (hasTtWork) {
        import::NimbySaveTimetableImporter::appendImportCommands(
            bridge_->document(), ttPlan_, ttOpts, *cmd, &createdTypes, &createdTemplates,
            &createdDispatched);
    }
    if (cmd->size() == 0) {
        return false;
    }

    const std::size_t stCount = plan_.selectedImportCount;
    const std::size_t sbCount = opts.importTrackSections ? plan_.plannedSignalBoxCount : 0;
    const std::size_t secCount =
        opts.importTrackSections ? plan_.plannedNewSectionEntityCount : 0;

    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("导入NimbyRails存档失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return false;
    }

    importedStationCount_ = static_cast<int>(stCount);
    importedSignalBoxCount_ = static_cast<int>(sbCount);
    importedSectionCount_ = static_cast<int>(secCount);
    importedTrainTypeCount_ = createdTypes;
    importedTemplateTrainCount_ = createdTemplates;
    importedDispatchedTrainCount_ = createdDispatched;
    accept();
    return true;
}

}  // namespace railweave::gui
