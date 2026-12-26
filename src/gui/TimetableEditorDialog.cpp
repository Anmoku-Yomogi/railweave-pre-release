#include "gui/TrackPickerDialog.h"
#include "gui/TimetableEditorDialog.h"
#include <QSignalBlocker>
#include "gui/TimetableIssues.h"

#include "gui/GuiUtils.h"
#include "app/TrainCommands.h"
#include "gui/AppSettings.h"
#include "gui/QtSessionBridge.h"
#include "logic/TimetableService.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QResizeEvent>
#include <QShortcut>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cstdio>
#include <set>
#include <unordered_map>

namespace railweave::gui {

namespace {

class ScheduleTable final : public QTableWidget {
public:
    using QTableWidget::QTableWidget;

    void fitColumns() {
        const QFontMetrics fm = fontMetrics();
        const int unit = fm.horizontalAdvance(QStringLiteral("站"));
        const int time = fm.horizontalAdvance(QStringLiteral("88:88:88(+10)")) + 18;
        const int duration = fm.horizontalAdvance(QStringLiteral("888:88:88")) + 18;
        int widths[] = {std::max(44, fm.horizontalAdvance(QStringLiteral("8888")) + 12),
                        unit * 7 + 16, unit * 5 + 18, unit * 4 + 28,
                        time, time, duration, std::max(duration, 6 * unit + 18), 4 * unit + 12};
        int spare = viewport()->width();
        for (int width : widths) spare -= width;
        // Share the extra width between the station, times, durations and platform.
        const int share = std::max(0, spare) / 7;
        widths[1] += 2 * share;
        for (int col = 4; col <= 8; ++col) widths[col] += share;
        for (int col = 0; col < 9; ++col) setColumnWidth(col, widths[col]);
        verticalHeader()->setDefaultSectionSize(std::max(30, fm.height() + 14));
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QTableWidget::resizeEvent(event);
        if (columnCount() == 9 && event->size().width() != event->oldSize().width()) fitColumns();
    }
};

using timetable::validationText;

QString completenessText(logic::TimetableCompleteness comp) {
    switch (comp) {
        case logic::TimetableCompleteness::Empty:
            return QStringLiteral("空白");
        case logic::TimetableCompleteness::Partial:
            return QStringLiteral("部分完成");
        case logic::TimetableCompleteness::Complete:
            return QStringLiteral("完整");
    }
    return QStringLiteral("未知");
}

QString stopTypeDisplayText(core::StopType st) {
    switch (st) {
        case core::StopType::Stop:
            return QStringLiteral("停车");
        case core::StopType::Pass:
            return QStringLiteral("通过");
        case core::StopType::None:
            return QStringLiteral("无");
    }
    return QStringLiteral("无");
}

QString contrastTextColor(const QColor& bg) {
    const double luminance = (0.299 * bg.red() + 0.587 * bg.green() + 0.114 * bg.blue()) / 255.0;
    return (luminance < 0.55) ? QStringLiteral("#FFFFFF") : QStringLiteral("#111827");
}

QString stationName(const core::ProjectDocument& doc, const core::ScheduleRecord& rec) {
    const auto* st = doc.railwayNetwork.getStation(rec.stationId);
    return QtSessionBridge::toQString(st ? st->name : rec.stationId);
}

QString times(const core::ScheduleRecord& rec) {
    auto format = [](const auto& t) {
        return t ? QtSessionBridge::toQString(logic::TimeFormatter::formatServiceTime(
            *t, true, logic::CrossMidnightStyle::Extended24)) : QString("—");
    };
    return QString("到 %1 / 发 %2").arg(format(rec.arrivalTime), format(rec.departureTime));
}

bool sameRecord(const core::ScheduleRecord& a, const core::ScheduleRecord& b) {
    return a.occurrenceId == b.occurrenceId && a.stationId == b.stationId &&
           a.stopType == b.stopType && a.arrivalTime == b.arrivalTime &&
           a.departureTime == b.departureTime && a.trackId == b.trackId && a.platform == b.platform;
}

bool schedulesEqual(const core::Schedule& a, const core::Schedule& b) {
    return std::equal(a.records.begin(), a.records.end(), b.records.begin(), b.records.end(), sameRecord);
}

QString buildScheduleDiffSummary(const core::ProjectDocument& doc, const core::Schedule& draft,
                                 const core::Schedule& latest) {
    auto describe = [&](const auto& r) {
        return QString("%1 %2 %3 股道 %4 站台 %5").arg(stationName(doc,r), stopTypeDisplayText(r.stopType),
            times(r), QtSessionBridge::toQString(r.trackId.value_or("")), QtSessionBridge::toQString(r.platform));
    };
    QStringList lines;
    int count = 0;
    for (size_t i = 0; i < std::max(draft.records.size(), latest.records.size()); ++i) {
        const auto* a = i < draft.records.size() ? &draft.records[i] : nullptr;
        const auto* b = i < latest.records.size() ? &latest.records[i] : nullptr;
        if (a && b && sameRecord(*a,*b)) continue;
        if (++count <= 8)
            lines << QString("%1. 草稿 %2  |  外部 %3").arg(i+1)
                .arg(a ? describe(*a) : QString("无"), b ? describe(*b) : QString("无"));
    }
    return QString("外部时刻表已更新，与草稿有 %1 处差异").arg(count) +
           (lines.isEmpty() ? QString() : "\n" + lines.join("\n"));
}

bool confirm(QWidget* parent, const QString& name, const QString& title, const QString& text) {
    QMessageBox box(QMessageBox::Question, title, text, QMessageBox::Yes | QMessageBox::Cancel, parent);
    box.setTextFormat(Qt::PlainText);
    box.setObjectName(name);
    box.setDefaultButton(QMessageBox::Cancel);
    return box.exec() == QMessageBox::Yes;
}

int syncedChildren(const core::ProjectDocument& doc, const core::TrainID& id) {
    return std::count_if(doc.trains.begin(), doc.trains.end(), [&](const auto& entry) {
        return entry.first != id && entry.second.baseTrainId == id && entry.second.syncWithBase;
    });
}

void convertUntimedIntermediateStopsToPass(const core::RailwayNetwork& net,
                                           core::Schedule& schedule) {
    const std::size_t n = schedule.records.size();
    if (n < 3) return;
    std::optional<std::size_t> firstTimed;
    std::optional<std::size_t> lastTimed;
    std::size_t timedCount = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const auto& rec = schedule.records[i];
        if (rec.arrivalTime.has_value() || rec.departureTime.has_value()) {
            if (!firstTimed.has_value()) firstTimed = i;
            lastTimed = i;
            ++timedCount;
        }
    }
    if (timedCount < 2 || !firstTimed.has_value() || !lastTimed.has_value() ||
        *lastTimed <= *firstTimed + 1) {
        return;
    }
    for (std::size_t i = *firstTimed + 1; i < *lastTimed; ++i) {
        auto& rec = schedule.records[i];
        if (rec.stopType != core::StopType::Stop) continue;
        if (rec.arrivalTime.has_value() || rec.departureTime.has_value()) continue;
        if (rec.trackId.has_value() || !rec.platform.empty()) continue;
        const auto* st = net.getStation(rec.stationId);
        if (st && st->isSignalBox()) continue;
        rec.stopType = core::StopType::Pass;
        logic::TimetableService::normalizeRecord(rec, false, false);
    }
}

std::size_t cascadeTailNoneFromLastTimedStop(core::Schedule& schedule, std::size_t idx) {
    const std::size_t n = schedule.records.size();
    if (n == 0 || idx + 1 != n) return 0;
    std::optional<std::size_t> lastStopIdx;
    for (std::size_t i = idx; i > 0; --i) {
        const auto& rec = schedule.records[i - 1];
        if (rec.stopType == core::StopType::Stop &&
            (rec.arrivalTime.has_value() || rec.departureTime.has_value())) {
            lastStopIdx = i - 1;
            break;
        }
    }
    if (!lastStopIdx.has_value()) {
        auto& lastRec = schedule.records[idx];
        lastRec.stopType = core::StopType::None;
        lastRec.arrivalTime = std::nullopt;
        lastRec.departureTime = std::nullopt;
        lastRec.trackId.reset();
        lastRec.platform.clear();
        logic::TimetableService::normalizeRecord(lastRec, false, true);
        return 0;
    }
    std::size_t extraCleared = 0;
    for (std::size_t i = *lastStopIdx + 1; i < n; ++i) {
        auto& rec = schedule.records[i];
        rec.stopType = core::StopType::None;
        rec.arrivalTime = std::nullopt;
        rec.departureTime = std::nullopt;
        rec.trackId.reset();
        rec.platform.clear();
        logic::TimetableService::normalizeRecord(rec, false, i + 1 == n);
        if (i < idx) {
            ++extraCleared;
        }
    }
    return extraCleared;
}

class StopTypeComboBox final : public QComboBox {
public:
    StopTypeComboBox(QCheckBox* wheelSwitchCheck, QWidget* parent = nullptr)
        : QComboBox(parent), wheelSwitchCheck_(wheelSwitchCheck) {
        setFocusPolicy(Qt::StrongFocus);
    }

protected:
    void wheelEvent(QWheelEvent* event) override {
        if (view() && view()->isVisible()) {
            QComboBox::wheelEvent(event);
            return;
        }
        const bool enabled = wheelSwitchCheck_ && wheelSwitchCheck_->isChecked();
        if (!enabled) {
            event->ignore();
            return;
        }
        int delta = event->angleDelta().y();
        if (delta == 0) {
            delta = event->pixelDelta().y();
        }
        event->accept();
        const int n = count();
        if (delta != 0 && n > 1) {
            const int cur = currentIndex();
            const int step = (delta > 0) ? -1 : 1;
            const int nextIdx = (cur + step + n) % n;
            if (nextIdx != cur) {
                setCurrentIndex(nextIdx);
            }
        }
    }

private:
    QCheckBox* wheelSwitchCheck_ = nullptr;
};

}  // namespace

TimetableEditorDialog::TimetableEditorDialog(QtSessionBridge* bridge,
                                             const core::TrainID& trainId,
                                             QWidget* parent)
    : QDialog(parent), bridge_(bridge), trainId_(trainId) {
    setWindowTitle(QStringLiteral("列车时刻表编辑器"));
    resize(1040, 640);
    buildUi();
    loadDraftFromDocument();

    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, &TimetableEditorDialog::onDataChanged);
        connect(bridge_, &QtSessionBridge::documentReset,
                this, &TimetableEditorDialog::onDocumentReset);
    }

    refresh();
}

void TimetableEditorDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 10);
    root->setSpacing(8);

    // --- 1. 顶部信息与状态栏 ---
    auto* headerRow = new QHBoxLayout();
    headerRow->setSpacing(8);

    trainBadgeLabel_ = new QLabel(this);
    trainBadgeLabel_->setAlignment(Qt::AlignCenter);
    trainBadgeLabel_->setMinimumWidth(36);
    trainBadgeLabel_->setStyleSheet(QStringLiteral(
        "padding: 3px 8px; border-radius: 4px; font-weight: bold; background: #475569; color: #FFFFFF;"));

    trainInfoLabel_ = new QLabel(this);
    QFont infoFont = trainInfoLabel_->font();
    infoFont.setPointSize(11);
    infoFont.setBold(true);
    trainInfoLabel_->setFont(infoFont);

    summaryLabel_ = new QLabel(this);
    summaryLabel_->setStyleSheet(QStringLiteral("color: #374151;"));

    exceed24Badge_ = new QLabel(QStringLiteral(">24h"), this);
    exceed24Badge_->setToolTip(QStringLiteral("总历时超过 24 小时"));
    exceed24Badge_->setStyleSheet(QStringLiteral(
        "padding: 2px 6px; border-radius: 4px; font-weight: bold; "
        "background: #FEF3C7; color: #92400E; border: 1px solid #F59E0B;"));
    exceed24Badge_->hide();

    crossMidnightCombo_ = new QComboBox(this);
    crossMidnightCombo_->addItem(QStringLiteral("24:30"),
                                 static_cast<int>(logic::CrossMidnightStyle::Extended24));
    crossMidnightCombo_->addItem(QStringLiteral("00:30(+1)"),
                                 static_cast<int>(logic::CrossMidnightStyle::DaySuffix));
    {
        const int defCmIdx = crossMidnightCombo_->findData(
            static_cast<int>(AppSettings::instance().defaultCrossMidnightStyle()));
        if (defCmIdx >= 0) {
            crossMidnightCombo_->setCurrentIndex(defCmIdx);
        }
    }
    crossMidnightCombo_->setToolTip(QStringLiteral("跨午夜时刻显示风格"));
    connect(crossMidnightCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &TimetableEditorDialog::onCrossMidnightStyleChanged);

    showSecondsCheck_ = new QCheckBox(QStringLiteral("显示秒"), this);
    showSecondsCheck_->setChecked(AppSettings::instance().defaultShowSeconds());
    showSecondsCheck_->setToolTip(QStringLiteral("始终以 HH:mm:ss 格式显示时刻"));
    connect(showSecondsCheck_, &QCheckBox::toggled,
            this, &TimetableEditorDialog::onCrossMidnightStyleChanged);

    initSkeletonBtn_ = new QToolButton(this);
    initSkeletonBtn_->setObjectName("initSkeletonBtn");
    initSkeletonBtn_->setText("初始化");
    initSkeletonBtn_->setAutoRaise(true);
    initSkeletonBtn_->setPopupMode(QToolButton::InstantPopup);
    initSkeletonBtn_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    auto* initMenu = new QMenu(initSkeletonBtn_);
    struct InitOption {
        QString label;
        logic::ScheduleInitMode mode;
    };
    const InitOption options[] = {
        {QStringLiteral("全部置空"), logic::ScheduleInitMode::Blank},
        {QStringLiteral("仅首末站停车"), logic::ScheduleInitMode::EndpointsOnly},
        {QStringLiteral("全站停车"), logic::ScheduleInitMode::AllStop},
        {QStringLiteral("按车站等级停站"), logic::ScheduleInitMode::ByStationLevel},
    };
    for (const auto& opt : options) {
        QAction* act = initMenu->addAction(opt.label);
        const int modeInt = static_cast<int>(opt.mode);
        connect(act, &QAction::triggered, this, [this, modeInt]() {
            applyInitializeMode(modeInt);
        });
    }
    initSkeletonBtn_->setMenu(initMenu);

    editTrainNumberRangeBtn_ = new QPushButton(QStringLiteral("车次信息/种别…"), this);
    editTrainNumberRangeBtn_->setObjectName(QStringLiteral("editTrainNumberRangeBtn"));
    editTrainNumberRangeBtn_->setToolTip(QStringLiteral("编辑当前车次的种别、所属号段、车次号与名称"));
    connect(editTrainNumberRangeBtn_, &QPushButton::clicked,
            this, &TimetableEditorDialog::onEditTrainNumberRange);

    headerRow->addWidget(trainBadgeLabel_);
    headerRow->addWidget(trainInfoLabel_);
    headerRow->addWidget(editTrainNumberRangeBtn_);
    headerRow->addSpacing(8);
    headerRow->addWidget(summaryLabel_, 1);
    headerRow->addWidget(exceed24Badge_);
    viewBase_ = new QPushButton("查看基底", this);
    viewBase_->setObjectName("viewBaseTrainBtn");
    headerRow->addWidget(viewBase_);
    connect(viewBase_, &QPushButton::clicked, this, [this] {
        emit openTrainTimetableRequested(viewBase_->property("baseId").toString(), {});
    });
    root->addLayout(headerRow);

    nimbyHintLabel_ = new QLabel(this);
    nimbyHintLabel_->setWordWrap(true);
    nimbyHintLabel_->hide();
    root->addWidget(nimbyHintLabel_);

    // --- 2. 批处理操作栏 ---
    auto* batchRow = new QHBoxLayout();
    batchRow->setSpacing(6);

    cascadeCheck_ = new QCheckBox(QStringLiteral("联动后续时刻"), this);
    cascadeCheck_->setChecked(true);
    cascadeCheck_->setToolTip(QStringLiteral("修改停站时长或区间运行时分时，自动平移后续各站时刻"));

    cascadeCheck_->setObjectName("cascadeCheck");
    stopsOnlyCheck_ = new QCheckBox(QStringLiteral("仅看停车站"), this);
    stopsOnlyCheck_->setObjectName(QStringLiteral("stopsOnlyCheck"));
    stopsOnlyCheck_->setToolTip(QStringLiteral("保留原站序。平移、插值和联动仍按完整线路计算。"));
    batchRow->addWidget(stopsOnlyCheck_);
    batchRow->addWidget(cascadeCheck_);
    batchRow->addWidget(crossMidnightCombo_);
    batchRow->addWidget(showSecondsCheck_);
    wheelStopSwitchCheck_ = new QCheckBox(QStringLiteral("滚轮切停站"), this);
    wheelStopSwitchCheck_->setObjectName(QStringLiteral("wheelStopSwitchCheck"));
    wheelStopSwitchCheck_->setToolTip(QStringLiteral(
        "开启后，在停站类型列滚动鼠标滚轮可快捷切换停车/通过/无；关闭时滚轮仅滚动表格防误触"));
    wheelStopSwitchCheck_->setChecked(AppSettings::instance().timetableWheelSwitchStopType());
    connect(wheelStopSwitchCheck_, &QCheckBox::toggled, this, [](bool checked) {
        AppSettings::instance().setTimetableWheelSwitchStopType(checked);
    });
    batchRow->addWidget(wheelStopSwitchCheck_);
    batchRow->addStretch();
    auto menu = [&](QString name, QString title) {
        auto button = new QToolButton(this);
        button->setObjectName(name);
        button->setText(title);
        button->setPopupMode(QToolButton::InstantPopup);
        button->setMenu(new QMenu(button));
        batchRow->addWidget(button);
        return button->menu();
    };
    auto batch = menu("batchAdjustBtn", "批量调整");
    batch->addAction("平移时刻…", this, &TimetableEditorDialog::onShiftSchedule);
    batch->addAction("统一停站时长…", this, &TimetableEditorDialog::onUniformDwell);
    batch->addAction("线性插值补时", this, &TimetableEditorDialog::onInterpolateLinear)
        ->setToolTip("补齐所选区间内的时刻，含隐藏站。未选区间时应用于全程。");
    auto exchange = menu("dataExchangeBtn", "数据交换");
    exchange->addAction("复制所选行时刻 (Ctrl+C)", this, &TimetableEditorDialog::copySelectedTimes);
    pasteTsvAction_ = exchange->addAction("粘贴 TSV…", this, &TimetableEditorDialog::onPasteTsv);
    exchange->addAction("导出 CSV…", this, &TimetableEditorDialog::onExportCsv);
    auto divider = new QFrame(this);
    divider->setFrameShape(QFrame::VLine);
    batchRow->addWidget(divider);
    batchRow->addWidget(initSkeletonBtn_);
    root->addLayout(batchRow);
    revealBar_ = timetable::revealBar(this, [this] {
        tempRevealedOccurrences_.clear();
        applyStopFilter();
    });
    root->addWidget(revealBar_);
    conflictBanner_ = new QWidget(this);
    conflictBanner_->setObjectName("draftConflictBanner");
    auto conflictRow = new QHBoxLayout(conflictBanner_);
    conflictText_ = new QLabel(conflictBanner_);
    conflictText_->setTextFormat(Qt::PlainText);
    conflictText_->setWordWrap(true);
    conflictText_->setStyleSheet("background:#FEF3C7;color:#78350F;padding:4px");
    conflictRow->addWidget(conflictText_, 1);
    auto keep = new QPushButton("保留当前草稿", conflictBanner_);
    keep->setObjectName("keepDraftBtn");
    auto reload = new QPushButton("放弃草稿并加载最新", conflictBanner_);
    reload->setObjectName("reloadLatestBtn");
    conflictRow->addWidget(keep);
    conflictRow->addWidget(reload);
    connect(keep, &QPushButton::clicked, this, [this] {
        baseDocumentSchedule_ = bridge_->document().trains.at(trainId_).schedule;
        updateConflict();
    });
    connect(reload, &QPushButton::clicked, this, &TimetableEditorDialog::discardUnsavedChanges);
    root->addWidget(conflictBanner_);
    conflictBanner_->hide();

    // --- 3. 时刻表电子表格 ---
    auto* schedule = new ScheduleTable(this);
    table_ = schedule;
    table_->setColumnCount(9);
    table_->setHorizontalHeaderLabels({
        QStringLiteral("序"),
        QStringLiteral("车站"),
        QStringLiteral("等级"),
        QStringLiteral("停站类型"),
        QStringLiteral("到达时刻"),
        QStringLiteral("出发时刻"),
        QStringLiteral("停站时长"),
        QStringLiteral("区间运行时分"),
        QStringLiteral("股道/站台"),
    });
    table_->verticalHeader()->setVisible(false);
    table_->setAlternatingRowColors(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table_->setEditTriggers(QAbstractItemView::DoubleClicked |
                              QAbstractItemView::EditKeyPressed |
                              QAbstractItemView::AnyKeyPressed);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);

    table_->setWordWrap(false);
    table_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    schedule->fitColumns();
    connect(stopsOnlyCheck_, &QCheckBox::toggled, this, &TimetableEditorDialog::applyStopFilter);
    auto* copy = new QShortcut(QKeySequence::Copy, table_);
    copy->setContext(Qt::WidgetShortcut);
    connect(copy, &QShortcut::activated, this, &TimetableEditorDialog::copySelectedTimes);
    table_->setToolTip(QStringLiteral("Ctrl+C 复制所选行的到达、出发时刻和停站类型"));

    connect(table_, &QTableWidget::itemChanged,
            this, &TimetableEditorDialog::onTableItemChanged);
    connect(table_, &QTableWidget::cellClicked,
            this, &TimetableEditorDialog::onTableCellClicked);
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int row, int col) {
        if (col == 8) pickTrack(row);
    });
    connect(table_, &QTableWidget::customContextMenuRequested,
            this, &TimetableEditorDialog::onTableContextMenuRequested);

    root->addWidget(table_, 1);
    auto panel = new QWidget(this);
    panel->setObjectName("issueListPanel");
    auto layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0,0,0,0);
    issueTree_ = new QTreeWidget(panel);
    issueTree_->setObjectName("validationIssueTree");
    issueTree_->setMaximumHeight(120);
    layout->addWidget(issueTree_);
    root->addWidget(panel);
    connect(issueTree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) {
        if (!item->parent()) return;
        auto occ = QtSessionBridge::fromQString(item->data(0, Qt::UserRole).toString());
        if (!occ.empty()) focusField(occ, item->data(0, Qt::UserRole+1).toInt());
    });

    // --- 4. 底部内联校验/提示状态栏与手动保存按钮 ---
    auto* footerRow = new QHBoxLayout();
    statusLabel_ = new QLabel(QStringLiteral("就绪"), this);
    statusLabel_->setWordWrap(true);

    saveBtn_ = new QPushButton(QStringLiteral("保存修改 (Ctrl+S)"), this);
    saveBtn_->setEnabled(false);
    connect(saveBtn_, &QPushButton::clicked, this, [this]() { saveChanges(); });

    closeBtn_ = new QPushButton(QStringLiteral("关闭"), this);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::close);

    auto* saveShortcut = new QShortcut(QKeySequence::Save, this);
    connect(saveShortcut, &QShortcut::activated, this, [this]() { saveChanges(); });

    footerRow->addWidget(statusLabel_, 1);
    footerRow->addWidget(saveBtn_);
    footerRow->addWidget(closeBtn_);
    root->addLayout(footerRow);
}

void TimetableEditorDialog::loadDraftFromDocument() {
    if (!bridge_) {
        draftSchedule_ = core::Schedule{};
        draftLoaded_ = false;
        dirty_ = false;
        return;
    }
    const auto& doc = bridge_->document();
    auto trIt = doc.trains.find(trainId_);
    if (trIt == doc.trains.end()) {
        draftSchedule_ = core::Schedule{};
        draftLoaded_ = false;
        dirty_ = false;
        return;
    }
    draftSchedule_ = trIt->second.schedule;
    baseDocumentSchedule_ = draftSchedule_;
    draftLoaded_ = true;
    dirty_ = false;
}

void TimetableEditorDialog::markDraftDirty(const QString& hintText) {
    dirty_ = true;
    refresh();
    if (!hintText.isEmpty()) {
        setStatusWarning(hintText + QStringLiteral("（尚未保存）"), false);
    }
}

void TimetableEditorDialog::updateConflict() {
    const auto& doc = bridge_->document();
    auto it = doc.trains.find(trainId_);
    hasExternalConflict_ = dirty_ && it != doc.trains.end() &&
                           !schedulesEqual(baseDocumentSchedule_, it->second.schedule);
    if (hasExternalConflict_)
        conflictText_->setText(buildScheduleDiffSummary(doc, draftSchedule_, it->second.schedule));
    conflictBanner_->setVisible(hasExternalConflict_);
}

bool TimetableEditorDialog::saveChanges() {
    if (!bridge_) {
        return false;
    }
    if (!dirty_) {
        return true;
    }
    updateConflict();
    if (hasExternalConflict_) {
        QMessageBox box(QMessageBox::Warning, "外部修改", conflictText_->text(), QMessageBox::Cancel, this);
        box.setTextFormat(Qt::PlainText);
        box.setObjectName("draftConflictSaveDialog");
        auto overwrite = box.addButton("覆盖保存当前草稿", QMessageBox::AcceptRole);
        auto reload = box.addButton("放弃草稿加载最新", QMessageBox::DestructiveRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.exec();
        if (box.clickedButton() == reload) {
            discardUnsavedChanges();
            return true;
        }
        if (box.clickedButton() != overwrite) return false;
    }
    const int count = syncedChildren(bridge_->document(), trainId_);
    if (count && !confirm(this, "baseImpactConfirmDialog", "保存基底车次",
                         QString("当前车次为基底车次，保存后将同步影响 %1 趟随基底同步的派生班次").arg(count)))
        return false;
    ScopedBoolGuard saving(savingSelf_);
    auto cmd = std::make_unique<app::ModifyScheduleCommand>(
        trainId_, draftSchedule_, "保存时刻表修改");
    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        setStatusWarning(QtSessionBridge::toQString(res.errorMessage), true);
        return false;
    }
    dirty_ = false;
    loadDraftFromDocument();
    refresh();
    setStatusWarning(QStringLiteral("时刻表修改已保存"), false);
    return true;
}

void TimetableEditorDialog::discardUnsavedChanges() {
    dirty_ = false;
    loadDraftFromDocument();
    refresh();
}

bool TimetableEditorDialog::confirmCloseWithUnsavedPrompt() {
    if (!dirty_) {
        return true;
    }
    QMessageBox box(this);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(QStringLiteral("未保存的修改"));
    box.setText(QStringLiteral("当前车次时刻表有未保存的修改，是否在退出前保存？"));
    QPushButton* btnSave = box.addButton(QStringLiteral("保存并关闭"), QMessageBox::AcceptRole);
    QPushButton* btnDiscard = box.addButton(QStringLiteral("不保存"), QMessageBox::DestructiveRole);
    QPushButton* btnCancel = box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(btnSave);
    box.exec();

    QAbstractButton* clicked = box.clickedButton();
    if (clicked == btnCancel || clicked == nullptr) {
        return false;
    }
    if (clicked == btnSave) {
        return saveChanges();
    }
    if (clicked == btnDiscard) {
        discardUnsavedChanges();
        return true;
    }
    return false;
}

void TimetableEditorDialog::closeEvent(QCloseEvent* event) {
    if (confirmCloseWithUnsavedPrompt()) {
        event->accept();
    } else {
        event->ignore();
    }
}

void TimetableEditorDialog::reject() {
    if (confirmCloseWithUnsavedPrompt()) {
        QDialog::reject();
    }
}

logic::CrossMidnightStyle TimetableEditorDialog::currentTimeStyle() const {
    if (!crossMidnightCombo_) {
        return logic::CrossMidnightStyle::Extended24;
    }
    return static_cast<logic::CrossMidnightStyle>(crossMidnightCombo_->currentData().toInt());
}

QString TimetableEditorDialog::formatTimeCell(const std::optional<core::ServiceTime>& t,
                                              bool includeSeconds) const {
    if (!t.has_value()) {
        return QString();
    }
    const bool needSec = includeSeconds || (t->seconds % 60 != 0);
    return QtSessionBridge::toQString(
        logic::TimeFormatter::formatServiceTime(*t, needSec, currentTimeStyle()));
}

void TimetableEditorDialog::setStatusWarning(const QString& text, bool isError) {
    if (!statusLabel_) {
        return;
    }
    statusLabel_->setText(text);
    if (isError) {
        statusLabel_->setStyleSheet(QStringLiteral("color: #B91C1C; font-weight: bold;"));
    } else {
        statusLabel_->setStyleSheet(QStringLiteral("color: #065F46;"));
    }
}

void TimetableEditorDialog::updateHeaderAndSummary(const core::ProjectDocument& doc,
                                                   const core::Train& train) {
    QString typeName = QtSessionBridge::toQString(train.trainTypeId);
    QString diaName = QStringLiteral("车");
    if (auto it = doc.trainTypes.find(train.trainTypeId); it != doc.trainTypes.end()) {
        typeName = QtSessionBridge::toQString(it->second.name);
        if (!it->second.diaName.empty()) {
            diaName = QtSessionBridge::toQString(it->second.diaName);
        }
    }
    const QColor badgeColor(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(train.trainTypeId)));
    const QColor safeColor = badgeColor.isValid() ? badgeColor : QColor(QStringLiteral("#475569"));
    trainBadgeLabel_->setText(diaName + " " + QtSessionBridge::toQString(train.trainNumber));
    trainBadgeLabel_->setToolTip(typeName);
    trainBadgeLabel_->setStyleSheet(
        QStringLiteral("padding: 3px 8px; border-radius: 4px; font-weight: bold; "
                       "background: %1; color: %2;")
            .arg(safeColor.name(), contrastTextColor(safeColor)));

    QString info;
    if (!train.trainName.empty()) {
        info = QtSessionBridge::toQString(train.trainName);
    }
    if (!train.directionLabel.empty()) {
        info += QStringLiteral(" [") + QtSessionBridge::toQString(train.directionLabel) + QStringLiteral("]");
    }
    if (!train.schedule.records.empty()) {
        if (!info.isEmpty()) info += " · ";
        info += QString("%1 → %2").arg(stationName(doc, train.schedule.records.front()),
                                        stationName(doc, train.schedule.records.back()));
    }
    auto base = train.baseTrainId ? doc.trains.find(*train.baseTrainId) : doc.trains.end();
    viewBase_->setVisible(base != doc.trains.end());
    if (base != doc.trains.end()) {
        info += " · 派生自 " + QtSessionBridge::toQString(base->second.trainNumber);
        viewBase_->setProperty("baseId", QtSessionBridge::toQString(base->first));
    }
    trainInfoLabel_->setToolTip(info);
    trainInfoLabel_->setWordWrap(true);
    trainInfoLabel_->setText(info);
    setWindowTitle(QStringLiteral("时刻表编辑器 - %1%2")
                       .arg(QtSessionBridge::toQString(train.trainNumber),
                            dirty_ ? QStringLiteral(" *") : QString()));

    if (saveBtn_) {
        saveBtn_->setEnabled(dirty_);
        saveBtn_->setText(dirty_ ? QStringLiteral("保存修改 (Ctrl+S)")
                                 : QStringLiteral("已保存"));
        saveBtn_->setStyleSheet(
            dirty_ ? QStringLiteral("QPushButton { background: #2563EB; color: #FFFFFF; font-weight: bold; padding: 5px 12px; border-radius: 5px; }")
                   : QString());
    }

    const logic::TimetableSummary summary = logic::TimetableService::computeSummary(train.schedule);
    const QString durText = summary.totalDuration.has_value()
                                ? formatDurationHms(*summary.totalDuration)
                                : QStringLiteral("--:--:--");
    summaryLabel_->setText(
        QStringLiteral("历时 %1 · 停 %2 / 通 %3 · %4")
            .arg(durText)
            .arg(summary.stopCount)
            .arg(summary.passCount)
            .arg(completenessText(summary.completeness)));
    exceed24Badge_->setVisible(summary.exceeds24Hours);

    if (nimbyHintLabel_) {
        if (train.nimbySource.has_value() && train.isTemplateOnly) {
            const int syncedChildrenCount = syncedChildren(doc, train.id);
            nimbyHintLabel_->setText(
                QStringLiteral("NIMBY 线路模板 · 停站时长将同步到 %1 趟派生班次，可直接写回存档。")
                    .arg(syncedChildrenCount));
            nimbyHintLabel_->setStyleSheet(QStringLiteral(
                "background: #ECFEFF; color: #0F766E; border: 1px solid #99F6E4; "
                "border-radius: 4px; padding: 5px 8px;"));
            nimbyHintLabel_->show();
        } else if (train.nimbySource.has_value() && !train.isTemplateOnly) {
            nimbyHintLabel_->setText(QStringLiteral(
                "NIMBY 派生班次 · 单独修改停站时长会阻止写回并生成副线路清单。调整全线请编辑模板。"));
            nimbyHintLabel_->setStyleSheet(QStringLiteral(
                "background: #FFFBEB; color: #B45309; border: 1px solid #FDE68A; "
                "border-radius: 4px; padding: 5px 8px;"));
            nimbyHintLabel_->show();
        } else {
            nimbyHintLabel_->hide();
        }
    }
}

void TimetableEditorDialog::refresh() {
    if (!bridge_) {
        return;
    }
    const auto& doc = bridge_->document();
    auto trIt = doc.trains.find(trainId_);
    if (trIt == doc.trains.end()) {
        dirty_ = false;
        close();
        return;
    }
    if (!dirty_ || !draftLoaded_) {
        loadDraftFromDocument();
    }
    updateConflict();
    core::Train train = trIt->second;
    train.schedule = draftSchedule_;

    const int prevRow = table_->currentRow();
    const int prevCol = table_->currentColumn();

    ScopedBoolGuard guard(populating_);
    updateHeaderAndSummary(doc, train);

    const auto& records = train.schedule.records;
    const std::size_t n = records.size();
    const bool includeSeconds = showSecondsCheck_ && showSecondsCheck_->isChecked();

    table_->setRowCount(static_cast<int>(n));

    const QColor lockedBg(QStringLiteral("#F3F4F6"));
    const QColor lockedFg(QStringLiteral("#9CA3AF"));
    const QString dash = QStringLiteral("—");
    const auto& levelCfg = doc.railwayNetwork.stationLevelConfig();

    for (std::size_t i = 0; i < n; ++i) {
        const auto& rec = records[i];
        const bool isFirst = (i == 0);
        const bool isLast = (i + 1 == n);
        const int row = static_cast<int>(i);

        const core::Station* st = doc.railwayNetwork.getStation(rec.stationId);
        const bool isSignalBox = (st && st->isSignalBox());
        const QString baseName = st ? QtSessionBridge::toQString(st->name)
                                    : QtSessionBridge::toQString(rec.stationId);
        const QString stName = isSignalBox ? QStringLiteral("[信] %1").arg(baseName) : baseName;
        const QColor sbRowBg(QStringLiteral("#F0FDFA"));

        // Col 0: 序
        auto* idxItem = new QTableWidgetItem(QString::number(i + 1));
        idxItem->setFlags(idxItem->flags() & ~Qt::ItemIsEditable);
        idxItem->setTextAlignment(Qt::AlignCenter);
        idxItem->setData(Qt::UserRole, QtSessionBridge::toQString(rec.occurrenceId));
        idxItem->setData(Qt::UserRole + 1, QtSessionBridge::toQString(rec.stationId));
        if (isSignalBox) idxItem->setBackground(sbRowBg);
        table_->setItem(row, 0, idxItem);

        // Col 1: 车站
        auto* stItem = new QTableWidgetItem(stName);
        stItem->setToolTip(stName);
        stItem->setFlags(stItem->flags() & ~Qt::ItemIsEditable);
        if (isSignalBox) {
            stItem->setForeground(QColor(QStringLiteral("#0F766E")));
            stItem->setBackground(sbRowBg);
            stItem->setToolTip(QStringLiteral("独立信号场：禁止停站，仅支持「通过」或「无」"));
        }
        table_->setItem(row, 1, stItem);

        // Col 2: 车站等级
        QString levelText = dash;
        QString levelTip;
        if (isSignalBox) {
            levelText = QStringLiteral("信号场");
            levelTip = QStringLiteral("独立信号场：禁止办理客运停站");
        } else if (st) {
            const QString levelName = QtSessionBridge::toQString(levelCfg.getName(st->level));
            levelText = QStringLiteral("L%1 %2").arg(st->level).arg(levelName);
            levelTip = QStringLiteral("车站等级：L%1（%2）").arg(st->level).arg(levelName);
        }
        auto* levelItem = new QTableWidgetItem(levelText);
        levelItem->setFlags(levelItem->flags() & ~Qt::ItemIsEditable);
        levelItem->setTextAlignment(Qt::AlignCenter);
        if (!levelTip.isEmpty()) {
            levelItem->setToolTip(levelTip);
        }
        if (isSignalBox) {
            levelItem->setForeground(QColor(QStringLiteral("#0F766E")));
            levelItem->setBackground(sbRowBg);
        } else if (st && st->level >= 5) {
            QFont lf = levelItem->font();
            lf.setBold(true);
            levelItem->setFont(lf);
            levelItem->setForeground(QColor(QStringLiteral("#1E3A8A")));
        } else {
            levelItem->setForeground(QColor(QStringLiteral("#475569")));
        }
        table_->setItem(row, 2, levelItem);

        // Col 3: 停站类型 (嵌入式 QComboBox)
        auto* stopItem = new QTableWidgetItem();
        stopItem->setFlags(stopItem->flags() & ~Qt::ItemIsEditable);
        if (isSignalBox) stopItem->setBackground(sbRowBg);
        table_->setItem(row, 3, stopItem);

        auto* stopCombo = new StopTypeComboBox(wheelStopSwitchCheck_, table_);
        if (!isSignalBox) {
            stopCombo->addItem(stopTypeDisplayText(core::StopType::Stop),
                               static_cast<int>(core::StopType::Stop));
        }
        if (isSignalBox || (!isFirst && !isLast)) {
            stopCombo->addItem(stopTypeDisplayText(core::StopType::Pass),
                               static_cast<int>(core::StopType::Pass));
        }
        stopCombo->addItem(stopTypeDisplayText(core::StopType::None),
                           static_cast<int>(core::StopType::None));
        int comboIdx = stopCombo->findData(static_cast<int>(rec.stopType));
        if (comboIdx < 0 && isSignalBox) {
            comboIdx = stopCombo->findData(static_cast<int>(core::StopType::Pass));
        }
        if (comboIdx >= 0) {
            stopCombo->setCurrentIndex(comboIdx);
        }
        connect(stopCombo, qOverload<int>(&QComboBox::currentIndexChanged),
                this, [this, row, stopCombo](int idx) {
                    if (populating_ || idx < 0) {
                        return;
                    }
                    onRowStopTypeChanged(row, stopCombo->itemData(idx).toInt());
                });
        table_->setCellWidget(row, 3, stopCombo);

        // Col 4: 到达时刻（非始发站支持直接输入并自动转为停车+填充通过；信号场锁灰不可编辑）
        const bool arrEditable = !isFirst && !isSignalBox;
        const bool arrHasStop = (!isSignalBox && rec.stopType == core::StopType::Stop && !isFirst);
        const QString arrText = arrHasStop ? formatTimeCell(rec.arrivalTime, includeSeconds) : dash;
        auto* arrItem = new QTableWidgetItem(arrText);
        arrItem->setTextAlignment(Qt::AlignCenter);
        arrItem->setData(Qt::UserRole, arrText);
        if (!arrEditable) {
            arrItem->setFlags(arrItem->flags() & ~Qt::ItemIsEditable);
            arrItem->setBackground(lockedBg);
            arrItem->setForeground(lockedFg);
            if (isSignalBox) {
                arrItem->setToolTip(QStringLiteral("信号场不可停站，到达时刻锁定"));
            }
        } else if (!arrHasStop) {
            arrItem->setForeground(QColor(148, 163, 184));
            arrItem->setToolTip(QStringLiteral("可直接输入到达时刻，将自动转为停车并自动识别中间通过站"));
        }
        table_->setItem(row, 4, arrItem);

        // Col 5: 出发时刻（非终到站允许填写或直接从“无”启停；信号场锁灰不可编辑）
        const bool depHasActive =
            (rec.stopType == core::StopType::Pass) ||
            (!isSignalBox && rec.stopType == core::StopType::Stop && !isLast);
        const bool depEditable = !isLast && !isSignalBox;
        const QString depText = depHasActive ? formatTimeCell(rec.departureTime, includeSeconds) : dash;
        auto* depItem = new QTableWidgetItem(depText);
        depItem->setTextAlignment(Qt::AlignCenter);
        depItem->setData(Qt::UserRole, depText);
        if (!depEditable) {
            depItem->setFlags(depItem->flags() & ~Qt::ItemIsEditable);
            depItem->setBackground(lockedBg);
            depItem->setForeground(lockedFg);
            if (isSignalBox) {
                depItem->setToolTip(QStringLiteral("信号场不可停站，时刻格不可编辑"));
            }
        } else if (!depHasActive) {
            depItem->setForeground(QColor(148, 163, 184));
            depItem->setToolTip(QStringLiteral("可直接输入出发时刻，将自动转为停车状态"));
        }
        table_->setItem(row, 5, depItem);

        // Col 6: 停站时长
        const bool dwellEditable =
            (!isSignalBox && !isFirst && !isLast &&
             rec.stopType == core::StopType::Stop && rec.arrivalTime.has_value());
        const auto dwellOpt = logic::TimetableService::computeDwellTime(rec);
        QString dwellText = dash;
        if (rec.stopType == core::StopType::Stop && !isFirst && !isLast) {
            dwellText = dwellOpt.has_value()
                            ? QtSessionBridge::toQString(logic::TimeFormatter::formatDuration(*dwellOpt))
                            : QString();
        }
        auto* dwellItem = new QTableWidgetItem(dwellText);
        dwellItem->setTextAlignment(Qt::AlignCenter);
        dwellItem->setData(Qt::UserRole, dwellText);
        if (!dwellEditable) {
            dwellItem->setFlags(dwellItem->flags() & ~Qt::ItemIsEditable);
            dwellItem->setBackground(lockedBg);
            dwellItem->setForeground(lockedFg);
        }
        table_->setItem(row, 6, dwellItem);

        // Col 7: 区间运行时分
        bool runEditable = false;
        QString runText = dash;
        if (!isFirst && rec.stopType != core::StopType::None) {
            const auto& prev = records[i - 1];
            if (prev.stopType != core::StopType::None && prev.departureTime.has_value()) {
                runEditable = true;
                const auto runOpt = logic::TimetableService::computeSectionRunTime(prev, rec);
                runText = runOpt.has_value()
                              ? QtSessionBridge::toQString(logic::TimeFormatter::formatDuration(*runOpt))
                              : QString();
            }
        }
        auto* runItem = new QTableWidgetItem(runText);
        runItem->setTextAlignment(Qt::AlignCenter);
        runItem->setData(Qt::UserRole, runText);
        if (!runEditable) {
            runItem->setFlags(runItem->flags() & ~Qt::ItemIsEditable);
            runItem->setBackground(lockedBg);
            runItem->setForeground(lockedFg);
        }
        table_->setItem(row, 7, runItem);

        // Col 8: 站台
        const bool platEditable = (rec.stopType != core::StopType::None);
        const QString platText = platEditable ? QtSessionBridge::toQString(rec.platform) : dash;
        auto* platItem = new QTableWidgetItem(platText);
        platItem->setTextAlignment(Qt::AlignCenter);
        platItem->setData(Qt::UserRole, platText);
        if (platEditable) TrackPickerDialog::formatItem(platItem, st, rec);
        if (!platEditable) {
            platItem->setFlags(platItem->flags() & ~Qt::ItemIsEditable);
            platItem->setBackground(lockedBg);
            platItem->setForeground(lockedFg);
        }
        table_->setItem(row, 8, platItem);
    }

    applyValidationColoring(doc, train);
    applyStopFilter();

    if (prevRow >= 0 && prevRow < table_->rowCount() && !table_->isRowHidden(prevRow) &&
        prevCol >= 0 && prevCol < table_->columnCount()) {
        table_->setCurrentCell(prevRow, prevCol);
    }
}

void TimetableEditorDialog::applyStopFilter() {
    // Hide rows in place. All editor callbacks still use original schedule indices.
    const bool filtered = stopsOnlyCheck_->isChecked();
    QSignalBlocker blocker(table_);
    if (!filtered) tempRevealedOccurrences_.clear();
    revealBar_->setVisible(!tempRevealedOccurrences_.empty());
    const int current = table_->currentRow();
    int first = -1;
    for (int row = 0; row < table_->rowCount(); ++row) {
        const auto& rec = draftSchedule_.records[row];
        const bool revealed = tempRevealedOccurrences_.count(rec.occurrenceId);
        auto index = table_->item(row, 0);
        if (revealed || index->data(Qt::UserRole+2).isValid()) {
            if (!index->data(Qt::UserRole+2).isValid()) index->setData(Qt::UserRole+2, index->background());
            index->setBackground(revealed ? QBrush(QColor("#DBEAFE")) :
                                 index->data(Qt::UserRole+2).value<QBrush>());
        }
        const bool hide = filtered && rec.stopType != core::StopType::Stop && !revealed;
        table_->setRowHidden(row, hide);
        if (!hide && first < 0) first = row;
    }
    if (current >= 0 && table_->isRowHidden(current)) {
        table_->clearSelection();
        table_->setCurrentCell(-1, -1);
    }
    pasteTsvAction_->setEnabled(first >= 0);
    if (filtered && first < 0) {
        stopsOnlyCheck_->setText(QStringLiteral("仅看停车站（无停车站）"));
    } else {
        stopsOnlyCheck_->setText(QStringLiteral("仅看停车站"));
    }
}

std::vector<std::size_t> TimetableEditorDialog::selectedVisibleRows() const {
    std::vector<std::size_t> rows;
    for (const auto& index : table_->selectionModel()->selectedRows()) {
        if (!table_->isRowHidden(index.row())) rows.push_back(static_cast<std::size_t>(index.row()));
    }
    std::sort(rows.begin(), rows.end());
    return rows;
}

void TimetableEditorDialog::copySelectedTimes() {
    QStringList lines;
    for (const auto row : selectedVisibleRows()) {
        const auto& rec = draftSchedule_.records[row];
        lines << formatTimeCell(rec.arrivalTime, true) + QLatin1Char('\t') +
                 formatTimeCell(rec.departureTime, true) + QLatin1Char('\t') +
                 stopTypeDisplayText(rec.stopType);
    }
    if (!lines.isEmpty()) QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
}

void TimetableEditorDialog::applyValidationColoring(const core::ProjectDocument& doc,
                                                    const core::Train& train) {
    const auto issues = logic::TimetableService::validateTrainTimetable(doc, train);
    timetable::populate(issueTree_, doc, train, issues, tempRevealedOccurrences_);
    issueTree_->parentWidget()->setVisible(!issues.empty());

    std::unordered_map<core::OccurrenceID, std::vector<core::ValidationResult>> rowIssues;
    std::vector<core::ValidationResult> trainLevelIssues;

    std::set<core::OccurrenceID> occSet;
    for (const auto& rec : train.schedule.records) {
        occSet.insert(rec.occurrenceId);
    }

    for (const auto& issue : issues) {
        bool boundToRow = false;
        for (const auto& relId : issue.relatedEntityIds) {
            if (occSet.count(relId) > 0) {
                rowIssues[relId].push_back(issue);
                boundToRow = true;
            }
        }
        if (!boundToRow) {
            trainLevelIssues.push_back(issue);
        }
    }

    const QColor errorBg(QStringLiteral("#FEE2E2"));
    const QColor warnBg(QStringLiteral("#FEF3C7"));

    int errorCount = 0;
    int warnCount = 0;
    QString firstErrorMsg;

    for (const auto& issue : issues) {
        if (issue.severity == core::ValidationSeverity::Basic ||
            issue.severity == core::ValidationSeverity::Structural) {
            ++errorCount;
        } else {
            ++warnCount;
        }
        if (firstErrorMsg.isEmpty()) {
            firstErrorMsg = validationText(issue);
        }
    }

    for (int row = 0; row < table_->rowCount(); ++row) {
        QTableWidgetItem* idxItem = table_->item(row, 0);
        if (!idxItem) {
            continue;
        }
        const core::OccurrenceID occId = QtSessionBridge::fromQString(idxItem->data(Qt::UserRole).toString());
        auto it = rowIssues.find(occId);
        if (it == rowIssues.end()) {
            continue;
        }

        bool hasBlocking = false;
        QStringList tooltips;
        for (const auto& issue : it->second) {
            if (issue.severity == core::ValidationSeverity::Basic ||
                issue.severity == core::ValidationSeverity::Structural) {
                hasBlocking = true;
            }
            tooltips.push_back(validationText(issue));
        }

        const QColor tint = hasBlocking ? errorBg : warnBg;
        const QString tip = tooltips.join(QStringLiteral("\n"));

        for (int col = 0; col < table_->columnCount(); ++col) {
            if (QTableWidgetItem* cell = table_->item(row, col)) {
                cell->setBackground(tint);
                cell->setToolTip(tip);
            }
        }
    }

    if (issues.empty()) {
        setStatusWarning(
            dirty_ ? QStringLiteral("校验通过 · 未保存")
                   : QStringLiteral("校验通过"),
            false);
    } else {
        QString summary = QStringLiteral("%1 项错误 · %2 项警告　%3")
                              .arg(errorCount)
                              .arg(warnCount)
                              .arg(firstErrorMsg);
        if (!trainLevelIssues.empty() && validationText(trainLevelIssues.front()) != firstErrorMsg) {
            summary += QStringLiteral(" | ") + validationText(trainLevelIssues.front());
        }
        if (dirty_) {
            summary += QStringLiteral(" （未保存）");
        }
        setStatusWarning(summary, errorCount > 0);
    }
}

void TimetableEditorDialog::focusOccurrence(const core::OccurrenceID& occId) {
    focusField(occId, 1);
}

void TimetableEditorDialog::focusField(const core::OccurrenceID& occId, int column) {
    const QString target = QtSessionBridge::toQString(occId);
    for (int row = 0; row < table_->rowCount(); ++row) {
        if (QTableWidgetItem* idxItem = table_->item(row, 0)) {
            if (idxItem->data(Qt::UserRole).toString() == target) {
                if (table_->isRowHidden(row)) {
                    tempRevealedOccurrences_.insert(occId);
                    applyStopFilter();
                }
                table_->setCurrentCell(row, column, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
                table_->scrollToItem(idxItem, QAbstractItemView::PositionAtCenter);
                table_->setFocus();
                return;
            }
        }
    }
}

void TimetableEditorDialog::onDataChanged(const std::vector<core::DataChangedEvent>& events) {
    if (savingSelf_) return;
    bool relevant = false;
    for (const auto& ev : events) {
        if (ev.entity == core::DataChangedEvent::EntityType::Train &&
            ev.entityId == trainId_ &&
            ev.change == core::DataChangedEvent::ChangeType::Deleted) {
            dirty_ = false;
            close();
            return;
        }
        if (ev.entity == core::DataChangedEvent::EntityType::Train ||
            ev.entity == core::DataChangedEvent::EntityType::Schedule ||
            ev.entity == core::DataChangedEvent::EntityType::TrainType ||
            ev.entity == core::DataChangedEvent::EntityType::Station ||
            ev.entity == core::DataChangedEvent::EntityType::StationLevelConfig) {
            relevant = true;
        }
    }
    if (relevant) {
        refresh();
    }
}

void TimetableEditorDialog::onDocumentReset() {
    dirty_ = false;
    loadDraftFromDocument();
    refresh();
}

void TimetableEditorDialog::onCrossMidnightStyleChanged() {
    refresh();
}

void TimetableEditorDialog::onTableCellClicked(int row, int col) {
    (void)col;
    if (row < 0 || row >= table_->rowCount()) {
        return;
    }
    if (QTableWidgetItem* idxItem = table_->item(row, 0)) {
        const QString stationId = idxItem->data(Qt::UserRole + 1).toString();
        if (!stationId.isEmpty()) {
            emit stationFocusRequested(stationId);
        }
    }
}

void TimetableEditorDialog::applyInitializeMode(int modeInt) {
    if (!bridge_) {
        return;
    }
    const auto& doc = bridge_->document();
    auto trIt = doc.trains.find(trainId_);
    if (trIt == doc.trains.end()) {
        return;
    }

    QStringList entries;
    int count = 0;
    for (const auto& rec : draftSchedule_.records) {
        if (rec.stopType == core::StopType::None && !rec.arrivalTime && !rec.departureTime) continue;
        if (++count <= 12)
            entries << QString("%1. %2  %3").arg(&rec - draftSchedule_.records.data()+1)
                       .arg(stationName(doc, rec), times(rec));
    }
    if (count > 12) entries = entries.mid(0,10) << QString("等共 %1 站").arg(count);
    if (count && !confirm(this, "initOverwriteDialog", "确认初始化时刻表",
                          "将覆盖下列站次，是否继续？\n" + entries.join("\n"))) return;

    const auto mode = static_cast<logic::ScheduleInitMode>(modeInt);
    const std::string keepId =
        draftSchedule_.id.empty() ? ("sched_" + trainId_) : draftSchedule_.id;
    draftSchedule_ = logic::TimetableService::initializeSchedule(
        doc, trIt->second.route, trIt->second.trainTypeId, mode, keepId);
    draftLoaded_ = true;
    markDraftDirty();
}

void TimetableEditorDialog::onRowStopTypeChanged(int row, int stopTypeInt) {
    if (populating_ || !bridge_) {
        return;
    }
    core::Schedule sched = draftSchedule_;
    const std::size_t n = sched.records.size();
    if (row < 0 || static_cast<std::size_t>(row) >= n) {
        return;
    }

    const std::size_t idx = static_cast<std::size_t>(row);
    const bool isFirst = (idx == 0);
    const bool isLast = (idx + 1 == n);
    const auto newType = static_cast<core::StopType>(stopTypeInt);

    auto res = logic::TimetableService::switchStopType(
        bridge_->document().railwayNetwork, sched.records[idx], newType, isFirst, isLast);
    if (!res.success) {
        setStatusWarning(QtSessionBridge::toQString(res.errorMessage), true);
        refresh();
        return;
    }

    QString hintText;
    if (isLast && newType == core::StopType::None) {
        const std::size_t extraCleared = cascadeTailNoneFromLastTimedStop(sched, idx);
        if (extraCleared > 0) {
            hintText = QStringLiteral("已将末站及最后停站后的 %1 个站次设为无").arg(extraCleared);
        }
    }

    draftSchedule_ = std::move(sched);
    markDraftDirty(hintText);
}

void TimetableEditorDialog::onTableItemChanged(QTableWidgetItem* item) {
    if (populating_ || !item || !bridge_) {
        return;
    }

    const int row = item->row();
    const int col = item->column();
    const QString prevText = item->data(Qt::UserRole).toString();
    const QString rawQText = item->text().trimmed();

    auto restorePrev = [&]() {
        ScopedBoolGuard guard(populating_);
        item->setText(prevText);
    };

    core::Schedule sched = draftSchedule_;
    const std::size_t n = sched.records.size();
    if (row < 0 || static_cast<std::size_t>(row) >= n) {
        return;
    }
    const std::size_t idx = static_cast<std::size_t>(row);
    const bool isFirst = (idx == 0);
    const bool isLast = (idx + 1 == n);

    const std::string rawText = QtSessionBridge::fromQString(rawQText);
    const bool isCleared = rawQText.isEmpty() || rawQText == QStringLiteral("-") ||
                           rawQText == QStringLiteral("--") || rawQText == QStringLiteral("—");

    if (col == 4 || col == 5) {
        // 到达 / 出发时刻
        std::optional<core::ServiceTime> parsedTime;
        if (!isCleared) {
            auto parsed = logic::TimeParser::parseServiceTime(rawText);
            if (!parsed.success) {
                setStatusWarning(
                    QStringLiteral("时刻格式无效: %1").arg(QtSessionBridge::toQString(parsed.errorMessage)),
                    true);
                restorePrev();
                return;
            }
            parsedTime = parsed.value;
        }

        if (col == 4 && parsedTime.has_value()) {
            const core::Duration defaultDwell{AppSettings::instance().defaultDwellSeconds()};
            auto quickRes = logic::TimetableService::applyQuickArrivalInput(
                sched, idx, *parsedTime, true, defaultDwell, &bridge_->document().railwayNetwork);
            if (!quickRes.success) {
                setStatusWarning(QtSessionBridge::toQString(quickRes.errorMessage), true);
                restorePrev();
                return;
            }
            convertUntimedIntermediateStopsToPass(bridge_->document().railwayNetwork, quickRes.value);
            draftSchedule_ = std::move(quickRes.value);
            markDraftDirty();
            return;
        }

        if (col == 5 && parsedTime.has_value() && sched.records[idx].stopType == core::StopType::None) {
            auto quickRes = logic::TimetableService::applyQuickDepartureInput(
                sched, idx, *parsedTime, true, &bridge_->document().railwayNetwork);
            if (!quickRes.success) {
                setStatusWarning(QtSessionBridge::toQString(quickRes.errorMessage), true);
                restorePrev();
                return;
            }
            convertUntimedIntermediateStopsToPass(bridge_->document().railwayNetwork, quickRes.value);
            draftSchedule_ = std::move(quickRes.value);
            markDraftDirty();
            return;
        }

        if (col == 5 && parsedTime.has_value() &&
            sched.records[idx].stopType == core::StopType::Pass &&
            !isFirst && !isLast &&
            !sched.records[idx].arrivalTime.has_value() &&
            !sched.records[idx].departureTime.has_value()) {
            const auto* st = bridge_->document().railwayNetwork.getStation(sched.records[idx].stationId);
            if (!st || !st->isSignalBox()) {
                sched.records[idx].stopType = core::StopType::Stop;
                sched.records[idx].departureTime = parsedTime;
                logic::TimetableService::normalizeRecord(sched.records[idx], isFirst, isLast);
                convertUntimedIntermediateStopsToPass(bridge_->document().railwayNetwork, sched);
                draftSchedule_ = std::move(sched);
                markDraftDirty();
                return;
            }
        }

        if (col == 4) {
            sched.records[idx].arrivalTime = parsedTime;
        } else {
            sched.records[idx].departureTime = parsedTime;
        }
        logic::TimetableService::normalizeRecord(sched.records[idx], isFirst, isLast);
        if (parsedTime.has_value() && sched.records[idx].stopType == core::StopType::Stop) {
            convertUntimedIntermediateStopsToPass(bridge_->document().railwayNetwork, sched);
        }

        draftSchedule_ = std::move(sched);
        markDraftDirty();
        return;
    }

    if (col == 6) {
        // 停站时长
        auto durRes = logic::TimeParser::parseDuration(rawText);
        if (!durRes.success) {
            setStatusWarning(
                QStringLiteral("停站时长格式无效（支持 5 / 05:30 / 1:05:30）: %1")
                    .arg(QtSessionBridge::toQString(durRes.errorMessage)),
                true);
            restorePrev();
            return;
        }
        auto editRes = logic::TimetableService::editDwellTime(
            sched, idx, durRes.value, cascadeCheck_->isChecked());
        if (!editRes.success) {
            setStatusWarning(QtSessionBridge::toQString(editRes.errorMessage), true);
            restorePrev();
            return;
        }

        const auto summary = cascadeCheck_->isChecked() ? impact(editRes.value) : QString();
        draftSchedule_ = std::move(editRes.value);
        markDraftDirty(summary);
        return;
    }

    if (col == 7) {
        // 区间运行时分 (rowIdx in [1, n - 1])
        auto durRes = logic::TimeParser::parseDuration(rawText);
        if (!durRes.success) {
            setStatusWarning(
                QStringLiteral("区间运行时分格式无效（支持 5 / 05:30 / 1:05:30）: %1")
                    .arg(QtSessionBridge::toQString(durRes.errorMessage)),
                true);
            restorePrev();
            return;
        }
        auto editRes = logic::TimetableService::editSectionRunTime(
            sched, idx, durRes.value, cascadeCheck_->isChecked());
        if (!editRes.success) {
            setStatusWarning(QtSessionBridge::toQString(editRes.errorMessage), true);
            restorePrev();
            return;
        }

        const auto summary = cascadeCheck_->isChecked() ? impact(editRes.value) : QString();
        draftSchedule_ = std::move(editRes.value);
        markDraftDirty(summary);
        return;
    }

    if (col == 8) {
        // 站台
        const auto* station = bridge_->document().railwayNetwork.getStation(sched.records[idx].stationId);
        if (station && station->hasStationYard()) return;
        sched.records[idx].trackId.reset();
        sched.records[idx].platform = rawText;
        draftSchedule_ = std::move(sched);
        markDraftDirty();
    }
}

std::vector<logic::ReachableTrackOption> TimetableEditorDialog::availableTracksForRow(int row) const {
    if (!bridge_ || row < 0 || static_cast<std::size_t>(row) >= draftSchedule_.records.size()) return {};
    return TrackPickerDialog::available(bridge_->document(), trainId_, draftSchedule_.records[row]);
}

bool TimetableEditorDialog::selectTrackForRow(int row, std::optional<core::StationTrackID> id) {
    if (!bridge_ || row < 0 || static_cast<std::size_t>(row) >= draftSchedule_.records.size()) return false;
    if (!TrackPickerDialog::assign(bridge_->document(), trainId_, draftSchedule_.records[row], id)) return false;
    markDraftDirty();
    return true;
}

void TimetableEditorDialog::pickTrack(int row) {
    if (!bridge_ || row < 0 || static_cast<std::size_t>(row) >= draftSchedule_.records.size()) return;
    auto rec = draftSchedule_.records[row];
    const auto& doc = bridge_->document();
    const auto* st = doc.railwayNetwork.getStation(rec.stationId);
    if (st && st->hasStationYard() && TrackPickerDialog::pick(doc, trainId_, rec, this))
        selectTrackForRow(row, rec.trackId);
}

void TimetableEditorDialog::onTableContextMenuRequested(const QPoint& pos) {
    if (!table_) {
        return;
    }
    const int row = table_->rowAt(pos.y());
    if (row >= 0) {
        if (table_->columnAt(pos.x()) == 8 && bridge_ &&
            static_cast<std::size_t>(row) < draftSchedule_.records.size()) {
            const auto& rec = draftSchedule_.records[row];
            const auto* st = bridge_->document().railwayNetwork.getStation(rec.stationId);
            if (st && st->hasStationYard() && rec.stopType != core::StopType::None) {
                QMenu menu(table_);
                auto* action = menu.addAction(QStringLiteral("选择可达股道..."));
                if (menu.exec(table_->viewport()->mapToGlobal(pos)) == action) pickTrack(row);
                return;
            }
        }
        rightClickToggleStopPass(row);
    }
}

bool TimetableEditorDialog::quickSetArrivalAtRow(int row, const QString& timeText) {
    if (!bridge_) {
        return false;
    }
    const core::Schedule& sched = draftSchedule_;
    if (row <= 0 || static_cast<std::size_t>(row) >= sched.records.size()) {
        return false;
    }
    auto parsed = logic::TimeParser::parseServiceTime(QtSessionBridge::fromQString(timeText.trimmed()));
    if (!parsed.success) {
        setStatusWarning(
            QStringLiteral("时刻格式无效: %1").arg(QtSessionBridge::toQString(parsed.errorMessage)),
            true);
        return false;
    }
    const core::Duration defaultDwell{AppSettings::instance().defaultDwellSeconds()};
    auto quickRes = logic::TimetableService::applyQuickArrivalInput(
        sched, static_cast<std::size_t>(row), parsed.value, true, defaultDwell,
        &bridge_->document().railwayNetwork);
    if (!quickRes.success) {
        setStatusWarning(QtSessionBridge::toQString(quickRes.errorMessage), true);
        return false;
    }
    convertUntimedIntermediateStopsToPass(bridge_->document().railwayNetwork, quickRes.value);
    draftSchedule_ = std::move(quickRes.value);
    markDraftDirty();
    return true;
}

bool TimetableEditorDialog::reassignTrainNumberFromRange(const core::NumberRangeID& rangeId,
                                                         const std::string& customNumber,
                                                         bool syncBoundTrainType) {
    if (!bridge_ || trainId_.empty()) {
        return false;
    }
    const auto& doc = bridge_->document();
    const auto trIt = doc.trains.find(trainId_);
    if (trIt == doc.trains.end()) {
        return false;
    }
    const core::Train train = trIt->second;

    std::string newNumber;
    if (!customNumber.empty()) {
        const QString trimmed = QtSessionBridge::toQString(customNumber).trimmed();
        if (trimmed.isEmpty()) {
            setStatusWarning(QStringLiteral("车次号不能为空"), true);
            return false;
        }
        newNumber = QtSessionBridge::fromQString(trimmed);
    } else {
        if (rangeId.empty()) {
            setStatusWarning(QStringLiteral("请选择有效号段或输入自定义车次号"), true);
            return false;
        }
        const auto allocRes = app::allocateUnusedTrainNumbers(doc, rangeId, 1);
        if (!allocRes.success || allocRes.value.empty()) {
            setStatusWarning(QtSessionBridge::toQString(allocRes.errorMessage), true);
            return false;
        }
        newNumber = allocRes.value.front();
    }

    core::TrainTypeID newTypeId = train.trainTypeId;
    if (syncBoundTrainType && !rangeId.empty()) {
        if (const auto effTypeId = doc.getEffectiveNumberRangeTrainTypeId(rangeId);
            effTypeId.has_value() && doc.trainTypes.count(*effTypeId) > 0) {
            newTypeId = *effTypeId;
        }
    }

    if (newNumber == train.trainNumber && newTypeId == train.trainTypeId) {
        return true;
    }

    {
        ScopedBoolGuard saving(savingSelf_);
        auto cmd = std::make_unique<app::ModifyTrainCommand>(
            train.id, newNumber, train.trainName, newTypeId, train.formation, train.directionLabel);
        const auto res = bridge_->execute(std::move(cmd), false);
        if (!res.success) {
            setStatusWarning(QtSessionBridge::toQString(res.errorMessage), true);
            return false;
        }
    }

    const auto& latestDoc = bridge_->document();
    if (auto latestIt = latestDoc.trains.find(trainId_); latestIt != latestDoc.trains.end()) {
        core::Train displayTrain = latestIt->second;
        displayTrain.schedule = draftSchedule_;
        updateHeaderAndSummary(latestDoc, displayTrain);
    }
    updateConflict();
    setStatusWarning(
        QStringLiteral("已更新车次号为 %1").arg(QtSessionBridge::toQString(newNumber)), false);
    return true;
}

void TimetableEditorDialog::onEditTrainNumberRange() {
    if (!bridge_ || trainId_.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    const auto trIt = doc.trains.find(trainId_);
    if (trIt == doc.trains.end()) {
        return;
    }
    const core::Train train = trIt->second;

    QString routeSummary = QStringLiteral("未配置运行路径");
    if (!draftSchedule_.records.empty()) {
        routeSummary = QStringLiteral("%1 → %2 · 共 %3 站")
                           .arg(stationName(doc, draftSchedule_.records.front()),
                                stationName(doc, draftSchedule_.records.back()))
                           .arg(draftSchedule_.records.size());
    } else if (train.route.occurrences.size() >= 2) {
        routeSummary = QStringLiteral("%1 → %2 · 共 %3 站")
                           .arg(formatStationLabel(doc.railwayNetwork, train.route.occurrences.front().stationId, false),
                                formatStationLabel(doc.railwayNetwork, train.route.occurrences.back().stationId, false))
                           .arg(train.route.occurrences.size());
    }

    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("trainInfoCardDialog"));
    dlg.setWindowTitle(QStringLiteral("编辑车次信息 — %1")
                           .arg(QtSessionBridge::toQString(train.trainNumber)));
    dlg.setMinimumWidth(420);

    auto* root = new QVBoxLayout(&dlg);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(12);

    // --- 顶部实时预览卡片头 ---
    auto* cardHeader = new QFrame(&dlg);
    cardHeader->setObjectName(QStringLiteral("trainInfoCardHeader"));
    cardHeader->setStyleSheet(QStringLiteral(
        "QFrame#trainInfoCardHeader { background: #FFFFFF; border: 1px solid #E2E8F0;"
        " border-radius: 8px; }"));
    auto* headerLayout = new QHBoxLayout(cardHeader);
    headerLayout->setContentsMargins(12, 10, 12, 10);
    headerLayout->setSpacing(10);

    auto* previewBadge = new QLabel(cardHeader);
    previewBadge->setObjectName(QStringLiteral("trainInfoPreviewBadge"));
    previewBadge->setAlignment(Qt::AlignCenter);

    auto* headerTextCol = new QVBoxLayout();
    headerTextCol->setContentsMargins(0, 0, 0, 0);
    headerTextCol->setSpacing(2);
    auto* previewTitle = new QLabel(cardHeader);
    previewTitle->setObjectName(QStringLiteral("trainInfoPreviewTitle"));
    previewTitle->setStyleSheet(QStringLiteral("font-weight: 600; font-size: 13px; color: #0F172A;"));
    auto* previewRoute = new QLabel(routeSummary, cardHeader);
    previewRoute->setObjectName(QStringLiteral("trainInfoPreviewRoute"));
    previewRoute->setStyleSheet(QStringLiteral("font-size: 11px; color: #64748B;"));
    headerTextCol->addWidget(previewTitle);
    headerTextCol->addWidget(previewRoute);

    headerLayout->addWidget(previewBadge, 0, Qt::AlignVCenter);
    headerLayout->addLayout(headerTextCol, 1);
    root->addWidget(cardHeader);

    // --- 表单区 ---
    auto* form = new QFormLayout();
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(8);

    auto* rangeRow = new QHBoxLayout();
    rangeRow->setSpacing(6);
    auto* rangeCombo = new QComboBox(&dlg);
    rangeCombo->setObjectName(QStringLiteral("trainNumberRangeCombo"));
    rangeCombo->addItem(QStringLiteral("自定义 / 不限号段"), QString());
    for (const core::TrainNumberRange* r : app::sortedNumberRangesHierarchical(doc)) {
        rangeCombo->addItem(
            QtSessionBridge::toQString(app::formatTrainNumberRangeTreeLabel(doc, *r)),
            QtSessionBridge::toQString(r->id));
    }
    if (const auto matched = doc.findMostSpecificNumberRange(train.trainNumber)) {
        const int idx = rangeCombo->findData(QtSessionBridge::toQString(*matched));
        if (idx >= 0) {
            QSignalBlocker blk(rangeCombo);
            rangeCombo->setCurrentIndex(idx);
        }
    }
    auto* allocBtn = new QPushButton(QStringLiteral("自动分配"), &dlg);
    allocBtn->setObjectName(QStringLiteral("autoAllocateTrainNumberBtn"));
    allocBtn->setEnabled(!rangeCombo->currentData().toString().isEmpty());
    rangeRow->addWidget(rangeCombo, 1);
    rangeRow->addWidget(allocBtn);

    auto* numberEdit = new QLineEdit(QtSessionBridge::toQString(train.trainNumber), &dlg);
    numberEdit->setObjectName(QStringLiteral("trainNumberEdit"));

    auto* typeCombo = new QComboBox(&dlg);
    typeCombo->setObjectName(QStringLiteral("trainTypeCombo"));
    std::vector<const core::TrainType*> types;
    types.reserve(doc.trainTypes.size());
    for (const auto& [id, tt] : doc.trainTypes) {
        (void)id;
        types.push_back(&tt);
    }
    std::sort(types.begin(), types.end(),
              [](const core::TrainType* a, const core::TrainType* b) {
                  if (a->level != b->level) return a->level > b->level;
                  return a->id < b->id;
              });
    for (const core::TrainType* tt : types) {
        const QColor c(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tt->id)));
        typeCombo->addItem(makeColorSwatchIcon(c),
                           QtSessionBridge::toQString(tt->name),
                           QtSessionBridge::toQString(tt->id));
    }
    if (const int idx = typeCombo->findData(QtSessionBridge::toQString(train.trainTypeId)); idx >= 0) {
        typeCombo->setCurrentIndex(idx);
    }

    auto* nameEdit = new QLineEdit(QtSessionBridge::toQString(train.trainName), &dlg);
    nameEdit->setObjectName(QStringLiteral("trainNameEdit"));
    nameEdit->setPlaceholderText(QStringLiteral("可选，例如：复兴号 / 城际快车"));

    auto* metaRow = new QHBoxLayout();
    metaRow->setSpacing(6);
    auto* dirCombo = new QComboBox(&dlg);
    dirCombo->setObjectName(QStringLiteral("trainDirectionCombo"));
    dirCombo->setEditable(true);
    dirCombo->addItems({QString(), QStringLiteral("上行"), QStringLiteral("下行"),
                        QStringLiteral("顺向"), QStringLiteral("逆向")});
    dirCombo->setCurrentText(QtSessionBridge::toQString(train.directionLabel));
    dirCombo->setMinimumWidth(96);

    auto* formationEdit = new QLineEdit(QtSessionBridge::toQString(train.formation), &dlg);
    formationEdit->setObjectName(QStringLiteral("trainFormationEdit"));
    formationEdit->setPlaceholderText(QStringLiteral("编组备注（可选）"));
    metaRow->addWidget(dirCombo);
    metaRow->addWidget(new QLabel(QStringLiteral("编组:"), &dlg));
    metaRow->addWidget(formationEdit, 1);

    auto updatePreview = [&]() {
        const auto& curDoc = bridge_->document();
        const core::TrainTypeID selTypeId =
            QtSessionBridge::fromQString(typeCombo->currentData().toString());
        const core::TrainTypeID effTypeId = selTypeId.empty() ? train.trainTypeId : selTypeId;
        QString diaName = QStringLiteral("车");
        QString typeName = QStringLiteral("未分类");
        if (auto tIt = curDoc.trainTypes.find(effTypeId); tIt != curDoc.trainTypes.end()) {
            typeName = QtSessionBridge::toQString(tIt->second.name);
            if (!tIt->second.diaName.empty()) {
                diaName = QtSessionBridge::toQString(tIt->second.diaName);
            } else if (!typeName.isEmpty()) {
                diaName = typeName.left(1);
            }
        }
        const QColor rawColor(QtSessionBridge::toQString(curDoc.getEffectiveTrainTypeColor(effTypeId)));
        const QColor safeColor = rawColor.isValid() ? rawColor : QColor(QStringLiteral("#475569"));
        const QString numText = numberEdit->text().trimmed().isEmpty()
                                    ? QStringLiteral("未命名")
                                    : numberEdit->text().trimmed();
        previewBadge->setText(QStringLiteral("[%1] %2").arg(diaName, numText));
        previewBadge->setStyleSheet(QStringLiteral(
            "padding: 5px 10px; border-radius: 5px; font-weight: bold; font-size: 13px;"
            " background: %1; color: %2;")
            .arg(safeColor.name(), contrastTextColor(safeColor)));

        const QString nameText = nameEdit->text().trimmed();
        const QString dirText = dirCombo->currentText().trimmed();
        QString titleText = nameText.isEmpty() ? typeName : QStringLiteral("%1 · %2").arg(nameText, typeName);
        if (!dirText.isEmpty()) {
            titleText += QStringLiteral(" [%1]").arg(dirText);
        }
        previewTitle->setText(titleText);
    };
    updatePreview();

    auto applyNumberRange = [&](bool showWarning) {
        const core::NumberRangeID rid =
            QtSessionBridge::fromQString(rangeCombo->currentData().toString());
        allocBtn->setEnabled(!rid.empty());
        if (rid.empty()) return;
        const auto& curDoc = bridge_->document();
        const auto allocRes = app::allocateUnusedTrainNumbers(curDoc, rid, 1);
        if (allocRes.success && !allocRes.value.empty()) {
            numberEdit->setText(QtSessionBridge::toQString(allocRes.value.front()));
        } else if (showWarning) {
            QMessageBox::warning(&dlg, QStringLiteral("号段分配失败"),
                                 QtSessionBridge::toQString(allocRes.errorMessage));
        }
        if (const auto effTypeId = curDoc.getEffectiveNumberRangeTrainTypeId(rid)) {
            const int tIdx = typeCombo->findData(QtSessionBridge::toQString(*effTypeId));
            if (tIdx >= 0) {
                typeCombo->setCurrentIndex(tIdx);
            }
        }
        updatePreview();
    };

    connect(rangeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, [&](int) {
        applyNumberRange(false);
    });
    connect(allocBtn, &QPushButton::clicked, &dlg, [&]() { applyNumberRange(true); });
    connect(typeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, [&](int) {
        updatePreview();
    });
    connect(numberEdit, &QLineEdit::textChanged, &dlg, [&](const QString&) { updatePreview(); });
    connect(nameEdit, &QLineEdit::textChanged, &dlg, [&](const QString&) { updatePreview(); });
    connect(dirCombo, &QComboBox::currentTextChanged, &dlg, [&](const QString&) { updatePreview(); });

    form->addRow(QStringLiteral("所属号段:"), rangeRow);
    form->addRow(QStringLiteral("车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("列车种别:"), typeCombo);
    form->addRow(QStringLiteral("列车名称:"), nameEdit);
    form->addRow(QStringLiteral("方向标签:"), metaRow);
    root->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    if (auto* okBtn = buttons->button(QDialogButtonBox::Ok)) {
        okBtn->setText(QStringLiteral("保存"));
        okBtn->setDefault(true);
    }
    if (auto* cancelBtn = buttons->button(QDialogButtonBox::Cancel)) {
        cancelBtn->setText(QStringLiteral("取消"));
    }
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("车次号不能为空。"));
            return;
        }
        dlg.accept();
    });
    root->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    const std::string newNumber = QtSessionBridge::fromQString(numberEdit->text().trimmed());
    const std::string newName = QtSessionBridge::fromQString(nameEdit->text().trimmed());
    const core::TrainTypeID selectedTypeId =
        QtSessionBridge::fromQString(typeCombo->currentData().toString());
    const core::TrainTypeID resolvedTypeId =
        selectedTypeId.empty() ? train.trainTypeId : selectedTypeId;
    const std::string newDir = QtSessionBridge::fromQString(dirCombo->currentText().trimmed());
    const std::string newFormation = QtSessionBridge::fromQString(formationEdit->text().trimmed());

    if (newNumber == train.trainNumber && newName == train.trainName &&
        resolvedTypeId == train.trainTypeId && newDir == train.directionLabel &&
        newFormation == train.formation) {
        return;
    }
    if (!resolvedTypeId.empty() && bridge_->document().trainTypes.count(resolvedTypeId) == 0) {
        setStatusWarning(QStringLiteral("指定的列车种别不存在"), true);
        return;
    }

    {
        ScopedBoolGuard saving(savingSelf_);
        auto cmd = std::make_unique<app::ModifyTrainCommand>(
            train.id, newNumber, newName, resolvedTypeId, newFormation, newDir);
        const auto res = bridge_->execute(std::move(cmd), false);
        if (!res.success) {
            setStatusWarning(QtSessionBridge::toQString(res.errorMessage), true);
            return;
        }
    }

    const auto& latestDoc = bridge_->document();
    if (auto latestIt = latestDoc.trains.find(trainId_); latestIt != latestDoc.trains.end()) {
        core::Train displayTrain = latestIt->second;
        displayTrain.schedule = draftSchedule_;
        updateHeaderAndSummary(latestDoc, displayTrain);
    }
    updateConflict();
    setStatusWarning(
        QStringLiteral("已更新车次 %1 的信息").arg(QtSessionBridge::toQString(newNumber)), false);
}

bool TimetableEditorDialog::rightClickToggleStopPass(int row) {
    if (!bridge_) {
        return false;
    }
    const auto& doc = bridge_->document();
    core::Schedule sched = draftSchedule_;
    const std::size_t n = sched.records.size();
    if (row <= 0 || static_cast<std::size_t>(row + 1) >= n) {
        setStatusWarning(QStringLiteral("始发/终到站不支持直接切换停站/通过状态"), false);
        return false;
    }

    const std::size_t idx = static_cast<std::size_t>(row);
    const core::StopType targetType =
        (sched.records[idx].stopType == core::StopType::Stop) ? core::StopType::Pass
                                                             : core::StopType::Stop;
    auto swRes = logic::TimetableService::switchStopType(
        doc.railwayNetwork, sched.records[idx], targetType, false, false);
    if (!swRes.success) {
        setStatusWarning(QtSessionBridge::toQString(swRes.errorMessage), true);
        return false;
    }
    logic::TimetableService::autoFillPassBetweenStops(sched);

    const core::StationID stId = sched.records[idx].stationId;
    draftSchedule_ = std::move(sched);
    const auto* st = doc.railwayNetwork.getStation(stId);
    const QString stName = st ? QtSessionBridge::toQString(st->name)
                              : QtSessionBridge::toQString(stId);
    markDraftDirty(
        QStringLiteral("已切换 %1 为「%2」").arg(stName, stopTypeDisplayText(targetType)));
    return true;
}

QString TimetableEditorDialog::impact(const core::Schedule& next) const {
    const auto& before = draftSchedule_.records;
    const auto& after = next.records;
    size_t first = 0, last = 0, count = 0;
    for (size_t i = 0; i < before.size(); ++i) {
        if (before[i].arrivalTime == after[i].arrivalTime &&
            before[i].departureTime == after[i].departureTime) continue;
        if (count == 0) first = i;
        ++count;
        last = i;
    }
    if (!count) return "影响 0 站 · 终到不变";
    auto terminal = [](const auto& r) { return r.arrivalTime ? r.arrivalTime : r.departureTime; };
    const auto a = terminal(before.back()), b = terminal(after.back());
    QString end = "终到不变";
    if (!(a == b)) {
        end = QString("终到 %1 → %2").arg(a ? formatTimeCell(a,true) : QString("—"),
                                          b ? formatTimeCell(b,true) : QString("—"));
        if (a && b) {
            const auto delta = b->seconds - a->seconds;
            end += QString(" (%1%2%3)").arg(delta > 0 ? "+" : "")
                .arg(delta % 60 ? delta : delta/60).arg(delta % 60 ? "秒" : "分");
        }
    }
    const auto& doc = bridge_->document();
    return QString("影响 %1 站 · %2 → %3 · %4").arg(count)
        .arg(stationName(doc,before[first]), stationName(doc,before[last]), end);
}

void TimetableEditorDialog::onShiftSchedule() {
    if (!bridge_ || draftSchedule_.records.empty()) {
        return;
    }
    const std::size_t n = draftSchedule_.records.size();

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("平移列车时刻"));
    auto* form = new QFormLayout(&dlg);

    auto* shiftEdit = new QLineEdit(QStringLiteral("+10"), &dlg);
    shiftEdit->setPlaceholderText(QStringLiteral("例如 +10 (分钟), -05:00, +1:00:00"));
    form->addRow(QStringLiteral("时间偏移:"), shiftEdit);

    auto* allRadio = new QRadioButton(QStringLiteral("全列车 (第 1 ~ %1 站)").arg(n), &dlg);
    auto* rangeRadio = new QRadioButton(QStringLiteral("指定站序范围（含隐藏站）"), &dlg);

    int selMin = 0;
    int selMax = static_cast<int>(n) - 1;
    const auto rows = selectedVisibleRows();
    if (!rows.empty()) {
        selMin = static_cast<int>(rows.front());
        selMax = static_cast<int>(rows.back());
        if (selMin > 0 || selMax < static_cast<int>(n) - 1) {
            rangeRadio->setChecked(true);
        } else {
            allRadio->setChecked(true);
        }
    } else {
        allRadio->setChecked(true);
    }

    auto* rangeRow = new QHBoxLayout();
    auto* startSpin = new QSpinBox(&dlg);
    startSpin->setRange(1, static_cast<int>(n));
    startSpin->setValue(selMin + 1);
    auto* endSpin = new QSpinBox(&dlg);
    endSpin->setRange(1, static_cast<int>(n));
    endSpin->setValue(selMax + 1);
    rangeRow->addWidget(new QLabel(QStringLiteral("第"), &dlg));
    rangeRow->addWidget(startSpin);
    rangeRow->addWidget(new QLabel(QStringLiteral("站 至 第"), &dlg));
    rangeRow->addWidget(endSpin);
    rangeRow->addWidget(new QLabel(QStringLiteral("站"), &dlg));

    startSpin->setEnabled(rangeRadio->isChecked());
    endSpin->setEnabled(rangeRadio->isChecked());
    connect(rangeRadio, &QRadioButton::toggled, startSpin, &QSpinBox::setEnabled);
    connect(rangeRadio, &QRadioButton::toggled, endSpin, &QSpinBox::setEnabled);

    form->addRow(QStringLiteral("作用范围:"), allRadio);
    form->addRow(QString(), rangeRadio);
    form->addRow(QString(), rangeRow);

    auto preview = new QLabel(&dlg);
    preview->setObjectName("batchImpactLabel");
    form->addRow(preview);
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    form->addRow(buttons);
    core::Schedule pending;
    auto updatePreview = [&] {
        const auto parsed = logic::TimeParser::parseSignedShiftSeconds(
            QtSessionBridge::fromQString(shiftEdit->text()));
        buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
        if (!parsed.success) return preview->setText(QtSessionBridge::toQString(parsed.errorMessage));
        const size_t start = rangeRadio->isChecked() ? startSpin->value()-1 : 0;
        const size_t end = rangeRadio->isChecked() ? endSpin->value()-1 : n-1;
        if (start > end) return preview->setText("起始站序号不能大于结束站序号。");
        auto res = logic::TimetableService::shiftSchedule(draftSchedule_, parsed.value, start, end);
        if (!res.success) return preview->setText(QtSessionBridge::toQString(res.errorMessage));
        pending = std::move(res.value);
        preview->setText(impact(pending));
        buttons->button(QDialogButtonBox::Ok)->setEnabled(true);
    };
    connect(shiftEdit, &QLineEdit::textChanged, &dlg, updatePreview);
    connect(rangeRadio, &QRadioButton::toggled, &dlg, updatePreview);
    for (auto spin : {startSpin, endSpin}) connect(spin, &QSpinBox::valueChanged, &dlg, updatePreview);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    updatePreview();
    if (dlg.exec() != QDialog::Accepted || !buttons->button(QDialogButtonBox::Ok)->isEnabled()) return;
    draftSchedule_ = std::move(pending);
    markDraftDirty();
}

void TimetableEditorDialog::onUniformDwell() {
    if (!bridge_ || draftSchedule_.records.empty()) {
        return;
    }
    const core::Schedule& sched = draftSchedule_;
    const std::size_t n = sched.records.size();

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("统一停站时长"));
    auto* form = new QFormLayout(&dlg);

    auto* dwellEdit = new QLineEdit(QStringLiteral("2"), &dlg);
    dwellEdit->setPlaceholderText(QStringLiteral("例如 2 (分钟), 02:30"));
    form->addRow(QStringLiteral("统一停站时长:"), dwellEdit);

    auto selectedRows = selectedVisibleRows();

    auto* onlySelectedCheck = new QCheckBox(
        QStringLiteral("仅应用于当前选中的 %1 行").arg(selectedRows.size()), &dlg);
    onlySelectedCheck->setEnabled(!selectedRows.empty());
    onlySelectedCheck->setChecked(selectedRows.size() > 1);
    form->addRow(QString(), onlySelectedCheck);

    auto preview = new QLabel(&dlg);
    preview->setObjectName("batchImpactLabel");
    form->addRow(preview);
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    form->addRow(buttons);
    core::Schedule pending;
    std::vector<size_t> allRows;
    for (size_t i = 0; i < n; ++i) allRows.push_back(i);
    auto updatePreview = [&] {
        const auto parsed = logic::TimeParser::parseDuration(QtSessionBridge::fromQString(dwellEdit->text()));
        buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
        if (!parsed.success) return preview->setText(QtSessionBridge::toQString(parsed.errorMessage));
        const auto& rows = onlySelectedCheck->isChecked() ? selectedRows : allRows;
        auto res = logic::TimetableService::applyUniformDwell(sched, rows, parsed.value, cascadeCheck_->isChecked());
        if (!res.success) return preview->setText(QtSessionBridge::toQString(res.errorMessage));
        pending = std::move(res.value);
        preview->setText(impact(pending));
        buttons->button(QDialogButtonBox::Ok)->setEnabled(true);
    };
    connect(dwellEdit, &QLineEdit::textChanged, &dlg, updatePreview);
    connect(onlySelectedCheck, &QCheckBox::toggled, &dlg, updatePreview);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    updatePreview();
    if (dlg.exec() != QDialog::Accepted || !buttons->button(QDialogButtonBox::Ok)->isEnabled()) return;
    draftSchedule_ = std::move(pending);
    markDraftDirty();
}

void TimetableEditorDialog::onInterpolateLinear() {
    if (!bridge_ || draftSchedule_.records.size() < 2) {
        return;
    }
    const std::size_t n = draftSchedule_.records.size();

    std::size_t startIdx = 0;
    std::size_t endIdx = n - 1;
    const auto rows = selectedVisibleRows();
    if (rows.size() >= 2) {
        startIdx = rows.front();
        endIdx = rows.back();
    }

    auto res = logic::TimetableService::interpolateLinear(draftSchedule_, startIdx, endIdx);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("线性插值失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }
    if (schedulesEqual(draftSchedule_, res.value)) return;
    if (!confirm(this, "batchImpactConfirmDialog", "线性插值补时", impact(res.value))) return;
    draftSchedule_ = std::move(res.value);
    markDraftDirty();
}

void TimetableEditorDialog::onPasteTsv() {
    if (!bridge_ || draftSchedule_.records.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    const core::Schedule& currentSched = draftSchedule_;
    const QString clipText = QApplication::clipboard() ? QApplication::clipboard()->text() : QString();
    if (clipText.trimmed().isEmpty()) {
        QMessageBox::information(this, QStringLiteral("粘贴 TSV"),
                                 QStringLiteral("剪贴板为空，请先从 Excel 或文本表格复制 2~3 列时刻数据。"));
        return;
    }

    // Preserve the parser's endpoint rules. Insert empty placeholders for
    // filtered gaps, then merge only the visible destinations into the draft.
    QStringList lines = clipText.split(QLatin1Char('\n'));
    while (!lines.isEmpty() && lines.last().trimmed().isEmpty()) lines.removeLast();
    QStringList expanded;
    std::vector<int> destinations;
    int row = std::max(0, table_->currentRow());
    for (const auto& line : lines) {
        while (row < table_->rowCount() && table_->isRowHidden(row)) {
            if (!destinations.empty()) expanded << QStringLiteral("\t");
            ++row;
        }
        if (row == table_->rowCount()) {
            QMessageBox::warning(this, QStringLiteral("粘贴 TSV"), QStringLiteral("剩余可见站数不足。"));
            return;
        }
        destinations.push_back(row++);
        expanded << line;
    }
    if (destinations.empty()) return;
    const int startRow = destinations.front();
    const auto tsvStd = QtSessionBridge::fromQString(expanded.join(QLatin1Char('\n')));
    auto parse = [&](bool autoMidnight) {
        return logic::TimetableService::parseClipboardGrid(
            tsvStd, currentSched, startRow, autoMidnight, &doc.railwayNetwork);
    };
    auto parsedRes = parse(true);
    if (!parsedRes.success) {
        QMessageBox::warning(this, QStringLiteral("解析剪贴板失败"),
                             QtSessionBridge::toQString(parsedRes.errorMessage));
        return;
    }

    // 预览弹窗
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("粘贴 TSV 预览 (自第 %1 站起)").arg(startRow + 1));
    dlg.resize(620, 420);
    auto* v = new QVBoxLayout(&dlg);

    auto* autoMidnightCheck = new QCheckBox(QStringLiteral("自动识别跨午夜时刻 (+24h)"), &dlg);
    autoMidnightCheck->setChecked(true);
    v->addWidget(autoMidnightCheck);

    auto* previewTable = new QTableWidget(&dlg);
    previewTable->setColumnCount(5);
    previewTable->setHorizontalHeaderLabels({
        QStringLiteral("序"),
        QStringLiteral("车站"),
        QStringLiteral("停站类型"),
        QStringLiteral("到达时刻"),
        QStringLiteral("出发时刻"),
    });
    previewTable->verticalHeader()->setVisible(false);
    previewTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    previewTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    v->addWidget(previewTable, 1);

    core::Schedule candidateSched = std::move(parsedRes.value);
    auto populatePreview = [&]() {
        const auto& recs = candidateSched.records;
        previewTable->setRowCount(static_cast<int>(destinations.size()));
        for (int r = 0; r < previewTable->rowCount(); ++r) {
            const int i = destinations[r];
            const auto& rec = recs[i];
            const core::Station* st = doc.railwayNetwork.getStation(rec.stationId);
            const QString stName = st ? QtSessionBridge::toQString(st->name)
                                      : QtSessionBridge::toQString(rec.stationId);
            previewTable->setItem(r, 0, new QTableWidgetItem(QString::number(i + 1)));
            previewTable->setItem(r, 1, new QTableWidgetItem(stName));
            previewTable->setItem(r, 2, new QTableWidgetItem(stopTypeDisplayText(rec.stopType)));
            previewTable->setItem(r, 3, new QTableWidgetItem(formatTimeCell(rec.arrivalTime, false)));
            previewTable->setItem(r, 4, new QTableWidgetItem(formatTimeCell(rec.departureTime, false)));
        }
    };
    populatePreview();

    connect(autoMidnightCheck, &QCheckBox::toggled, &dlg, [&](bool checked) {
        auto nextRes = parse(checked);
        if (nextRes.success) {
            candidateSched = std::move(nextRes.value);
            populatePreview();
        }
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    v->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    for (int index : destinations) draftSchedule_.records[index] = std::move(candidateSched.records[index]);
    markDraftDirty();
}

void TimetableEditorDialog::onExportCsv() {
    if (!bridge_) {
        return;
    }
    const auto& doc = bridge_->document();
    auto trIt = doc.trains.find(trainId_);
    if (trIt == doc.trains.end()) {
        return;
    }

    core::Train exportTrain = trIt->second;
    exportTrain.schedule = draftSchedule_;

    const QString defaultName = QtSessionBridge::toQString(exportTrain.trainNumber) + QStringLiteral("_时刻表.csv");
    const QString path = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("导出列车时刻表 CSV"),
        defaultName,
        QStringLiteral("CSV 文件 (*.csv);;所有文件 (*)"));
    if (path.isEmpty()) {
        return;
    }

    const bool includeSeconds = showSecondsCheck_ && showSecondsCheck_->isChecked();
    const std::string csv = logic::TimetableService::exportTrainToCsv(
        doc, exportTrain, includeSeconds, currentTimeStyle());

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, QStringLiteral("导出失败"),
                             QStringLiteral("无法写入文件: %1").arg(file.errorString()));
        return;
    }

    // 写入 UTF-8 BOM 以便 Excel 正确识别中文编码
    static constexpr char kUtf8Bom[] = "\xEF\xBB\xBF";
    file.write(kUtf8Bom, 3);
    file.write(csv.data(), static_cast<qint64>(csv.size()));
    file.close();

    setStatusWarning(QStringLiteral("已导出 CSV 至: %1").arg(path), false);
}

}  // namespace railweave::gui
