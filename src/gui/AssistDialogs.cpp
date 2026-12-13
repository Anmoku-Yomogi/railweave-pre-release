#include "gui/AssistDialogs.h"
#include "app/Commands.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "gui/AppSettings.h"
#include "gui/QtSessionBridge.h"
#include "logic/TimeUtils.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QFont>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QTextEdit>
#include <QVBoxLayout>

#include <algorithm>
#include <tuple>
#include <unordered_set>

namespace railweave::gui {

namespace {

QString conflictTypeDisplay(logic::GlobalConflictType type) {
    switch (type) {
        case logic::GlobalConflictType::SingleTrackHeadOn:
            return QStringLiteral("单线对向相撞");
        case logic::GlobalConflictType::HeadwayViolation:
            return QStringLiteral("追踪间隔不足");
        case logic::GlobalConflictType::IllegalOvertake:
            return QStringLiteral("区间越行");
        case logic::GlobalConflictType::PlatformOverlap:
            return QStringLiteral("同站台冲突");
    }
    return QStringLiteral("未知冲突");
}

QColor conflictTypeColor(logic::GlobalConflictType type) {
    switch (type) {
        case logic::GlobalConflictType::SingleTrackHeadOn:
            return QColor(QStringLiteral("#DC2626"));
        case logic::GlobalConflictType::IllegalOvertake:
            return QColor(QStringLiteral("#D97706"));
        case logic::GlobalConflictType::HeadwayViolation:
            return QColor(QStringLiteral("#2563EB"));
        case logic::GlobalConflictType::PlatformOverlap:
            return QColor(QStringLiteral("#7C3AED"));
    }
    return QColor(QStringLiteral("#334155"));
}

QString formatSecondsText(int64_t sec) {
    return QStringLiteral("%1 (%2s)")
        .arg(QtSessionBridge::formatDuration(core::Duration{sec}))
        .arg(sec);
}

QString formatTimeWindow(int64_t startSec, int64_t endSec) {
    const QString s = QtSessionBridge::toQString(
        logic::TimeFormatter::formatServiceTime(core::ServiceTime{startSec}));
    const QString e = QtSessionBridge::toQString(
        logic::TimeFormatter::formatServiceTime(core::ServiceTime{endSec}));
    return (s == e) ? s : (s + QStringLiteral(" - ") + e);
}

QString stationDisplayLabel(const core::ProjectDocument& doc, const core::StationID& sid) {
    if (const core::Station* st = doc.railwayNetwork.getStation(sid)) {
        if (!st->name.empty()) {
            return QtSessionBridge::toQString(st->name);
        }
    }
    return QtSessionBridge::toQString(sid);
}

QString sectionDisplayLabel(const core::ProjectDocument& doc, const core::SectionID& secId) {
    if (const core::Section* sec = doc.railwayNetwork.getSection(secId)) {
        const QString sName = sec->name.empty() ? QtSessionBridge::toQString(secId)
                                                : QtSessionBridge::toQString(sec->name);
        const QString stA = stationDisplayLabel(doc, sec->startStationId);
        const QString stB = stationDisplayLabel(doc, sec->endStationId);
        return QStringLiteral("%1 (%2 - %3)").arg(sName, stA, stB);
    }
    return QtSessionBridge::toQString(secId);
}

QString trainDisplayLabel(const core::ProjectDocument& doc, const core::TrainID& tid) {
    auto it = doc.trains.find(tid);
    if (it != doc.trains.end()) {
        if (!it->second.trainNumber.empty()) {
            return QtSessionBridge::toQString(it->second.trainNumber);
        }
    }
    return QtSessionBridge::toQString(tid);
}

void sortConflictsDeterministically(std::vector<logic::GlobalConflict>& conflicts) {
    std::sort(conflicts.begin(), conflicts.end(),
              [](const logic::GlobalConflict& a, const logic::GlobalConflict& b) {
                  if (a.startSeconds != b.startSeconds) {
                      return a.startSeconds < b.startSeconds;
                  }
                  if (a.endSeconds != b.endSeconds) {
                      return a.endSeconds < b.endSeconds;
                  }
                  if (a.type != b.type) {
                      return static_cast<int>(a.type) < static_cast<int>(b.type);
                  }
                  if (a.sectionId != b.sectionId) {
                      return a.sectionId < b.sectionId;
                  }
                  if (a.stationId != b.stationId) {
                      return a.stationId < b.stationId;
                  }
                  if (a.trainA != b.trainA) {
                      return a.trainA < b.trainA;
                  }
                  if (a.trainB != b.trainB) {
                      return a.trainB < b.trainB;
                  }
                  return a.conflictKey < b.conflictKey;
              });
}

}  // namespace

// ============================================================================
// RunTimeCalibrationDialog
// ============================================================================

RunTimeCalibrationDialog::RunTimeCalibrationDialog(QtSessionBridge* bridge, QWidget* parent)
    : QDialog(parent), bridge_(bridge) {
    setWindowTitle(QStringLiteral("区间基准运行时间标定"));
    resize(880, 600);
    buildUi();
    populateTrainList();
    refreshPreview();
}

void RunTimeCalibrationDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 10);
    root->setSpacing(10);

    auto* hintLbl = new QLabel(
        QStringLiteral("统计既有列车在各物理区间的实际运行时分样本，生成新的区间基准运行时间（baseRunTime）。"),
        this);
    hintLbl->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));
    root->addWidget(hintLbl);

    auto* configBox = new QGroupBox(QStringLiteral("标定参数与参考车次范围"), this);
    auto* cfgLayout = new QVBoxLayout(configBox);
    cfgLayout->setSpacing(8);

    auto* topRow = new QHBoxLayout();
    allTrainsRadio_ = new QRadioButton(QStringLiteral("全部正式车次"), configBox);
    customTrainsRadio_ = new QRadioButton(QStringLiteral("指定参考车次"), configBox);
    allTrainsRadio_->setChecked(true);

    topRow->addWidget(new QLabel(QStringLiteral("样本来源:"), configBox));
    topRow->addWidget(allTrainsRadio_);
    topRow->addWidget(customTrainsRadio_);
    topRow->addSpacing(20);

    topRow->addWidget(new QLabel(QStringLiteral("聚合策略:"), configBox));
    aggregateCombo_ = new QComboBox(configBox);
    aggregateCombo_->addItem(QStringLiteral("中位数 (Median)"),
                             static_cast<int>(logic::CalibrationAggregate::Median));
    aggregateCombo_->addItem(QStringLiteral("最小值 (Minimum)"),
                             static_cast<int>(logic::CalibrationAggregate::Minimum));
    topRow->addWidget(aggregateCombo_);
    topRow->addStretch(1);

    refreshBtn_ = new QPushButton(QStringLiteral("刷新预览"), configBox);
    topRow->addWidget(refreshBtn_);
    cfgLayout->addLayout(topRow);

    trainListWidget_ = new QListWidget(configBox);
    trainListWidget_->setMaximumHeight(110);
    trainListWidget_->setEnabled(false);
    cfgLayout->addWidget(trainListWidget_);

    root->addWidget(configBox);

    auto* actionBar = new QHBoxLayout();
    selectAllBtn_ = new QPushButton(QStringLiteral("全选"), this);
    clearAllBtn_ = new QPushButton(QStringLiteral("全不选"), this);
    selectChangedBtn_ = new QPushButton(QStringLiteral("仅勾选有变化项"), this);
    actionBar->addWidget(selectAllBtn_);
    actionBar->addWidget(clearAllBtn_);
    actionBar->addWidget(selectChangedBtn_);
    actionBar->addStretch(1);
    root->addLayout(actionBar);

    previewTable_ = new QTableWidget(this);
    previewTable_->setColumnCount(7);
    previewTable_->setHorizontalHeaderLabels({
        QStringLiteral("应用"),
        QStringLiteral("区间名称 / 起讫站"),
        QStringLiteral("原基准时分"),
        QStringLiteral("样本数"),
        QStringLiteral("最小样本"),
        QStringLiteral("中位样本"),
        QStringLiteral("建议新基准时分"),
    });
    previewTable_->verticalHeader()->setVisible(false);
    previewTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    previewTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    previewTable_->setAlternatingRowColors(true);
    auto* hdr = previewTable_->horizontalHeader();
    hdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(1, QHeaderView::Stretch);
    hdr->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(6, QHeaderView::ResizeToContents);
    root->addWidget(previewTable_, 1);

    auto* footer = new QHBoxLayout();
    summaryLabel_ = new QLabel(this);
    summaryLabel_->setStyleSheet(QStringLiteral("color: #334155; font-size: 12px;"));
    applyBtn_ = new QPushButton(QStringLiteral("确认写入区间基准时分"), this);
    applyBtn_->setDefault(true);
    auto* cancelBtn = new QPushButton(QStringLiteral("关闭"), this);

    footer->addWidget(summaryLabel_, 1);
    footer->addWidget(cancelBtn);
    footer->addWidget(applyBtn_);
    root->addLayout(footer);

    connect(allTrainsRadio_, &QRadioButton::toggled, this, &RunTimeCalibrationDialog::onScopeChanged);
    connect(customTrainsRadio_, &QRadioButton::toggled, this, &RunTimeCalibrationDialog::onScopeChanged);
    connect(aggregateCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &RunTimeCalibrationDialog::onAggregateChanged);
    connect(refreshBtn_, &QPushButton::clicked, this, &RunTimeCalibrationDialog::refreshPreview);
    connect(trainListWidget_, &QListWidget::itemChanged,
            this, &RunTimeCalibrationDialog::onTrainListItemChanged);
    connect(previewTable_, &QTableWidget::itemChanged,
            this, &RunTimeCalibrationDialog::onPreviewTableItemChanged);
    connect(selectAllBtn_, &QPushButton::clicked, this, &RunTimeCalibrationDialog::onSelectAllRows);
    connect(clearAllBtn_, &QPushButton::clicked, this, &RunTimeCalibrationDialog::onClearAllRows);
    connect(selectChangedBtn_, &QPushButton::clicked,
            this, &RunTimeCalibrationDialog::onSelectChangedOnly);
    connect(applyBtn_, &QPushButton::clicked, this, &RunTimeCalibrationDialog::onApplyClicked);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
}

void RunTimeCalibrationDialog::populateTrainList() {
    populating_ = true;
    trainListWidget_->clear();
    if (!bridge_) {
        populating_ = false;
        return;
    }

    const auto& doc = bridge_->document();
    std::vector<const core::Train*> trains;
    trains.reserve(doc.trains.size());
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        trains.push_back(&tr);
    }
    std::sort(trains.begin(), trains.end(),
              [](const core::Train* a, const core::Train* b) {
                  if (a->isTemplateOnly != b->isTemplateOnly) {
                      return !a->isTemplateOnly;
                  }
                  if (a->trainNumber != b->trainNumber) {
                      return a->trainNumber < b->trainNumber;
                  }
                  return a->id < b->id;
              });

    for (const core::Train* tr : trains) {
        QString label = tr->trainNumber.empty()
                            ? QtSessionBridge::toQString(tr->id)
                            : QtSessionBridge::toQString(tr->trainNumber);
        if (!tr->trainName.empty()) {
            label += QStringLiteral(" (%1)").arg(QtSessionBridge::toQString(tr->trainName));
        }
        if (tr->isTemplateOnly) {
            label += QStringLiteral(" [模板]");
        }
        auto* item = new QListWidgetItem(label, trainListWidget_);
        item->setData(Qt::UserRole, QtSessionBridge::toQString(tr->id));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(tr->isTemplateOnly ? Qt::Unchecked : Qt::Checked);
    }
    populating_ = false;
}

int RunTimeCalibrationDialog::previewCount() const {
    return static_cast<int>(entries_.size());
}

void RunTimeCalibrationDialog::setAggregateMode(logic::CalibrationAggregate mode) {
    const int idx = aggregateCombo_->findData(static_cast<int>(mode));
    if (idx >= 0) {
        aggregateCombo_->setCurrentIndex(idx);
    }
}

void RunTimeCalibrationDialog::setUseAllFormalTrains(bool useAll) {
    if (useAll) {
        allTrainsRadio_->setChecked(true);
    } else {
        customTrainsRadio_->setChecked(true);
    }
}

void RunTimeCalibrationDialog::refreshPreview() {
    populating_ = true;
    entries_.clear();
    previewTable_->setRowCount(0);

    if (!bridge_) {
        populating_ = false;
        updateSummaryLabel();
        return;
    }

    const auto& doc = bridge_->document();
    const auto mode = static_cast<logic::CalibrationAggregate>(
        aggregateCombo_->currentData().toInt());

    std::vector<core::TrainID> sourceIds;
    bool skipQueryBecauseEmptyCustom = false;
    if (customTrainsRadio_->isChecked()) {
        for (int i = 0; i < trainListWidget_->count(); ++i) {
            QListWidgetItem* item = trainListWidget_->item(i);
            if (item && item->checkState() == Qt::Checked) {
                sourceIds.push_back(QtSessionBridge::fromQString(item->data(Qt::UserRole).toString()));
            }
        }
        if (sourceIds.empty()) {
            skipQueryBecauseEmptyCustom = true;
        }
    }

    if (!skipQueryBecauseEmptyCustom) {
        entries_ = logic::RunTimeCalibrator::previewCalibration(doc, sourceIds, mode);
    }

    previewTable_->setRowCount(static_cast<int>(entries_.size()));
    for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
        const auto& e = entries_[static_cast<std::size_t>(i)];

        auto* checkItem = new QTableWidgetItem();
        checkItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        checkItem->setCheckState(Qt::Checked);
        previewTable_->setItem(i, 0, checkItem);

        auto* secItem = new QTableWidgetItem(sectionDisplayLabel(doc, e.sectionId));
        secItem->setFlags(secItem->flags() & ~Qt::ItemIsEditable);
        secItem->setData(Qt::UserRole, QtSessionBridge::toQString(e.sectionId));
        previewTable_->setItem(i, 1, secItem);

        const QString oldText = e.oldBaseRunTime.has_value()
                                    ? formatSecondsText(e.oldBaseRunTime->seconds)
                                    : QStringLiteral("未设置");
        auto* oldItem = new QTableWidgetItem(oldText);
        oldItem->setFlags(oldItem->flags() & ~Qt::ItemIsEditable);
        oldItem->setTextAlignment(Qt::AlignCenter);
        previewTable_->setItem(i, 2, oldItem);

        auto* cntItem = new QTableWidgetItem(QString::number(e.sampleCount));
        cntItem->setFlags(cntItem->flags() & ~Qt::ItemIsEditable);
        cntItem->setTextAlignment(Qt::AlignCenter);
        previewTable_->setItem(i, 3, cntItem);

        auto* minItem = new QTableWidgetItem(formatSecondsText(e.minSampleSec));
        minItem->setFlags(minItem->flags() & ~Qt::ItemIsEditable);
        minItem->setTextAlignment(Qt::AlignCenter);
        previewTable_->setItem(i, 4, minItem);

        auto* medItem = new QTableWidgetItem(formatSecondsText(e.medianSampleSec));
        medItem->setFlags(medItem->flags() & ~Qt::ItemIsEditable);
        medItem->setTextAlignment(Qt::AlignCenter);
        previewTable_->setItem(i, 5, medItem);

        auto* propItem = new QTableWidgetItem(formatSecondsText(e.proposedBaseRunTime.seconds));
        propItem->setFlags(propItem->flags() & ~Qt::ItemIsEditable);
        propItem->setTextAlignment(Qt::AlignCenter);
        const bool changed = !e.oldBaseRunTime.has_value() ||
                             (*e.oldBaseRunTime != e.proposedBaseRunTime);
        if (changed) {
            QFont boldFont = propItem->font();
            boldFont.setBold(true);
            propItem->setFont(boldFont);
            propItem->setForeground(QBrush(QColor(QStringLiteral("#0F766E"))));
        }
        previewTable_->setItem(i, 6, propItem);
    }

    populating_ = false;
    updateSummaryLabel();
}

void RunTimeCalibrationDialog::updateSummaryLabel() {
    int checkedCount = 0;
    int changedCheckedCount = 0;
    for (int i = 0; i < previewTable_->rowCount() && i < static_cast<int>(entries_.size()); ++i) {
        const QTableWidgetItem* chk = previewTable_->item(i, 0);
        if (chk && chk->checkState() == Qt::Checked) {
            ++checkedCount;
            const auto& e = entries_[static_cast<std::size_t>(i)];
            if (!e.oldBaseRunTime.has_value() || *e.oldBaseRunTime != e.proposedBaseRunTime) {
                ++changedCheckedCount;
            }
        }
    }

    summaryLabel_->setText(
        QStringLiteral("共 %1 个区间具备有效实测样本 · 已勾选 %2 项（其中 %3 项与原基准不同）")
            .arg(entries_.size())
            .arg(checkedCount)
            .arg(changedCheckedCount));
    applyBtn_->setEnabled(checkedCount > 0);
}

bool RunTimeCalibrationDialog::applyCheckedEntries() {
    if (!bridge_) {
        return false;
    }

    auto macro = std::make_unique<app::MacroCommand>("批量标定区间基准运行时间");
    int checkedCount = 0;
    const auto& net = bridge_->document().railwayNetwork;

    for (int i = 0; i < previewTable_->rowCount() && i < static_cast<int>(entries_.size()); ++i) {
        const QTableWidgetItem* chk = previewTable_->item(i, 0);
        if (!chk || chk->checkState() != Qt::Checked) {
            continue;
        }
        ++checkedCount;
        const auto& e = entries_[static_cast<std::size_t>(i)];
        const core::Section* sec = net.getSection(e.sectionId);
        if (!sec) {
            continue;
        }
        if (sec->baseRunTime.has_value() && *sec->baseRunTime == e.proposedBaseRunTime) {
            continue;
        }
        core::Section updated = *sec;
        updated.baseRunTime = e.proposedBaseRunTime;
        macro->addCommand(std::make_unique<app::ModifySectionCommand>(std::move(updated)));
    }

    if (checkedCount == 0) {
        return false;
    }
    if (macro->isEmpty()) {
        return true;
    }

    app::BatchUpdateGuard guard(bridge_->session());
    const auto res = bridge_->execute(std::move(macro), false);
    return res.success;
}

void RunTimeCalibrationDialog::onScopeChanged() {
    trainListWidget_->setEnabled(customTrainsRadio_->isChecked());
    refreshPreview();
}

void RunTimeCalibrationDialog::onAggregateChanged() {
    refreshPreview();
}

void RunTimeCalibrationDialog::onTrainListItemChanged(QListWidgetItem* item) {
    (void)item;
    if (populating_ || !customTrainsRadio_->isChecked()) {
        return;
    }
    refreshPreview();
}

void RunTimeCalibrationDialog::onPreviewTableItemChanged(QTableWidgetItem* item) {
    if (populating_ || !item || item->column() != 0) {
        return;
    }
    updateSummaryLabel();
}

void RunTimeCalibrationDialog::onSelectAllRows() {
    QSignalBlocker blocker(previewTable_);
    for (int i = 0; i < previewTable_->rowCount(); ++i) {
        if (auto* item = previewTable_->item(i, 0)) {
            item->setCheckState(Qt::Checked);
        }
    }
    updateSummaryLabel();
}

void RunTimeCalibrationDialog::onClearAllRows() {
    QSignalBlocker blocker(previewTable_);
    for (int i = 0; i < previewTable_->rowCount(); ++i) {
        if (auto* item = previewTable_->item(i, 0)) {
            item->setCheckState(Qt::Unchecked);
        }
    }
    updateSummaryLabel();
}

void RunTimeCalibrationDialog::onSelectChangedOnly() {
    QSignalBlocker blocker(previewTable_);
    for (int i = 0; i < previewTable_->rowCount() && i < static_cast<int>(entries_.size()); ++i) {
        if (auto* item = previewTable_->item(i, 0)) {
            const auto& e = entries_[static_cast<std::size_t>(i)];
            const bool changed = !e.oldBaseRunTime.has_value() ||
                                 (*e.oldBaseRunTime != e.proposedBaseRunTime);
            item->setCheckState(changed ? Qt::Checked : Qt::Unchecked);
        }
    }
    updateSummaryLabel();
}

void RunTimeCalibrationDialog::onApplyClicked() {
    if (applyCheckedEntries()) {
        accept();
    } else {
        QMessageBox::warning(this, QStringLiteral("标定失败"),
                             QStringLiteral("请至少勾选一个有效区间并确保区间状态有效。"));
    }
}

// ============================================================================
// AssistFixDialog
// ============================================================================

AssistFixDialog::AssistFixDialog(QtSessionBridge* bridge,
                                 const logic::GlobalConflict& conflict,
                                 const logic::ConflictCheckOptions& checkOpts,
                                 QWidget* parent)
    : QDialog(parent), bridge_(bridge), conflict_(conflict), checkOpts_(checkOpts) {
    setWindowTitle(QStringLiteral("智能冲突消解辅助"));
    resize(840, 560);
    buildUi();
    recomputeProposals();
}

void AssistFixDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 10);
    root->setSpacing(10);

    bannerLabel_ = new QLabel(formatConflictBanner(), this);
    bannerLabel_->setWordWrap(true);
    bannerLabel_->setStyleSheet(
        QStringLiteral("background: #F8FAFC; border: 1px solid #CBD5E1; border-radius: 6px; "
                       "padding: 8px 10px; color: #0F172A; font-size: 12px;"));
    root->addWidget(bannerLabel_);

    auto* lockGroup = new QGroupBox(QStringLiteral("列车锁定约束（勾选的车次在生成方案时保持时刻不变）"), this);
    auto* lockLayout = new QHBoxLayout(lockGroup);
    lockTrainACheck_ = new QCheckBox(
        QStringLiteral("锁定 %1").arg(formatTrainTitle(conflict_.trainA)), lockGroup);
    lockTrainBCheck_ = new QCheckBox(
        QStringLiteral("锁定 %1").arg(formatTrainTitle(conflict_.trainB)), lockGroup);
    if (conflict_.trainA == conflict_.trainB) {
        lockTrainBCheck_->setEnabled(false);
    }
    lockLayout->addWidget(lockTrainACheck_);
    lockLayout->addWidget(lockTrainBCheck_);
    lockLayout->addStretch(1);
    root->addWidget(lockGroup);

    nimbyCompatCheck_ = new QCheckBox(
        QStringLiteral("NIMBY 写回兼容模式（按线路模板 / 排班指令联动）"), this);
    bool hasNimbyTrain = false;
    if (bridge_) {
        const auto& trains = bridge_->document().trains;
        if (auto itA = trains.find(conflict_.trainA);
            itA != trains.end() && itA->second.nimbySource.has_value()) {
            hasNimbyTrain = true;
        }
        if (auto itB = trains.find(conflict_.trainB);
            itB != trains.end() && itB->second.nimbySource.has_value()) {
            hasNimbyTrain = true;
        }
    }
    nimbyCompatCheck_->setChecked(hasNimbyTrain);
    nimbyCompatCheck_->setVisible(hasNimbyTrain);
    root->addWidget(nimbyCompatCheck_);

    proposalTable_ = new QTableWidget(this);
    proposalTable_->setColumnCount(4);
    proposalTable_->setHorizontalHeaderLabels({
        QStringLiteral("消解方案"),
        QStringLiteral("冲突变化"),
        QStringLiteral("受影响列车时刻调整"),
        QStringLiteral("调整说明"),
    });
    proposalTable_->verticalHeader()->setVisible(false);
    proposalTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    proposalTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    proposalTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    proposalTable_->setAlternatingRowColors(true);
    auto* hdr = proposalTable_->horizontalHeader();
    hdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(3, QHeaderView::Stretch);
    root->addWidget(proposalTable_, 1);

    detailPreview_ = new QTextEdit(this);
    detailPreview_->setReadOnly(true);
    detailPreview_->setMaximumHeight(110);
    detailPreview_->setPlaceholderText(QStringLiteral("选中一条消解方案查看详细调整说明与前后冲突对比。"));
    root->addWidget(detailPreview_);

    auto* footer = new QHBoxLayout();
    statusLabel_ = new QLabel(this);
    statusLabel_->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));
    applyBtn_ = new QPushButton(QStringLiteral("应用选中消解方案"), this);
    applyBtn_->setDefault(true);
    applyBtn_->setEnabled(false);
    auto* closeBtn = new QPushButton(QStringLiteral("关闭"), this);

    footer->addWidget(statusLabel_, 1);
    footer->addWidget(closeBtn);
    footer->addWidget(applyBtn_);
    root->addLayout(footer);

    connect(lockTrainACheck_, &QCheckBox::toggled, this, &AssistFixDialog::onLockChanged);
    connect(lockTrainBCheck_, &QCheckBox::toggled, this, &AssistFixDialog::onLockChanged);
    connect(nimbyCompatCheck_, &QCheckBox::toggled, this, &AssistFixDialog::onLockChanged);
    connect(proposalTable_, &QTableWidget::itemSelectionChanged,
            this, &AssistFixDialog::onProposalSelectionChanged);
    connect(applyBtn_, &QPushButton::clicked, this, &AssistFixDialog::onApplyClicked);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
}

QString AssistFixDialog::formatTrainTitle(const core::TrainID& trainId) const {
    if (!bridge_) {
        return QtSessionBridge::toQString(trainId);
    }
    return trainDisplayLabel(bridge_->document(), trainId);
}

QString AssistFixDialog::formatConflictBanner() const {
    const QString typeStr = conflictTypeDisplay(conflict_.type);
    QString locStr;
    if (bridge_) {
        const auto& doc = bridge_->document();
        locStr = !conflict_.sectionId.empty()
                     ? sectionDisplayLabel(doc, conflict_.sectionId)
                     : stationDisplayLabel(doc, conflict_.stationId);
    } else {
        locStr = QtSessionBridge::toQString(
            !conflict_.sectionId.empty() ? conflict_.sectionId : conflict_.stationId);
    }
    return QStringLiteral("<b>[%1]</b> 位置: %2 · 涉事车次: %3 vs %4 · 时段: %5<br>%6")
        .arg(typeStr, locStr, formatTrainTitle(conflict_.trainA),
             formatTrainTitle(conflict_.trainB),
             formatTimeWindow(conflict_.startSeconds, conflict_.endSeconds),
             QtSessionBridge::toQString(conflict_.description));
}

int AssistFixDialog::proposalCount() const {
    return static_cast<int>(proposals_.size());
}

void AssistFixDialog::setTrainLocked(const core::TrainID& trainId, bool locked) {
    if (trainId == conflict_.trainA) {
        lockTrainACheck_->setChecked(locked);
    } else if (trainId == conflict_.trainB) {
        lockTrainBCheck_->setChecked(locked);
    }
}

void AssistFixDialog::setNimbyWriteBackCompatible(bool enabled) {
    if (nimbyCompatCheck_) {
        nimbyCompatCheck_->setChecked(enabled);
    }
}

void AssistFixDialog::recomputeProposals() {
    proposals_.clear();
    proposalTable_->setRowCount(0);
    detailPreview_->clear();

    if (!bridge_) {
        statusLabel_->setText(QStringLiteral("会话未就绪"));
        applyBtn_->setEnabled(false);
        return;
    }

    std::unordered_set<core::TrainID> lockedIds;
    if (lockTrainACheck_->isChecked()) {
        lockedIds.insert(conflict_.trainA);
    }
    if (lockTrainBCheck_->isChecked()) {
        lockedIds.insert(conflict_.trainB);
    }

    const bool nimbyCompat = nimbyCompatCheck_ && nimbyCompatCheck_->isChecked();
    proposals_ = logic::AssistScheduler::generateConflictFixes(
        bridge_->document(), conflict_, lockedIds, checkOpts_, nimbyCompat);

    proposalTable_->setRowCount(static_cast<int>(proposals_.size()));
    for (int i = 0; i < static_cast<int>(proposals_.size()); ++i) {
        const auto& prop = proposals_[static_cast<std::size_t>(i)];

        auto* titleItem = new QTableWidgetItem(QtSessionBridge::toQString(prop.title));
        proposalTable_->setItem(i, 0, titleItem);

        const QString deltaText = QStringLiteral("%1 -> %2 (净减 %3)")
                                      .arg(prop.conflictsBefore)
                                      .arg(prop.conflictsAfter)
                                      .arg(prop.netReduction);
        auto* deltaItem = new QTableWidgetItem(deltaText);
        deltaItem->setTextAlignment(Qt::AlignCenter);
        if (prop.netReduction > 0) {
            deltaItem->setForeground(QBrush(QColor(QStringLiteral("#0F766E"))));
        } else if (prop.netReduction < 0) {
            deltaItem->setForeground(QBrush(QColor(QStringLiteral("#D97706"))));
        }
        proposalTable_->setItem(i, 1, deltaItem);

        QStringList editSummaries;
        for (const auto& ed : prop.edits) {
            editSummaries.append(QtSessionBridge::toQString(ed.summary));
        }
        auto* editItem = new QTableWidgetItem(editSummaries.join(QStringLiteral("；")));
        proposalTable_->setItem(i, 2, editItem);

        auto* ratItem = new QTableWidgetItem(QtSessionBridge::toQString(prop.rationale));
        proposalTable_->setItem(i, 3, ratItem);
    }

    if (proposals_.empty()) {
        if (nimbyCompat) {
            statusLabel_->setText(QStringLiteral(
                "全线联动未找到可行消解方案；可取消勾选「NIMBY 写回兼容模式」改用单趟避让，并在导出时按副线路引导清单在游戏内自建副线路。"));
        } else {
            statusLabel_->setText(
                QStringLiteral("当前锁定条件下未找到可行消解方案（可尝试解除部分车次锁定）。"));
        }
        applyBtn_->setEnabled(false);
    } else {
        statusLabel_->setText(QStringLiteral("已生成 %1 个经全网冲突沙箱验证的候选方案。").arg(proposals_.size()));
        proposalTable_->selectRow(0);
        onProposalSelectionChanged();
    }
}

bool AssistFixDialog::applyProposalAt(int index) {
    if (!bridge_ || index < 0 || index >= static_cast<int>(proposals_.size())) {
        return false;
    }

    const auto& prop = proposals_[static_cast<std::size_t>(index)];
    if (prop.edits.empty()) {
        return false;
    }

    auto macro = std::make_unique<app::MacroCommand>("智能冲突消解: " + prop.title);
    const auto& docTrains = bridge_->document().trains;
    for (const auto& edit : prop.edits) {
        if (edit.baseOffsetDeltaSeconds != 0) {
            if (auto it = docTrains.find(edit.trainId); it != docTrains.end()) {
                const auto& tr = it->second;
                macro->addCommand(std::make_unique<app::SetTrainTemplateOptionsCommand>(
                    edit.trainId, tr.isTemplateOnly, tr.baseTrainId, tr.syncWithBase,
                    tr.baseTimeOffsetSeconds + edit.baseOffsetDeltaSeconds));
            }
        }
        macro->addCommand(std::make_unique<app::ModifyScheduleCommand>(
            edit.trainId, edit.updatedSchedule, edit.summary));
    }

    app::BatchUpdateGuard guard(bridge_->session());
    const auto res = bridge_->execute(std::move(macro), false);
    return res.success;
}

void AssistFixDialog::onLockChanged() {
    recomputeProposals();
}

void AssistFixDialog::onProposalSelectionChanged() {
    const int row = proposalTable_->currentRow();
    if (row < 0 || row >= static_cast<int>(proposals_.size())) {
        applyBtn_->setEnabled(false);
        detailPreview_->clear();
        return;
    }

    const auto& prop = proposals_[static_cast<std::size_t>(row)];
    QStringList lines;
    lines << QStringLiteral("方案: %1").arg(QtSessionBridge::toQString(prop.title));
    lines << QStringLiteral("冲突评估: %1 -> %2 (净减 %3)")
                 .arg(prop.conflictsBefore)
                 .arg(prop.conflictsAfter)
                 .arg(prop.netReduction);
    lines << QStringLiteral("依据: %1").arg(QtSessionBridge::toQString(prop.rationale));
    for (const auto& ed : prop.edits) {
        lines << QStringLiteral("调整车次 [%1]: %2 (%3 条站序记录)")
                     .arg(formatTrainTitle(ed.trainId),
                          QtSessionBridge::toQString(ed.summary))
                     .arg(ed.updatedSchedule.records.size());
    }
    detailPreview_->setPlainText(lines.join(QStringLiteral("\n")));
    applyBtn_->setEnabled(true);
}

void AssistFixDialog::onApplyClicked() {
    const int row = proposalTable_->currentRow();
    if (applyProposalAt(row)) {
        accept();
    } else {
        QMessageBox::warning(this, QStringLiteral("应用失败"),
                             QStringLiteral("无法应用所选消解方案，请检查列车时刻表状态。"));
    }
}

// ============================================================================
// GlobalConflictPanel
// ============================================================================

GlobalConflictPanel::GlobalConflictPanel(QtSessionBridge* bridge, QWidget* parent)
    : QWidget(parent), bridge_(bridge) {
    buildUi();
    connectSignals();
    repopulateFilterCombos();
    refreshAll();
}

void GlobalConflictPanel::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    auto* filterBar = new QHBoxLayout();
    filterBar->setSpacing(6);

    typeFilterCombo_ = new QComboBox(this);
    typeFilterCombo_->addItem(QStringLiteral("全部类型"), -1);
    typeFilterCombo_->addItem(QStringLiteral("单线对向相撞"),
                              static_cast<int>(logic::GlobalConflictType::SingleTrackHeadOn));
    typeFilterCombo_->addItem(QStringLiteral("追踪间隔不足"),
                              static_cast<int>(logic::GlobalConflictType::HeadwayViolation));
    typeFilterCombo_->addItem(QStringLiteral("区间越行"),
                              static_cast<int>(logic::GlobalConflictType::IllegalOvertake));
    typeFilterCombo_->addItem(QStringLiteral("同站台冲突"),
                              static_cast<int>(logic::GlobalConflictType::PlatformOverlap));

    lineFilterCombo_ = new QComboBox(this);
    lineFilterCombo_->addItem(QStringLiteral("全部线路"), QString());

    trainFilterCombo_ = new QComboBox(this);
    trainFilterCombo_->addItem(QStringLiteral("全部车次"), QString());

    platformOverlapCheck_ = new QCheckBox(QStringLiteral("检测站台重叠"), this);
    showIgnoredCheck_ = new QCheckBox(QStringLiteral("显示已忽略"), this);
    scanNowBtn_ = new QPushButton(QStringLiteral("立即全网扫描"), this);

    filterBar->addWidget(new QLabel(QStringLiteral("类型:"), this));
    filterBar->addWidget(typeFilterCombo_);
    filterBar->addWidget(new QLabel(QStringLiteral("线路:"), this));
    filterBar->addWidget(lineFilterCombo_);
    filterBar->addWidget(new QLabel(QStringLiteral("车次:"), this));
    filterBar->addWidget(trainFilterCombo_);
    filterBar->addWidget(platformOverlapCheck_);
    filterBar->addWidget(showIgnoredCheck_);
    filterBar->addStretch(1);
    filterBar->addWidget(scanNowBtn_);
    root->addLayout(filterBar);

    table_ = new QTableWidget(this);
    table_->setColumnCount(6);
    table_->setHorizontalHeaderLabels({
        QStringLiteral("类型"),
        QStringLiteral("区间或车站"),
        QStringLiteral("涉事车次A"),
        QStringLiteral("涉事车次B"),
        QStringLiteral("冲突时段"),
        QStringLiteral("说明"),
    });
    table_->verticalHeader()->setVisible(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    auto* hdr = table_->horizontalHeader();
    hdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(5, QHeaderView::Stretch);
    root->addWidget(table_, 1);

    auto* actionBar = new QHBoxLayout();
    summaryLabel_ = new QLabel(this);
    summaryLabel_->setStyleSheet(QStringLiteral("color: #334155; font-size: 12px;"));
    toggleIgnoreBtn_ = new QPushButton(QStringLiteral("忽略/恢复选中冲突"), this);
    assistFixBtn_ = new QPushButton(QStringLiteral("智能消解..."), this);
    clearIgnoredBtn_ = new QPushButton(QStringLiteral("清空已忽略"), this);

    actionBar->addWidget(summaryLabel_, 1);
    actionBar->addWidget(toggleIgnoreBtn_);
    actionBar->addWidget(assistFixBtn_);
    actionBar->addWidget(clearIgnoredBtn_);
    root->addLayout(actionBar);
}

void GlobalConflictPanel::connectSignals() {
    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, &GlobalConflictPanel::onDataChanged);
        connect(bridge_, &QtSessionBridge::documentReset,
                this, &GlobalConflictPanel::onDocumentReset);
    }
    connect(&AppSettings::instance(), &AppSettings::settingsChanged,
            this, &GlobalConflictPanel::onSettingsChanged);

    connect(typeFilterCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &GlobalConflictPanel::onFilterChanged);
    connect(lineFilterCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &GlobalConflictPanel::onFilterChanged);
    connect(trainFilterCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &GlobalConflictPanel::onFilterChanged);
    connect(platformOverlapCheck_, &QCheckBox::toggled,
            this, &GlobalConflictPanel::onPlatformCheckToggled);
    connect(showIgnoredCheck_, &QCheckBox::toggled,
            this, &GlobalConflictPanel::onFilterChanged);
    connect(scanNowBtn_, &QPushButton::clicked, this, &GlobalConflictPanel::refreshAll);

    connect(table_, &QTableWidget::cellDoubleClicked,
            this, &GlobalConflictPanel::onCellDoubleClicked);
    connect(table_, &QTableWidget::itemSelectionChanged,
            this, &GlobalConflictPanel::onSelectionChanged);
    connect(toggleIgnoreBtn_, &QPushButton::clicked,
            this, &GlobalConflictPanel::onToggleIgnoreClicked);
    connect(assistFixBtn_, &QPushButton::clicked,
            this, &GlobalConflictPanel::onAssistFixClicked);
    connect(clearIgnoredBtn_, &QPushButton::clicked,
            this, &GlobalConflictPanel::onClearIgnoredClicked);
}

int GlobalConflictPanel::conflictCount() const {
    return table_->rowCount();
}

logic::ConflictCheckOptions GlobalConflictPanel::currentScanOptions() const {
    logic::ConflictCheckOptions opts;
    opts.checkPlatformOverlap = platformOverlapCheck_->isChecked();
    return opts;
}

void GlobalConflictPanel::refreshAll() {
    allConflicts_.clear();
    if (bridge_) {
        allConflicts_ = logic::ConflictChecker::checkAll(bridge_->document(), currentScanOptions());
    }
    hasScanned_ = true;
    repopulateFilterCombos();
    applyFilterAndPopulateTable();
}

void GlobalConflictPanel::repopulateFilterCombos() {
    populatingFilters_ = true;
    const QString prevLine = lineFilterCombo_->currentData().toString();
    const QString prevTrain = trainFilterCombo_->currentData().toString();

    lineFilterCombo_->clear();
    lineFilterCombo_->addItem(QStringLiteral("全部线路"), QString());
    trainFilterCombo_->clear();
    trainFilterCombo_->addItem(QStringLiteral("全部车次"), QString());

    if (bridge_) {
        const auto& doc = bridge_->document();
        std::vector<const core::Line*> lines;
        lines.reserve(doc.railwayNetwork.lines().size());
        for (const auto& [lid, ln] : doc.railwayNetwork.lines()) {
            (void)lid;
            lines.push_back(&ln);
        }
        std::sort(lines.begin(), lines.end(),
                  [](const core::Line* a, const core::Line* b) {
                      if (a->name != b->name) {
                          return a->name < b->name;
                      }
                      return a->id < b->id;
                  });
        for (const core::Line* ln : lines) {
            const QString label = ln->name.empty() ? QtSessionBridge::toQString(ln->id)
                                                   : QtSessionBridge::toQString(ln->name);
            lineFilterCombo_->addItem(label, QtSessionBridge::toQString(ln->id));
        }

        std::vector<const core::Train*> trains;
        trains.reserve(doc.trains.size());
        for (const auto& [tid, tr] : doc.trains) {
            (void)tid;
            if (!tr.isTemplateOnly) {
                trains.push_back(&tr);
            }
        }
        std::sort(trains.begin(), trains.end(),
                  [](const core::Train* a, const core::Train* b) {
                      if (a->trainNumber != b->trainNumber) {
                          return a->trainNumber < b->trainNumber;
                      }
                      return a->id < b->id;
                  });
        for (const core::Train* tr : trains) {
            const QString label = tr->trainNumber.empty() ? QtSessionBridge::toQString(tr->id)
                                                          : QtSessionBridge::toQString(tr->trainNumber);
            trainFilterCombo_->addItem(label, QtSessionBridge::toQString(tr->id));
        }
    }

    const int lineIdx = lineFilterCombo_->findData(prevLine);
    lineFilterCombo_->setCurrentIndex(lineIdx >= 0 ? lineIdx : 0);
    const int trainIdx = trainFilterCombo_->findData(prevTrain);
    trainFilterCombo_->setCurrentIndex(trainIdx >= 0 ? trainIdx : 0);
    populatingFilters_ = false;
}

QString GlobalConflictPanel::formatLocationLabel(const logic::GlobalConflict& c) const {
    if (!bridge_) {
        return QtSessionBridge::toQString(!c.sectionId.empty() ? c.sectionId : c.stationId);
    }
    const auto& doc = bridge_->document();
    if (!c.sectionId.empty()) {
        return sectionDisplayLabel(doc, c.sectionId);
    }
    return stationDisplayLabel(doc, c.stationId);
}

QString GlobalConflictPanel::formatTrainName(const core::TrainID& trainId) const {
    if (!bridge_) {
        return QtSessionBridge::toQString(trainId);
    }
    return trainDisplayLabel(bridge_->document(), trainId);
}

void GlobalConflictPanel::applyFilterAndPopulateTable() {
    filteredConflicts_.clear();
    table_->setRowCount(0);

    const int typeFilter = typeFilterCombo_->currentData().toInt();
    const core::LineID lineFilter = QtSessionBridge::fromQString(lineFilterCombo_->currentData().toString());
    const core::TrainID trainFilter = QtSessionBridge::fromQString(trainFilterCombo_->currentData().toString());
    const bool showIgnored = showIgnoredCheck_->isChecked();

    std::unordered_set<core::SectionID> lineSections;
    std::unordered_set<core::StationID> lineStations;
    if (!lineFilter.empty() && bridge_) {
        if (const core::Line* ln = bridge_->document().railwayNetwork.getLine(lineFilter)) {
            lineSections.insert(ln->sectionIds.begin(), ln->sectionIds.end());
            for (const auto& rs : ln->reverseSectionIds) {
                if (rs) lineSections.insert(*rs);
            }
            lineStations.insert(ln->stationIds.begin(), ln->stationIds.end());
        }
    }

    std::unordered_set<std::string> ignoredSet;
    for (const QString& k : AppSettings::instance().ignoredConflictKeys()) {
        ignoredSet.insert(QtSessionBridge::fromQString(k));
    }

    int ignoredTotal = 0;
    for (const auto& c : allConflicts_) {
        const bool isIgnored = ignoredSet.count(c.conflictKey) > 0;
        if (isIgnored) {
            ++ignoredTotal;
            if (!showIgnored) {
                continue;
            }
        }
        if (typeFilter >= 0 && static_cast<int>(c.type) != typeFilter) {
            continue;
        }
        if (!lineFilter.empty()) {
            const bool secMatch = !c.sectionId.empty() && lineSections.count(c.sectionId) > 0;
            const bool stMatch = !c.stationId.empty() && lineStations.count(c.stationId) > 0;
            if (!secMatch && !stMatch) {
                continue;
            }
        }
        if (!trainFilter.empty() && c.trainA != trainFilter && c.trainB != trainFilter) {
            continue;
        }
        filteredConflicts_.push_back(c);
    }

    table_->setRowCount(static_cast<int>(filteredConflicts_.size()));
    for (int i = 0; i < static_cast<int>(filteredConflicts_.size()); ++i) {
        const auto& c = filteredConflicts_[static_cast<std::size_t>(i)];
        const bool isIgnored = ignoredSet.count(c.conflictKey) > 0;

        QString typeText = conflictTypeDisplay(c.type);
        if (isIgnored) {
            typeText = QStringLiteral("[已忽略] ") + typeText;
        }
        auto* typeItem = new QTableWidgetItem(typeText);
        typeItem->setData(Qt::UserRole, QtSessionBridge::toQString(c.conflictKey));
        typeItem->setForeground(QBrush(isIgnored ? QColor(QStringLiteral("#64748B"))
                                                 : conflictTypeColor(c.type)));
        table_->setItem(i, 0, typeItem);

        auto* locItem = new QTableWidgetItem(formatLocationLabel(c));
        auto* trAItem = new QTableWidgetItem(formatTrainName(c.trainA));
        auto* trBItem = new QTableWidgetItem(formatTrainName(c.trainB));
        auto* timeItem = new QTableWidgetItem(formatTimeWindow(c.startSeconds, c.endSeconds));
        timeItem->setTextAlignment(Qt::AlignCenter);
        auto* descItem = new QTableWidgetItem(QtSessionBridge::toQString(c.description));

        if (isIgnored) {
            const QBrush muted(QColor(QStringLiteral("#64748B")));
            locItem->setForeground(muted);
            trAItem->setForeground(muted);
            trBItem->setForeground(muted);
            timeItem->setForeground(muted);
            descItem->setForeground(muted);
        }

        table_->setItem(i, 1, locItem);
        table_->setItem(i, 2, trAItem);
        table_->setItem(i, 3, trBItem);
        table_->setItem(i, 4, timeItem);
        table_->setItem(i, 5, descItem);
    }

    const int activeTotal = static_cast<int>(allConflicts_.size()) - ignoredTotal;
    summaryLabel_->setText(
        QStringLiteral("当前显示 %1 条 · 全网活跃冲突 %2 条 · 已忽略 %3 条")
            .arg(filteredConflicts_.size())
            .arg(activeTotal)
            .arg(ignoredTotal));
    clearIgnoredBtn_->setEnabled(!AppSettings::instance().ignoredConflictKeys().isEmpty());
    updateButtonStates();
}

void GlobalConflictPanel::updateButtonStates() {
    const auto sel = selectedConflict();
    const bool hasSel = sel.has_value();
    toggleIgnoreBtn_->setEnabled(hasSel);
    assistFixBtn_->setEnabled(hasSel);
    if (hasSel) {
        const QString keyQ = QtSessionBridge::toQString(sel->conflictKey);
        const bool isIgnored = AppSettings::instance().ignoredConflictKeys().contains(keyQ);
        toggleIgnoreBtn_->setText(isIgnored ? QStringLiteral("恢复选中冲突")
                                            : QStringLiteral("忽略选中冲突"));
    } else {
        toggleIgnoreBtn_->setText(QStringLiteral("忽略/恢复选中冲突"));
    }
}

std::optional<logic::GlobalConflict> GlobalConflictPanel::selectedConflict() const {
    const int row = table_->currentRow();
    if (row < 0 || row >= static_cast<int>(filteredConflicts_.size())) {
        return std::nullopt;
    }
    return filteredConflicts_[static_cast<std::size_t>(row)];
}

bool GlobalConflictPanel::toggleIgnoreSelected() {
    const auto sel = selectedConflict();
    if (!sel.has_value()) {
        return false;
    }
    const QString keyQ = QtSessionBridge::toQString(sel->conflictKey);
    QStringList keys = AppSettings::instance().ignoredConflictKeys();
    if (keys.contains(keyQ)) {
        keys.removeAll(keyQ);
        AppSettings::instance().setIgnoredConflictKeys(keys);
    } else {
        AppSettings::instance().addIgnoredConflictKey(keyQ);
    }
    return true;
}

bool GlobalConflictPanel::openAssistFixForSelected() {
    if (!bridge_) {
        return false;
    }
    const auto sel = selectedConflict();
    if (!sel.has_value()) {
        return false;
    }
    AssistFixDialog dlg(bridge_, *sel, currentScanOptions(), this);
    return dlg.exec() == QDialog::Accepted;
}

void GlobalConflictPanel::onDataChanged(const std::vector<core::DataChangedEvent>& events) {
    if (!bridge_) {
        return;
    }
    if (!hasScanned_) {
        refreshAll();
        return;
    }

    bool needFullScan = false;
    bool needRepopulateCombos = false;
    bool needTableRefresh = false;

    std::unordered_set<core::SectionID> affectedSections;
    std::unordered_set<core::StationID> affectedStations;
    std::unordered_set<core::TrainID> dirtyTrainIds;

    const auto& doc = bridge_->document();
    const bool checkPlatforms = platformOverlapCheck_->isChecked();

    auto collectTrainScope = [&](const core::TrainID& tid) {
        dirtyTrainIds.insert(tid);
        for (const auto& c : allConflicts_) {
            if (c.trainA == tid || c.trainB == tid) {
                if (!c.sectionId.empty()) {
                    affectedSections.insert(c.sectionId);
                }
                if (!c.stationId.empty()) {
                    affectedStations.insert(c.stationId);
                }
            }
        }
        auto it = doc.trains.find(tid);
        if (it != doc.trains.end() && !it->second.isTemplateOnly) {
            for (const auto& secId : it->second.route.sectionIds) {
                affectedSections.insert(secId);
            }
            if (checkPlatforms) {
                for (const auto& occ : it->second.route.occurrences) {
                    affectedStations.insert(occ.stationId);
                }
            }
        }
    };

    for (const auto& ev : events) {
        switch (ev.entity) {
            case core::DataChangedEvent::EntityType::SectionNet:
                needFullScan = true;
                break;
            case core::DataChangedEvent::EntityType::Section:
                if (ev.change == core::DataChangedEvent::ChangeType::Created ||
                    ev.change == core::DataChangedEvent::ChangeType::Deleted) {
                    needFullScan = true;
                } else {
                    affectedSections.insert(ev.entityId);
                    // 若列车路径经过该区间，区间基准时分变化可能影响同趟车未填时刻 Pass 站线性插值
                    for (const auto& [tid, tr] : doc.trains) {
                        (void)tid;
                        if (tr.isTemplateOnly) {
                            continue;
                        }
                        if (std::find(tr.route.sectionIds.begin(), tr.route.sectionIds.end(),
                                      ev.entityId) != tr.route.sectionIds.end()) {
                            for (const auto& sid : tr.route.sectionIds) {
                                affectedSections.insert(sid);
                            }
                        }
                    }
                }
                break;
            case core::DataChangedEvent::EntityType::Station:
                if (ev.change == core::DataChangedEvent::ChangeType::Deleted) {
                    needFullScan = true;
                } else if (ev.change == core::DataChangedEvent::ChangeType::Modified) {
                    needTableRefresh = true;
                }
                break;
            case core::DataChangedEvent::EntityType::Line:
                needRepopulateCombos = true;
                needTableRefresh = true;
                break;
            case core::DataChangedEvent::EntityType::Train:
                needRepopulateCombos = true;
                if (ev.change == core::DataChangedEvent::ChangeType::Deleted) {
                    needFullScan = true;
                } else {
                    collectTrainScope(ev.entityId);
                }
                break;
            case core::DataChangedEvent::EntityType::Schedule:
                collectTrainScope(ev.entityId);
                break;
            case core::DataChangedEvent::EntityType::StationLevelConfig:
            case core::DataChangedEvent::EntityType::TrainType:
            case core::DataChangedEvent::EntityType::Layout:
            case core::DataChangedEvent::EntityType::DiagramConfig:
            case core::DataChangedEvent::EntityType::TrainNumberRange:
            case core::DataChangedEvent::EntityType::ProjectDefaults:
            case core::DataChangedEvent::EntityType::NimbySyncBinding:
                break;
        }
        if (needFullScan) {
            break;
        }
    }

    if (needFullScan) {
        refreshAll();
        return;
    }

    const bool hasIncrementalScope = !affectedSections.empty() ||
                                     (checkPlatforms && !affectedStations.empty()) ||
                                     !dirtyTrainIds.empty();
    if (hasIncrementalScope) {
        allConflicts_.erase(
            std::remove_if(allConflicts_.begin(), allConflicts_.end(),
                           [&](const logic::GlobalConflict& c) {
                               if (!c.sectionId.empty() && affectedSections.count(c.sectionId) > 0) {
                                   return true;
                               }
                               if (checkPlatforms && !c.stationId.empty() &&
                                   affectedStations.count(c.stationId) > 0) {
                                   return true;
                               }
                               return dirtyTrainIds.count(c.trainA) > 0 ||
                                      dirtyTrainIds.count(c.trainB) > 0;
                           }),
            allConflicts_.end());

        const auto incremental = logic::ConflictChecker::checkSections(
            doc, affectedSections, affectedStations, currentScanOptions());

        std::unordered_set<std::string> existingKeys;
        existingKeys.reserve(allConflicts_.size() + incremental.size());
        for (const auto& c : allConflicts_) {
            existingKeys.insert(c.conflictKey);
        }
        for (const auto& c : incremental) {
            if (existingKeys.insert(c.conflictKey).second) {
                allConflicts_.push_back(c);
            }
        }
        sortConflictsDeterministically(allConflicts_);
        needTableRefresh = true;
    }

    if (needRepopulateCombos) {
        repopulateFilterCombos();
    }
    if (needTableRefresh || needRepopulateCombos) {
        applyFilterAndPopulateTable();
    }
}

void GlobalConflictPanel::onDocumentReset() {
    refreshAll();
}

void GlobalConflictPanel::onSettingsChanged() {
    applyFilterAndPopulateTable();
}

void GlobalConflictPanel::onFilterChanged() {
    if (populatingFilters_) {
        return;
    }
    applyFilterAndPopulateTable();
}

void GlobalConflictPanel::onPlatformCheckToggled(bool checked) {
    (void)checked;
    refreshAll();
}

void GlobalConflictPanel::onCellDoubleClicked(int row, int col) {
    (void)col;
    if (row < 0 || row >= static_cast<int>(filteredConflicts_.size())) {
        return;
    }
    const auto& c = filteredConflicts_[static_cast<std::size_t>(row)];
    emit jumpToConflictRequested(QtSessionBridge::toQString(c.trainA),
                                 QtSessionBridge::toQString(c.sectionId),
                                 QtSessionBridge::toQString(c.occA));
}

void GlobalConflictPanel::onSelectionChanged() {
    updateButtonStates();
}

void GlobalConflictPanel::onToggleIgnoreClicked() {
    toggleIgnoreSelected();
}

void GlobalConflictPanel::onAssistFixClicked() {
    openAssistFixForSelected();
}

void GlobalConflictPanel::onClearIgnoredClicked() {
    AppSettings::instance().clearIgnoredConflictKeys();
}

// ============================================================================
// MeetingTableDialog
// ============================================================================

MeetingTableDialog::MeetingTableDialog(QtSessionBridge* bridge, QWidget* parent)
    : QDialog(parent), bridge_(bridge) {
    setWindowTitle(QStringLiteral("单线交会与越行分析表"));
    resize(980, 600);
    buildUi();
    repopulateLineCombo();
    refresh();

    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, &MeetingTableDialog::onDataChanged);
        connect(bridge_, &QtSessionBridge::documentReset,
                this, &MeetingTableDialog::onDocumentReset);
    }
}

void MeetingTableDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 10);
    root->setSpacing(8);

    auto* topBar = new QHBoxLayout();
    topBar->addWidget(new QLabel(QStringLiteral("分析范围:"), this));
    lineCombo_ = new QComboBox(this);
    lineCombo_->setMinimumWidth(220);
    topBar->addWidget(lineCombo_);

    topBar->addSpacing(12);
    topBar->addWidget(new QLabel(QStringLiteral("最小可会车车站等级:"), this));
    minLevelSpin_ = new QSpinBox(this);
    minLevelSpin_->setRange(core::StationLevelConfig::kMinLevel,
                            core::StationLevelConfig::kMaxLevel);
    minLevelSpin_->setValue(0);
    minLevelSpin_->setPrefix(QStringLiteral("Lv "));
    topBar->addWidget(minLevelSpin_);

    topBar->addStretch(1);
    refreshBtn_ = new QPushButton(QStringLiteral("重新分析"), this);
    topBar->addWidget(refreshBtn_);
    root->addLayout(topBar);

    table_ = new QTableWidget(this);
    table_->setColumnCount(7);
    table_->setHorizontalHeaderLabels({
        QStringLiteral("事件类型"),
        QStringLiteral("时刻"),
        QStringLiteral("位置 (车站/区间)"),
        QStringLiteral("列车 A"),
        QStringLiteral("列车 B"),
        QStringLiteral("事件摘要"),
        QStringLiteral("推荐会车/避让站"),
    });
    table_->verticalHeader()->setVisible(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    auto* hdr = table_->horizontalHeader();
    hdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(5, QHeaderView::Stretch);
    hdr->setSectionResizeMode(6, QHeaderView::Stretch);
    root->addWidget(table_, 1);

    auto* footer = new QHBoxLayout();
    summaryLabel_ = new QLabel(this);
    summaryLabel_->setStyleSheet(QStringLiteral("color: #334155; font-size: 12px;"));
    assistFixBtn_ = new QPushButton(QStringLiteral("智能消解选中冲突..."), this);
    assistFixBtn_->setEnabled(false);
    auto* closeBtn = new QPushButton(QStringLiteral("关闭"), this);

    footer->addWidget(summaryLabel_, 1);
    footer->addWidget(assistFixBtn_);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    connect(lineCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MeetingTableDialog::onControlsChanged);
    connect(minLevelSpin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, &MeetingTableDialog::onControlsChanged);
    connect(refreshBtn_, &QPushButton::clicked, this, &MeetingTableDialog::refresh);
    connect(table_, &QTableWidget::cellDoubleClicked,
            this, &MeetingTableDialog::onCellDoubleClicked);
    connect(table_, &QTableWidget::itemSelectionChanged,
            this, &MeetingTableDialog::onSelectionChanged);
    connect(assistFixBtn_, &QPushButton::clicked,
            this, &MeetingTableDialog::onAssistFixClicked);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
}

int MeetingTableDialog::rowCount() const {
    return table_->rowCount();
}

void MeetingTableDialog::repopulateLineCombo() {
    populating_ = true;
    const QString prev = lineCombo_->currentData().toString();
    lineCombo_->clear();
    lineCombo_->addItem(QStringLiteral("全部单线区间"), QString());

    if (bridge_) {
        std::vector<const core::Line*> lines;
        const auto& lineMap = bridge_->document().railwayNetwork.lines();
        lines.reserve(lineMap.size());
        for (const auto& [lid, ln] : lineMap) {
            (void)lid;
            lines.push_back(&ln);
        }
        std::sort(lines.begin(), lines.end(),
                  [](const core::Line* a, const core::Line* b) {
                      if (a->name != b->name) {
                          return a->name < b->name;
                      }
                      return a->id < b->id;
                  });
        for (const core::Line* ln : lines) {
            const QString label = ln->name.empty() ? QtSessionBridge::toQString(ln->id)
                                                   : QtSessionBridge::toQString(ln->name);
            lineCombo_->addItem(label, QtSessionBridge::toQString(ln->id));
        }
    }

    const int idx = lineCombo_->findData(prev);
    lineCombo_->setCurrentIndex(idx >= 0 ? idx : 0);
    populating_ = false;
}

void MeetingTableDialog::refresh() {
    rows_.clear();
    if (!bridge_) {
        populateTable();
        return;
    }

    const auto& doc = bridge_->document();
    const int minLv = minLevelSpin_->value();
    const core::LineID selectedLine =
        QtSessionBridge::fromQString(lineCombo_->currentData().toString());

    if (!selectedLine.empty()) {
        auto res = logic::MeetingAnalyzer::analyzeLine(doc, selectedLine, minLv);
        if (res.success) {
            rows_ = std::move(res.value);
        }
    } else {
        std::unordered_set<core::SectionID> coveredSections;
        std::vector<core::LineID> lineIds;
        lineIds.reserve(doc.railwayNetwork.lines().size());
        for (const auto& [lid, ln] : doc.railwayNetwork.lines()) {
            (void)ln;
            lineIds.push_back(lid);
        }
        std::sort(lineIds.begin(), lineIds.end());

        for (const auto& lid : lineIds) {
            if (const core::Line* ln = doc.railwayNetwork.getLine(lid)) {
                coveredSections.insert(ln->sectionIds.begin(), ln->sectionIds.end());
            }
            auto res = logic::MeetingAnalyzer::analyzeLine(doc, lid, minLv);
            if (res.success) {
                rows_.insert(rows_.end(), res.value.begin(), res.value.end());
            }
        }

        // 对未包含在任何逻辑线路中的独立单线区间，按双站走廊补齐分析
        for (const auto& [secId, sec] : doc.railwayNetwork.sections()) {
            if (coveredSections.count(secId) > 0) {
                continue;
            }
            const core::SectionNet* net = doc.railwayNetwork.getSectionNet(sec.sectionNetId);
            const bool isSingle = (sec.direction == core::SectionDirection::Bidirectional) ||
                                  (net != nullptr && !net->isDoubleLine);
            if (!isSingle) {
                continue;
            }
            auto extra = logic::MeetingAnalyzer::analyzeCorridor(
                doc, {sec.startStationId, sec.endStationId}, {secId}, minLv);
            rows_.insert(rows_.end(), extra.begin(), extra.end());
        }

        // 去重与统一排序
        std::sort(rows_.begin(), rows_.end(),
                  [](const logic::MeetingAnalysisRow& a, const logic::MeetingAnalysisRow& b) {
                      return std::tie(a.timeSeconds, a.kind, a.sectionId, a.stationId, a.trainA, a.trainB) <
                             std::tie(b.timeSeconds, b.kind, b.sectionId, b.stationId, b.trainA, b.trainB);
                  });
        rows_.erase(
            std::unique(rows_.begin(), rows_.end(),
                        [](const logic::MeetingAnalysisRow& a, const logic::MeetingAnalysisRow& b) {
                            return a.kind == b.kind &&
                                   a.sectionId == b.sectionId &&
                                   a.stationId == b.stationId &&
                                   a.trainA == b.trainA &&
                                   a.trainB == b.trainB &&
                                   a.timeSeconds == b.timeSeconds;
                        }),
            rows_.end());
    }

    populateTable();
}

QString MeetingTableDialog::formatTrainName(const core::TrainID& trainId) const {
    if (!bridge_) {
        return QtSessionBridge::toQString(trainId);
    }
    return trainDisplayLabel(bridge_->document(), trainId);
}

QString MeetingTableDialog::formatCandidateStations(const logic::MeetingAnalysisRow& row) const {
    if (row.candidateStations.empty()) {
        return (row.kind == logic::MeetingEventKind::SectionCollision)
                   ? QStringLiteral("无满足等级条件的邻近会车站")
                   : QStringLiteral("-");
    }

    QStringList parts;
    for (const auto& cand : row.candidateStations) {
        const core::TrainID& holdId = cand.trainNeedsHoldIsA ? row.trainA : row.trainB;
        parts.append(QStringLiteral("%1 (Lv%2) · 待避等待 %3s (让 %4)")
                         .arg(QtSessionBridge::toQString(cand.stationName))
                         .arg(cand.stationLevel)
                         .arg(cand.waitSeconds)
                         .arg(formatTrainName(holdId)));
    }
    return parts.join(QStringLiteral("；"));
}

void MeetingTableDialog::populateTable() {
    table_->setRowCount(static_cast<int>(rows_.size()));
    int meetCount = 0;
    int collisionCount = 0;
    int overtakeCount = 0;

    for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
        const auto& r = rows_[static_cast<std::size_t>(i)];

        QString kindLabel;
        QColor kindColor;
        switch (r.kind) {
            case logic::MeetingEventKind::StationMeet:
                kindLabel = QStringLiteral("站内交会");
                kindColor = QColor(QStringLiteral("#0F766E"));
                ++meetCount;
                break;
            case logic::MeetingEventKind::SectionCollision:
                kindLabel = QStringLiteral("区间相撞冲突");
                kindColor = QColor(QStringLiteral("#DC2626"));
                ++collisionCount;
                break;
            case logic::MeetingEventKind::SameDirOvertake:
                kindLabel = QStringLiteral("同向越行");
                kindColor = QColor(QStringLiteral("#D97706"));
                ++overtakeCount;
                break;
        }

        auto* kindItem = new QTableWidgetItem(kindLabel);
        kindItem->setForeground(QBrush(kindColor));
        table_->setItem(i, 0, kindItem);

        const QString tStr = QtSessionBridge::toQString(
            logic::TimeFormatter::formatServiceTime(core::ServiceTime{r.timeSeconds}));
        auto* timeItem = new QTableWidgetItem(tStr);
        timeItem->setTextAlignment(Qt::AlignCenter);
        table_->setItem(i, 1, timeItem);

        QString locStr;
        if (bridge_) {
            const auto& doc = bridge_->document();
            locStr = !r.stationId.empty() ? stationDisplayLabel(doc, r.stationId)
                                          : sectionDisplayLabel(doc, r.sectionId);
        } else {
            locStr = QtSessionBridge::toQString(!r.stationId.empty() ? r.stationId : r.sectionId);
        }
        table_->setItem(i, 2, new QTableWidgetItem(locStr));
        table_->setItem(i, 3, new QTableWidgetItem(formatTrainName(r.trainA)));
        table_->setItem(i, 4, new QTableWidgetItem(formatTrainName(r.trainB)));
        table_->setItem(i, 5, new QTableWidgetItem(QtSessionBridge::toQString(r.summary)));
        table_->setItem(i, 6, new QTableWidgetItem(formatCandidateStations(r)));
    }

    summaryLabel_->setText(
        QStringLiteral("共 %1 条分析记录：站内交会 %2 · 区间相撞冲突 %3 · 同向越行 %4")
            .arg(rows_.size())
            .arg(meetCount)
            .arg(collisionCount)
            .arg(overtakeCount));
    onSelectionChanged();
}

void MeetingTableDialog::onControlsChanged() {
    if (populating_) {
        return;
    }
    refresh();
}

void MeetingTableDialog::onCellDoubleClicked(int row, int col) {
    (void)col;
    if (row < 0 || row >= static_cast<int>(rows_.size())) {
        return;
    }
    const auto& r = rows_[static_cast<std::size_t>(row)];
    emit jumpToConflictRequested(QtSessionBridge::toQString(r.trainA),
                                 QtSessionBridge::toQString(r.sectionId),
                                 QString());
}

void MeetingTableDialog::onSelectionChanged() {
    const int row = table_->currentRow();
    bool canFix = false;
    if (row >= 0 && row < static_cast<int>(rows_.size())) {
        const auto& r = rows_[static_cast<std::size_t>(row)];
        canFix = !r.sectionId.empty() &&
                 (r.kind == logic::MeetingEventKind::SectionCollision ||
                  r.kind == logic::MeetingEventKind::SameDirOvertake);
    }
    assistFixBtn_->setEnabled(canFix);
}

void MeetingTableDialog::onAssistFixClicked() {
    if (!bridge_) {
        return;
    }
    const int row = table_->currentRow();
    if (row < 0 || row >= static_cast<int>(rows_.size())) {
        return;
    }
    const auto& r = rows_[static_cast<std::size_t>(row)];
    if (r.sectionId.empty()) {
        return;
    }

    const auto secConflicts = logic::ConflictChecker::checkSections(
        bridge_->document(), {r.sectionId}, {}, logic::ConflictCheckOptions{});

    std::optional<logic::GlobalConflict> matched;
    for (const auto& c : secConflicts) {
        const bool pairMatch = (c.trainA == r.trainA && c.trainB == r.trainB) ||
                               (c.trainA == r.trainB && c.trainB == r.trainA);
        if (!pairMatch) {
            continue;
        }
        if (r.kind == logic::MeetingEventKind::SectionCollision &&
            c.type == logic::GlobalConflictType::SingleTrackHeadOn) {
            matched = c;
            break;
        }
        if (r.kind == logic::MeetingEventKind::SameDirOvertake &&
            c.type == logic::GlobalConflictType::IllegalOvertake) {
            matched = c;
            break;
        }
    }

    if (!matched.has_value()) {
        QMessageBox::information(this, QStringLiteral("智能消解"),
                                 QStringLiteral("未能在全局冲突扫描中匹配到对应区间冲突（可能为站内正常越行）。"));
        return;
    }

    AssistFixDialog dlg(bridge_, *matched, logic::ConflictCheckOptions{}, this);
    if (dlg.exec() == QDialog::Accepted) {
        refresh();
    }
}

void MeetingTableDialog::onDataChanged(const std::vector<core::DataChangedEvent>& events) {
    (void)events;
    repopulateLineCombo();
    refresh();
}

void MeetingTableDialog::onDocumentReset() {
    repopulateLineCombo();
    refresh();
}

}  // namespace railweave::gui
