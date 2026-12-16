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
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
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

}  // namespace

void SchedulingWorkbench::onAxisTimetableCellDoubleClicked(int row, int col) {
    if (row < 0 || col < 0) {
        return;
    }
    auto* item = axisTimetableTable_->item(row, col);
    if (!item) {
        return;
    }
    if (item->data(Qt::UserRole + 2).toBool()) {
        return;
    }
    const QString tid = item->data(Qt::UserRole).toString();
    const QString occId = item->data(Qt::UserRole + 1).toString();
    if (!tid.isEmpty()) {
        emit openTimetableDialogRequested(tid, occId);
    }
}

void SchedulingWorkbench::onCanvasTrainClicked(const QString& trainId) {
    const core::TrainID tid = QtSessionBridge::fromQString(trainId);
    selectTrainForScheduling(tid);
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
        bottomTabs_->setCurrentWidget(stationTimetablePage_);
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

void SchedulingWorkbench::populateAxisTimetableTable() {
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

    const QBrush signalBoxStripeBrush(QColor(QStringLiteral("#E2E8F0")), Qt::BDiagPattern);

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
        hHeader->setToolTip(fullTip);
        const QColor typeColor(QtSessionBridge::toQString(col.colorHex));
        if (typeColor.isValid()) {
            hHeader->setForeground(typeColor.darker(120));
        }
        axisTimetableTable_->setHorizontalHeaderItem(static_cast<int>(c), hHeader);

        QColor tintColor = typeColor.isValid() ? typeColor : QColor(QStringLiteral("#475569"));
        tintColor.setAlpha(col.isOppositeDirection ? 18 : 28);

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
                item->setBackground(tintColor);
                item->setToolTip(fullTip);
            }
            if (!currentTrainId_.empty() && col.trainId == currentTrainId_) {
                QFont f = item->font();
                f.setBold(true);
                item->setFont(f);
            }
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
