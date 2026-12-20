#include "support/gui/MeetingTableDialog.h"
#include "support/gui/AssistDialogUtils.h"
#include "support/gui/AssistFixDialog.h"
#include "gui/QtSessionBridge.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QColor>
#include <QComboBox>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace railweave::gui {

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
