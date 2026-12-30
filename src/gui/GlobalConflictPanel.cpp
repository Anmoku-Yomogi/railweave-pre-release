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
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaMethod>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <unordered_set>

namespace topodia::gui {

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
        if (sName.contains(stA) && sName.contains(stB)) return sName;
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

QString conflictWindow(const logic::GlobalConflict& conflict, bool precise = false) {
    const bool seconds = precise || conflict.startSeconds % 60 || conflict.endSeconds % 60;

    const auto format = [seconds](int64_t time) {
        return QtSessionBridge::toQString(
            logic::TimeFormatter::formatServiceTime(core::ServiceTime{time}, seconds));
    };
    const auto start = format(conflict.startSeconds);
    return conflict.startSeconds == conflict.endSeconds
        ? start : start + QStringLiteral("–") + format(conflict.endSeconds);
}

}  // namespace

// ============================================================================
// GlobalConflictPanel
// ============================================================================

GlobalConflictPanel::GlobalConflictPanel(QtSessionBridge* bridge, QWidget* parent, PanelMode mode)
    : QWidget(parent), refreshState_(this, mode, [this] { refreshAll(); }), bridge_(bridge) {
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
    scanNowBtn_ = new QPushButton(QStringLiteral("扫描"), this);
    platformOverlapCheck_->hide();
    levelCombo_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    filterBar->setStretch(0, 1);
    filterBar->addWidget(scanNowBtn_);
    root->addLayout(filterBar);

    auto* filters = new QHBoxLayout;
    for (auto* combo : {typeFilterCombo_, lineFilterCombo_, trainFilterCombo_}) {
        combo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        filters->addWidget(combo, 1);
    }
    root->addLayout(filters);

    table_ = new QTableWidget(this);
    table_->setColumnCount(4);
    table_->setHorizontalHeaderLabels({QStringLiteral("类型"), QStringLiteral("车次"),
                                       QStringLiteral("地点"), QStringLiteral("时段")});
    table_->setWordWrap(false);
    table_->setTextElideMode(Qt::ElideRight);

    table_->verticalHeader()->setVisible(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    auto* hdr = table_->horizontalHeader();
    hdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    hdr->setMinimumSectionSize(24);
    hdr->setSectionResizeMode(1, QHeaderView::Stretch);
    hdr->setSectionResizeMode(2, QHeaderView::Stretch);
    hdr->setSectionResizeMode(3, QHeaderView::ResizeToContents);

    viewportOnlyCheck_ = new QCheckBox(QStringLiteral("只看当前视野"), this);
    viewportOnlyCheck_->setObjectName("conflictViewportOnlyCheck");
    auto* navigation = new QHBoxLayout;
    summaryLabel_ = new QLabel(this);
    summaryLabel_->setObjectName("conflictSummaryLabel");
    summaryLabel_->setWordWrap(true);
    auto* summary = new QHBoxLayout;
    summary->addWidget(summaryLabel_, 1);
    auto* checks = new QVBoxLayout;
    checks->setSpacing(0);
    checks->addWidget(viewportOnlyCheck_);
    checks->addWidget(showIgnoredCheck_);
    summary->addLayout(checks);
    root->addLayout(summary);

    auto button = [this](QHBoxLayout* bar, const char* name, const QString& text) {
        auto* b = new QPushButton(text, this);
        b->setObjectName(name);
        bar->addWidget(b);
        return b;
    };
    prevConflictBtn_ = button(navigation, "prevConflictBtn", QStringLiteral("上一条"));
    nextConflictBtn_ = button(navigation, "nextConflictBtn", QStringLiteral("下一条"));
    locateConflictBtn_ = button(navigation, "locateConflictBtn", QStringLiteral("定位"));
    returnOriginBtn_ = button(navigation, "returnOriginBtn", QStringLiteral("返回原视图"));
    setCanReturnOrigin(false);
    navigation->setSpacing(3);

    auto* empty = new QHBoxLayout;
    emptyLabel_ = new QLabel(this);
    emptyLabel_->setObjectName("conflictEmptyLabel");
    emptyLabel_->setWordWrap(true);
    empty->addStretch();
    empty->addWidget(emptyLabel_);
    emptyAction_ = button(empty, "conflictEmptyAction", {});
    empty->addStretch();
    root->addLayout(empty);
    connect(emptyAction_, &QPushButton::clicked, this, [this] {
        if (!canvasConflicts().empty()) {
            viewportOnlyCheck_->setChecked(false);
            return;
        }
        populatingFilters_ = true;
        typeFilterCombo_->setCurrentIndex(0);
        lineFilterCombo_->setCurrentIndex(0);
        trainFilterCombo_->setCurrentIndex(0);
        if (ignoredTotal_ == static_cast<int>(allConflicts_.size()))
            showIgnoredCheck_->setChecked(true);
        populatingFilters_ = false;
        QSignalBlocker block(viewportOnlyCheck_);
        viewportOnlyCheck_->setChecked(false);
        applyFilterAndPopulateTable();
    });
    root->addWidget(table_, 1);

    detailLabel_ = new QLabel(this);
    detailLabel_->setObjectName(QStringLiteral("conflictDetailLabel"));
    detailLabel_->setTextFormat(Qt::PlainText);
    detailLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    detailLabel_->setWordWrap(true);
    detailLabel_->setStyleSheet(QStringLiteral(
        "color: #7F1D1D; background: #FFF1F2; border-left: 3px solid #DC2626; padding: 4px 7px;"));
    root->addWidget(detailLabel_);
    root->addLayout(navigation);

    auto* actionBar = new QHBoxLayout();
    summaryLabel_->setStyleSheet(QStringLiteral("color: #334155; font-size: 12px;"));
    toggleIgnoreBtn_ = new QPushButton(QStringLiteral("忽略"), this);
    assistFixBtn_ = new QPushButton(QStringLiteral("智能消解…"), this);

    assistFixBtn_->setObjectName(QStringLiteral("assistFixBtn"));
    assistFixBtn_->setVisible(isSupportEditionEnabled());
    clearIgnoredBtn_ = new QPushButton(QStringLiteral("清空忽略"), this);

    adjustTrainABtn_ = button(actionBar, "adjustTrainABtn", QStringLiteral("调整 A"));
    adjustTrainBBtn_ = button(actionBar, "adjustTrainBBtn", QStringLiteral("调整 B"));
    actionBar->setSpacing(3);

    addCompareBtn_ = new QPushButton(QStringLiteral("高亮冲突双方"), this);
    addCompareBtn_->setObjectName("addCompareBtn");
    addCompareBtn_->setEnabled(false);
    actionBar->addWidget(addCompareBtn_);
    exitCompareBtn_ = button(actionBar, "exitCompareBtn", QStringLiteral("退出对比"));
    setCompareActive(false);
    connect(viewportOnlyCheck_, &QCheckBox::toggled, this, &GlobalConflictPanel::populateRows);
    connect(prevConflictBtn_, &QPushButton::clicked, this, &GlobalConflictPanel::selectPreviousConflict);
    connect(nextConflictBtn_, &QPushButton::clicked, this, &GlobalConflictPanel::selectNextConflict);
    connect(returnOriginBtn_, &QPushButton::clicked, this, &GlobalConflictPanel::returnOriginRequested);
    connect(exitCompareBtn_, &QPushButton::clicked, this, &GlobalConflictPanel::exitCompareRequested);
    connect(locateConflictBtn_, &QPushButton::clicked, this, [this] {
        if (auto c = selectedConflict()) emit locateConflictRequested(*c);
    });
    for (auto* b : {adjustTrainABtn_, adjustTrainBBtn_}) {
        connect(b, &QPushButton::clicked, this, [this, b] {
            const auto c = selectedConflict();
            if (!c) return;
            const bool a = b == adjustTrainABtn_;
            emit adjustTrainRequested(QtSessionBridge::toQString(a ? c->trainA : c->trainB),
                                      QtSessionBridge::toQString(a ? c->occA : c->occB),
                                      QtSessionBridge::toQString(c->stationId));
        });
    }
    connect(addCompareBtn_, &QPushButton::clicked, this, [this] {
        const auto selected = selectedConflict();
        if (!selected) return;
        QStringList ids;
        for (const auto& id : {selected->trainA, selected->trainB})
            if (!id.empty()) ids.append(QtSessionBridge::toQString(id));
        ids.removeDuplicates();
        emit compareConflictRequested(*selected);
        if (!ids.empty()) emit addTrainsToCompareRequested(ids);
    });
    root->addLayout(actionBar);
    auto* ignoreBar = new QHBoxLayout;
    ignoreBar->addWidget(toggleIgnoreBtn_);
    ignoreBar->addWidget(assistFixBtn_);
    ignoreBar->addWidget(clearIgnoredBtn_);
    root->addLayout(ignoreBar);
    for (auto* b : {adjustTrainABtn_, adjustTrainBBtn_, addCompareBtn_, exitCompareBtn_,
                    prevConflictBtn_, nextConflictBtn_, locateConflictBtn_, returnOriginBtn_}) {
        b->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        b->setStyleSheet(QStringLiteral("padding: 3px 2px;"));
    }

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
    table_->viewport()->installEventFilter(this);
    connect(table_->verticalScrollBar(), &QScrollBar::valueChanged,
            this, &GlobalConflictPanel::updateVisibleRows);
    connect(toggleIgnoreBtn_, &QPushButton::clicked,
            this, &GlobalConflictPanel::onToggleIgnoreClicked);
    connect(assistFixBtn_, &QPushButton::clicked,
            this, &GlobalConflictPanel::onAssistFixClicked);
    connect(clearIgnoredBtn_, &QPushButton::clicked,
            this, &GlobalConflictPanel::onClearIgnoredClicked);
}

void GlobalConflictPanel::setCanvasActive(bool active) {
    canvasActive_ = active;
}

int GlobalConflictPanel::conflictCount() const {
    refreshState_.ensure();
    return table_->rowCount();
}

logic::ConflictCheckOptions GlobalConflictPanel::currentScanOptions() const {
    return AppSettings::instance().conflictOptions();
}

void GlobalConflictPanel::refreshAll() {
    refreshState_.markClean();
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
        QList<QStandardItem*> rows;
        rows.reserve(trains.size());
        for (const core::Train* tr : trains) {
            const QString label = tr->trainNumber.empty() ? QtSessionBridge::toQString(tr->id)
                                                          : QtSessionBridge::toQString(tr->trainNumber);
            auto* item = new QStandardItem(label);
            item->setData(QtSessionBridge::toQString(tr->id), Qt::UserRole);
            rows.append(item);
        }
        auto* model = qobject_cast<QStandardItemModel*>(trainFilterCombo_->model());
        model->invisibleRootItem()->appendRows(rows);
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
    scopedConflicts_.reset();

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

    ignoredKeys_.clear();
    for (const QString& k : AppSettings::instance().ignoredConflictKeys()) {
        ignoredKeys_.insert(QtSessionBridge::fromQString(k));
    }

    ignoredTotal_ = 0;
    if (typeFilter < 0 && lineFilter.empty() && trainFilter.empty() && ignoredKeys_.empty()) {
        populateRows();
        emit filteredConflictsChanged();
        return;
    }
    auto& scoped = scopedConflicts_.emplace();
    for (const auto& c : allConflicts_) {
        const bool isIgnored = ignoredKeys_.count(c.conflictKey) > 0;
        if (isIgnored) {
            ++ignoredTotal_;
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
        scoped.push_back(c);
    }
    populateRows();
    emit filteredConflictsChanged();
}

void GlobalConflictPanel::populateRows() {
    const int row = table_->currentRow();
    QSignalBlocker blocker(table_);
    {
        QScopedValueRollback updating(updatingRows_, true);
        table_->setRowCount(0);
        cachedBegin_ = cachedEnd_ = 0;
        viewportConflicts_.reset();
        if (viewportOnlyCheck_->isChecked()) {
            auto& visible = viewportConflicts_.emplace();
            for (const auto& c : canvasConflicts())
                if (viewportVisibleKeys_.count(c.conflictKey)) visible.push_back(c);
        }
        table_->setRowCount(static_cast<int>(filteredConflicts().size()));
    }
    updateVisibleRows();
    updateSummary();
    if (!lastSelectedKey_.isEmpty() && !selectConflictByKey(lastSelectedKey_) && conflictCount())
        table_->selectRow(std::clamp(row, 0, conflictCount() - 1));
    blocker.unblock();
    if (conflictCount()) onSelectionChanged();
    else {
        updateButtonStates();
        emit selectedConflictChanged({});
    }
}

bool GlobalConflictPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == table_->viewport() &&
        (event->type() == QEvent::Show || event->type() == QEvent::Resize))
        updateVisibleRows();
    return QWidget::eventFilter(watched, event);
}

void GlobalConflictPanel::updateVisibleRows() {
    if (updatingRows_ || refreshState_.pending() || !conflictCount()) return;
    QScopedValueRollback updating(updatingRows_, true);
    // 保留完整行号及选择模型。只为视口附近生成四列文本、图刷和提示。
    const int first = std::max(0, table_->rowAt(0));
    const int height = table_->viewport()->height();
    const int bottom = table_->rowAt(std::max(0, height - 1));
    const int last = bottom >= first ? bottom
        : std::min(conflictCount() - 1, first + height / std::max(1, table_->rowHeight(first)) + 1);
    if (first >= cachedBegin_ && last < cachedEnd_) return;
    constexpr int buffer = 64;
    const int begin = std::max(0, first - buffer);
    const int end = std::min(conflictCount(), last + 1 + buffer);
    for (int i = cachedBegin_; i < cachedEnd_; ++i) {
        if (i >= begin && i < end) continue;
        for (int col = 0; col < table_->columnCount(); ++col)
            delete table_->takeItem(i, col);
    }
    const auto& conflicts = filteredConflicts();
    for (int i = begin; i < end; ++i) {
        if (i >= cachedBegin_ && i < cachedEnd_) continue;
        const auto& c = conflicts[static_cast<std::size_t>(i)];
        const bool isIgnored = ignoredKeys_.count(c.conflictKey) > 0;

        using Type = logic::GlobalConflictType;
        QString typeText;
        switch (c.type) {
            case Type::SingleTrackHeadOn: typeText = QStringLiteral("对撞"); break;
            case Type::IllegalOvertake: typeText = QStringLiteral("越行"); break;
            case Type::HeadwayViolation: typeText = QStringLiteral("追踪"); break;
            case Type::PlatformOverlap: typeText = QStringLiteral("站台"); break;
        }
        if (isIgnored) typeText.prepend(QStringLiteral("[略]"));

        auto* typeItem = new QTableWidgetItem(typeText);
        typeItem->setData(Qt::UserRole, QtSessionBridge::toQString(c.conflictKey));
        typeItem->setForeground(QBrush(isIgnored ? QColor(QStringLiteral("#64748B"))
                                                 : conflictTypeColor(c.type)));
        typeItem->setToolTip(conflictTypeDisplay(c.type));
        table_->setItem(i, 0, typeItem);

        const auto separator = c.type == Type::SingleTrackHeadOn ? QStringLiteral(" ↔ ") : QStringLiteral(" / ");
        auto* trains = new QTableWidgetItem(formatTrainName(c.trainA) + separator + formatTrainName(c.trainB));
        trains->setToolTip(trains->text());
        const auto location = formatLocationLabel(c);
        auto* place = new QTableWidgetItem(location);
        if (const auto* sec = bridge_->document().railwayNetwork.getSection(c.sectionId)) {
            place->setText(stationDisplayLabel(bridge_->document(), sec->startStationId) + QStringLiteral("–") +
                           stationDisplayLabel(bridge_->document(), sec->endStationId));
        }
        place->setToolTip(location);
        auto* timeItem = new QTableWidgetItem(conflictWindow(c));
        timeItem->setTextAlignment(Qt::AlignCenter);
        timeItem->setToolTip(conflictWindow(c, true) + "\n" + QtSessionBridge::toQString(c.description));
        if (isIgnored) {
            for (auto* item : {trains, place, timeItem}) item->setForeground(typeItem->foreground());
        }
        table_->setItem(i, 1, trains);
        table_->setItem(i, 2, place);
        table_->setItem(i, 3, timeItem);
    }

    cachedBegin_ = begin;
    cachedEnd_ = end;
}

void GlobalConflictPanel::setCanvasVisibility(const std::unordered_set<std::string>& axis,
                                               const std::unordered_set<std::string>& viewport) {
    const bool changed = viewportVisibleKeys_ != viewport;
    axisVisibleKeys_ = axis;
    viewportVisibleKeys_ = viewport;
    if (changed && viewportOnlyCheck_->isChecked()) populateRows();
    else {
        updateSummary();
        updateButtonStates();
    }
}

void GlobalConflictPanel::updateSummary() {
    const int active = static_cast<int>(allConflicts_.size()) - ignoredTotal_;
    QString summary = QStringLiteral("全网活跃 %1 条 · 筛选后 %2 条 · 当前轴可见 %3 条 · 当前视野 %4 条")
        .arg(active).arg(canvasConflicts().size()).arg(axisVisibleKeys_.size()).arg(viewportVisibleKeys_.size());
    if (ignoredTotal_) summary += QStringLiteral(" · 已忽略 %1 条").arg(ignoredTotal_);
    summaryLabel_->setText(summary);
    clearIgnoredBtn_->setEnabled(!AppSettings::instance().ignoredConflictKeys().isEmpty());
    const bool empty = filteredConflicts().empty();
    table_->setVisible(!empty);
    emptyLabel_->setVisible(empty);
    emptyAction_->setVisible(empty && !allConflicts_.empty());
    prevConflictBtn_->setEnabled(!empty);
    nextConflictBtn_->setEnabled(!empty);
    if (!empty) return;
    if (!canvasConflicts().empty()) {
        const auto where = axisVisibleKeys_.empty() ? QStringLiteral("位于其他线路")
            : QStringLiteral("当前轴可见 %1 条").arg(axisVisibleKeys_.size());
        emptyLabel_->setText(QStringLiteral("当前筛选下有 %1 条冲突，但均不在当前视野内（%2）")
                             .arg(canvasConflicts().size()).arg(where));
        emptyAction_->setText(QStringLiteral("显示全部视野"));
    } else if (active || (ignoredTotal_ && showIgnoredCheck_->isChecked())) {
        emptyLabel_->setText(QStringLiteral("全网有 %1 条冲突，已被当前筛选条件隐藏")
                             .arg(active ? active : ignoredTotal_));
        emptyAction_->setText(QStringLiteral("清除筛选"));
    } else if (ignoredTotal_) {
        emptyLabel_->setText(QStringLiteral("存在 %1 条已忽略冲突").arg(ignoredTotal_));
        emptyAction_->setText(QStringLiteral("显示已忽略"));
    } else emptyLabel_->setText(QStringLiteral("当前路网未检测到冲突"));
}

void GlobalConflictPanel::selectPreviousConflict() {
    const int row = selectedConflict() ? table_->currentRow() : 0;
    if (conflictCount()) table_->selectRow((row + conflictCount() - 1) % conflictCount());
}

void GlobalConflictPanel::selectNextConflict() {
    if (conflictCount()) table_->selectRow(selectedConflict() ? (table_->currentRow() + 1) % conflictCount() : 0);
}

void GlobalConflictPanel::setCanReturnOrigin(bool enabled, const QString& label) {
    returnOriginBtn_->setVisible(enabled);
    returnOriginBtn_->setToolTip(label);
}

void GlobalConflictPanel::setCompareActive(bool active) {
    exitCompareBtn_->setVisible(active);
}

const core::Line* GlobalConflictPanel::targetLine(const logic::GlobalConflict& c) const {
    if (!bridge_) return nullptr;
    const core::Line* best = nullptr;
    for (const auto& [id, line] : bridge_->document().railwayNetwork.lines()) {
        const auto contains = [](const auto& values, const auto& key) {
            return !key.empty() && std::find(values.begin(), values.end(), key) != values.end();
        };
        if ((contains(line.sectionIds, c.sectionId) || contains(line.reverseSectionIds, c.sectionId) ||
             contains(line.stationIds, c.stationId)) && (!best || id < best->id))
            best = &line;
    }
    return best;
}

bool GlobalConflictPanel::selectConflictByKey(const QString& conflictKey) {
    const auto key = QtSessionBridge::fromQString(conflictKey);
    const auto& conflicts = filteredConflicts();
    const auto it = std::find_if(conflicts.begin(), conflicts.end(),
                                 [&key](const auto& c) { return c.conflictKey == key; });
    if (it == conflicts.end()) return false;
    const int row = static_cast<int>(it - conflicts.begin());
    table_->setCurrentCell(row, 0, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    table_->scrollTo(table_->model()->index(row, 0), QAbstractItemView::PositionAtCenter);
    return true;
}

void GlobalConflictPanel::updateButtonStates() {
    const auto sel = selectedConflict();
    const bool hasSel = sel.has_value();
    toggleIgnoreBtn_->setEnabled(hasSel);
    addCompareBtn_->setEnabled(hasSel);
    assistFixBtn_->setEnabled(hasSel);
    detailLabel_->setVisible(hasSel);
    for (auto* button : {adjustTrainABtn_, adjustTrainBBtn_, locateConflictBtn_})
        button->setEnabled(hasSel);
    adjustTrainABtn_->setToolTip(sel ? formatTrainName(sel->trainA) : QString());
    adjustTrainBBtn_->setToolTip(sel ? formatTrainName(sel->trainB) : QString());

    if (hasSel) {
        using Type = logic::GlobalConflictType;
        const auto time = [](int64_t t) {
            return QtSessionBridge::toQString(logic::TimeFormatter::formatServiceTime(core::ServiceTime{t}, true));
        };
        const bool platform = sel->type == Type::PlatformOverlap;
        QString detail = conflictTypeDisplay(sel->type) + " · " + formatLocationLabel(*sel);
        if (platform)
            detail += (sel->byTrackId ? QStringLiteral(" · 同股道 ") : QStringLiteral(" · 同站台 "))
                      + QtSessionBridge::toQString(sel->trackLabel);
        const auto verb = platform ? QStringLiteral("停靠") : QStringLiteral("占用");
        detail += QStringLiteral(" · %1 %2 %3–%4 · %5 %2 %6–%7")
            .arg(formatTrainName(sel->trainA), verb, time(sel->trainAStartSeconds), time(sel->trainAEndSeconds),
                 formatTrainName(sel->trainB), time(sel->trainBStartSeconds), time(sel->trainBEndSeconds));
        if (sel->type == Type::HeadwayViolation)
            detail += QStringLiteral(" · 实际间隔 %1 秒 · 要求间隔 %2 秒 · 缺少 %3 秒")
                .arg(sel->actualGapSeconds).arg(sel->requiredGapSeconds).arg(sel->requiredGapSeconds - sel->actualGapSeconds);
        else detail += QStringLiteral(" · 重叠 %1 秒").arg(sel->overlapSeconds);
        if (!axisVisibleKeys_.count(sel->conflictKey)) {
            const auto* line = targetLine(*sel);
            const auto target = line ? QtSessionBridge::toQString(line->name.empty() ? line->id : line->name)
                                     : formatTrainName(sel->trainA) + QStringLiteral(" 路径");
            detail += QStringLiteral("【位于其他线路：%1，点击“定位到冲突”将切换纵轴】").arg(target);
        } else if (!viewportVisibleKeys_.count(sel->conflictKey))
            detail += QStringLiteral("【位于当前视野外，点击“定位到冲突”查看】");
        if (sel->type == Type::SingleTrackHeadOn && bridge_) {
            if (auto* ext = activeSupportExtension()) {
                const QString hint = ext->summarizeConflictMeetingHint(bridge_->document(), *sel);
                if (!hint.isEmpty()) detail += QLatin1Char('\n') + hint;
            }
        }
        detailLabel_->setText(detail);
        const QString keyQ = QtSessionBridge::toQString(sel->conflictKey);
        const bool isIgnored = AppSettings::instance().ignoredConflictKeys().contains(keyQ);
        toggleIgnoreBtn_->setText(isIgnored ? QStringLiteral("恢复") : QStringLiteral("忽略"));

    } else {
        detailLabel_->clear();
        toggleIgnoreBtn_->setText(QStringLiteral("忽略"));
    }
}

std::optional<logic::GlobalConflict> GlobalConflictPanel::selectedConflict() const {
    refreshState_.ensure();
    const auto selected = table_->selectionModel()->selectedRows();
    if (selected.isEmpty()) return std::nullopt;
    const int row = selected.front().row();
    if (row < 0 || row >= static_cast<int>(filteredConflicts().size())) {
        return std::nullopt;
    }
    return filteredConflicts()[static_cast<std::size_t>(row)];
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
    if (isSignalConnected(QMetaMethod::fromSignal(&GlobalConflictPanel::assistFixRequested))) {
        assistKey_ = sel->conflictKey;
        assistRow_ = table_->currentRow();
        emit assistFixRequested(*sel, currentScanOptions());
        return true;
    }
    return ext->openConflictAssistFixDialog(bridge_, *sel, currentScanOptions(), this);
}

bool GlobalConflictPanel::selectNextUnresolvedConflictAfter(const std::string& previousKey) {
    int start = previousKey == assistKey_ ? assistRow_ : table_->currentRow();
    assistKey_.clear();
    assistRow_ = -1;
    for (int i = 0; i < conflictCount(); ++i)
        if (filteredConflicts()[i].conflictKey == previousKey) start = i + 1;
    int last = -1;
    for (int i = 0; i < conflictCount(); ++i) {
        const auto& key = filteredConflicts()[i].conflictKey;
        if (key == previousKey || ignoredKeys_.count(key)) continue;
        last = i;
        if (i >= start) break;
    }
    if (last >= 0)
        return selectConflictByKey(QtSessionBridge::toQString(filteredConflicts()[last].conflictKey));
    table_->clearSelection();
    lastSelectedKey_.clear();
    return false;
}

void GlobalConflictPanel::onDataChanged(const std::vector<core::DataChangedEvent>& events) {
    if (!bridge_) {
        return;
    }
    if (!canvasActive_ && refreshState_.deferred()) {
        using Entity = core::DataChangedEvent::EntityType;
        for (const auto& event : events) {
            if (event.entity == Entity::Train || event.entity == Entity::Schedule ||
                event.entity == Entity::SectionNet || event.entity == Entity::Section ||
                event.entity == Entity::Station || event.entity == Entity::Line) {
                refreshState_.request();
                break;
            }
        }
        return;
    }
    if (!hasScanned_ || refreshState_.pending()) {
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
    assistKey_.clear();
    assistRow_ = -1;
    lastSelectedKey_.clear();
    {
        const QSignalBlocker blocker(table_);
        table_->clearSelection();
    }
    if (canvasActive_) refreshAll();
    else refreshState_.request();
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
        if (canvasActive_) refreshAll();
        else refreshState_.request();
        return;
    }
    if (refreshState_.pending()) return;
    const auto ignored = settings.ignoredConflictKeys();
    if (ignored.size() != static_cast<qsizetype>(ignoredKeys_.size()) ||
        std::any_of(ignored.cbegin(), ignored.cend(), [this](const QString& key) {
            return !ignoredKeys_.count(QtSessionBridge::fromQString(key));
        })) applyFilterAndPopulateTable();
}

void GlobalConflictPanel::onFilterChanged() {
    if (populatingFilters_ || refreshState_.pending()) {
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
    if (row < 0 || row >= static_cast<int>(filteredConflicts().size())) {
        return;
    }
    const auto& c = filteredConflicts()[static_cast<std::size_t>(row)];
    emit jumpToConflictRequested(QtSessionBridge::toQString(c.trainA),
                                 QtSessionBridge::toQString(c.sectionId),
                                 QtSessionBridge::toQString(c.occA));
}

void GlobalConflictPanel::onSelectionChanged() {
    const auto sel = selectedConflict();
    lastSelectedKey_ = sel ? QtSessionBridge::toQString(sel->conflictKey) : QString{};
    updateButtonStates();
    emit selectedConflictChanged(lastSelectedKey_);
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

}  // namespace topodia::gui
