#include "gui/GlobalConflictPanel.h"
#include <QSpinBox>
#include "gui/AppSettings.h"
#include "gui/QtSessionBridge.h"
#include "gui/SupportExtension.h"
#include "logic/TimeUtils.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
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
            return QStringLiteral("同股道/站台冲突");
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
                  if (a.startSeconds != b.startSeconds) return a.startSeconds < b.startSeconds;
                  if (a.endSeconds != b.endSeconds) return a.endSeconds < b.endSeconds;
                  if (a.type != b.type) return static_cast<int>(a.type) < static_cast<int>(b.type);
                  if (a.sectionId != b.sectionId) return a.sectionId < b.sectionId;
                  if (a.stationId != b.stationId) return a.stationId < b.stationId;
                  if (a.trainA != b.trainA) return a.trainA < b.trainA;
                  if (a.trainB != b.trainB) return a.trainB < b.trainB;
                  return a.conflictKey < b.conflictKey;
              });
}

QString conflictWindow(const logic::GlobalConflict& conflict) {
    const bool seconds = conflict.startSeconds % 60 || conflict.endSeconds % 60;
    const auto format = [seconds](int64_t time) {
        return QtSessionBridge::toQString(
            logic::TimeFormatter::formatServiceTime(core::ServiceTime{time}, seconds));
    };
    const auto start = format(conflict.startSeconds);
    return conflict.startSeconds == conflict.endSeconds
        ? start : start + QStringLiteral(" – ") + format(conflict.endSeconds);
}

}  // namespace

// ============================================================================
// GlobalConflictPanel
// ============================================================================

GlobalConflictPanel::GlobalConflictPanel(QtSessionBridge* bridge, QWidget* parent)
    : QWidget(parent), bridge_(bridge) {
    buildUi();
    connectSignals();
    onSettingsChanged();
}

void GlobalConflictPanel::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    auto* filterBar = new QHBoxLayout();
    filterBar->setSpacing(6);

    const bool support = isSupportEditionEnabled();
    levelCombo_ = new QComboBox(this);
    levelCombo_->setObjectName("conflictLevelCombo");
    levelCombo_->addItem(QStringLiteral("轻度（越行/相撞）"), 0);
    if (support) {
        levelCombo_->addItem(QStringLiteral("中度（+追踪间隔）"), 1);
        levelCombo_->addItem(QStringLiteral("重度（+站台冲突）"), 2);
    } else {
        levelCombo_->setEnabled(false);
        levelCombo_->setToolTip(QStringLiteral("Free 版仅提供轻度冲突检测；中度（追踪间隔）与重度（站台冲突）为 Support 版功能"));
    }
    headwaySpin_ = new QSpinBox(this);
    headwaySpin_->setObjectName("conflictHeadwaySpin");
    headwaySpin_->setRange(0, 3600);
    headwaySpin_->setSingleStep(30);
    headwaySpin_->setSuffix(" s");
    headwaySpin_->setToolTip(QStringLiteral("安全追踪间隔，区间要求更高时取较大值"));
    headwaySpin_->setVisible(support);
    filterBar->addWidget(levelCombo_);
    filterBar->addWidget(headwaySpin_);
    typeFilterCombo_ = new QComboBox(this);
    typeFilterCombo_->addItem(QStringLiteral("全部类型"), -1);
    typeFilterCombo_->addItem(QStringLiteral("单线对向相撞"),
                              static_cast<int>(logic::GlobalConflictType::SingleTrackHeadOn));
    if (support) typeFilterCombo_->addItem(QStringLiteral("追踪间隔不足"),
                              static_cast<int>(logic::GlobalConflictType::HeadwayViolation));
    typeFilterCombo_->addItem(QStringLiteral("区间越行"),
                              static_cast<int>(logic::GlobalConflictType::IllegalOvertake));
    if (support) typeFilterCombo_->addItem(QStringLiteral("同股道/站台冲突"),
                              static_cast<int>(logic::GlobalConflictType::PlatformOverlap));

    lineFilterCombo_ = new QComboBox(this);
    lineFilterCombo_->addItem(QStringLiteral("全部线路"), QString());

    trainFilterCombo_ = new QComboBox(this);
    trainFilterCombo_->addItem(QStringLiteral("全部车次"), QString());

    platformOverlapCheck_ = new QCheckBox(QStringLiteral("检测股道/站台重叠"), this);
    showIgnoredCheck_ = new QCheckBox(QStringLiteral("显示已忽略"), this);
    scanNowBtn_ = new QPushButton(QStringLiteral("立即全网扫描"), this);

    filterBar->addWidget(new QLabel(QStringLiteral("类型:"), this));
    filterBar->addWidget(typeFilterCombo_);
    filterBar->addWidget(new QLabel(QStringLiteral("线路:"), this));
    filterBar->addWidget(lineFilterCombo_);
    filterBar->addWidget(new QLabel(QStringLiteral("车次:"), this));
    filterBar->addWidget(trainFilterCombo_);
    platformOverlapCheck_->hide();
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

    detailLabel_ = new QLabel(this);
    detailLabel_->setObjectName(QStringLiteral("conflictDetailLabel"));
    detailLabel_->setTextFormat(Qt::PlainText);
    detailLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    detailLabel_->setWordWrap(true);
    detailLabel_->setStyleSheet(QStringLiteral(
        "color: #7F1D1D; background: #FFF1F2; border-left: 3px solid #DC2626; padding: 4px 7px;"));
    root->addWidget(detailLabel_);

    auto* actionBar = new QHBoxLayout();
    summaryLabel_ = new QLabel(this);
    summaryLabel_->setStyleSheet(QStringLiteral("color: #334155; font-size: 12px;"));
    toggleIgnoreBtn_ = new QPushButton(QStringLiteral("忽略/恢复选中冲突"), this);
    assistFixBtn_ = new QPushButton(QStringLiteral("智能消解..."), this);
    assistFixBtn_->setObjectName(QStringLiteral("assistFixBtn"));
    assistFixBtn_->setVisible(isSupportEditionEnabled());
    clearIgnoredBtn_ = new QPushButton(QStringLiteral("清空已忽略"), this);

    actionBar->addWidget(summaryLabel_, 1);
    addCompareBtn_ = new QPushButton(QStringLiteral("高亮冲突双方"), this);
    addCompareBtn_->setObjectName("addCompareBtn");
    addCompareBtn_->setEnabled(false);
    actionBar->addWidget(addCompareBtn_);
    connect(addCompareBtn_, &QPushButton::clicked, this, [this] {
        const auto selected = selectedConflict();
        if (!selected) return;
        QStringList ids;
        for (const auto& id : {selected->trainA, selected->trainB})
            if (!id.empty()) ids.append(QtSessionBridge::toQString(id));
        ids.removeDuplicates();
        if (!ids.empty()) emit addTrainsToCompareRequested(ids);
    });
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
    if (isSupportEditionEnabled()) {
        connect(levelCombo_, &QComboBox::currentIndexChanged, &AppSettings::instance(),
                &AppSettings::setConflictAnalysisLevel);
        connect(headwaySpin_, &QSpinBox::valueChanged, &AppSettings::instance(),
                &AppSettings::setConflictSafetyHeadwaySeconds);
    }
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
    return AppSettings::instance().conflictOptions();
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
    const auto previous = selectedConflict();
    QSignalBlocker blocker(table_);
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
        auto* timeItem = new QTableWidgetItem(conflictWindow(c));
        timeItem->setTextAlignment(Qt::AlignCenter);
        auto* descItem = new QTableWidgetItem(QtSessionBridge::toQString(c.description));
        descItem->setToolTip(descItem->text());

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
    blocker.unblock();
    if (!previous || !selectConflictByKey(QtSessionBridge::toQString(previous->conflictKey)))
        updateButtonStates();
    emit filteredConflictsChanged();
}

bool GlobalConflictPanel::selectConflictByKey(const QString& conflictKey) {
    const auto key = QtSessionBridge::fromQString(conflictKey);
    const auto it = std::find_if(filteredConflicts_.begin(), filteredConflicts_.end(),
                                 [&key](const auto& c) { return c.conflictKey == key; });
    if (it == filteredConflicts_.end()) return false;
    const int row = static_cast<int>(it - filteredConflicts_.begin());
    table_->setCurrentCell(row, 0, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    table_->scrollToItem(table_->item(row, 0), QAbstractItemView::PositionAtCenter);
    return true;
}

void GlobalConflictPanel::updateButtonStates() {
    const auto sel = selectedConflict();
    const bool hasSel = sel.has_value();
    toggleIgnoreBtn_->setEnabled(hasSel);
    addCompareBtn_->setEnabled(hasSel);
    assistFixBtn_->setEnabled(hasSel);
    detailLabel_->setVisible(hasSel);
    if (hasSel) {
        QString detail = QtSessionBridge::toQString(sel->description);
        if (sel->type == logic::GlobalConflictType::SingleTrackHeadOn) {
            detail = QStringLiteral("%1  ·  单线对向冲突，%2 与 %3 在 %4 的占用时间重叠 %5 秒")
                .arg(conflictWindow(*sel), formatTrainName(sel->trainA), formatTrainName(sel->trainB),
                     formatLocationLabel(*sel)).arg(sel->endSeconds - sel->startSeconds);
        } else if (sel->type != logic::GlobalConflictType::PlatformOverlap) {
            detail.prepend(conflictWindow(*sel) + QStringLiteral("  ·  "));
        }
        detailLabel_->setText(detail);
        const QString keyQ = QtSessionBridge::toQString(sel->conflictKey);
        const bool isIgnored = AppSettings::instance().ignoredConflictKeys().contains(keyQ);
        toggleIgnoreBtn_->setText(isIgnored ? QStringLiteral("恢复选中冲突")
                                            : QStringLiteral("忽略选中冲突"));
    } else {
        detailLabel_->clear();
        toggleIgnoreBtn_->setText(QStringLiteral("忽略/恢复选中冲突"));
    }
}

std::optional<logic::GlobalConflict> GlobalConflictPanel::selectedConflict() const {
    const auto selected = table_->selectionModel()->selectedRows();
    if (selected.isEmpty()) return std::nullopt;
    const int row = selected.front().row();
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
    auto* ext = activeSupportExtension();
    if (!bridge_ || !ext) {
        return false;
    }
    const auto sel = selectedConflict();
    if (!sel.has_value()) {
        return false;
    }
    return ext->openConflictAssistFixDialog(bridge_, *sel, currentScanOptions(), this);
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
    const bool checkPlatforms = currentScanOptions().checkPlatformOverlap;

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
    table_->clearSelection();
    refreshAll();
}

void GlobalConflictPanel::onSettingsChanged() {
    const auto& settings = AppSettings::instance();
    const int level = static_cast<int>(settings.effectiveConflictLevel());
    const int seconds = settings.conflictSafetyHeadwaySeconds();
    if (level != appliedLevel_ || seconds != appliedHeadway_) {
        appliedLevel_ = level;
        appliedHeadway_ = seconds;
        const QSignalBlocker a(levelCombo_), b(headwaySpin_), c(platformOverlapCheck_);
        levelCombo_->setCurrentIndex(level);
        headwaySpin_->setValue(seconds);
        headwaySpin_->setEnabled(level > 0);
        platformOverlapCheck_->setChecked(level == 2);
        refreshAll();
        return;
    }
    applyFilterAndPopulateTable();
}

void GlobalConflictPanel::onFilterChanged() {
    if (populatingFilters_) {
        return;
    }
    applyFilterAndPopulateTable();
}

void GlobalConflictPanel::onPlatformCheckToggled(bool checked) {
    if (isSupportEditionEnabled()) {
        levelCombo_->setCurrentIndex(checked ? 2 : 1);
    } else {
        const QSignalBlocker blocker(platformOverlapCheck_);
        platformOverlapCheck_->setChecked(false);
    }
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


}  // namespace railweave::gui
