#include "gui/StationTimetablePage.h"

#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/StationSearchUtils.h"
#include "gui/TimetableEditorDialog.h"
#include "logic/TimeUtils.h"
#include "logic/TimetableService.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QFont>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMetaMethod>
#include <QSignalBlocker>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QPushButton>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>
#include <map>
#include <set>

namespace railweave::gui {

namespace {

QString formatServiceTimeOpt(const std::optional<core::ServiceTime>& t) {
    if (!t.has_value()) {
        return QStringLiteral("—");
    }
    const bool needSec = (t->seconds % 60 != 0);
    return QtSessionBridge::toQString(
        logic::TimeFormatter::formatServiceTime(*t, needSec, logic::CrossMidnightStyle::Extended24));
}

}  // namespace

// ============================================================================
// JapaneseStationTimetableWidget
// ============================================================================

namespace {

constexpr int kJpHeaderH = 28;
constexpr int kJpHourColW = 36;
constexpr int kJpCellW = 48;
constexpr int kJpRowH = 58;
constexpr int kJpRightPad = 8;

void drawCondensedCenteredText(QPainter& painter,
                               const QRectF& rect,
                               const QFont& font,
                               const QColor& color,
                               const QString& text) {
    if (text.isEmpty()) {
        return;
    }
    painter.save();
    painter.setFont(font);
    painter.setPen(color);

    const QFontMetricsF fm(font);
    const double availW = std::max(8.0, rect.width() - 4.0);
    const double textW = fm.horizontalAdvance(text);
    const double baselineY = rect.center().y() + (fm.ascent() - fm.descent()) * 0.5;

    if (textW > availW && textW > 0.0) {
        const double sx = availW / textW;
        painter.translate(rect.center().x(), baselineY);
        painter.scale(sx, 1.0);
        painter.drawText(QPointF(-textW * 0.5, 0.0), text);
    } else {
        painter.drawText(rect, Qt::AlignCenter, text);
    }
    painter.restore();
}

}  // namespace

JapaneseStationTimetableWidget::JapaneseStationTimetableWidget(QWidget* parent)
    : QWidget(parent) {
    setMouseTracking(true);
    setAutoFillBackground(false);
    rebuildLayout();
}

void JapaneseStationTimetableWidget::setTimetableData(const QString& headerTitle,
                                                      std::vector<StationTimetableCell> cells) {
    headerTitle_ = headerTitle;
    cells_ = std::move(cells);
    hoverIndex_ = -1;
    selectedIndex_ = -1;
    rebuildLayout();
    update();
}

void JapaneseStationTimetableWidget::setMinViewportWidth(int width) {
    const int clamped = std::max(260, width);
    if (minViewportWidth_ == clamped) {
        return;
    }
    minViewportWidth_ = clamped;
    const int contentW = kJpHourColW + maxCellsPerHour_ * kJpCellW + kJpRightPad;
    const int targetW = std::max(minViewportWidth_, contentW);
    if (targetW != this->width()) {
        setFixedWidth(targetW);
    }
}

bool JapaneseStationTimetableWidget::triggerDoubleClickFirstEntry() {
    if (cells_.empty()) {
        return false;
    }
    emit entryDoubleClicked(cells_.front().trainId, cells_.front().occurrenceId);
    return true;
}

void JapaneseStationTimetableWidget::rebuildLayout() {
    hours_.clear();
    hitBoxes_.clear();
    maxCellsPerHour_ = 0;

    if (cells_.empty()) {
        hourRowCount_ = 0;
        const int targetW = std::max(minViewportWidth_, kJpHourColW + kJpCellW * 4);
        setFixedSize(targetW, kJpHeaderH + 110);
        return;
    }

    int minH = cells_.front().hour;
    int maxH = cells_.front().hour;
    for (const auto& c : cells_) {
        minH = std::min(minH, c.hour);
        maxH = std::max(maxH, c.hour);
    }

    for (int h = minH; h <= maxH; ++h) {
        hours_.push_back(h);
    }
    hourRowCount_ = static_cast<int>(hours_.size());

    std::map<int, int> countInHour;
    hitBoxes_.reserve(cells_.size());
    for (std::size_t i = 0; i < cells_.size(); ++i) {
        const int h = cells_[i].hour;
        const int col = countInHour[h]++;
        maxCellsPerHour_ = std::max(maxCellsPerHour_, col + 1);
        const int row = h - minH;
        const double x = static_cast<double>(kJpHourColW + 4 + col * kJpCellW);
        const double y = static_cast<double>(kJpHeaderH + row * kJpRowH);
        hitBoxes_.push_back(CellHitBox{i, QRectF(x, y, kJpCellW, kJpRowH)});
    }

    const int contentW = kJpHourColW + 4 + std::max(1, maxCellsPerHour_) * kJpCellW + kJpRightPad;
    const int targetW = std::max(minViewportWidth_, contentW);
    const int targetH = kJpHeaderH + hourRowCount_ * kJpRowH + 2;
    setFixedSize(targetW, targetH);
}

int JapaneseStationTimetableWidget::hitTestCell(const QPoint& pos) const {
    const QPointF p(pos);
    for (int i = 0; i < static_cast<int>(hitBoxes_.size()); ++i) {
        if (hitBoxes_[static_cast<std::size_t>(i)].rect.contains(p)) {
            return i;
        }
    }
    return -1;
}

QString JapaneseStationTimetableWidget::buildCellTooltip(const StationTimetableCell& cell) {
    QStringList lines;
    lines << QStringLiteral("车次: %1 (%2)").arg(cell.trainNumber, cell.typeShortName);
    if (!cell.directionLabel.isEmpty()) {
        lines << QStringLiteral("方向: %1").arg(cell.directionLabel);
    }
    if (!cell.corridorLabel.isEmpty()) {
        lines << QStringLiteral("进路: %1").arg(cell.corridorLabel);
    }
    if (!cell.arrivalText.isEmpty()) {
        lines << QStringLiteral("到达: %1").arg(cell.arrivalText);
    }
    if (!cell.departureText.isEmpty()) {
        lines << QStringLiteral("%1: %2")
                     .arg(cell.isPass ? QStringLiteral("通过") : QStringLiteral("出发"),
                          cell.departureText);
    }
    if (!cell.platform.isEmpty()) {
        lines << QStringLiteral("站台: %1").arg(cell.platform);
    }
    if (!cell.destinationName.isEmpty()) {
        lines << QStringLiteral("终到: %1").arg(cell.destinationName);
    }
    lines << QStringLiteral("(双击打开该车次时刻表)");
    return lines.join(QLatin1Char('\n'));
}

void JapaneseStationTimetableWidget::paintEvent(QPaintEvent* event) {
    (void)event;
    QPainter painter(this);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    const int w = width();
    const int h = height();

    // 白底背景
    painter.fillRect(rect(), Qt::white);

    // 顶部标题栏
    painter.fillRect(QRect(0, 0, w, kJpHeaderH), QColor("#F3F4F6"));
    painter.save();
    painter.setPen(QPen(QColor("#64748B"), 1.0, Qt::DotLine));
    painter.drawRect(QRectF(0.5, 0.5, w - 1.0, kJpHeaderH - 2.0));
    painter.restore();

    QFont headerFont = font();
    headerFont.setPointSizeF(9.5);
    headerFont.setBold(true);
    painter.setFont(headerFont);
    painter.setPen(QColor("#111827"));
    painter.drawText(QRect(8, 0, std::max(40, w - 16), kJpHeaderH),
                     Qt::AlignVCenter | Qt::AlignLeft,
                     headerTitle_.isEmpty() ? QStringLiteral("车站时刻表") : headerTitle_);

    const QPen gridPen(QColor("#1F2937"), 1.0);
    painter.setPen(gridPen);
    painter.drawLine(0, kJpHeaderH, w, kJpHeaderH);

    if (hours_.empty()) {
        QFont emptyFont = font();
        emptyFont.setPointSizeF(9.5);
        painter.setFont(emptyFont);
        painter.setPen(QColor("#64748B"));
        painter.drawText(QRect(0, kJpHeaderH, w, std::max(40, h - kJpHeaderH)),
                         Qt::AlignCenter,
                         QStringLiteral("当前筛选条件下暂无停站/发车时刻"));
        painter.setPen(gridPen);
        painter.drawRect(QRect(0, 0, w - 1, h - 1));
        return;
    }

    const int tableBottom = kJpHeaderH + hourRowCount_ * kJpRowH;

    // 绘制各小时行边框与左侧小时数字
    QFont hourFont = font();
    hourFont.setPointSizeF(10.5);
    for (int row = 0; row < hourRowCount_; ++row) {
        const int y = kJpHeaderH + row * kJpRowH;
        painter.setFont(hourFont);
        painter.setPen(QColor("#111827"));
        painter.drawText(QRect(0, y, kJpHourColW, kJpRowH),
                         Qt::AlignCenter,
                         QString::number(hours_[static_cast<std::size_t>(row)]));

        painter.setPen(gridPen);
        painter.drawLine(0, y + kJpRowH, w, y + kJpRowH);
    }

    // 小时列竖线与外框
    painter.setPen(gridPen);
    painter.drawLine(kJpHourColW, kJpHeaderH, kJpHourColW, tableBottom);
    painter.drawRect(QRect(0, 0, w - 1, tableBottom));

    // 绘制各车次单元格（上：种别简称，中：两位数分钟，下：终到站）
    QFont typeFont = font();
    typeFont.setPointSizeF(9.0);
    QFont minFont = font();
    minFont.setPointSizeF(11.5);
    QFont destFont = font();
    destFont.setPointSizeF(8.5);

    for (int i = 0; i < static_cast<int>(hitBoxes_.size()); ++i) {
        const auto& hb = hitBoxes_[static_cast<std::size_t>(i)];
        const auto& cell = cells_[hb.cellIndex];

        if (i == hoverIndex_) {
            painter.fillRect(hb.rect.adjusted(1.0, 1.0, -1.0, -1.0), QColor("#EFF6FF"));
        }
        if (i == selectedIndex_) {
            painter.save();
            painter.setPen(QPen(QColor("#2563EB"), 1.2, Qt::DashLine));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(hb.rect.adjusted(1.5, 2.0, -1.5, -2.0));
            painter.restore();
        }

        QColor textColor = cell.typeColor.isValid() ? cell.typeColor : QColor("#111827");
        if (cell.isPass) {
            textColor.setAlpha(185);
        }

        QFont tf = typeFont;
        QFont mf = minFont;
        QFont df = destFont;
        if (cell.isPass) {
            tf.setItalic(true);
            mf.setItalic(true);
            df.setItalic(true);
        }

        const QRectF topRect(hb.rect.left(), hb.rect.top() + 3.0, hb.rect.width(), 16.0);
        const QRectF midRect(hb.rect.left(), hb.rect.top() + 19.0, hb.rect.width(), 20.0);
        const QRectF botRect(hb.rect.left(), hb.rect.top() + 39.0, hb.rect.width(), 16.0);

        const QString typeStr = cell.isPass
                                    ? QStringLiteral("通 %1").arg(cell.typeShortName)
                                    : cell.typeShortName;
        QString minStr = QString::asprintf("%02d", cell.minute);
        if (cell.isTerminalArrival) {
            minStr += QStringLiteral("着");
        }

        drawCondensedCenteredText(painter, topRect, tf, textColor, typeStr);
        drawCondensedCenteredText(painter, midRect, mf, textColor, minStr);
        drawCondensedCenteredText(painter, botRect, df, textColor, cell.destinationName);
    }
}

void JapaneseStationTimetableWidget::mouseMoveEvent(QMouseEvent* event) {
    const int idx = hitTestCell(event->pos());
    if (idx != hoverIndex_) {
        hoverIndex_ = idx;
        update();
    }
    if (idx >= 0) {
        const auto& cell = cells_[hitBoxes_[static_cast<std::size_t>(idx)].cellIndex];
        QToolTip::showText(event->globalPosition().toPoint(), buildCellTooltip(cell), this);
    } else {
        QToolTip::hideText();
    }
    QWidget::mouseMoveEvent(event);
}

void JapaneseStationTimetableWidget::leaveEvent(QEvent* event) {
    if (hoverIndex_ != -1) {
        hoverIndex_ = -1;
        update();
    }
    QToolTip::hideText();
    QWidget::leaveEvent(event);
}

void JapaneseStationTimetableWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        const int idx = hitTestCell(event->pos());
        if (idx != selectedIndex_) {
            selectedIndex_ = idx;
            update();
        }
    }
    QWidget::mousePressEvent(event);
}

void JapaneseStationTimetableWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        const int idx = hitTestCell(event->pos());
        if (idx >= 0) {
            const auto& cell = cells_[hitBoxes_[static_cast<std::size_t>(idx)].cellIndex];
            emit entryDoubleClicked(cell.trainId, cell.occurrenceId);
            event->accept();
            return;
        }
    }
    QWidget::mouseDoubleClickEvent(event);
}

// ============================================================================
// StationTimetablePage
// ============================================================================

StationTimetablePage::StationTimetablePage(QtSessionBridge* bridge, QWidget* parent)
    : QWidget(parent), bridge_(bridge) {
    buildUi();

    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, &StationTimetablePage::onDataChanged);
        connect(bridge_, &QtSessionBridge::documentReset,
                this, &StationTimetablePage::refresh);
    }

    refresh();
}

void StationTimetablePage::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    filterLayout_ = new QVBoxLayout();
    root->addLayout(filterLayout_);
    stationLabel_ = new QLabel(QStringLiteral("车站:"), this);
    stationCombo_ = new QComboBox(this);
    stationCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    stationCombo_->setMinimumContentsLength(6);
    configureSearchableStationCombo(stationCombo_, QStringLiteral("搜索站名/副站名..."));
    stationPickBtn_ = new QToolButton(this);
    stationPickBtn_->setText(QStringLiteral("筛选"));
    stationPickBtn_->setToolTip(QStringLiteral("按关键字/线路/规模筛选车站"));
    lineFilterCombo_ = new QComboBox(this);
    lineFilterCombo_->setObjectName("stationLineFilterCombo");
    lineFilterCombo_->setToolTip(QStringLiteral("按经过本站的逻辑线路及上下行方向筛选车次"));
    lineFilterCombo_->setMaximumWidth(210);
    lineFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    lineFilterCombo_->setMinimumContentsLength(6);
    lineFilterCombo_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    lineFilterCombo_->view()->setTextElideMode(Qt::ElideNone);
    connect(lineFilterCombo_, &QComboBox::currentIndexChanged, this, &StationTimetablePage::onFilterChanged);
    corridorFilterBtn_ = new QToolButton(this);
    corridorFilterBtn_->setObjectName("stationCorridorFilterBtn");
    corridorFilterBtn_->setPopupMode(QToolButton::InstantPopup);
    corridorFilterBtn_->setMaximumWidth(175);
    corridorFilterBtn_->setMinimumWidth(96);
    corridorFilterBtn_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    corridorFilterBtn_->setText(QStringLiteral("全部进路"));
    corridorFilterMenu_ = new QMenu(corridorFilterBtn_);
    corridorFilterMenu_->setObjectName("stationCorridorFilterMenu");
    corridorFilterMenu_->installEventFilter(this);
    corridorFilterBtn_->setMenu(corridorFilterMenu_);
    auto* selectAll = corridorFilterMenu_->addAction(QStringLiteral("全选"));
    selectAll->setObjectName("corridorSelectAllAction");
    connect(selectAll, &QAction::triggered, this, [this] {
        setSelectedCorridorKeys(availableCorridorKeys());
    });
    auto* clearAll = corridorFilterMenu_->addAction(QStringLiteral("清空"));
    clearAll->setObjectName("corridorClearAllAction");
    connect(clearAll, &QAction::triggered, this, [this] { setSelectedCorridorKeys({}); });
    corridorFilterMenu_->addSeparator();
    typeFilterCombo_ = new QComboBox(this);
    typeFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    typeFilterCombo_->setMinimumContentsLength(4);
    typeFilterCombo_->setMaximumWidth(140);
    typeFilterCombo_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    showPassCheck_ = new QCheckBox(QStringLiteral("含通过"), this);
    showPassCheck_->setToolTip(QStringLiteral("勾选后同时显示仅通过不停车的车次"));
    showPassCheck_->setChecked(false);
    hideTerminalCheck_ = new QCheckBox(QStringLiteral("不显示终着"), this);
    hideTerminalCheck_->setObjectName("stationHideTerminalCheck");
    hideTerminalCheck_->setToolTip(QStringLiteral("勾选后隐藏在本站终到的车次"));
    periodFilterCombo_ = new QComboBox(this);
    periodFilterCombo_->setMaximumWidth(145);
    periodFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    periodFilterCombo_->setMinimumContentsLength(4);
    periodFilterCombo_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    periodFilterCombo_->setObjectName("stationPeriodFilter");
    periodFilterCombo_->addItems({"全部时段", "早高峰 (06-09)", "白天 (09-17)", "晚高峰 (17-20)", "夜间 (20-06)"});
    fullscreenBtn_ = new QPushButton(this);
    fullscreenBtn_->setObjectName("stationFullscreenBtn");
    setFullscreenMode(false);
    connect(periodFilterCombo_, &QComboBox::currentIndexChanged, this, &StationTimetablePage::onFilterChanged);
    connect(fullscreenBtn_, &QPushButton::clicked, this, [this] {
        emit fullscreenToggleRequested(!fullscreenMode_);
    });

    connect(stationCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &StationTimetablePage::onFilterChanged);
    connect(stationPickBtn_, &QToolButton::clicked, this, [this]() {
        if (!bridge_) {
            return;
        }
        const core::StationID curId =
            QtSessionBridge::fromQString(stationCombo_->currentData().toString());
        StationPickerDialog dlg(bridge_->document().railwayNetwork,
                                QStringLiteral("筛选查询车站"), curId, this, false);
        if (dlg.exec() == QDialog::Accepted) {
            if (const auto picked = dlg.selectedStationId()) {
                selectStation(*picked);
            }
        }
    });
    connect(hideTerminalCheck_, &QCheckBox::toggled,
            this, &StationTimetablePage::onFilterChanged);
    connect(typeFilterCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &StationTimetablePage::onFilterChanged);
    connect(showPassCheck_, &QCheckBox::toggled,
            this, &StationTimetablePage::onFilterChanged);

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(false);
    scrollArea_->setFrameShape(QFrame::StyledPanel);
    scrollArea_->setBackgroundRole(QPalette::Base);
    timetableWidget_ = new JapaneseStationTimetableWidget(scrollArea_);
    scrollArea_->setWidget(timetableWidget_);

    connect(timetableWidget_, &JapaneseStationTimetableWidget::entryDoubleClicked,
            this, &StationTimetablePage::onEntryDoubleClicked);

    root->addWidget(scrollArea_, 1);
}

void StationTimetablePage::updateFilterLayout() {
    const bool wide = fullscreenMode_ || width() >= 820;
    if (filterLayout_->count() && wide == wideFilterLayout_) return;
    wideFilterLayout_ = wide;
    // Removing the row layouts leaves their widgets owned by this page.
    while (filterLayout_->count()) delete filterLayout_->takeAt(0);
    auto addRow = [this] {
        auto* row = new QHBoxLayout();
        row->setSpacing(4);
        filterLayout_->addLayout(row);
        return row;
    };
    auto* station = addRow();
    stationCombo_->setMaximumWidth(wide ? 300 : QWIDGETSIZE_MAX);
    station->addWidget(stationLabel_);
    station->addWidget(stationCombo_, wide ? 0 : 1);
    station->addWidget(stationPickBtn_);
    if (wide) {
        station->addStretch(1);
        station->addWidget(fullscreenBtn_);
    }
    auto* filters = addRow();
    filters->addWidget(lineFilterCombo_, wide ? 0 : 1);
    filters->addWidget(corridorFilterBtn_, wide ? 0 : 1);
    if (!wide) filters = addRow();
    filters->addWidget(typeFilterCombo_, wide ? 0 : 1);
    filters->addWidget(periodFilterCombo_, wide ? 0 : 1);
    if (!wide) filters = addRow();
    filters->addWidget(showPassCheck_);
    filters->addWidget(hideTerminalCheck_);
    filters->addStretch(1);
    if (!wide) filters->addWidget(fullscreenBtn_);
}

bool StationTimetablePage::eventFilter(QObject* watched, QEvent* event) {
    if (watched == corridorFilterMenu_ && event->type() == QEvent::MouseButtonRelease) {
        auto* mouse = static_cast<QMouseEvent*>(event);
        auto* action = corridorFilterMenu_->actionAt(mouse->position().toPoint());
        if (mouse->button() == Qt::LeftButton && action && action->isCheckable()) {
            action->trigger();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

QStringList StationTimetablePage::availableCorridorKeys() const {
    QStringList keys;
    for (auto* action : corridorFilterMenu_->actions()) {
        if (action->isCheckable()) keys << action->data().toString();
    }
    return keys;
}

QStringList StationTimetablePage::selectedCorridorKeys() const {
    return QStringList(selectedCorridorKeys_.begin(), selectedCorridorKeys_.end());
}

void StationTimetablePage::setSelectedCorridorKeys(const QStringList& keys) {
    selectedCorridorKeys_ = std::set<QString>(keys.begin(), keys.end());
    onFilterChanged();
}

void StationTimetablePage::updateCorridorMenu(const QList<QPair<QString, QString>>& options) {
    // Reuse unchanged actions so a toggle never destroys its own sender.
    QList<QAction*> actions;
    for (auto* action : corridorFilterMenu_->actions()) {
        if (action->isCheckable()) actions << action;
    }
    while (actions.size() > options.size()) {
        auto* action = actions.takeLast();
        corridorFilterMenu_->removeAction(action);
        action->deleteLater();
    }
    std::set<QString> valid;
    QStringList selectedLabels;
    for (qsizetype i = 0; i < options.size(); ++i) {
        const auto& [key, label] = options[i];
        if (i == actions.size()) {
            auto* action = corridorFilterMenu_->addAction(label);
            action->setCheckable(true);
            connect(action, &QAction::toggled, this, [this, action](bool checked) {
                const auto key = action->data().toString();
                if (checked) selectedCorridorKeys_.insert(key);
                else selectedCorridorKeys_.erase(key);
                onFilterChanged();
            });
            actions << action;
        }
        auto* action = actions[i];
        action->setData(key);
        action->setText(label);
        const bool checked = selectedCorridorKeys_.count(key) != 0;
        if (checked) {
            valid.insert(key);
            selectedLabels << label;
        }
        if (action->isChecked() != checked) {
            const QSignalBlocker blocker(action);
            action->setChecked(checked);
        }
    }
    selectedCorridorKeys_.swap(valid);
    const auto count = selectedCorridorKeys_.size();
    corridorFilterBtn_->setText(!count || count == static_cast<std::size_t>(options.size())
        ? QStringLiteral("全部进路") : count == 1 ? selectedLabels.first() : QStringLiteral("已选 %1 条进路").arg(count));
    corridorFilterBtn_->setToolTip(count ? selectedLabels.join('\n') : corridorFilterBtn_->text());
}

void StationTimetablePage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateFilterLayout();
    if (scrollArea_ && timetableWidget_) {
        timetableWidget_->setMinViewportWidth(scrollArea_->viewport()->width());
    }
}

void StationTimetablePage::onDataChanged(const std::vector<core::DataChangedEvent>& events) {
    for (const auto& ev : events) {
        if (ev.entity == core::DataChangedEvent::EntityType::Train ||
            ev.entity == core::DataChangedEvent::EntityType::Schedule ||
            ev.entity == core::DataChangedEvent::EntityType::TrainType ||
            ev.entity == core::DataChangedEvent::EntityType::Line ||
            ev.entity == core::DataChangedEvent::EntityType::Station) {
            refresh();
            return;
        }
    }
}

void StationTimetablePage::onFilterChanged() {
    if (populating_ || !bridge_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    populateTable(bridge_->document());
}

void StationTimetablePage::populateStationAndFilters(const core::ProjectDocument& doc) {
    const QString prevStation = stationCombo_->currentData().toString();
    const QString prevType = typeFilterCombo_->currentData().toString();

    stationCombo_->clear();
    std::vector<const core::Station*> stations;
    for (const auto& [sid, st] : doc.railwayNetwork.stations()) {
        (void)sid;
        if (st.isSignalBox()) {
            continue;
        }
        stations.push_back(&st);
    }
    std::sort(stations.begin(), stations.end(),
              [](const core::Station* a, const core::Station* b) {
                  if (a->name != b->name) {
                      return a->name < b->name;
                  }
                  return a->id < b->id;
              });
    for (const core::Station* st : stations) {
        stationCombo_->addItem(formatStationSearchLabel(*st, &doc.railwayNetwork.stationLevelConfig()),
                               QtSessionBridge::toQString(st->id));
    }
    const int stIdx = stationCombo_->findData(prevStation);
    if (stIdx >= 0) {
        stationCombo_->setCurrentIndex(stIdx);
    } else if (stationCombo_->count() > 0) {
        stationCombo_->setCurrentIndex(0);
    }

    typeFilterCombo_->clear();
    typeFilterCombo_->addItem(QStringLiteral("全部种别"), QString());
    std::vector<const core::TrainType*> types;
    for (const auto& [id, tt] : doc.trainTypes) {
        (void)id;
        types.push_back(&tt);
    }
    std::sort(types.begin(), types.end(),
              [](const core::TrainType* a, const core::TrainType* b) { return a->name < b->name; });
    for (const core::TrainType* tt : types) {
        typeFilterCombo_->addItem(QtSessionBridge::toQString(tt->name),
                                  QtSessionBridge::toQString(tt->id));
    }
    const int typeIdx = typeFilterCombo_->findData(prevType);
    typeFilterCombo_->setCurrentIndex(typeIdx >= 0 ? typeIdx : 0);
}

void StationTimetablePage::updateLineFilterOptions(const core::ProjectDocument& doc,
                                                   const QString& selection) {
    const QSignalBlocker blocker(lineFilterCombo_);
    lineFilterCombo_->clear();
    lineNeighbors_.clear();
    lineFilterCombo_->addItem(QStringLiteral("全部线路"), QString());
    const auto stId = selectedStationId();
    const auto& network = doc.railwayNetwork;
    std::vector<const core::Line*> lines;
    for (const auto& [id, line] : network.lines()) {
        const auto& ids = line.stationIds;
        if (!stId.empty() && std::find(ids.begin(), ids.end(), stId) != ids.end())
            lines.push_back(&line);
    }
    std::sort(lines.begin(), lines.end(), [](const auto* a, const auto* b) {
        return a->name == b->name ? a->id < b->id : a->name < b->name;
    });
    auto stationName = [&](const core::StationID& id) {
        const auto* st = network.getStation(id);
        return QtSessionBridge::toQString(st ? st->name : id);
    };
    for (const auto* line : lines) {
        std::vector<core::StationID> ids;
        for (const auto& id : line->stationIds) {
            const auto* st = network.getStation(id);
            if (!st || !st->isSignalBox()) ids.push_back(id);
        }
        const auto key = QtSessionBridge::toQString(line->id);
        const auto name = QtSessionBridge::toQString(line->name);
        auto& neighbors = lineNeighbors_[key];
        for (std::size_t i = 0; i < ids.size(); ++i) {
            if (ids[i] != stId) continue;
            if (i) neighbors.prev.insert(ids[i - 1]);
            if (i + 1 < ids.size()) neighbors.next.insert(ids[i + 1]);
        }
        lineFilterCombo_->addItem(QStringLiteral("%1（双向）").arg(name), key + "|both");
        if (neighbors.prev.empty() && neighbors.next.empty()) continue;
        const auto start = stationName(ids.front());
        const auto end = stationName(ids.back());
        lineFilterCombo_->addItem(start == end ? QStringLiteral("  %1 · 正向").arg(name)
                                               : QStringLiteral("  %1 · 往%2方向").arg(name, end),
                                  key + "|fwd");
        lineFilterCombo_->addItem(start == end ? QStringLiteral("  %1 · 反向").arg(name)
                                               : QStringLiteral("  %1 · 往%2方向").arg(name, start),
                                  key + "|rev");
    }
    auto* view = lineFilterCombo_->view();
    const auto metrics = view->fontMetrics();
    int longest = 0;
    for (int i = 0; i < lineFilterCombo_->count(); ++i)
        longest = std::max(longest, metrics.horizontalAdvance(lineFilterCombo_->itemText(i)));
    view->setMinimumWidth(longest + 48);
    lineFilterCombo_->setCurrentIndex(std::max(0, lineFilterCombo_->findData(selection)));
}

void StationTimetablePage::populateTable(const core::ProjectDocument& doc) {
    if (!timetableWidget_) {
        return;
    }
    if (scrollArea_) {
        timetableWidget_->setMinViewportWidth(scrollArea_->viewport()->width());
    }

    const QString stIdQ = stationCombo_->currentData().toString();
    const core::StationID stId = QtSessionBridge::fromQString(stIdQ);
    if (lastCorridorStationId_ != stId) {
        updateLineFilterOptions(doc, {});
        selectedCorridorKeys_.clear();
        lastCorridorStationId_ = stId;
    }
    if (stIdQ.isEmpty()) {
        updateCorridorMenu({});
        timetableWidget_->setTimetableData(QStringLiteral("车站时刻表"), {});
        return;
    }

    const core::Station* station = doc.railwayNetwork.getStation(stId);
    const QString stationName = station ? QtSessionBridge::toQString(station->name) : stIdQ;

    const QString filterTypeId = typeFilterCombo_->currentData().toString();
    const auto allEntries = logic::StationTimetableService::queryStation(doc, stId);
    struct Row {
        const logic::StationTimetableEntry* entry;
        QString key;
    };
    std::vector<Row> rows;
    std::map<QString, QString> labels;
    for (const auto& e : allEntries) {
        if (e.stopType == core::StopType::None ||
            (e.stopType == core::StopType::Pass && !showPassCheck_->isChecked())) continue;
        const bool isTerminalArrival = !e.departureTime && e.stopType == core::StopType::Stop && e.arrivalTime;
        if ((!e.departureTime && !isTerminalArrival) ||
            (hideTerminalCheck_->isChecked() && isTerminalArrival)) continue;

        const QString key = QStringLiteral("%1->%2").arg(QtSessionBridge::toQString(e.prevStationId),
                                                        QtSessionBridge::toQString(e.nextStationId));
        rows.push_back({&e, key});
        if (labels.count(key)) continue;
        const auto prev = QtSessionBridge::toQString(e.prevStationName);
        const auto next = QtSessionBridge::toQString(e.nextStationName);
        if (e.prevStationId.empty()) {
            labels[key] = e.nextStationId.empty() ? QStringLiteral("本站始发终着")
                                                  : QStringLiteral("始发 → %1").arg(next);
        } else if (e.nextStationId.empty()) {
            labels[key] = QStringLiteral("%1 → 终着").arg(prev);
        } else {
            labels[key] = QStringLiteral("%1 → %2").arg(prev, next);
            if (e.prevStationId == e.nextStationId) labels[key] += QStringLiteral(" (折返)");
        }
    }
    QList<QPair<QString, QString>> options;
    for (const auto& [key, label] : labels) options.append(qMakePair(key, label));
    auto group = [](const QString& key) {
        return key.startsWith("->") ? 1 : key.endsWith("->") ? 2 : 0;
    };
    std::stable_sort(options.begin(), options.end(), [&](const auto& a, const auto& b) {
        const int ga = group(a.first), gb = group(b.first);
        return ga != gb ? ga < gb : a.second < b.second;
    });
    updateCorridorMenu(options);
    const auto count = selectedCorridorKeys_.size();
    const bool restrictCorridors = count > 0 && count < labels.size();
    QStringList headerParts{stationName};
    const auto lineData = lineFilterCombo_->currentData().toString();
    const auto separator = lineData.lastIndexOf('|');
    const auto mode = lineData.mid(separator + 1);
    const auto line = lineNeighbors_.find(lineData.left(separator));
    if (!lineData.isEmpty()) headerParts << lineFilterCombo_->currentText().trimmed();
    if (count == 1) headerParts << labels.at(*selectedCorridorKeys_.begin());
    else if (restrictCorridors) headerParts << QStringLiteral("已选%1条进路").arg(count);
    if (!filterTypeId.isEmpty()) {
        headerParts << typeFilterCombo_->currentText();
    }
    const int period = periodFilterCombo_->currentIndex();
    if (period > 0) headerParts << periodFilterCombo_->currentText();
    headerParts << QStringLiteral("时刻表");
    const QString headerTitle = headerParts.join(QLatin1Char(' '));

    std::vector<StationTimetableCell> cells;
    cells.reserve(rows.size());
    for (const auto& row : rows) {
        if (restrictCorridors && !selectedCorridorKeys_.count(row.key)) continue;
        const auto& e = *row.entry;
        if (line != lineNeighbors_.end()) {
            // Reverse travel swaps the two neighbor sets. Only arrivals without
            // a following station use the incoming side of the line.
            const auto& neighbors = line->second;
            const bool arrival = e.nextStationId.empty();
            const auto& id = arrival ? e.prevStationId : e.nextStationId;
            const bool fwd = (arrival ? neighbors.prev : neighbors.next).count(id);
            const bool rev = (arrival ? neighbors.next : neighbors.prev).count(id);
            if (id.empty() || !(mode == "fwd" ? fwd : mode == "rev" ? rev : fwd || rev)) continue;
        }
        auto trIt = doc.trains.find(e.trainId);
        if (!filterTypeId.isEmpty()) {
            if (trIt == doc.trains.end() ||
                QtSessionBridge::toQString(trIt->second.trainTypeId) != filterTypeId) {
                continue;
            }
        }

        const bool isTerminalArrival = !e.departureTime;
        const auto& dispTime = isTerminalArrival ? e.arrivalTime : e.departureTime;
        const int hour = ((dispTime->seconds % 86400 + 86400) % 86400) / 3600;
        const int bucket = hour < 6 || hour >= 20 ? 4 : hour < 9 ? 1 : hour < 17 ? 2 : 3;
        if (period && period != bucket) continue;

        StationTimetableCell cell;
        cell.trainId = QtSessionBridge::toQString(e.trainId);
        cell.occurrenceId = QtSessionBridge::toQString(e.occurrenceId);
        cell.trainNumber = QtSessionBridge::toQString(e.trainNumber);
        if (e.visitNumber > 1) {
            cell.trainNumber += QStringLiteral(" (第%1次)").arg(e.visitNumber);
        }

        QString typeShort = QtSessionBridge::toQString(e.trainTypeDiaName).trimmed();
        if (typeShort.isEmpty() && trIt != doc.trains.end()) {
            if (auto ttIt = doc.trainTypes.find(trIt->second.trainTypeId);
                ttIt != doc.trainTypes.end()) {
                typeShort = QtSessionBridge::toQString(
                    !ttIt->second.diaName.empty() ? ttIt->second.diaName : ttIt->second.name);
            }
        }
        cell.typeShortName = typeShort.isEmpty() ? QStringLiteral("列车") : typeShort;

        QString colorStr = QtSessionBridge::toQString(e.trainTypeColor);
        if (colorStr.isEmpty() && trIt != doc.trains.end()) {
            colorStr = QtSessionBridge::toQString(
                doc.getEffectiveTrainTypeColor(trIt->second.trainTypeId));
        }
        QColor color(colorStr);
        if (!color.isValid()) {
            color = QColor("#111827");
        }
        cell.typeColor = color;

        QString destName = QtSessionBridge::toQString(e.destinationName).trimmed();
        if (isTerminalArrival && (destName.isEmpty() || destName == stationName)) {
            destName = QStringLiteral("终到");
        }
        cell.destinationName = destName;
        cell.directionLabel = QtSessionBridge::toQString(e.directionLabel);
        cell.corridorLabel = labels.at(row.key);
        cell.platform = QtSessionBridge::toQString(e.platform);
        cell.arrivalText = e.arrivalTime.has_value() ? formatServiceTimeOpt(e.arrivalTime) : QString();
        cell.departureText =
            e.departureTime.has_value() ? formatServiceTimeOpt(e.departureTime) : QString();
        cell.displaySeconds = std::max<int64_t>(0, dispTime->seconds);
        cell.hour = static_cast<int>(cell.displaySeconds / 3600);
        cell.minute = static_cast<int>((cell.displaySeconds % 3600) / 60);
        cell.isPass = (e.stopType == core::StopType::Pass);
        cell.isTerminalArrival = isTerminalArrival;

        cells.push_back(std::move(cell));
    }

    std::sort(cells.begin(), cells.end(),
              [](const StationTimetableCell& a, const StationTimetableCell& b) {
                  if (a.displaySeconds != b.displaySeconds) {
                      return a.displaySeconds < b.displaySeconds;
                  }
                  if (a.trainNumber != b.trainNumber) {
                      return a.trainNumber < b.trainNumber;
                  }
                  return a.trainId < b.trainId;
              });

    timetableWidget_->setTimetableData(headerTitle, std::move(cells));
}

void StationTimetablePage::refresh() {
    if (!bridge_ || !stationCombo_ || !timetableWidget_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    const auto& doc = bridge_->document();
    populateStationAndFilters(doc);
    if (lastCorridorStationId_ == selectedStationId())
        updateLineFilterOptions(doc, lineFilterCombo_->currentData().toString());
    populateTable(doc);
}

void StationTimetablePage::setFullscreenMode(bool fullscreen) {
    fullscreenMode_ = fullscreen;
    updateFilterLayout();
    fullscreenBtn_->setText(fullscreen ? QStringLiteral("退出全屏 (Esc)") : QStringLiteral("全屏查看"));
    fullscreenBtn_->setStyleSheet(fullscreen ? QStringLiteral(
        "QPushButton { background: #1D4ED8; color: white; padding: 5px 10px; border-radius: 4px; }") : QString());
}

StationTimetablePage::StationViewState StationTimetablePage::viewState() const {
    return {selectedStationId(), lineFilterCombo_->currentData().toString(), selectedCorridorKeys(),
            typeFilterCombo_->currentData().toString(), periodFilterCombo_->currentIndex(),
            showPassCheck_->isChecked(), hideTerminalCheck_->isChecked(), scrollArea_->horizontalScrollBar()->value(),
            scrollArea_->verticalScrollBar()->value()};
}

void StationTimetablePage::restoreViewState(const StationViewState& state) {
    if (!bridge_) return;
    ScopedBoolGuard guard(populating_);
    stationCombo_->setCurrentIndex(stationCombo_->findData(QtSessionBridge::toQString(state.stationId)));
    typeFilterCombo_->setCurrentIndex(std::max(0, typeFilterCombo_->findData(state.typeData)));
    periodFilterCombo_->setCurrentIndex(state.periodIndex);
    showPassCheck_->setChecked(state.showPass);
    hideTerminalCheck_->setChecked(state.hideTerminal);
    lastCorridorStationId_ = selectedStationId();
    updateLineFilterOptions(bridge_->document(), state.lineData);
    setSelectedCorridorKeys(state.selectedCorridors);
    populateTable(bridge_->document());
    scrollArea_->horizontalScrollBar()->setValue(state.scrollX);
    scrollArea_->verticalScrollBar()->setValue(state.scrollY);
}

void StationTimetablePage::selectStation(const core::StationID& stationId) {
    if (!bridge_ || !stationCombo_) {
        return;
    }
    const QString target = QtSessionBridge::toQString(stationId);
    int idx = stationCombo_->findData(target);
    if (idx < 0) {
        refresh();
        idx = stationCombo_->findData(target);
    }
    if (idx >= 0) {
        stationCombo_->setCurrentIndex(idx);
    }
}

core::StationID StationTimetablePage::selectedStationId() const {
    if (!stationCombo_) {
        return {};
    }
    return QtSessionBridge::fromQString(stationCombo_->currentData().toString());
}

void StationTimetablePage::onEntryDoubleClicked(const QString& trainId, const QString& occurrenceId) {
    if (!trainId.isEmpty()) {
        emit openTrainTimetableRequested(trainId, occurrenceId);
    }
}

}  // namespace railweave::gui
