#include "support/gui/AssistFixDialog.h"
#include "app/TrainCommands.h"
#include "support/gui/AssistDialogUtils.h"
#include "gui/QtSessionBridge.h"
#include "logic/TimeUtils.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QFont>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QTextEdit>
#include <QVBoxLayout>

namespace railweave::gui {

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


}  // namespace railweave::gui
