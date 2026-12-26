#include "support/gui/AssistFixDialog.h"
#include "app/TrainCommands.h"
#include "support/gui/AssistDialogUtils.h"
#include "gui/QtSessionBridge.h"
#include "logic/TimeUtils.h"
#include "logic/DiagramService.h"
#include <QListWidget>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <unordered_set>
#include <algorithm>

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
    resetConstraints();
    recomputeProposals();
}

AssistFixDialog::AssistFixDialog(const SupportAssistFixHost& host,
                                 const logic::GlobalConflict& conflict,
                                 const logic::ConflictCheckOptions& checkOpts)
    : QDialog(host.parentWindow, Qt::Tool), bridge_(host.bridge), conflict_(conflict),
      checkOpts_(checkOpts) {
    setObjectName(QStringLiteral("assistFixDialog"));
    setWindowTitle(QStringLiteral("智能冲突消解辅助"));
    setModal(false);
    setWindowModality(Qt::NonModal);
    resize(660, 520);
    buildUi();
    statusLabel_->setWordWrap(true);
    detailPreview_->setMaximumHeight(72);
    auto* root = static_cast<QVBoxLayout*>(layout());
    auto* alert = new QHBoxLayout;
    staleBannerLabel_ = new QLabel(
        QStringLiteral("外部数据已变动，当前候选方案已失效，请重新计算或关闭"), this);
    staleBannerLabel_->setObjectName("assistStaleBanner");
    staleBannerLabel_->setStyleSheet("background:#ffedd5;color:#9a3412;padding:5px");
    recomputeBtn_ = new QPushButton(QStringLiteral("重新计算"), this);
    recomputeBtn_->setObjectName("assistRecomputeBtn");
    alert->addWidget(staleBannerLabel_, 1);
    alert->addWidget(recomputeBtn_);
    root->insertLayout(1, alert);
    conflictDiffSummaryLabel_ = new QLabel(this);
    conflictDiffSummaryLabel_->setObjectName("assistConflictDiffSummary");
    conflictDiffList_ = new QListWidget(this);
    conflictDiffList_->setObjectName("assistConflictDiffList");
    root->insertWidget(root->count() - 1, conflictDiffSummaryLabel_);
    root->insertWidget(root->count() - 1, conflictDiffList_, 1);
    connect(conflictDiffList_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        const int row = conflictDiffList_->row(item);
        if (host_.locateConflict && row >= 0 && row < int(displayedConflicts_.size()))
            host_.locateConflict(displayedConflicts_[row]);
    });
    connect(recomputeBtn_, &QPushButton::clicked, this, &AssistFixDialog::recomputeProposals);
    setHost(host);
    setTargetConflict(conflict, checkOpts);
}

void AssistFixDialog::setHost(const SupportAssistFixHost& host) {
    clearPreview();
    if (host_.bridge) disconnect(host_.bridge, nullptr, this, nullptr);
    host_ = host;
    bridge_ = host.bridge;
    if (!bridge_) return;
    connect(bridge_, &QtSessionBridge::documentReset, this, [this] {
        proposals_.clear();
        proposalTable_->setRowCount(0);
        reject();
    });
    connect(bridge_, &QtSessionBridge::dataChanged, this,
            [this](const std::vector<core::DataChangedEvent>& events) {
        if (applyingProposal_ || proposalsStale_ || !isVisible()) return;
        using Entity = core::DataChangedEvent::EntityType;
        for (const auto& ev : events) {
            if (ev.entity != Entity::Train && ev.entity != Entity::Schedule &&
                ev.entity != Entity::Section && ev.entity != Entity::Station &&
                ev.entity != Entity::Line && ev.entity != Entity::SectionNet) continue;
            proposalsStale_ = true;
            staleBannerLabel_->show();
            recomputeBtn_->show();
            statusLabel_->clear();
            onProposalSelectionChanged();
            break;
        }
    });
}

void AssistFixDialog::setTargetConflict(const logic::GlobalConflict& conflict,
                                        const logic::ConflictCheckOptions& checkOpts) {
    conflict_ = conflict;
    checkOpts_ = checkOpts;
    proposalsStale_ = false;
    bannerLabel_->setText(formatConflictBanner());
    resetConstraints();
    recomputeProposals();
}

AssistFixDialog::~AssistFixDialog() {
    clearPreview();
}

void AssistFixDialog::done(int result) {
    clearPreview();
    QDialog::done(result);
}

void AssistFixDialog::clearPreview() {
    if (!conflictDiffList_) return;
    displayedConflicts_.clear();
    conflictDiffList_->clear();
    conflictDiffSummaryLabel_->clear();
    if (previewActive_ && host_.clearPreview) host_.clearPreview();
    previewActive_ = false;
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
    lockTrainACheck_ = new QCheckBox(lockGroup);
    lockTrainBCheck_ = new QCheckBox(lockGroup);
    lockLayout->addWidget(lockTrainACheck_);
    lockLayout->addWidget(lockTrainBCheck_);
    lockLayout->addStretch(1);
    root->addWidget(lockGroup);

    nimbyCompatCheck_ = new QCheckBox(
        QStringLiteral("NIMBY 写回兼容模式（按线路模板 / 排班指令联动）"), this);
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
    applyBtn_->setObjectName("applyBtn");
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

void AssistFixDialog::resetConstraints() {
    const QSignalBlocker a(lockTrainACheck_), b(lockTrainBCheck_), n(nimbyCompatCheck_);
    lockTrainACheck_->setText(QStringLiteral("锁定 %1").arg(formatTrainTitle(conflict_.trainA)));
    lockTrainBCheck_->setText(QStringLiteral("锁定 %1").arg(formatTrainTitle(conflict_.trainB)));
    lockTrainACheck_->setChecked(false);
    lockTrainBCheck_->setChecked(false);
    lockTrainACheck_->setEnabled(true);
    nimbyCompatCheck_->setEnabled(true);
    lockTrainBCheck_->setEnabled(conflict_.trainA != conflict_.trainB);
    auto isNimby = [this](const core::TrainID& id) {
        const auto& trains = bridge_->document().trains;
        auto it = trains.find(id);
        return it != trains.end() && it->second.nimbySource.has_value();
    };
    const bool compat = bridge_ && (isNimby(conflict_.trainA) || isNimby(conflict_.trainB));
    nimbyCompatCheck_->setChecked(compat);
    nimbyCompatCheck_->setVisible(compat);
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
    const QSignalBlocker blocker(proposalTable_);
    proposals_.clear();
    proposalTable_->setRowCount(0);
    detailPreview_->clear();
    applyBtn_->setEnabled(false);
    if (staleBannerLabel_) {
        staleBannerLabel_->hide();
        recomputeBtn_->hide();
    }
    if (proposalsStale_ && bridge_) {
        proposalsStale_ = false;
        const auto current = logic::ConflictChecker::checkAll(bridge_->document(), checkOpts_);
        auto match = std::find_if(current.begin(), current.end(), [this](const auto& c) {
            return c.conflictKey == conflict_.conflictKey;
        });
        if (match == current.end()) {
            statusLabel_->setText(QStringLiteral("原冲突已不存在，请从冲突列表重新选择。"));
            lockTrainACheck_->setEnabled(false);
            lockTrainBCheck_->setEnabled(false);
            nimbyCompatCheck_->setEnabled(false);
            return;
        }
        conflict_ = *match;
        lockTrainACheck_->setEnabled(true);
        lockTrainBCheck_->setEnabled(conflict_.trainA != conflict_.trainB);
        nimbyCompatCheck_->setEnabled(true);
        bannerLabel_->setText(formatConflictBanner());
    }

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
        clearPreview();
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
    if (!bridge_ || proposalsStale_ || applyingProposal_ ||
        index < 0 || index >= static_cast<int>(proposals_.size())) {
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

    QScopedValueRollback<bool> applying(applyingProposal_, true);
    app::BatchUpdateGuard guard(bridge_->session());
    const auto res = bridge_->execute(std::move(macro), false);
    return res.success;
}

void AssistFixDialog::onLockChanged() {
    if (!proposalsStale_) recomputeProposals();
}

std::vector<logic::SchedulePreviewOverride> AssistFixDialog::buildPreviewOverrides(
    const logic::FixProposal& prop) const {
    std::vector<logic::SchedulePreviewOverride> overrides;
    std::unordered_set<core::TrainID> seen;
    for (const auto& edit : prop.edits) {
        if (seen.insert(edit.trainId).second)
            overrides.push_back({edit.trainId, edit.updatedSchedule});
    }
    for (const auto& edit : prop.edits) {
        auto expanded = logic::DiagramService::expandPreviewWithSyncedChildren(
            bridge_->document(), edit.trainId, edit.updatedSchedule);
        for (auto& child : expanded)
            if (seen.insert(child.trainId).second) overrides.push_back(std::move(child));
    }
    return overrides;
}

void AssistFixDialog::showDiff(const logic::ScheduleConflictDiff& diff) {
    conflictDiffSummaryLabel_->setText(QStringLiteral("预计消除 %1 条 · 新增 %2 条 · 仍存在 %3 条")
        .arg(diff.resolved.size()).arg(diff.introduced.size()).arg(diff.persisting.size()));
    conflictDiffList_->clear();
    displayedConflicts_.clear();
    const auto& doc = bridge_->document();
    auto append = [&](const auto& group, const QString& tag, const QColor& color) {
        for (const auto& c : group) {
            const auto place = c.sectionId.empty() ? stationDisplayLabel(doc, c.stationId)
                                                   : sectionDisplayLabel(doc, c.sectionId);
            const auto text = QStringLiteral("[%1] %2 · %3 · %4 / %5 · %6")
                .arg(tag, conflictTypeDisplay(c.type), place, formatTrainTitle(c.trainA),
                     formatTrainTitle(c.trainB), formatTimeWindow(c.startSeconds, c.endSeconds));
            auto* item = new QListWidgetItem(text, conflictDiffList_);
            item->setForeground(QBrush(color));
            item->setToolTip(text);
            displayedConflicts_.push_back(c);
        }
    };
    append(diff.resolved, QStringLiteral("消除"), QColor("#0F766E"));
    append(diff.introduced, QStringLiteral("新增"), QColor("#DC2626"));
    append(diff.persisting, QStringLiteral("仍存在"), palette().text().color());
}

void AssistFixDialog::onProposalSelectionChanged() {
    const int row = proposalTable_->currentRow();
    if (proposalsStale_ || row < 0 || row >= static_cast<int>(proposals_.size()) ||
        !proposalTable_->selectionModel()->isRowSelected(row)) {
        clearPreview();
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
    if (conflictDiffList_) {
        const auto overrides = buildPreviewOverrides(prop);
        const auto diff = logic::ConflictChecker::compareSchedulePreview(
            bridge_->document(), overrides, checkOpts_);
        showDiff(diff);
        if (host_.applyPreview) {
            previewActive_ = true;
            host_.applyPreview(overrides, diff, QtSessionBridge::toQString(prop.title));
        }
    }
}

void AssistFixDialog::onApplyClicked() {
    if (proposalsStale_ || !applyBtn_->isEnabled()) return;
    const int row = proposalTable_->currentRow();
    if (applyProposalAt(row)) {
        clearPreview();
        if (host_.onProposalApplied) host_.onProposalApplied(conflict_.conflictKey);
        accept();
    } else {
        QMessageBox::warning(this, QStringLiteral("应用失败"),
                             QStringLiteral("无法应用所选消解方案，请检查列车时刻表状态。"));
    }
}


}  // namespace railweave::gui
