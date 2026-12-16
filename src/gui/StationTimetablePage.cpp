#include "gui/StationTimetablePage.h"

#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/StationSearchUtils.h"
#include "gui/TimetableEditorDialog.h"
#include "logic/TimeUtils.h"
#include "logic/TimetableService.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFont>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaMethod>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollArea>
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

    auto* filterRow1 = new QHBoxLayout();
    filterRow1->setSpacing(4);
    auto* stLabel = new QLabel(QStringLiteral("车站:"), this);
    stationCombo_ = new QComboBox(this);
    stationCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    stationCombo_->setMinimumContentsLength(6);
    configureSearchableStationCombo(stationCombo_, QStringLiteral("搜索站名/副站名..."));
    stationPickBtn_ = new QToolButton(this);
    stationPickBtn_->setText(QStringLiteral("筛选"));
    stationPickBtn_->setToolTip(QStringLiteral("按关键字/线路/规模筛选车站"));
    filterRow1->addWidget(stLabel);
    filterRow1->addWidget(stationCombo_, 1);
    filterRow1->addWidget(stationPickBtn_);
    root->addLayout(filterRow1);

    auto* filterRow2 = new QHBoxLayout();
    filterRow2->setSpacing(4);
    dirFilterCombo_ = new QComboBox(this);
    dirFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    dirFilterCombo_->setMinimumContentsLength(4);
    typeFilterCombo_ = new QComboBox(this);
    typeFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    typeFilterCombo_->setMinimumContentsLength(4);
    showPassCheck_ = new QCheckBox(QStringLiteral("含通过"), this);
    showPassCheck_->setToolTip(QStringLiteral("勾选后同时显示仅通过不停车的车次"));
    showPassCheck_->setChecked(false);
    filterRow2->addWidget(dirFilterCombo_, 1);
    filterRow2->addWidget(typeFilterCombo_, 1);
    filterRow2->addWidget(showPassCheck_);
    root->addLayout(filterRow2);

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
    connect(dirFilterCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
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

void StationTimetablePage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (scrollArea_ && timetableWidget_) {
        timetableWidget_->setMinViewportWidth(scrollArea_->viewport()->width());
    }
}

void StationTimetablePage::onDataChanged(const std::vector<core::DataChangedEvent>& events) {
    for (const auto& ev : events) {
        if (ev.entity == core::DataChangedEvent::EntityType::Train ||
            ev.entity == core::DataChangedEvent::EntityType::Schedule ||
            ev.entity == core::DataChangedEvent::EntityType::TrainType ||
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
    const QString prevDir = dirFilterCombo_->currentData().toString();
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

    std::set<std::string> dirs;
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        if (!tr.directionLabel.empty()) {
            dirs.insert(tr.directionLabel);
        }
    }
    dirFilterCombo_->clear();
    dirFilterCombo_->addItem(QStringLiteral("全部方向"), QString());
    for (const auto& d : dirs) {
        const QString dq = QtSessionBridge::toQString(d);
        dirFilterCombo_->addItem(dq, dq);
    }
    const int dirIdx = dirFilterCombo_->findData(prevDir);
    dirFilterCombo_->setCurrentIndex(dirIdx >= 0 ? dirIdx : 0);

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

void StationTimetablePage::populateTable(const core::ProjectDocument& doc) {
    if (!timetableWidget_) {
        return;
    }
    if (scrollArea_) {
        timetableWidget_->setMinViewportWidth(scrollArea_->viewport()->width());
    }

    const QString stIdQ = stationCombo_->currentData().toString();
    if (stIdQ.isEmpty()) {
        timetableWidget_->setTimetableData(QStringLiteral("车站时刻表"), {});
        return;
    }

    const core::StationID stId = QtSessionBridge::fromQString(stIdQ);
    const core::Station* station = doc.railwayNetwork.getStation(stId);
    const QString stationName = station ? QtSessionBridge::toQString(station->name) : stIdQ;

    const QString filterDir = dirFilterCombo_->currentData().toString();
    const QString filterTypeId = typeFilterCombo_->currentData().toString();
    const bool includePass = showPassCheck_ && showPassCheck_->isChecked();

    QStringList headerParts{stationName};
    if (!filterDir.isEmpty()) {
        headerParts << filterDir;
    }
    if (!filterTypeId.isEmpty()) {
        headerParts << typeFilterCombo_->currentText();
    }
    headerParts << QStringLiteral("时刻表");
    const QString headerTitle = headerParts.join(QLatin1Char(' '));

    const auto allEntries = logic::StationTimetableService::queryStation(doc, stId);
    std::vector<StationTimetableCell> cells;
    cells.reserve(allEntries.size());

    for (const auto& e : allEntries) {
        if (e.stopType == core::StopType::None) {
            continue;
        }
        if (e.stopType == core::StopType::Pass && !includePass) {
            continue;
        }
        if (!filterDir.isEmpty() && QtSessionBridge::toQString(e.directionLabel) != filterDir) {
            continue;
        }
        auto trIt = doc.trains.find(e.trainId);
        if (!filterTypeId.isEmpty()) {
            if (trIt == doc.trains.end() ||
                QtSessionBridge::toQString(trIt->second.trainTypeId) != filterTypeId) {
                continue;
            }
        }

        std::optional<core::ServiceTime> dispTime = e.departureTime;
        bool isTerminalArrival = false;
        if (!dispTime.has_value() && e.stopType == core::StopType::Stop && e.arrivalTime.has_value()) {
            dispTime = e.arrivalTime;
            isTerminalArrival = true;
        }
        if (!dispTime.has_value()) {
            continue;
        }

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
    populateTable(doc);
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
