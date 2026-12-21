#include "gui/TrackPickerDialog.h"
#include <QMenu>
#include "gui/SchedulingWorkbench.h"

#include "app/TrainCommands.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/TrainPanels.h"
#include "logic/TimetableService.h"

#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QFont>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPersistentModelIndex>
#include <QScrollBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <algorithm>
#include <memory>
#include <optional>

namespace railweave::gui {

namespace {

QString formatCompactTime(const std::optional<core::ServiceTime>& t) {
    if (!t.has_value()) {
        return QString();
    }
    const bool needSec = (t->seconds % 60 != 0);
    return QtSessionBridge::toQString(
        logic::TimeFormatter::formatServiceTime(*t, needSec, logic::CrossMidnightStyle::Extended24));
}

// 编辑器不把文本写回表格模型。只有 Enter 会发起命令，失焦、隐藏和 Esc 都取消。
class AxisTimeEditor final : public QLineEdit {
public:
    explicit AxisTimeEditor(QWidget* parent) : QLineEdit(parent) {
        setObjectName(QStringLiteral("axisTimeEditor"));
        setAttribute(Qt::WA_DeleteOnClose);
        setAlignment(Qt::AlignCenter);
        setStyleSheet(QStringLiteral(
            "QLineEdit { background: white; color: #1E293B; border: 2px solid #E60033;"
            " border-radius: 3px; selection-background-color: #334155; }"));
    }

protected:
    bool event(QEvent* event) override {
        if (event->type() == QEvent::ShortcutOverride &&
            static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
            event->accept();
            return true;
        }
        return QLineEdit::event(event);
    }
    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Escape) {
            close();
            return;
        }
        QLineEdit::keyPressEvent(event);
    }
    void focusOutEvent(QFocusEvent* event) override {
        QLineEdit::focusOutEvent(event);
        close();
    }
    void hideEvent(QHideEvent* event) override {
        QLineEdit::hideEvent(event);
        setObjectName(QString());
        deleteLater();
    }
};

const core::ScheduleRecord* findStop(const core::ProjectDocument& doc, const core::Train& train,
                                    const core::OccurrenceID& occurrence) {
    const auto& records = train.schedule.records;
    const auto it = std::find_if(records.begin(), records.end(), [&](const auto& rec) {
        return rec.occurrenceId == occurrence;
    });
    if (it == records.end() || it->stopType != core::StopType::Stop) return nullptr;
    const auto* station = doc.railwayNetwork.getStation(it->stationId);
    return station && !station->isSignalBox() ? &*it : nullptr;
}

// 与时刻表校验一致，跨站逆序作为业务警告，允许用户分步调整相邻站。
QString adjacentTimeWarning(const core::Schedule& schedule, std::size_t index) {
    const auto& rows = schedule.records;
    const auto& current = rows[index];
    for (auto i = index; i > 0 && current.arrivalTime; --i) {
        const auto& prev = rows[i - 1];
        const auto& last = prev.departureTime ? prev.departureTime : prev.arrivalTime;
        if (!last || prev.stopType == core::StopType::None) continue;
        if (*current.arrivalTime < *last) return QStringLiteral("到达早于前站时刻，请检查跨日或前站设置");
        break;
    }
    for (auto i = index + 1; i < rows.size() && current.departureTime; ++i) {
        const auto& next = rows[i];
        const auto& first = next.arrivalTime ? next.arrivalTime : next.departureTime;
        if (!first || next.stopType == core::StopType::None) continue;
        if (*first < *current.departureTime) return QStringLiteral("出发晚于后站时刻，请检查跨日或后站设置");
        break;
    }
    return {};
}

}  // namespace

void SchedulingWorkbench::onAxisTimetableCellDoubleClicked(int row, int col) {
    auto* table = axisTimetableTable_;
    if (!bridge_ || populating_ || !table->isVisible() || row < 0 || col < 0) return;
    const QPersistentModelIndex cell(table->model()->index(row, col));
    if (!cell.isValid() || cell.data(Qt::UserRole + 2).toBool()) return;
    const auto tid = QtSessionBridge::fromQString(cell.data(Qt::UserRole).toString());
    const auto occ = QtSessionBridge::fromQString(cell.data(Qt::UserRole + 1).toString());
    if (tid.empty() || occ.empty()) return;
    const auto& doc = bridge_->document();
    const auto trainIt = doc.trains.find(tid);
    if (trainIt == doc.trains.end()) return;
    const auto& train = trainIt->second;
    const auto* stop = findStop(doc, train, occ);
    if (!stop) {
        emit statusHintChanged(QStringLiteral("仅可编辑停车站的到发时刻"), true);
        return;
    }
    if (train.baseTrainId && train.syncWithBase) {
        emit statusHintChanged(QStringLiteral("此车次随基底同步，请编辑基底车次或先取消同步"), true);
        return;
    }

    const auto& records = train.schedule.records;
    const bool arrival = stop != &records.front();
    const bool departure = stop != &records.back();
    if (!arrival && !departure) return;
    const QString format = arrival && departure ? QStringLiteral("到达 / 出发")
                           : arrival ? QStringLiteral("到达") : QStringLiteral("出发");
    const QString hint = QStringLiteral("%1 · 输入%2，支持 0730 或 07:30:15，Enter 保存，Esc 取消")
                             .arg(QtSessionBridge::toQString(train.trainNumber), format);
    QStringList times;
    if (arrival) times << formatCompactTime(stop->arrivalTime);
    if (departure) times << formatCompactTime(stop->departureTime);
    table->scrollTo(cell);
    auto* edit = new AxisTimeEditor(table->viewport());
    edit->setAccessibleName(format);
    edit->setToolTip(hint);
    edit->setPlaceholderText(format);
    edit->setText(times.join(QStringLiteral(" / ")));
    auto* label = new QLabel(format, edit);
    label->setAttribute(Qt::WA_TransparentForMouseEvents);
    label->setStyleSheet(QStringLiteral("color: #64748B; background: transparent;"));
    const int labelWidth = label->sizeHint().width() + 10;
    edit->setTextMargins(labelWidth, 0, 0, 0);
    auto rect = table->visualRect(cell);
    const int minWidth = edit->fontMetrics().horizontalAdvance(
        arrival && departure ? QStringLiteral("00:00:00 / 00:00:00") : QStringLiteral("00:00:00")) + 24;
    rect.setWidth(std::min(table->viewport()->width(), std::max(rect.width(), minWidth + labelWidth)));
    rect.moveLeft(std::clamp(rect.left(), 0, table->viewport()->width() - rect.width()));
    edit->setGeometry(rect);
    label->setGeometry(6, 0, labelWidth, rect.height());
    connect(table->model(), &QAbstractItemModel::modelAboutToBeReset, edit, &QWidget::close);
    connect(table->model(), &QAbstractItemModel::layoutAboutToBeChanged, edit, &QWidget::close);
    for (auto* bar : {table->verticalScrollBar(), table->horizontalScrollBar()})
        connect(bar, &QScrollBar::valueChanged, edit, &QWidget::close);
    for (auto* header : {table->horizontalHeader(), table->verticalHeader()}) {
        connect(header, &QHeaderView::sectionResized, edit, &QWidget::close);
        connect(header, &QHeaderView::sectionMoved, edit, &QWidget::close);
    }
    connect(edit, &QLineEdit::returnPressed, this,
            [this, edit, cell, tid, occ, original = *stop, arrival, departure, format] {
        if (!edit->isVisible() || !cell.isValid()) return;
        const auto fields = edit->text().split(QLatin1Char('/'));
        auto invalid = [this, edit](const QString& reason) {
            edit->selectAll();
            emit statusHintChanged(reason, true);
        };
        if (fields.size() != int(arrival) + int(departure)) {
            invalid(QStringLiteral("请按“%1”格式输入时刻").arg(format));
            return;
        }
        auto changed = original;
        int field = 0;
        for (auto* value : {arrival ? &changed.arrivalTime : nullptr,
                            departure ? &changed.departureTime : nullptr}) {
            if (!value) continue;
            const auto parsed = logic::TimeParser::parseServiceTime(
                QtSessionBridge::fromQString(fields.at(field++).trimmed()));
            if (!parsed.success) {
                invalid(QStringLiteral("时刻无效，请输入 0730、073015 或 07:30:15"));
                return;
            }
            *value = parsed.value;
        }
        if (arrival && departure && *changed.departureTime < *changed.arrivalTime) {
            invalid(QStringLiteral("出发不能早于到达，跨日可用 25:00 表示次日 01:00"));
            return;
        }
        edit->close();
        if (changed.arrivalTime == original.arrivalTime && changed.departureTime == original.departureTime) return;

        // 在编辑事件返回后重查稳定 ID，拒绝覆盖刷新、切换工程或其他命令产生的新数据。
        QTimer::singleShot(0, this, [this, cell, tid, occ, original, changed, arrival, departure] {
            if (!bridge_ || !cell.isValid() || !axisTimetableTable_->isVisible()
                || QtSessionBridge::fromQString(cell.data(Qt::UserRole).toString()) != tid
                || QtSessionBridge::fromQString(cell.data(Qt::UserRole + 1).toString()) != occ) {
                emit statusHintChanged(QStringLiteral("线路时刻表已切换，未写入时刻"), true);
                return;
            }
            const auto& latest = bridge_->document();
            const auto it = latest.trains.find(tid);
            const auto* record = it == latest.trains.end() ? nullptr : findStop(latest, it->second, occ);
            if (!record || record->stationId != original.stationId ||
                record->arrivalTime != original.arrivalTime || record->departureTime != original.departureTime ||
                (record != &it->second.schedule.records.front()) != arrival ||
                (record != &it->second.schedule.records.back()) != departure ||
                (it->second.baseTrainId && it->second.syncWithBase)) {
                emit statusHintChanged(QStringLiteral("车次或停站已变更，请重新编辑时刻"), true);
                return;
            }
            auto schedule = it->second.schedule;
            const auto index = static_cast<std::size_t>(record - it->second.schedule.records.data());
            auto& target = schedule.records[index];
            target.arrivalTime = changed.arrivalTime;
            target.departureTime = changed.departureTime;
            const QString warning = adjacentTimeWarning(schedule, index);
            const auto result = bridge_->execute(std::make_unique<app::ModifyScheduleCommand>(
                tid, std::move(schedule), "编辑线路时刻表到发时刻"), false);
            if (!result.success) emit statusHintChanged(QtSessionBridge::toQString(result.errorMessage), true);
            else if (!warning.isEmpty()) emit statusHintChanged(QStringLiteral("已更新时刻，") + warning, true);
            else emit statusHintChanged(QStringLiteral("已更新线路时刻表"), false);
        });
    });
    edit->show();
    edit->setFocus();
    edit->selectAll();
    emit statusHintChanged(hint, false);
}

void SchedulingWorkbench::onCanvasTrainClicked(const QString& trainId) {
    switchEditingTrain(QtSessionBridge::fromQString(trainId));
}

void SchedulingWorkbench::onCanvasTrainDoubleClicked(const QString& trainId) {
    emit openTimetableDialogRequested(trainId, QString());
}

void SchedulingWorkbench::onCanvasStationClicked(const QString& stationId) {
    const core::StationID sid = QtSessionBridge::fromQString(stationId);
    if (bridge_ && !sid.empty()) {
        if (const core::Station* st = bridge_->document().railwayNetwork.getStation(sid);
            st && st->isSignalBox()) {
            emit statusHintChanged(
                QStringLiteral("[信] %1 为独立信号场，不办理客运停站，无车站时刻表")
                    .arg(QtSessionBridge::toQString(st->name)),
                false);
            return;
        }
    }
    if (stationTimetablePage_ && !sid.empty()) {
        stationTimetablePage_->selectStation(sid);
        showEditorPage(2);
        emit statusHintChanged(
            QStringLiteral("已切换至车站 %1 的单站时刻表").arg(stationDisplayName(sid)),
            false);
    }
}

void SchedulingWorkbench::onCanvasNodeTimeDragged(const QString& trainIdQ,
                                                  const QString& occIdQ,
                                                  bool isArrival,
                                                  qint64 deltaSeconds,
                                                  bool cascadeFollowing) {
    if (!bridge_ || deltaSeconds == 0) {
        return;
    }
    const core::TrainID trainId = QtSessionBridge::fromQString(trainIdQ);
    const core::OccurrenceID occId = QtSessionBridge::fromQString(occIdQ);
    const auto& doc = bridge_->document();
    auto trIt = doc.trains.find(trainId);
    if (trIt == doc.trains.end()) {
        return;
    }
    const core::Train& train = trIt->second;
    core::Schedule sched = train.schedule;

    std::optional<std::size_t> recIdxOpt;
    for (std::size_t i = 0; i < sched.records.size(); ++i) {
        if (sched.records[i].occurrenceId == occId) {
            recIdxOpt = i;
            break;
        }
    }
    if (!recIdxOpt.has_value()) {
        return;
    }
    const std::size_t recIdx = *recIdxOpt;

    if (cascadeFollowing) {
        auto shiftRes = logic::TimetableService::shiftSchedule(
            sched, static_cast<int64_t>(deltaSeconds), recIdx, sched.records.size() - 1);
        if (!shiftRes.success) {
            emit statusHintChanged(QtSessionBridge::toQString(shiftRes.errorMessage), true);
            return;
        }
        sched = std::move(shiftRes.value);
    } else {
        auto& rec = sched.records[recIdx];
        const bool isFirst = (recIdx == 0);
        const bool isLast = (recIdx + 1 == sched.records.size());
        if (isArrival) {
            if (rec.arrivalTime.has_value()) {
                const int64_t newArr = std::max<int64_t>(
                    0, rec.arrivalTime->seconds + static_cast<int64_t>(deltaSeconds));
                rec.arrivalTime = core::ServiceTime{newArr};
                if (rec.departureTime.has_value() && rec.departureTime->seconds < newArr) {
                    rec.departureTime = core::ServiceTime{newArr};
                }
            } else if (rec.departureTime.has_value()) {
                const int64_t newDep = std::max<int64_t>(
                    0, rec.departureTime->seconds + static_cast<int64_t>(deltaSeconds));
                rec.departureTime = core::ServiceTime{newDep};
            }
        } else {
            if (rec.departureTime.has_value()) {
                const int64_t newDep = std::max<int64_t>(
                    0, rec.departureTime->seconds + static_cast<int64_t>(deltaSeconds));
                rec.departureTime = core::ServiceTime{newDep};
                if (rec.arrivalTime.has_value() && rec.arrivalTime->seconds > newDep) {
                    rec.arrivalTime = core::ServiceTime{newDep};
                }
            } else if (rec.arrivalTime.has_value()) {
                const int64_t newArr = std::max<int64_t>(
                    0, rec.arrivalTime->seconds + static_cast<int64_t>(deltaSeconds));
                rec.arrivalTime = core::ServiceTime{newArr};
            }
        }
        logic::TimetableService::normalizeRecord(rec, isFirst, isLast);
    }

    auto cmd = std::make_unique<app::ModifyScheduleCommand>(
        trainId,
        std::move(sched),
        cascadeFollowing ? "运行图顺延拖拽调整时刻" : "运行图单站拖拽调整时刻");
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return;
    }

    emit statusHintChanged(
        QStringLiteral("已通过运行图拖拽更新车次 %1 时刻（%2 %3s）")
            .arg(QtSessionBridge::toQString(train.trainNumber))
            .arg(cascadeFollowing ? QStringLiteral("顺延") : QStringLiteral("单站"))
            .arg(deltaSeconds > 0 ? QStringLiteral("+%1").arg(deltaSeconds)
                                  : QString::number(deltaSeconds)),
        false);
}

bool SchedulingWorkbench::assignAxisCellTrack(const core::TrainID& tid, const core::OccurrenceID& occ,
                                               std::optional<core::StationTrackID> id) {
    return commitAxisTrack(tid, occ, id, {});
}

bool SchedulingWorkbench::commitAxisTrack(const core::TrainID& tid, const core::OccurrenceID& occ,
                                          std::optional<core::StationTrackID> id, const std::string& legacy) {
    if (!bridge_) return false;
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(tid);
    if (it == doc.trains.end()) return false;
    if (it->second.syncWithBase) {
        emit statusHintChanged(QStringLiteral("此车次随基底同步，请编辑基底车次"), true);
        return false;
    }
    auto schedule = it->second.schedule;
    for (auto& rec : schedule.records) {
        if (rec.occurrenceId != occ) continue;
        if (!TrackPickerDialog::assign(doc, tid, rec, id)) return false;
        if (!id && !doc.railwayNetwork.getStation(rec.stationId)->hasStationYard()) rec.platform = legacy;
        const auto result = bridge_->execute(std::make_unique<app::ModifyScheduleCommand>(
            tid, std::move(schedule), "编辑线路时刻表股道"), false);
        if (!result.success) emit statusHintChanged(QtSessionBridge::toQString(result.errorMessage), true);
        return result.success;
    }
    return false;
}

void SchedulingWorkbench::onAxisTrackMenu(const QPoint& pos) {
    const auto index = axisTimetableTable_->indexAt(pos);
    if (!bridge_ || !index.isValid() || index.data(Qt::UserRole + 2).toBool()) return;
    const auto trainText = index.data(Qt::UserRole).toString();
    const auto occText = index.data(Qt::UserRole + 1).toString();
    if (occText.isEmpty()) return;
    const auto tid = trainText.toStdString();
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(tid);
    if (it == doc.trains.end()) return;
    for (auto rec : it->second.schedule.records) {
        if (rec.occurrenceId != occText.toStdString() || rec.stopType == core::StopType::None) continue;
        const bool synced = it->second.syncWithBase;
        QMenu menu(axisTimetableTable_);
        auto* pick = menu.addAction(QStringLiteral("选择停靠股道..."));
        auto* open = menu.addAction(QStringLiteral("打开完整时刻表编辑器..."));
        auto* chosen = menu.exec(axisTimetableTable_->viewport()->mapToGlobal(pos));
        if (chosen == open) emit openTimetableDialogRequested(trainText, occText);
        if (chosen == pick) {
            if (synced) emit statusHintChanged(QStringLiteral("此车次随基底同步，请编辑基底车次"), true);
            else if (TrackPickerDialog::pick(doc, tid, rec, this))
                commitAxisTrack(tid, rec.occurrenceId, rec.trackId, rec.platform);
        }
        return;
    }
}

void SchedulingWorkbench::populateAxisTimetableTable() {
    axisTimetableTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(axisTimetableTable_, &QTableWidget::customContextMenuRequested, this,
            &SchedulingWorkbench::onAxisTrackMenu, Qt::UniqueConnection);
    ScopedBoolGuard guard(populating_);
    const auto& rows = displayData_.stationRows;
    const auto& cols = displayData_.timetableColumns;
    const bool showSb = !showSignalBoxesCheck_ || showSignalBoxesCheck_->isChecked();

    bool hasTopOriginRow = false;
    bool hasBottomDestRow = false;
    for (const auto& col : cols) {
        for (const auto& sp : col.spans) {
            if (sp.startsOutsideAxis && sp.enterAxisRow == 0) {
                hasTopOriginRow = true;
            }
            if (sp.endsOutsideAxis && !rows.empty() && sp.exitAxisRow + 1 == rows.size()) {
                hasBottomDestRow = true;
            }
        }
    }

    const int rowOffset = hasTopOriginRow ? 1 : 0;
    const int totalRows =
        static_cast<int>(rows.size()) + rowOffset + (hasBottomDestRow ? 1 : 0);

    axisTimetableTable_->clear();
    axisTimetableTable_->setRowCount(totalRows);
    axisTimetableTable_->setColumnCount(static_cast<int>(cols.size()));

    if (hasTopOriginRow) {
        auto* topHdr = new QTableWidgetItem(QStringLiteral("始发站 (轴外)"));
        QFont f = topHdr->font();
        f.setItalic(true);
        topHdr->setFont(f);
        topHdr->setForeground(QColor(QStringLiteral("#475569")));
        axisTimetableTable_->setVerticalHeaderItem(0, topHdr);
        axisTimetableTable_->setRowHidden(0, false);
    }
    if (hasBottomDestRow) {
        auto* botHdr = new QTableWidgetItem(QStringLiteral("终到站 (轴外)"));
        QFont f = botHdr->font();
        f.setItalic(true);
        botHdr->setFont(f);
        botHdr->setForeground(QColor(QStringLiteral("#475569")));
        axisTimetableTable_->setVerticalHeaderItem(totalRows - 1, botHdr);
        axisTimetableTable_->setRowHidden(totalRows - 1, false);
    }

    for (std::size_t r = 0; r < rows.size(); ++r) {
        const auto& stRow = rows[r];
        const int vr = static_cast<int>(r) + rowOffset;
        QString label = QtSessionBridge::toQString(stRow.stationName);
        if (stRow.isSignalBox) {
            label = QStringLiteral("[信] ") + label;
        }
        if (stRow.nextHopBidirectionalSingle) {
            label += QStringLiteral(" [单]");
        }
        auto* vHeader = new QTableWidgetItem(label);
        vHeader->setData(Qt::UserRole, QtSessionBridge::toQString(stRow.stationId));
        if (stRow.isSignalBox) {
            vHeader->setForeground(QColor(QStringLiteral("#0F766E")));
            vHeader->setToolTip(
                QStringLiteral("[信] %1（独立信号场 · 禁止停站）")
                    .arg(QtSessionBridge::toQString(stRow.stationName)));
        } else {
            vHeader->setToolTip(
                stRow.nextHopBidirectionalSingle
                    ? QStringLiteral("%1（下一区间为双向单线）")
                          .arg(QtSessionBridge::toQString(stRow.stationName))
                    : QtSessionBridge::toQString(stRow.stationName));
        }
        if (!stRow.nextHopSectionNetName.empty()) {
            vHeader->setToolTip(vHeader->toolTip() + QStringLiteral("\n下一区间线网: ") +
                                QtSessionBridge::toQString(stRow.nextHopSectionNetName));
        }
        axisTimetableTable_->setVerticalHeaderItem(vr, vHeader);
        axisTimetableTable_->setRowHidden(vr, stRow.isSignalBox && !showSb);
    }

    const QBrush signalBoxStripeBrush(QColor(QStringLiteral("#EDF2F7")), Qt::BDiagPattern);
    QFont timeFont = axisTimetableTable_->font();
    timeFont.setFamilies({QStringLiteral("Consolas"), QStringLiteral("Menlo"),
                          QStringLiteral("DejaVu Sans Mono"), timeFont.family()});
    QFont activeTimeFont = timeFont;
    activeTimeFont.setBold(true);
    QFont headerFont = axisTimetableTable_->font();
    headerFont.setWeight(QFont::DemiBold);
    const QColor emptyColor(QStringLiteral("#94A3B8"));
    const QColor passingColor(QStringLiteral("#64748B"));

    for (std::size_t c = 0; c < cols.size(); ++c) {
        const auto& col = cols[c];
        const QString trainNumQ = QtSessionBridge::toQString(col.trainNumber);
        const QString diaNameQ = col.trainTypeDiaName.empty()
                                     ? QStringLiteral("车")
                                     : QtSessionBridge::toQString(col.trainTypeDiaName);
        const QString origNameQ = QtSessionBridge::toQString(col.originStationName);
        const QString destNameQ = QtSessionBridge::toQString(col.destinationStationName);

        QString headerText =
            trainNumQ + (col.isOppositeDirection ? QStringLiteral(" ↓") : QStringLiteral(" ↑"));
        if (!col.trainTypeDiaName.empty()) {
            headerText += QStringLiteral("\n[%1]").arg(QtSessionBridge::toQString(col.trainTypeDiaName));
        }

        QString spanSummary;
        if (!col.spans.empty() && !rows.empty()) {
            const auto& firstSp = col.spans.front();
            const auto& lastSp = col.spans.back();
            const QString enterName =
                firstSp.enterAxisRow < rows.size()
                    ? QtSessionBridge::toQString(rows[firstSp.enterAxisRow].stationName)
                    : origNameQ;
            const QString exitName =
                lastSp.exitAxisRow < rows.size()
                    ? QtSessionBridge::toQString(rows[lastSp.exitAxisRow].stationName)
                    : destNameQ;
            spanSummary = QStringLiteral(" · 本表区段：%1 → %2").arg(enterName, exitName);
        }
        const QString fullTip = QStringLiteral("%1 [%2] · 全程：%3 → %4%5")
                                    .arg(trainNumQ, diaNameQ, origNameQ, destNameQ, spanSummary);

        auto* hHeader = new QTableWidgetItem(headerText);
        hHeader->setData(Qt::UserRole, QtSessionBridge::toQString(col.trainId));
        hHeader->setToolTip(fullTip + QStringLiteral("\n双击车次号打开详细时刻表"));
        const QColor typeColor(QtSessionBridge::toQString(col.colorHex));
        const bool current = !currentTrainId_.empty() && col.trainId == currentTrainId_;
        hHeader->setFont(headerFont);
        // 种别色只用于列头，浅色降低亮度以保持文字清晰。
        QColor ink = typeColor.isValid() ? typeColor : QColor(QStringLiteral("#334155"));
        ink.setAlpha(255);
        const int gray = qGray(ink.rgb());
        if (gray > 102) ink = ink.darker(gray * 100 / 102);
        hHeader->setForeground(ink);
        axisTimetableTable_->setHorizontalHeaderItem(static_cast<int>(c), hHeader);

        if (hasTopOriginRow) {
            QString topText = QStringLiteral("—");
            for (const auto& sp : col.spans) {
                if (sp.startsOutsideAxis && sp.enterAxisRow == 0) {
                    topText = QStringLiteral("自 %1发").arg(
                        QtSessionBridge::toQString(sp.originStationName));
                    break;
                }
            }
            auto* topItem = new QTableWidgetItem(topText);
            topItem->setTextAlignment(Qt::AlignCenter);
            topItem->setData(Qt::UserRole, QtSessionBridge::toQString(col.trainId));
            topItem->setData(Qt::UserRole + 1, QString());
            topItem->setData(Qt::UserRole + 2, false);
            topItem->setBackground(QColor(QStringLiteral("#F8FAFC")));
            if (topText != QStringLiteral("—")) {
                QFont f = topItem->font();
                f.setItalic(true);
                f.setPointSizeF(std::max(7.5, f.pointSizeF() - 1.0));
                topItem->setFont(f);
                topItem->setForeground(QColor(QStringLiteral("#0F766E")));
                topItem->setToolTip(fullTip);
            } else {
                topItem->setForeground(QColor(QStringLiteral("#94A3B8")));
            }
            axisTimetableTable_->setItem(0, static_cast<int>(c), topItem);
        }

        if (hasBottomDestRow) {
            QString botText = QStringLiteral("—");
            for (const auto& sp : col.spans) {
                if (sp.endsOutsideAxis && !rows.empty() && sp.exitAxisRow + 1 == rows.size()) {
                    botText = QStringLiteral("往 %1行").arg(
                        QtSessionBridge::toQString(sp.destinationStationName));
                    break;
                }
            }
            auto* botItem = new QTableWidgetItem(botText);
            botItem->setTextAlignment(Qt::AlignCenter);
            botItem->setData(Qt::UserRole, QtSessionBridge::toQString(col.trainId));
            botItem->setData(Qt::UserRole + 1, QString());
            botItem->setData(Qt::UserRole + 2, false);
            botItem->setBackground(QColor(QStringLiteral("#F8FAFC")));
            if (botText != QStringLiteral("—")) {
                QFont f = botItem->font();
                f.setItalic(true);
                f.setPointSizeF(std::max(7.5, f.pointSizeF() - 1.0));
                botItem->setFont(f);
                botItem->setForeground(QColor(QStringLiteral("#0F766E")));
                botItem->setToolTip(fullTip);
            } else {
                botItem->setForeground(QColor(QStringLiteral("#94A3B8")));
            }
            axisTimetableTable_->setItem(totalRows - 1, static_cast<int>(c), botItem);
        }

        for (std::size_t r = 0; r < rows.size(); ++r) {
            const auto& stRow = rows[r];
            const int vr = static_cast<int>(r) + rowOffset;
            QString text = QStringLiteral("—");
            QString occIdQ;
            if (r < col.cells.size()) {
                const auto& cell = col.cells[r];
                occIdQ = QtSessionBridge::toQString(cell.occurrenceId);
                if (stRow.isSignalBox) {
                    if (cell.stopType == core::StopType::Pass ||
                        cell.stopType == core::StopType::Stop) {
                        const QString tStr = formatCompactTime(
                            cell.departure.has_value() ? cell.departure : cell.arrival);
                        text = tStr.isEmpty() ? QStringLiteral("通") : (QStringLiteral("通 ") + tStr);
                    }
                } else if (cell.stopType == core::StopType::Pass) {
                    const QString tStr = formatCompactTime(
                        cell.departure.has_value() ? cell.departure : cell.arrival);
                    text = tStr.isEmpty() ? QStringLiteral("通") : (QStringLiteral("通 ") + tStr);
                } else if (cell.stopType == core::StopType::Stop) {
                    const QString arrStr = formatCompactTime(cell.arrival);
                    const QString depStr = formatCompactTime(cell.departure);
                    if (!arrStr.isEmpty() && !depStr.isEmpty()) {
                        text = (arrStr == depStr)
                                   ? arrStr
                                   : QStringLiteral("%1 / %2").arg(arrStr, depStr);
                    } else if (!depStr.isEmpty()) {
                        text = depStr;
                    } else if (!arrStr.isEmpty()) {
                        text = arrStr;
                    } else {
                        text = QStringLiteral("停");
                    }
                }
            }

            auto* item = new QTableWidgetItem(text);
            item->setTextAlignment(Qt::AlignCenter);
            item->setData(Qt::UserRole, QtSessionBridge::toQString(col.trainId));
            item->setData(Qt::UserRole + 1, occIdQ);
            item->setData(Qt::UserRole + 2, stRow.isSignalBox);
            if (stRow.isSignalBox) {
                item->setBackground(signalBoxStripeBrush);
                item->setForeground(QColor(QStringLiteral("#0F766E")));
                item->setToolTip(
                    QStringLiteral("[信] %1（独立信号场 · 仅通过）\n%2")
                        .arg(QtSessionBridge::toQString(stRow.stationName), fullTip));
            } else {
                if (text == QStringLiteral("—")) item->setForeground(emptyColor);
                else if (text.startsWith(QStringLiteral("通"))) item->setForeground(passingColor);
                item->setToolTip(r < col.cells.size() && col.cells[r].stopType == core::StopType::Stop
                                     ? fullTip + QStringLiteral("\n双击编辑到发时刻")
                                     : fullTip);
                if (bridge_ && r < col.cells.size() && col.cells[r].stopType != core::StopType::None) {
                    const auto* st = bridge_->document().railwayNetwork.getStation(stRow.stationId);
                    core::ScheduleRecord rec;
                    rec.platform = col.cells[r].platform;
                    rec.trackId = col.cells[r].trackId;
                    auto label = logic::StationTrackQuery::resolveTrackDisplayLabel(st, rec);
                    item->setToolTip(item->toolTip() + QStringLiteral("\n股道：%1\n右键选择停靠股道")
                        .arg(label.empty() ? QStringLiteral("未指定") : QString::fromStdString(label)));
                }
            }
            item->setFont(current ? activeTimeFont : timeFont);
            axisTimetableTable_->setItem(vr, static_cast<int>(c), item);
        }

        // 轴内分支切入/分出徽章标注（↘ / ↗）
        auto findVisibleNeighbor = [&](std::size_t baseIdx, int step) -> std::optional<std::size_t> {
            int cur = static_cast<int>(baseIdx) + step;
            while (cur >= 0 && cur < static_cast<int>(rows.size())) {
                const std::size_t u = static_cast<std::size_t>(cur);
                if (showSb || !rows[u].isSignalBox) {
                    return u;
                }
                cur += step;
            }
            return std::nullopt;
        };

        auto applyBadgeToNeighborOrCell = [&](std::size_t anchorRow,
                                              int neighborStep,
                                              const QString& badgeText,
                                              bool prependOnAnchor) {
            if (auto nbrOpt = findVisibleNeighbor(anchorRow, neighborStep)) {
                const std::size_t nbr = *nbrOpt;
                if (nbr < col.cells.size() && col.cells[nbr].stopType == core::StopType::None) {
                    if (auto* nbrItem = axisTimetableTable_->item(
                            static_cast<int>(nbr) + rowOffset, static_cast<int>(c))) {
                        if (nbrItem->text() == QStringLiteral("—")) {
                            nbrItem->setText(badgeText);
                            QFont f = nbrItem->font();
                            f.setItalic(true);
                            f.setPointSizeF(std::max(7.5, f.pointSizeF() - 1.0));
                            nbrItem->setFont(f);
                            nbrItem->setForeground(QColor(QStringLiteral("#0F766E")));
                            nbrItem->setToolTip(fullTip);
                            return;
                        }
                    }
                }
            }
            if (auto* anchorItem = axisTimetableTable_->item(
                    static_cast<int>(anchorRow) + rowOffset, static_cast<int>(c))) {
                const QString curText = anchorItem->text();
                anchorItem->setText(prependOnAnchor ? (badgeText + QStringLiteral("\n") + curText)
                                                    : (curText + QStringLiteral("\n") + badgeText));
            }
        };

        for (const auto& sp : col.spans) {
            if (sp.startsOutsideAxis && sp.enterAxisRow > 0 && sp.enterAxisRow < rows.size()) {
                const bool goingDown = (sp.exitAxisRow >= sp.enterAxisRow) && !col.isOppositeDirection;
                const int preStep = goingDown ? -1 : 1;
                const QString arrow = goingDown ? QStringLiteral("↘") : QStringLiteral("↗");
                applyBadgeToNeighborOrCell(
                    sp.enterAxisRow, preStep,
                    QStringLiteral("%1 %2发").arg(
                        arrow, QtSessionBridge::toQString(sp.originStationName)),
                    true);
            }
            if (sp.endsOutsideAxis && !rows.empty() && sp.exitAxisRow + 1 < rows.size()) {
                const bool goingDown = (sp.exitAxisRow >= sp.enterAxisRow) && !col.isOppositeDirection;
                const int postStep = goingDown ? 1 : -1;
                const QString arrow = goingDown ? QStringLiteral("↘") : QStringLiteral("↗");
                applyBadgeToNeighborOrCell(
                    sp.exitAxisRow, postStep,
                    QStringLiteral("%1 往%2").arg(
                        arrow, QtSessionBridge::toQString(sp.destinationStationName)),
                    false);
            }
        }
    }

    axisTimetableTable_->resizeColumnsToContents();
    axisTimetableTable_->resizeRowsToContents();
}

}  // namespace railweave::gui
