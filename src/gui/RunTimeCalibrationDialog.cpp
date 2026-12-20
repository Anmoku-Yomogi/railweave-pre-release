#include "gui/RunTimeCalibrationDialog.h"
#include "app/Commands.h"
#include "gui/QtSessionBridge.h"

#include <QAbstractItemView>
#include <QBrush>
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
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <unordered_set>

namespace railweave::gui {

namespace {

QString formatSecondsText(int64_t sec) {
    return QStringLiteral("%1 (%2s)")
        .arg(QtSessionBridge::formatDuration(core::Duration{sec}))
        .arg(sec);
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


}  // namespace railweave::gui
