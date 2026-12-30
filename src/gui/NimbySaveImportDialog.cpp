#include "gui/NimbySaveImportDialog.h"
#include "app/ImportCommitProbe.h"

#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/SupportExtension.h"
#include "import/NimbyZstdCodec.h"
#include "import/NimbyTopoDiaTagRules.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

namespace topodia::gui {

namespace {

class ScopedWaitCursor {
public:
    ScopedWaitCursor() { QApplication::setOverrideCursor(Qt::WaitCursor); }
    ~ScopedWaitCursor() { QApplication::restoreOverrideCursor(); }
    ScopedWaitCursor(const ScopedWaitCursor&) = delete;
    ScopedWaitCursor& operator=(const ScopedWaitCursor&) = delete;
};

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
    resize(1120, 760);
    buildUi();
    if (bridge_) {
        const auto invalidate = [this] {
            if (asyncMode_ && !committing_ && (busy_ || hasLoadedSave_))
                invalidatePreview(QStringLiteral("工程或布局已改变，请重新读取存档。"));
        };
        connect(bridge_, &QtSessionBridge::dataChanged, this, invalidate);
        connect(bridge_, &QtSessionBridge::documentReset, this, invalidate);
        connect(bridge_, &QtSessionBridge::projectReplaced, this, invalidate);
        connect(bridge_, &QtSessionBridge::activeLayoutChanged, this, invalidate);
        connect(bridge_, &QObject::destroyed, this, [this] {
            bridge_ = nullptr;
            reject();
        });
    }
    connect(&progressTimer_, &QTimer::timeout, this, [this] {
        const auto s = runner_.status();
        if (!s.stage.empty()) updateTaskProgress(QtSessionBridge::toQString(s.stage), s.completed, s.total);
    });
    goToStep(StepSource);
}

void NimbySaveImportDialog::setDropHighlight(bool active) {
    if (dropZoneFrame_) {
        if (active) {
            dropZoneFrame_->setStyleSheet(QStringLiteral(
                "QFrame { background: #F0F9FF; border: 2px dashed #0EA5E9; border-radius: 8px; }"));
        } else {
            dropZoneFrame_->setStyleSheet(QStringLiteral(
                "QFrame { background: #F8FAFC; border: 2px dashed #CBD5E1; border-radius: 8px; }"));
        }
    }
    if (lblSummary_) {
        if (active) {
            lblSummary_->setStyleSheet(QStringLiteral(
                "QLabel { background: #F0F9FF; border: 2px dashed #0EA5E9; border-radius: 6px; padding: 7px 9px; color: #0369A1; font-size: 12px; font-weight: 600; }"));
        } else {
            lblSummary_->setStyleSheet(QStringLiteral(
                "QLabel { background: #F8FAFC; border: 1px solid #E2E8F0; border-radius: 6px; padding: 7px 10px; color: #334155; font-size: 12px; }"));
        }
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
        stopTask();
        hasLoadedSave_ = false;
        showLoadError(
            localPath,
            QStringLiteral("不支持的文件格式：请拖入 .nimbyrails5 存档文件（当前文件：%1）。")
                .arg(QFileInfo(localPath).fileName()));
        goToStep(StepSource);
        return;
    }
    event->acceptProposedAction();
    loadSaveFileAsync(localPath);
}

void NimbySaveImportDialog::closeEvent(QCloseEvent* event) {
    if (committing_) {
        event->ignore();
        return;
    }
    if (busy_) {
        hasLoadedSave_ = false;
        stopTask();
    }
    if (hasCommittedImport_) {
        accept();
        if (event) event->accept();
        return;
    }
    QDialog::closeEvent(event);
}

void NimbySaveImportDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    // 顶部：四步进度导航条
    auto* headerFrame = new QFrame(this);
    headerFrame->setStyleSheet(QStringLiteral(
        "QFrame { background: #F8FAFC; border: 1px solid #E2E8F0; border-radius: 8px; }"));
    auto* headerRow = new QHBoxLayout(headerFrame);
    headerRow->setContentsMargins(12, 8, 12, 8);
    headerRow->setSpacing(6);

    static const char* kStepTitles[4] = {
        "1. 选择来源",
        "2. 选择内容",
        "3. 确认差异",
        "4. 展示结果",
    };
    for (int i = 0; i < 4; ++i) {
        auto* btn = new QPushButton(QString::fromUtf8(kStepTitles[i]), headerFrame);
        btn->setFlat(true);
        btn->setCursor(Qt::PointingHandCursor);
        stepNavButtons_[i] = btn;
        connect(btn, &QPushButton::clicked, this, [this, i]() {
            if (i == StepSource) {
                goToStep(StepSource);
            } else if (i == StepSelect && hasLoadedSave_) {
                goToStep(StepSelect);
            } else if (i == StepConfirm && hasLoadedSave_) {
                goToStep(StepConfirm);
            } else if (i == StepResult && (hasCommittedImport_ || !lastCommitError_.isEmpty())) {
                goToStep(StepResult);
            }
        });
        headerRow->addWidget(btn);
        if (i < 3) {
            auto* arrow = new QLabel(QStringLiteral("→"), headerFrame);
            arrow->setStyleSheet(QStringLiteral("color: #94A3B8; font-weight: 600; border: none; background: transparent;"));
            headerRow->addWidget(arrow);
        }
    }
    headerRow->addStretch(1);
    lblModeBadge_ = new QLabel(QStringLiteral("首次导入"), headerFrame);
    lblModeBadge_->setStyleSheet(QStringLiteral(
        "QLabel { background: #EFF6FF; color: #1D4ED8; border: 1px solid #BFDBFE; border-radius: 10px; padding: 2px 10px; font-size: 12px; font-weight: 600; }"));
    headerRow->addWidget(lblModeBadge_);
    root->addWidget(headerFrame);

    // 主体四步页面堆栈
    stepsStack_ = new QStackedWidget(this);
    stepsStack_->addWidget(buildStep1SourcePage());
    stepsStack_->addWidget(buildStep2SelectPage());
    stepsStack_->addWidget(buildStep3ConfirmPage());
    stepsStack_->addWidget(buildStep4ResultPage());
    root->addWidget(stepsStack_, 1);

    // 底部公共导航栏
    auto* footerLine = new QFrame(this);
    footerLine->setFrameShape(QFrame::HLine);
    footerLine->setStyleSheet(QStringLiteral("color: #E2E8F0;"));
    root->addWidget(footerLine);

    auto* footer = new QHBoxLayout();
    footer->setSpacing(8);
    lblSelectionFooter_ = new QLabel(QStringLiteral("请先选择或拖入 .nimbyrails5 存档文件"), this);
    lblSelectionFooter_->setWordWrap(true);
    lblSelectionFooter_->setStyleSheet(QStringLiteral("color: #475569; font-weight: 600;"));

    btnCancel_ = new QPushButton(QStringLiteral("取消"), this);
    btnPrevStep_ = new QPushButton(QStringLiteral("上一步"), this);
    btnNextStep_ = new QPushButton(QStringLiteral("下一步"), this);
    btnNextStep_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #0F172A; color: #FFFFFF; border-radius: 6px; padding: 6px 16px; font-weight: 600; }"
        "QPushButton:hover { background: #1E293B; }"
        "QPushButton:disabled { background: #CBD5E1; color: #64748B; }"));

    btnImport_ = new QPushButton(QStringLiteral("开始导入"), this);
    btnImport_->setDefault(true);
    btnImport_->setEnabled(false);
    btnImport_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #E60033; color: #FFFFFF; border-radius: 6px; padding: 6px 18px; font-weight: 600; }"
        "QPushButton:hover { background: #C8002C; }"
        "QPushButton:disabled { background: #CBD5E1; color: #64748B; }"));

    btnFinish_ = new QPushButton(QStringLiteral("完成"), this);
    btnFinish_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #059669; color: #FFFFFF; border-radius: 6px; padding: 6px 18px; font-weight: 600; }"
        "QPushButton:hover { background: #047857; }"));

    connect(btnCancel_, &QPushButton::clicked, this, [this] {
        if (busy_) cancelImportTask();
        else reject();
    });
    connect(btnPrevStep_, &QPushButton::clicked, this, &NimbySaveImportDialog::onPrevStepClicked);
    connect(btnNextStep_, &QPushButton::clicked, this, &NimbySaveImportDialog::onNextStepClicked);
    connect(btnImport_, &QPushButton::clicked, this, &NimbySaveImportDialog::onExecuteImportClicked);
    connect(btnFinish_, &QPushButton::clicked, this, &QDialog::accept);

    footer->addWidget(lblSelectionFooter_, 1);
    footer->addWidget(btnCancel_);
    footer->addWidget(btnPrevStep_);
    footer->addWidget(btnNextStep_);
    footer->addWidget(btnImport_);
    footer->addWidget(btnFinish_);
    root->addLayout(footer);

    updateDisabledReasonHints();
}

QWidget* NimbySaveImportDialog::buildStep1SourcePage() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(12);

    // 文件选择与拖放卡片
    dropZoneFrame_ = new QFrame(page);
    auto* dropLay = new QVBoxLayout(dropZoneFrame_);
    dropLay->setContentsMargins(18, 18, 18, 18);
    dropLay->setSpacing(10);

    auto* titleLbl = new QLabel(QStringLiteral("选择或拖入 NIMBY Rails 存档（.nimbyrails5）"), dropZoneFrame_);
    titleLbl->setStyleSheet(QStringLiteral("font-size: 15px; font-weight: 700; color: #0F172A; border: none; background: transparent;"));
    dropLay->addWidget(titleLbl);

    lblDropZoneHint_ = new QLabel(
        QStringLiteral("可将 .nimbyrails5 存档直接拖入窗口任意位置，或点击右侧按钮浏览选择。导入与同步全程对原存档只读，不会修改原文件。"),
        dropZoneFrame_);
    lblDropZoneHint_->setWordWrap(true);
    lblDropZoneHint_->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px; border: none; background: transparent;"));
    dropLay->addWidget(lblDropZoneHint_);

    auto* fileRow = new QHBoxLayout();
    fileRow->setSpacing(8);
    auto* pathLbl = new QLabel(QStringLiteral("存档路径:"), dropZoneFrame_);
    pathLbl->setStyleSheet(QStringLiteral("border: none; background: transparent; color: #334155; font-weight: 600;"));
    editPath_ = new QLineEdit(dropZoneFrame_);
    editPath_->setReadOnly(true);
    editPath_->setAcceptDrops(false);
    editPath_->setPlaceholderText(QStringLiteral("尚未选择文件，可拖入 .nimbyrails5 存档或点击右侧按钮..."));
    auto* btnBrowse = new QPushButton(QStringLiteral("选择 .nimbyrails5 存档..."), dropZoneFrame_);
    btnBrowse->setStyleSheet(QStringLiteral(
        "QPushButton { background: #0F172A; color: #FFFFFF; border-radius: 6px; padding: 6px 14px; font-weight: 600; }"
        "QPushButton:hover { background: #1E293B; }"));
    connect(btnBrowse, &QPushButton::clicked, this, &NimbySaveImportDialog::onBrowseSaveClicked);
    fileRow->addWidget(pathLbl);
    fileRow->addWidget(editPath_, 1);
    fileRow->addWidget(btnBrowse);
    dropLay->addLayout(fileRow);

    // 读取进度行
    auto* progRow = new QHBoxLayout();
    progRow->setSpacing(10);
    loadProgressBar_ = new QProgressBar(dropZoneFrame_);
    loadProgressBar_->setRange(0, 100);
    loadProgressBar_->setValue(0);
    loadProgressBar_->setTextVisible(true);
    loadProgressBar_->setFixedHeight(18);
    lblLoadStatus_ = new QLabel(QStringLiteral("等待选择存档"), dropZoneFrame_);
    lblLoadStatus_->setStyleSheet(QStringLiteral("color: #64748B; font-size: 12px; border: none; background: transparent;"));
    progRow->addWidget(loadProgressBar_, 1);
    progRow->addWidget(lblLoadStatus_);
    dropLay->addLayout(progRow);

    lay->addWidget(dropZoneFrame_);

    // 读取失败提示区（保留路径、显示具体错误原因、提供重选入口）
    loadErrorFrame_ = new QFrame(page);
    loadErrorFrame_->setStyleSheet(QStringLiteral(
        "QFrame { background: #FEF2F2; border: 1px solid #FCA5A5; border-radius: 8px; }"));
    auto* errLay = new QHBoxLayout(loadErrorFrame_);
    errLay->setContentsMargins(14, 12, 14, 12);
    errLay->setSpacing(12);
    lblLoadError_ = new QLabel(loadErrorFrame_);
    lblLoadError_->setWordWrap(true);
    lblLoadError_->setStyleSheet(QStringLiteral("color: #B91C1C; font-size: 12px; font-weight: 600; border: none; background: transparent;"));
    btnRetryBrowse_ = new QPushButton(QStringLiteral("重新选择存档..."), loadErrorFrame_);
    connect(btnRetryBrowse_, &QPushButton::clicked, this, &NimbySaveImportDialog::onBrowseSaveClicked);
    errLay->addWidget(lblLoadError_, 1);
    errLay->addWidget(btnRetryBrowse_);
    loadErrorFrame_->setVisible(false);
    lay->addWidget(loadErrorFrame_);

    // 加载成功后的来源摘要卡
    sourceSummaryCard_ = new QFrame(page);
    sourceSummaryCard_->setStyleSheet(QStringLiteral(
        "QFrame { background: #FFFFFF; border: 1px solid #CBD5E1; border-radius: 8px; }"));
    auto* sumLay = new QVBoxLayout(sourceSummaryCard_);
    sumLay->setContentsMargins(16, 14, 16, 14);
    sumLay->setSpacing(8);
    auto* sumTitle = new QLabel(QStringLiteral("已读取存档概览"), sourceSummaryCard_);
    sumTitle->setStyleSheet(QStringLiteral("font-size: 14px; font-weight: 700; color: #0F172A; border: none; background: transparent;"));
    lblSourceSummary_ = new QLabel(sourceSummaryCard_);
    lblSourceSummary_->setWordWrap(true);
    lblSourceSummary_->setStyleSheet(QStringLiteral("color: #334155; font-size: 12px; line-height: 1.5; border: none; background: transparent;"));
    lblSourceActionHint_ = new QLabel(sourceSummaryCard_);
    lblSourceActionHint_->setWordWrap(true);
    lblSourceActionHint_->setStyleSheet(QStringLiteral(
        "QLabel { background: #F0FDF4; color: #166534; border: 1px solid #BBF7D0; border-radius: 6px; padding: 8px 10px; font-size: 12px; }"));
    sumLay->addWidget(sumTitle);
    sumLay->addWidget(lblSourceSummary_);
    sumLay->addWidget(lblSourceActionHint_);
    sourceSummaryCard_->setVisible(false);
    lay->addWidget(sourceSummaryCard_);

    lay->addStretch(1);
    setDropHighlight(false);
    return page;
}

QWidget* NimbySaveImportDialog::buildStep2SelectPage() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(8);

    // 顶部概览条（子类可追加差异同步模式专属开关）
    selectTopBarLayout_ = new QHBoxLayout();
    selectTopBarLayout_->setSpacing(8);
    lblSummary_ = new QLabel(
        QStringLiteral("可将 .nimbyrails5 存档直接拖入此窗口，或返回步骤 1 重新选择存档。"),
        page);
    lblSummary_->setWordWrap(true);
    selectTopBarLayout_->addWidget(lblSummary_, 1);
    lay->addLayout(selectTopBarLayout_);

    // 2 个主选项卡：车站与轨道 / 列车与时刻表（保持 tabWidget()->count() == 2）
    tabs_ = new QTabWidget(page);
    lay->addWidget(tabs_, 1);

    // --- Tab 1：车站与轨道 ---
    auto* tabNet = new QWidget(tabs_);
    netTabLayout_ = new QVBoxLayout(tabNet);
    auto* netLayout = netTabLayout_;
    netLayout->setContentsMargins(8, 8, 8, 8);
    netLayout->setSpacing(8);

    // 范围摘要与核心主开关
    auto* netScopeFrame = new QFrame(tabNet);
    netScopeFrame->setStyleSheet(QStringLiteral(
        "QFrame { background: #FFFFFF; border: 1px solid #E2E8F0; border-radius: 6px; }"));
    auto* netScopeLay = new QVBoxLayout(netScopeFrame);
    netScopeLay->setContentsMargins(10, 8, 10, 8);
    netScopeLay->setSpacing(6);

    auto* netMainRow = new QHBoxLayout();
    netMainRow->setSpacing(12);
    lblNetScopeSummary_ = new QLabel(QStringLiteral("待导入范围：等待加载存档"), netScopeFrame);
    lblNetScopeSummary_->setStyleSheet(QStringLiteral("color: #0F172A; font-weight: 600; font-size: 12px; border: none; background: transparent;"));
    chkImportTrackSections_ = new QCheckBox(
        QStringLiteral("由物理轨道图自动生成站间区间（方案 A）"), netScopeFrame);
    chkImportTrackSections_->setChecked(true);
    chkImportTrackSections_->setToolTip(
        QStringLiteral("解析全部轨道与道岔连接，按最近站归属划分识别单线/双线（多股道自动归并为标准复线）并增量补全区间"));
    btnNetAdvancedToggle_ = new QPushButton(QStringLiteral("▸ 高级设置"), netScopeFrame);
    btnNetAdvancedToggle_->setCheckable(true);
    btnNetAdvancedToggle_->setChecked(false);
    btnNetAdvancedToggle_->setFlat(true);
    btnNetAdvancedToggle_->setCursor(Qt::PointingHandCursor);
    btnNetAdvancedToggle_->setStyleSheet(QStringLiteral(
        "QPushButton { color: #2563EB; font-weight: 600; padding: 2px 6px; border: none; }"
        "QPushButton:hover { color: #1D4ED8; }"));

    netMainRow->addWidget(lblNetScopeSummary_, 1);
    if (isSupportEditionEnabled()) {
        lblNetScopeSummary_->setWordWrap(true);
        btnCustomTagRules_ = new QPushButton(QStringLiteral("自定义标签映射…"), netScopeFrame);
        netMainRow->addWidget(btnCustomTagRules_);
        connect(btnCustomTagRules_, &QPushButton::clicked, this, [this] {
            auto* extension = activeSupportExtension();
            if (extension && extension->openCustomTagMappingDialog(this, parseResult_.tags)) {
                rebuildPlan();
                if (!busy_ && hasLoadedSave_ && currentStepIndex() != StepConfirm) refreshConfirmDiffPage();
            }
        });
    }
    netMainRow->addWidget(chkImportTrackSections_);
    netMainRow->addWidget(btnNetAdvancedToggle_);
    netScopeLay->addLayout(netMainRow);

    lblTrackDisabledHint_ = new QLabel(
        QStringLiteral("前置说明：未勾选“由物理轨道图自动生成站间区间（方案 A）”，高级设置中的蓝图轨道、路径点、野外分叉信号场与多复复线分网选项已禁用。"),
        netScopeFrame);
    lblTrackDisabledHint_->setWordWrap(true);
    lblTrackDisabledHint_->setStyleSheet(QStringLiteral(
        "QLabel { background: #FFFBEB; color: #92400E; border: 1px solid #FDE68A; border-radius: 4px; padding: 4px 8px; font-size: 11px; }"));
    lblTrackDisabledHint_->setVisible(false);
    netScopeLay->addWidget(lblTrackDisabledHint_);

    // 可展开/收起的「高级设置」面板（默认收起）
    netAdvancedPanel_ = new QWidget(netScopeFrame);
    auto* optsGrid = new QGridLayout(netAdvancedPanel_);
    optsGrid->setContentsMargins(0, 6, 0, 2);
    optsGrid->setHorizontalSpacing(14);
    optsGrid->setVerticalSpacing(6);

    spnScaleMultiplier_ = new QDoubleSpinBox(netAdvancedPanel_);
    spnScaleMultiplier_->setRange(0.10, 10.00);
    spnScaleMultiplier_->setSingleStep(0.10);
    spnScaleMultiplier_->setDecimals(2);
    spnScaleMultiplier_->setValue(1.00);
    spnScaleMultiplier_->setSuffix(QStringLiteral(" x"));
    spnScaleMultiplier_->setToolTip(
        QStringLiteral("保持纵横同比例的整体放大倍率；增大可让整张线网更舒展"));

    spnTargetSpacing_ = new QDoubleSpinBox(netAdvancedPanel_);
    spnTargetSpacing_->setRange(40.0, 600.0);
    spnTargetSpacing_->setSingleStep(20.0);
    spnTargetSpacing_->setDecimals(0);
    spnTargetSpacing_->setValue(120.0);
    spnTargetSpacing_->setSuffix(QStringLiteral(" px"));
    spnTargetSpacing_->setToolTip(
        QStringLiteral("新建空白工程或单锚点导入时，典型相邻站距自动缩放的目标画布距离"));

    chkAutoLayoutLabels_ = new QCheckBox(
        QStringLiteral("导入后自动执行站名防重叠排版"), netAdvancedPanel_);
    chkAutoLayoutLabels_->setChecked(true);

    chkAutoSplitAlias_ = new QCheckBox(
        QStringLiteral("自动拆分主站名与副站名 (XXX/XXX 与 XXX - XXX)"), netAdvancedPanel_);
    chkAutoSplitAlias_->setChecked(true);

    chkAutoAlignExisting_ = new QCheckBox(
        QStringLiteral("自动对齐既有线路图并启用增量去重"), netAdvancedPanel_);
    chkAutoAlignExisting_->setChecked(true);

    chkSkipUnnamed_ = new QCheckBox(
        QStringLiteral("默认跳过未命名占位站"), netAdvancedPanel_);
    chkSkipUnnamed_->setChecked(true);

    chkAutoInferLevel_ = new QCheckBox(
        QStringLiteral("按站台轨数自动推算车站等级 (股道数-1)"), netAdvancedPanel_);
    chkAutoInferLevel_->setChecked(true);
    chkAutoInferLevel_->setToolTip(
        QStringLiteral("依据 NIMBY 车站站台节点数/2 计算股道数，并按 股道数 - 1 自动设置导入车站等级 (0–10)"));

    chkIncludePlannedTracks_ = new QCheckBox(
        QStringLiteral("包含蓝图规划轨道"), netAdvancedPanel_);
    chkIncludePlannedTracks_->setChecked(true);
    chkIncludePlannedTracks_->setToolTip(
        QStringLiteral("勾选后将游戏内尚未施工的蓝图规划轨道（state=1）也纳入连线生成"));

    chkImportTrackWaypoints_ = new QCheckBox(
        QStringLiteral("保留轨道线形路径点（平滑折线）"), netAdvancedPanel_);
    chkImportTrackWaypoints_->setChecked(true);
    chkImportTrackWaypoints_->setToolTip(
        QStringLiteral("沿存档物理轨道中轴线自动抽稀生成 Section 路径点，以平滑折线还原真实线形走势"));

    chkAutoCreateSignalBoxes_ = new QCheckBox(
        QStringLiteral("自动识别野外分叉信号场并写入通行限制"), netAdvancedPanel_);
    chkAutoCreateSignalBoxes_->setChecked(true);
    chkAutoCreateSignalBoxes_->setToolTip(
        QStringLiteral("依双端口道岔朝向识别 3 站及以上的野外分叉口，创建独立信号场（单站命名）并自动填充非顺向禁止进路"));

    chkSplitMultiTrack_ = new QCheckBox(
        QStringLiteral("识别多复复线并分网导入"), netAdvancedPanel_);
    chkSplitMultiTrack_->setChecked(true);
    chkSplitMultiTrack_->setToolTip(
        QStringLiteral("将同走廊多组平行复线（如复复线快慢线）自动拆分至独立平行线网导入"));

    optsGrid->addWidget(new QLabel(QStringLiteral("整体放大倍率:"), netAdvancedPanel_), 0, 0);
    optsGrid->addWidget(spnScaleMultiplier_, 0, 1);
    optsGrid->addWidget(new QLabel(QStringLiteral("典型相邻站距:"), netAdvancedPanel_), 0, 2);
    optsGrid->addWidget(spnTargetSpacing_, 0, 3);
    optsGrid->addWidget(chkAutoLayoutLabels_, 0, 4, 1, 2);
    optsGrid->addWidget(chkAutoSplitAlias_, 1, 0, 1, 2);
    optsGrid->addWidget(chkAutoAlignExisting_, 1, 2, 1, 2);
    optsGrid->addWidget(chkSkipUnnamed_, 1, 4, 1, 2);
    optsGrid->addWidget(chkAutoInferLevel_, 2, 0, 1, 2);
    optsGrid->addWidget(chkIncludePlannedTracks_, 2, 2, 1, 2);
    optsGrid->addWidget(chkImportTrackWaypoints_, 2, 4, 1, 2);
    optsGrid->addWidget(chkAutoCreateSignalBoxes_, 3, 0, 1, 4);
    optsGrid->addWidget(chkSplitMultiTrack_, 3, 4, 1, 2);
    chkImportStationYards_ = new QCheckBox(QStringLiteral("导入站内股道与咽喉"), netAdvancedPanel_);
    chkImportStationYards_->setChecked(true);
    chkImportStationYards_->setObjectName(QStringLiteral("importStationYards"));
    chkApplyTopoDiaTags_ = new QCheckBox(QStringLiteral("应用 topodia 标签规则"), netAdvancedPanel_);
    chkApplyTopoDiaTags_->setChecked(true);
    chkApplyTopoDiaTags_->setObjectName(QStringLiteral("applyTopoDiaTags"));
    QStringList ruleTips;
    for (const auto& rule : import::builtInTopoDiaTagRuleDocs())
        ruleTips << QString::fromStdString(rule.tagPath + "  " + rule.effect + " " + rule.status);
    chkApplyTopoDiaTags_->setToolTip(ruleTips.join(QLatin1Char('\n')));
    optsGrid->addWidget(chkImportStationYards_, 4, 0, 1, 2);
    optsGrid->addWidget(chkApplyTopoDiaTags_, 4, 2, 1, 4);
    optsGrid->setColumnStretch(6, 1);
    netAdvancedPanel_->setVisible(false);
    netScopeLay->addWidget(netAdvancedPanel_);
    netLayout->addWidget(netScopeFrame);

    connect(btnNetAdvancedToggle_, &QPushButton::toggled, this, [this](bool expanded) {
        netAdvancedPanel_->setVisible(expanded);
        btnNetAdvancedToggle_->setText(
            expanded ? QStringLiteral("▾ 收起高级设置") : QStringLiteral("▸ 高级设置"));
    });
    connect(spnScaleMultiplier_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(spnTargetSpacing_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkAutoLayoutLabels_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkAutoSplitAlias_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkAutoAlignExisting_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkSkipUnnamed_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkAutoInferLevel_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkImportTrackSections_, &QCheckBox::toggled, this, [this](bool enabled) {
        chkImportStationYards_->setEnabled(enabled);
        chkIncludePlannedTracks_->setEnabled(enabled);
        chkImportTrackWaypoints_->setEnabled(enabled);
        chkAutoCreateSignalBoxes_->setEnabled(enabled);
        chkSplitMultiTrack_->setEnabled(enabled);
        updateDisabledReasonHints();
        onTrackOptionsChanged();
    });
    connect(chkImportStationYards_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onTrackOptionsChanged);
    connect(chkApplyTopoDiaTags_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkIncludePlannedTracks_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onTrackOptionsChanged);
    connect(chkImportTrackWaypoints_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onTrackOptionsChanged);
    connect(chkAutoCreateSignalBoxes_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onTrackOptionsChanged);
    connect(chkSplitMultiTrack_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onTrackOptionsChanged);

    // 筛选、按标签筛选与批量勾选栏
    auto* filterRow = new QHBoxLayout();
    filterRow->setSpacing(6);
    editSearch_ = new QLineEdit(tabNet);
    editSearch_->setPlaceholderText(QStringLiteral("按站名 / 副站名 / 原始站名 / NIMBY ID 筛选..."));
    btnStationTagFilter_ = new QPushButton(QStringLiteral("按标签筛选（全部）"), tabNet);
    stationTagMenu_ = new QMenu(btnStationTagFilter_);
    btnStationTagFilter_->setMenu(stationTagMenu_);
    btnStationTagFilter_->setEnabled(false);

    lblStationFilterMatch_ = new QLabel(QStringLiteral("筛选命中 0 / 0 站"), tabNet);
    lblStationFilterMatch_->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));

    chkOnlyIncremental_ = new QCheckBox(QStringLiteral("仅显示增量新增"), tabNet);
    btnSelectVisible_ = new QPushButton(QStringLiteral("全选可见新增"), tabNet);
    btnUnselectVisible_ = new QPushButton(QStringLiteral("取消全选"), tabNet);
    btnUnselectDepots_ = new QPushButton(QStringLiteral("取消勾选基地/车库"), tabNet);
    filterRow->addWidget(editSearch_, 1);
    filterRow->addWidget(btnStationTagFilter_);
    filterRow->addWidget(lblStationFilterMatch_);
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

    // 7 列车站预览表（保持列数与列 4 表头 100% 兼容）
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
    for (int c = 0; c < 6; ++c) hdr->setSectionResizeMode(c, QHeaderView::Interactive);
    hdr->setSectionResizeMode(6, QHeaderView::Stretch);
    table_->setColumnWidth(0, 46);
    table_->setColumnWidth(1, 128);
    table_->setColumnWidth(2, 165);
    table_->setColumnWidth(3, 165);
    table_->setColumnWidth(4, 102);
    table_->setColumnWidth(5, 136);
    connect(table_, &QTableWidget::itemChanged, this, &NimbySaveImportDialog::onTableItemChanged);
    netLayout->addWidget(table_, 1);

    tabs_->addTab(tabNet, QStringLiteral("车站与轨道"));

    // --- Tab 2：列车与时刻表 ---
    auto* tabTt = new QWidget(tabs_);
    auto* ttLayout = new QVBoxLayout(tabTt);
    ttLayout->setContentsMargins(8, 8, 8, 8);
    ttLayout->setSpacing(8);

    auto* ttScopeFrame = new QFrame(tabTt);
    ttScopeFrame->setStyleSheet(QStringLiteral(
        "QFrame { background: #FFFFFF; border: 1px solid #E2E8F0; border-radius: 6px; }"));
    auto* ttScopeLay = new QVBoxLayout(ttScopeFrame);
    ttScopeLay->setContentsMargins(10, 8, 10, 8);
    ttScopeLay->setSpacing(6);

    auto* ttMainRow = new QHBoxLayout();
    ttMainRow->setSpacing(10);
    lblTtScopeSummary_ = new QLabel(QStringLiteral("运行线与班次范围：等待加载存档"), ttScopeFrame);
    lblTtScopeSummary_->setStyleSheet(QStringLiteral("color: #0F172A; font-weight: 600; font-size: 12px; border: none; background: transparent;"));
    btnTtAdvancedToggle_ = new QPushButton(QStringLiteral("▸ 高级设置"), ttScopeFrame);
    btnTtAdvancedToggle_->setCheckable(true);
    btnTtAdvancedToggle_->setChecked(false);
    btnTtAdvancedToggle_->setFlat(true);
    btnTtAdvancedToggle_->setCursor(Qt::PointingHandCursor);
    btnTtAdvancedToggle_->setStyleSheet(QStringLiteral(
        "QPushButton { color: #2563EB; font-weight: 600; padding: 2px 6px; border: none; }"
        "QPushButton:hover { color: #1D4ED8; }"));
    ttMainRow->addWidget(lblTtScopeSummary_, 1);
    ttMainRow->addWidget(btnTtAdvancedToggle_);
    ttScopeLay->addLayout(ttMainRow);

    auto* ttCoreRow = new QHBoxLayout();
    ttCoreRow->setSpacing(12);
    chkImportTimetables_ = new QCheckBox(QStringLiteral("导入列车种别与时刻表"), ttScopeFrame);
    chkImportTimetables_->setChecked(true);
    const bool createTemplates = isSupportEditionEnabled();
    chkImportTimetables_->setToolTip(createTemplates
        ? QStringLiteral("将 NIMBY 运行线映射为软件的“列车种别 + 列车运行模板/班次”，不自动创建逻辑线路")
        : QStringLiteral("将 NIMBY 运行线导入为列车种别与独立完整车次，不自动创建逻辑线路"));

    chkExpandDispatches_ = new QCheckBox(
        createTemplates ? QStringLiteral("按排班指令展开全天班次（基底模板 + 派生车次）")
                        : QStringLiteral("按排班指令展开全天班次（独立完整车次）"), ttScopeFrame);
    chkExpandDispatches_->setChecked(true);

    cmbOperatingDay_ = new QComboBox(ttScopeFrame);
    cmbOperatingDay_->addItem(QStringLiteral("周一"), 0);
    cmbOperatingDay_->addItem(QStringLiteral("周二"), 1);
    cmbOperatingDay_->addItem(QStringLiteral("周三"), 2);
    cmbOperatingDay_->addItem(QStringLiteral("周四"), 3);
    cmbOperatingDay_->addItem(QStringLiteral("周五"), 4);
    cmbOperatingDay_->addItem(QStringLiteral("周六"), 5);
    cmbOperatingDay_->addItem(QStringLiteral("周日"), 6);
    cmbOperatingDay_->addItem(QStringLiteral("全部运行日(去重)"), -1);

    ttCoreRow->addWidget(chkImportTimetables_);
    ttCoreRow->addWidget(chkExpandDispatches_);
    ttCoreRow->addWidget(new QLabel(QStringLiteral("展开星期规则:"), ttScopeFrame));
    ttCoreRow->addWidget(cmbOperatingDay_);
    ttCoreRow->addStretch(1);
    ttScopeLay->addLayout(ttCoreRow);

    lblTtDisabledHint_ = new QLabel(ttScopeFrame);
    lblTtDisabledHint_->setWordWrap(true);
    lblTtDisabledHint_->setStyleSheet(QStringLiteral(
        "QLabel { background: #FFFBEB; color: #92400E; border: 1px solid #FDE68A; border-radius: 4px; padding: 4px 8px; font-size: 11px; }"));
    lblTtDisabledHint_->setVisible(false);
    ttScopeLay->addWidget(lblTtDisabledHint_);

    // 时刻表高级设置折叠区（默认收起）
    ttAdvancedPanel_ = new QWidget(ttScopeFrame);
    auto* ttAdvRow = new QHBoxLayout(ttAdvancedPanel_);
    ttAdvRow->setContentsMargins(0, 4, 0, 2);
    ttAdvRow->setSpacing(14);
    chkSplitRoundTrips_ = new QCheckBox(
        QStringLiteral("按拓扑折返点自动拆分为单程"), ttAdvancedPanel_);
    chkSplitRoundTrips_->setChecked(true);
    chkSplitRoundTrips_->setToolTip(
        QStringLiteral("不依赖线名习惯，纯依据停站折返拓扑将往返线自动拆分为去程与回程列车；纯环线保持整圈"));
    chkAllowDirFallback_ = new QCheckBox(
        QStringLiteral("严格单向不可达时允许忽略方向回退"), ttAdvancedPanel_);
    chkAllowDirFallback_->setChecked(true);
    ttAdvRow->addWidget(chkSplitRoundTrips_);
    ttAdvRow->addWidget(chkAllowDirFallback_);
    ttAdvRow->addStretch(1);
    ttAdvancedPanel_->setVisible(false);
    ttScopeLay->addWidget(ttAdvancedPanel_);
    ttLayout->addWidget(ttScopeFrame);

    connect(btnTtAdvancedToggle_, &QPushButton::toggled, this, [this](bool expanded) {
        ttAdvancedPanel_->setVisible(expanded);
        btnTtAdvancedToggle_->setText(
            expanded ? QStringLiteral("▾ 收起高级设置") : QStringLiteral("▸ 高级设置"));
    });
    connect(chkImportTimetables_, &QCheckBox::toggled, this, [this](bool enabled) {
        chkSplitRoundTrips_->setEnabled(enabled);
        chkExpandDispatches_->setEnabled(enabled);
        cmbOperatingDay_->setEnabled(enabled && chkExpandDispatches_->isChecked());
        chkAllowDirFallback_->setEnabled(enabled);
        updateDisabledReasonHints();
        if (!asyncMode_ && !isSyncDiffMode() && enabled && hasLoadedSave_ && !hasEffectiveNetwork_) {
            refreshEffectiveNetworkAndTimetables();
        } else {
            onTimetableOptionsChanged();
        }
    });
    connect(chkSplitRoundTrips_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onTimetableOptionsChanged);
    connect(chkExpandDispatches_, &QCheckBox::toggled, this, [this](bool enabled) {
        cmbOperatingDay_->setEnabled(enabled && chkImportTimetables_->isChecked());
        updateDisabledReasonHints();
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
        createTemplates ? QStringLiteral("模板 / 班次") : QStringLiteral("独立完整车次"),
        QStringLiteral("路网重映射状态"),
    });
    ttTable_->verticalHeader()->setVisible(false);
    ttTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    ttTable_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    ttTable_->setAlternatingRowColors(true);
    auto* ttHdr = ttTable_->horizontalHeader();
    for (int c = 0; c < 7; ++c) ttHdr->setSectionResizeMode(c, QHeaderView::Interactive);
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

    auto* splitter = new QSplitter(Qt::Vertical, tabTt);
    splitter->addWidget(ttTable_);
    numberingPanel_ = new QGroupBox(QStringLiteral("拆分行程与车次号段分配"), splitter);
    numberingPanelLayout_ = new QVBoxLayout(numberingPanel_);
    auto* numLay = numberingPanelLayout_;
    auto* actions = new QHBoxLayout;
    auto addAction = [&](const QString& title, bool create, bool swap) {
        auto* button = new QPushButton(title, numberingPanel_);
        actions->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, create, swap]() {
            editNumbering(create, swap);
        });
    };
    addAction(QStringLiteral("批量设置分号..."), false, false);
    addAction(QStringLiteral("就地新建号段..."), true, false);
    addAction(QStringLiteral("互换奇偶"), false, true);
    numberingSummary_ = new QLabel(numberingPanel_);
    actions->addWidget(numberingSummary_, 1);
    numLay->addLayout(actions);

    ttNumberingTable_ = new QTableWidget(0, 9, numberingPanel_);
    ttNumberingTable_->setHorizontalHeaderLabels({
        QStringLiteral("启用"), QStringLiteral("来源线路"), QStringLiteral("拆分行程与方向"),
        QStringLiteral("目标种别"), createTemplates ? QStringLiteral("正式班次") : QStringLiteral("独立车次"),
        QStringLiteral("分号方式与号段"),
        QStringLiteral("奇偶 / 归组"), QStringLiteral("剩余容量"), QStringLiteral("编号预览")});
    ttNumberingTable_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    ttNumberingTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    ttNumberingTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ttNumberingTable_->setAlternatingRowColors(true);
    ttNumberingTable_->verticalHeader()->hide();
    const int widths[] = {48, 150, 190, 120, 90, 155, 104, 100, 260};
    for (int i = 0; i < 9; ++i) ttNumberingTable_->setColumnWidth(i, widths[i]);
    numLay->addWidget(ttNumberingTable_);

    connect(ttNumberingTable_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        ttNumberingTable_->selectRow(row);
        editNumbering(false, false);
    });
    connect(ttNumberingTable_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* cell) {
        if (!cell || cell->column() != 0) return;
        const auto key = QtSessionBridge::fromQString(cell->data(Qt::UserRole).toString());
        numberingConfig_.ruleByLegKey[key].excludeFromImport = cell->checkState() != Qt::Checked;
        if (asyncMode_) return startTask(TaskKind::Numbering, loadedSavePath_);
        refreshNumbering();
        updateSummaryLabels();
    });
    splitter->addWidget(numberingPanel_);
    splitter->setSizes({240, 220});
    ttLayout->addWidget(splitter, 1);
    tabs_->addTab(tabTt, QStringLiteral("列车与时刻表"));

    return page;
}

QWidget* NimbySaveImportDialog::buildStep3ConfirmPage() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(10);

    // 顶部四类数量汇总卡
    auto* cardRow = new QHBoxLayout();
    cardRow->setSpacing(10);
    auto makeCard = [&](const QString& title, const QString& bg, const QString& border,
                        const QString& fg, QLabel*& valueOut) {
        auto* frame = new QFrame(page);
        frame->setStyleSheet(QStringLiteral(
            "QFrame { background: %1; border: 1px solid %2; border-radius: 8px; }")
                                 .arg(bg, border));
        auto* cl = new QVBoxLayout(frame);
        cl->setContentsMargins(12, 8, 12, 8);
        cl->setSpacing(2);
        auto* t = new QLabel(title, frame);
        t->setStyleSheet(QStringLiteral("color: %1; font-size: 11px; font-weight: 600; border: none; background: transparent;").arg(fg));
        valueOut = new QLabel(QStringLiteral("0"), frame);
        valueOut->setStyleSheet(QStringLiteral("color: %1; font-size: 20px; font-weight: 700; border: none; background: transparent;").arg(fg));
        cl->addWidget(t);
        cl->addWidget(valueOut);
        cardRow->addWidget(frame, 1);
    };
    makeCard(QStringLiteral("新增对象"), QStringLiteral("#F0FDF4"), QStringLiteral("#BBF7D0"),
             QStringLiteral("#15803D"), lblConfirmAddedCount_);
    makeCard(QStringLiteral("变更对象"), QStringLiteral("#FFFBEB"), QStringLiteral("#FDE68A"),
             QStringLiteral("#B45309"), lblConfirmModifiedCount_);
    makeCard(QStringLiteral("跳过对象"), QStringLiteral("#F8FAFC"), QStringLiteral("#CBD5E1"),
             QStringLiteral("#475569"), lblConfirmSkippedCount_);
    makeCard(QStringLiteral("需要确认"), QStringLiteral("#FEF2F2"), QStringLiteral("#FECACA"),
             QStringLiteral("#B91C1C"), lblConfirmAttentionCount_);
    lay->addLayout(cardRow);

    // 无差异空状态提示
    confirmEmptyFrame_ = new QFrame(page);
    confirmEmptyFrame_->setStyleSheet(QStringLiteral(
        "QFrame { background: #F8FAFC; border: 1px solid #CBD5E1; border-radius: 6px; }"));
    auto* emptyLay = new QHBoxLayout(confirmEmptyFrame_);
    emptyLay->setContentsMargins(12, 10, 12, 10);
    lblConfirmEmptyHint_ = new QLabel(
        QStringLiteral("当前没有待执行的差异或变更。可点击“上一步”调整勾选范围，或点击“取消”退出。"),
        confirmEmptyFrame_);
    lblConfirmEmptyHint_->setWordWrap(true);
    lblConfirmEmptyHint_->setStyleSheet(QStringLiteral("color: #475569; font-weight: 600; border: none; background: transparent;"));
    emptyLay->addWidget(lblConfirmEmptyHint_, 1);
    confirmEmptyFrame_->setVisible(false);
    lay->addWidget(confirmEmptyFrame_);

    // 阻断校验提示横幅（存在未解决多义/缺号/撞号时显示）
    confirmBlockerFrame_ = new QFrame(page);
    confirmBlockerFrame_->setStyleSheet(QStringLiteral(
        "QFrame { background: #FEF2F2; border: 1px solid #F87171; border-radius: 6px; }"));
    auto* blkLay = new QHBoxLayout(confirmBlockerFrame_);
    blkLay->setContentsMargins(12, 10, 12, 10);
    blkLay->setSpacing(10);
    lblConfirmBlockerText_ = new QLabel(confirmBlockerFrame_);
    lblConfirmBlockerText_->setWordWrap(true);
    lblConfirmBlockerText_->setStyleSheet(QStringLiteral("color: #B91C1C; font-weight: 600; font-size: 12px; border: none; background: transparent;"));
    btnConfirmJumpFix_ = new QPushButton(QStringLiteral("返回修正分号/多义"), confirmBlockerFrame_);
    connect(btnConfirmJumpFix_, &QPushButton::clicked, this, [this]() {
        goToStep(StepSelect);
        if (tabs_) tabs_->setCurrentIndex(1);
    });
    blkLay->addWidget(lblConfirmBlockerText_, 1);
    blkLay->addWidget(btnConfirmJumpFix_);
    confirmBlockerFrame_->setVisible(false);
    lay->addWidget(confirmBlockerFrame_);

    // 可展开的差异详情树
    diffConfirmTree_ = new QTreeWidget(page);
    diffConfirmTree_->setObjectName(QStringLiteral("confirmDiffTree"));
    diffConfirmTree_->setColumnCount(3);
    diffConfirmTree_->setHeaderLabels({
        QStringLiteral("对象 / 分类"),
        QStringLiteral("变更前后与详情"),
        QStringLiteral("受影响对象 / 说明"),
    });
    diffConfirmTree_->setAlternatingRowColors(true);
    diffConfirmTree_->setUniformRowHeights(false);
    diffConfirmTree_->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    diffConfirmTree_->header()->setSectionResizeMode(1, QHeaderView::Interactive);
    diffConfirmTree_->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    diffConfirmTree_->setColumnWidth(0, 290);
    diffConfirmTree_->setColumnWidth(1, 360);
    lay->addWidget(diffConfirmTree_, 1);

    // 独立「操作范围与存档绑定」说明区
    const bool showWatchUi = isSupportEditionEnabled();
    auto* bindGroup = new QGroupBox(
        showWatchUi ? QStringLiteral("存档绑定与后台监听说明")
                    : QStringLiteral("导入范围与只读安全说明"),
        page);
    auto* bindLay = new QVBoxLayout(bindGroup);
    bindLay->setContentsMargins(12, 8, 12, 8);
    bindLay->setSpacing(6);

    lblBindScopeDesc_ = new QLabel(
        QStringLiteral("本次操作范围：仅将上述确认内容以单步可撤销命令写入当前 TopoDia 工程；原 .nimbyrails5 存档文件全程只读、不会被改写。"),
        bindGroup);
    lblBindScopeDesc_->setWordWrap(true);
    lblBindScopeDesc_->setStyleSheet(QStringLiteral("color: #334155; font-size: 12px;"));
    bindLay->addWidget(lblBindScopeDesc_);

    chkBindAndWatch_ = new QCheckBox(
        QStringLiteral("导入/同步后绑定此存档并开启后台监听"), bindGroup);
    chkBindAndWatch_->setChecked(false);
    connect(chkBindAndWatch_, &QCheckBox::toggled, this, &NimbySaveImportDialog::onBindWatchToggled);
    bindLay->addWidget(chkBindAndWatch_);

    lblBindWatchDesc_ = new QLabel(bindGroup);
    lblBindWatchDesc_->setWordWrap(true);
    lblBindWatchDesc_->setStyleSheet(QStringLiteral("color: #475569; font-size: 11px; padding-left: 20px;"));
    bindLay->addWidget(lblBindWatchDesc_);
    chkBindAndWatch_->setVisible(showWatchUi);
    lblBindWatchDesc_->setVisible(showWatchUi);
    onBindWatchToggled(false);
    lay->addWidget(bindGroup);

    return page;
}

QWidget* NimbySaveImportDialog::buildStep4ResultPage() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(12);

    resultBannerFrame_ = new QFrame(page);
    auto* bLay = new QVBoxLayout(resultBannerFrame_);
    bLay->setContentsMargins(16, 14, 16, 14);
    bLay->setSpacing(6);
    lblResultBannerTitle_ = new QLabel(resultBannerFrame_);
    lblResultBannerTitle_->setStyleSheet(QStringLiteral("font-size: 16px; font-weight: 700; border: none; background: transparent;"));
    lblResultUndoHint_ = new QLabel(resultBannerFrame_);
    lblResultUndoHint_->setWordWrap(true);
    lblResultUndoHint_->setStyleSheet(QStringLiteral("font-size: 12px; border: none; background: transparent;"));
    bLay->addWidget(lblResultBannerTitle_);
    bLay->addWidget(lblResultUndoHint_);
    lay->addWidget(resultBannerFrame_);

    auto* summaryFrame = new QFrame(page);
    summaryFrame->setStyleSheet(QStringLiteral(
        "QFrame { background: #FFFFFF; border: 1px solid #E2E8F0; border-radius: 8px; }"));
    auto* sLay = new QVBoxLayout(summaryFrame);
    sLay->setContentsMargins(16, 12, 16, 12);
    lblResultSummary_ = new QLabel(summaryFrame);
    lblResultSummary_->setWordWrap(true);
    lblResultSummary_->setStyleSheet(QStringLiteral("color: #0F172A; font-size: 13px; border: none; background: transparent;"));
    sLay->addWidget(lblResultSummary_);
    lay->addWidget(summaryFrame);

    auto* skipHeaderRow = new QHBoxLayout();
    lblResultSkippedHeader_ = new QLabel(QStringLiteral("跳过与需关注条目清单："), page);
    lblResultSkippedHeader_->setStyleSheet(QStringLiteral("font-weight: 600; color: #334155;"));
    btnResultBackToSettings_ = new QPushButton(QStringLiteral("返回对应设置"), page);
    connect(btnResultBackToSettings_, &QPushButton::clicked, this,
            &NimbySaveImportDialog::onReturnToSettingsFromResult);
    skipHeaderRow->addWidget(lblResultSkippedHeader_, 1);
    skipHeaderRow->addWidget(btnResultBackToSettings_);
    lay->addLayout(skipHeaderRow);

    resultSkippedList_ = new QListWidget(page);
    resultSkippedList_->setAlternatingRowColors(true);
    connect(resultSkippedList_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        onReturnToSettingsFromResult();
    });
    lay->addWidget(resultSkippedList_, 1);

    return page;
}

void NimbySaveImportDialog::onBrowseSaveClicked() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择 NIMBY Rails 存档"), editPath_ ? editPath_->text() : QString(),
        GuiFileFilters::kNimbySave());
    if (path.isEmpty()) return;

    loadSaveFileAsync(path);
}

bool NimbySaveImportDialog::loadSaveFile(const QString& filePath, QString* outError) {
    stopTask();
    asyncMode_ = false;
    hasLoadedSave_ = false;
    clearLoadError();
    if (editPath_) editPath_->setText(filePath);
    if (loadProgressBar_) loadProgressBar_->setValue(15);
    if (lblLoadStatus_) lblLoadStatus_->setText(QStringLiteral("正在读取并解压存档..."));

    ScopedWaitCursor waitCursor;
    auto res = import::NimbySaveStationImporter::parseSaveFile(
        QtSessionBridge::fromQString(filePath));
    if (!res.success) {
        const QString errMsg = QtSessionBridge::toQString(res.errorMessage);
        if (outError) *outError = errMsg;
        showLoadError(filePath, errMsg);
        goToStep(StepSource);
        return false;
    }

    if (loadProgressBar_) loadProgressBar_->setValue(60);
    if (lblLoadStatus_) lblLoadStatus_->setText(QStringLiteral("正在分析车站、轨道与时刻表..."));

    parseResult_ = std::move(res.value);
    resetLoadedSave(filePath);
    rebuildPlan();
    if (loadProgressBar_) loadProgressBar_->setValue(100);
    if (lblLoadStatus_) lblLoadStatus_->setText(QStringLiteral("存档读取完成"));
    updateDisabledReasonHints();
    refreshSourceSummaryCard();
    goToStep(StepSelect);
    return true;
}

void NimbySaveImportDialog::resetLoadedSave(const QString& filePath) {
    loadedSavePath_ = filePath;
    hasLoadedSave_ = true;
    hasEffectiveNetwork_ = false;
    hasCommittedImport_ = false;
    lastCommitError_.clear();
    manualCheckOverrides_.clear();
    ttSelectionOverrides_.clear();
    ttTrainTypeOverrides_.clear();
    numberingConfig_ = {};
    selectedStationTagIds_.clear();
    filterUntaggedStations_ = false;
    onSaveLoadedResetCustomState();

    if (editPath_) editPath_->setText(filePath);
    if (chkImportTimetables_) {
        const QSignalBlocker blocker(chkImportTimetables_);
        const bool hasTt = !parseResult_.timetables.lineTimetables.empty();
        chkImportTimetables_->setChecked(hasTt);
        chkSplitRoundTrips_->setEnabled(hasTt);
        chkExpandDispatches_->setEnabled(hasTt);
        cmbOperatingDay_->setEnabled(hasTt && chkExpandDispatches_->isChecked());
        chkAllowDirFallback_->setEnabled(hasTt);
    }
    rebuildStationTagFilterMenu();
}

void NimbySaveImportDialog::onTimetableOptionsChanged() {
    if (busy_ && !committing_) return cancelImportTask();
    onTimetableOptionsResetCustomState();
    if (!hasLoadedSave_) return;
    if (asyncMode_ || isSyncDiffMode()) {
        rebuildTimetablesOnly();
        return;
    }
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
    opts.createTemplateTrains = isSupportEditionEnabled();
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
    if (busy_ && !committing_) return cancelImportTask();
    if (!hasLoadedSave_) return;
    rebuildPlan();
}

void NimbySaveImportDialog::onTrackOptionsChanged() {
    if (busy_ && !committing_) return cancelImportTask();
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
    opts.minStationSpacingPx = 0.0;
    opts.autoLayoutLabels = chkAutoLayoutLabels_->isChecked();
    opts.fallbackCenter = core::Point2D{fallbackCenter_.x(), fallbackCenter_.y()};
    opts.defaultStationLevel = defaultStationLevel_;
    opts.autoInferLevelFromPlatforms = !chkAutoInferLevel_ || chkAutoInferLevel_->isChecked();
    opts.importTrackSections = !chkImportTrackSections_ || chkImportTrackSections_->isChecked();
    opts.importStationYards = chkImportStationYards_->isChecked();
    opts.applyTopoDiaTags = chkApplyTopoDiaTags_->isChecked();
    if (auto* extension = activeSupportExtension())
        opts.customStationTagEvaluator = extension->createCustomStationTagEvaluator();
    opts.includePlannedTracks = chkIncludePlannedTracks_ && chkIncludePlannedTracks_->isChecked();
    opts.importTrackWaypoints = !chkImportTrackWaypoints_ || chkImportTrackWaypoints_->isChecked();
    opts.autoCreateSignalBoxes = !chkAutoCreateSignalBoxes_ || chkAutoCreateSignalBoxes_->isChecked();
    opts.splitMultiTrackCorridors = !chkSplitMultiTrack_ || chkSplitMultiTrack_->isChecked();
    opts.doubleTrackHandedness = defaultHandedness_;
    return opts;
}

void NimbySaveImportDialog::rebuildSectionsOnly() {
    if (!bridge_ || !hasLoadedSave_) return;
    if (asyncMode_) return startTask(TaskKind::Sections, loadedSavePath_);
    ScopedWaitCursor waitCursor;
    import::NimbySaveStationImporter::rebuildPlannedSections(
        bridge_->document(), bridge_->activeLayoutId(), parseResult_.trackNodes, currentOptions(),
        plan_, &parseResult_.timetables, &parseResult_.trackSignals());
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
    if (asyncMode_) return startTask(TaskKind::Rebuild, loadedSavePath_);
    ScopedWaitCursor waitCursor;

    const auto opts = currentOptions();
    plan_ = import::NimbySaveStationImporter::buildImportPlan(
        bridge_->document(), bridge_->activeLayoutId(), parseResult_.stations, opts, parseResult_.tags);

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
        bridge_->document(), bridge_->activeLayoutId(), parseResult_.trackNodes, opts, plan_,
        &parseResult_.timetables, &parseResult_.trackSignals());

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
    if (asyncMode_) return startTask(TaskKind::Timetables, loadedSavePath_);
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
        selOvStd, &plan_.corridorIndex);
    refreshTimetableTable();
    updateSummaryLabels();
}

bool NimbySaveImportDialog::failCommit(
    const QString& reason,
    int problemTab,
    const std::vector<ResultNoticeItem>& extraNotices) {
    lastCommitSuccess_ = false;
    lastCommitError_ = reason;
    lastCommitProblemTab_ = problemTab;
    lastResultNotices_ = extraNotices;
    if (lastResultNotices_.empty()) {
        lastResultNotices_.push_back(ResultNoticeItem{
            problemTab, QStringLiteral("执行前校验未通过"), reason, true});
    }
    refreshResultPage();
    goToStep(StepResult);
    return false;
}

bool NimbySaveImportDialog::acceptImportNow() {
    app::ImportCommitProbe phase("main.preflight");
    if ((busy_ && !committing_) || (asyncMode_ && previewConsumed_)) return false;
    const auto opts = currentOptions();
    const auto ttOpts = currentTimetableOptions();

    lastCommitSuccess_ = false;
    lastCommitError_.clear();
    lastCommitProblemTab_ = 0;
    lastResultNotices_.clear();
    lastSplitAppliedCount_ = 0;
    lastModifiedStationCount_ = 0;
    lastRemovedStationCount_ = 0;
    lastRemovedTimetableCount_ = 0;
    lastSkippedCount_ = 0;

    if (!bridge_ || !hasLoadedSave_) {
        return failCommit(QStringLiteral("尚未加载有效的 NIMBY Rails 存档。"), 0);
    }

    std::vector<ResultNoticeItem> plannedSkips;
    collectPlannedSkipNotices(plannedSkips);

    const bool hasTtWork =
        ttOpts.importTimetables && ttPlan_.selectedLineCount > 0 &&
        std::any_of(currentNumberingPlan_.legs.begin(), currentNumberingPlan_.legs.end(),
                    [](const auto& entry) { return !entry.second.excluded; });
    if (plan_.selectedImportCount == 0 &&
        (!opts.importTrackSections ||
         (plan_.plannedSignalBoxCount == 0 && plan_.plannedNewSectionEntityCount == 0)) &&
        !hasTtWork) {
        return failCommit(QStringLiteral("当前没有勾选任何待导入的车站、区间或时刻表内容。"), 0);
    }

    if (hasTtWork) {
        phase.next("main.recheck_numbering");
        const auto check = import::validateNumberingPlanBeforeCommit(
            bridge_->document(), currentNumberingPlan_);
        if (!check.ok) {
            refreshNumbering();
            QSignalBlocker block(ttNumberingTable_);
            QStringList lines;
            std::vector<ResultNoticeItem> errs;
            for (const auto& reason : check.reasons) {
                const QString qReason = QtSessionBridge::toQString(reason);
                lines << qReason;
                errs.push_back(ResultNoticeItem{1, QStringLiteral("车次号段校验失败"), qReason, true});
            }
            for (int row = 0; row < ttNumberingTable_->rowCount(); ++row) {
                auto* cell = ttNumberingTable_->item(row, 0);
                if (!cell) continue;
                auto key = QtSessionBridge::fromQString(cell->data(Qt::UserRole).toString());
                const auto& keys = check.affectedLegKeys;
                if (std::find(keys.begin(), keys.end(), key) == keys.end()) continue;
                auto* preview = ttNumberingTable_->item(row, 8);
                if (!preview) continue;
                preview->setForeground(QColor(Qt::red));
                preview->setToolTip(lines.join('\n'));
                if (!check.occupiedNumbers.empty()) {
                    preview->setText(QStringLiteral("占用变更 · ") + preview->text());
                }
            }
            const QString summaryErr =
                QStringLiteral("提交前号段二次校验失败，请返回修改号段或排除冲突行程：\n") +
                lines.mid(0, 6).join('\n');
            return failCommit(summaryErr, 1, errs);
        }
    }

    phase.next("main.finalize_command");
    ScopedWaitCursor waitCursor;
    auto cmd = prepared_ ? std::move(prepared_->command)
                         : import::NimbySaveStationImporter::buildImportCommand(
        bridge_->document(), bridge_->activeLayoutId(), plan_, opts);
    if (!cmd) {
        cmd = std::make_unique<app::MacroCommand>("导入NimbyRails存档");
    }

    int createdTypes = 0;
    int createdTemplates = 0;
    int createdDispatched = 0;
    if (prepared_) {
        createdTypes = prepared_->createdTypes;
        createdTemplates = prepared_->createdTemplates;
        createdDispatched = prepared_->createdRuns;
    } else if (hasTtWork) {
        import::NimbySaveTimetableImporter::appendImportCommands(
            bridge_->document(), ttPlan_, ttOpts, *cmd, &createdTypes, &createdTemplates,
            &createdDispatched, &currentNumberingPlan_);
    }

    const bool bindAndWatch = isSupportEditionEnabled() &&
                              chkBindAndWatch_ && chkBindAndWatch_->isChecked() &&
                              !loadedSavePath_.isEmpty();
    if (bindAndWatch) {
        const std::string utf8Path = QtSessionBridge::fromQString(loadedSavePath_);
        std::string fp;
        std::string fpErr;
        if (prepared_) fp = prepared_->fingerprint;
        else import::computeSaveFileFingerprint(utf8Path, fp, fpErr);
        core::NimbySyncBinding binding = bridge_->document().nimbySyncBinding;
        binding.boundSavePath = utf8Path;
        binding.autoWatchSave = true;
        binding.lastSaveRelease = parseResult_.saveRelease;
        binding.lastSyncFingerprint = fp;
        cmd->addCommand(std::make_unique<app::ModifyNimbySyncBindingCommand>(std::move(binding)));
    }

    if (cmd->size() == 0) {
        return failCommit(QStringLiteral("未生成任何可写入工程的有效变更。"), 0);
    }

    const std::size_t stCount = plan_.selectedImportCount;
    const std::size_t sbCount = opts.importTrackSections ? plan_.plannedSignalBoxCount : 0;
    const std::size_t secCount =
        opts.importTrackSections ? plan_.plannedNewSectionEntityCount : 0;

    phase.next("main.bridge");
    const auto res = bridge_->execute(std::move(cmd), false);
    phase.next("main.result_page");
    if (!res.success) {
        return failCommit(QtSessionBridge::toQString(res.errorMessage), 0);
    }

    importedStationCount_ = static_cast<int>(stCount);
    importedSignalBoxCount_ = static_cast<int>(sbCount);
    importedSectionCount_ = static_cast<int>(secCount);
    importedTrainTypeCount_ = createdTypes;
    importedTemplateTrainCount_ = createdTemplates;
    importedDispatchedTrainCount_ = createdDispatched;
    lastCommitHadBinding_ = bindAndWatch;
    lastCommitAutoWatch_ = bindAndWatch;
    lastResultNotices_ = std::move(plannedSkips);
    lastSkippedCount_ = static_cast<int>(lastResultNotices_.size());
    hasCommittedImport_ = true;
    lastCommitSuccess_ = true;

    refreshResultPage();
    goToStep(StepResult);
    return true;
}

}  // namespace topodia::gui
