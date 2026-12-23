#include "gui/LineTimetableWidget.h"
#include "gui/TrackPickerDialog.h"
#include <QMenu>
#include "gui/SchedulingWorkbench.h"

#include "app/TrainCommands.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/SupportExtension.h"
#include "gui/TrainPanels.h"
#include "logic/TimetableService.h"

#include <QApplication>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QFont>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QScrollBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <algorithm>
#include <functional>
#include <memory>
#include <optional>

namespace railweave::gui {

namespace {

QString formatCompactTime(const std::optional<core::ServiceTime>& t) {
    if (!t.has_value()) {
        return QString();
    }
    const bool needSec = true;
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
        if (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) {
            auto* key = static_cast<QKeyEvent*>(event);
            if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) {
                event->accept();
                if (event->type() == QEvent::KeyPress) {
                    setProperty("tabStep", key->key() == Qt::Key_Backtab ||
                                key->modifiers().testFlag(Qt::ShiftModifier) ? -1 : 1);
                    emit returnPressed();
                    setProperty("tabStep", 0);
                }
                return true;
            }
        }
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
        // 提交时编辑器可能已关闭，避免同一次回车传给表格再次打开编辑器。
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
            event->accept();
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

struct SyncedBaseInfo {
    const core::Train* baseTrain = nullptr;
    QString baseTrainId;
    QString baseTrainNumber;
    QString baseOccId;
};

SyncedBaseInfo findSyncedBaseInfo(const core::ProjectDocument& doc,
                                  const core::Train& train,
                                  const core::OccurrenceID& occ) {
    SyncedBaseInfo info;
    if (!train.baseTrainId.has_value() || train.baseTrainId->empty()) {
        return info;
    }
    const auto baseIt = doc.trains.find(*train.baseTrainId);
    if (baseIt == doc.trains.end()) {
        return info;
    }
    info.baseTrain = &baseIt->second;
    info.baseTrainId = QtSessionBridge::toQString(baseIt->second.id);
    info.baseTrainNumber = QtSessionBridge::toQString(baseIt->second.trainNumber);

    const auto& childRecs = train.schedule.records;
    const auto& baseRecs = baseIt->second.schedule.records;
    for (std::size_t i = 0; i < childRecs.size(); ++i) {
        if (childRecs[i].occurrenceId != occ) continue;
        if (i < baseRecs.size() && baseRecs[i].stationId == childRecs[i].stationId) {
            info.baseOccId = QtSessionBridge::toQString(baseRecs[i].occurrenceId);
        } else {
            const auto stIt = std::find_if(baseRecs.begin(), baseRecs.end(), [&](const auto& rec) {
                return rec.occurrenceId == occ && rec.stationId == childRecs[i].stationId;
            });
            if (stIt != baseRecs.end()) {
                info.baseOccId = QtSessionBridge::toQString(stIt->occurrenceId);
            }
        }
        break;
    }
    return info;
}

bool resolveSyncedBaseEditAction(
    QWidget* parent,
    QtSessionBridge* bridge,
    const core::Train& train,
    const core::OccurrenceID& occ,
    const std::function<void(const QString&, const QString&)>& openBase,
    const std::function<void(const QString&, bool)>& reportHint) {
    if (!bridge) return false;
    const auto& doc = bridge->document();
    const auto base = findSyncedBaseInfo(doc, train, occ);
    const QString childNumber = QtSessionBridge::toQString(train.trainNumber);
    const bool allowBaseUi = isTemplateTrainManualUiEnabled() && base.baseTrain != nullptr;

    QMessageBox box(parent);
    box.setObjectName(QStringLiteral("syncedTrainActionDialog"));
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(QStringLiteral("随基底同步车次"));
    if (base.baseTrain != nullptr) {
        box.setText(QStringLiteral("车次 %1 随基底车次 %2 同步，无法直接单独修改。")
                        .arg(childNumber, base.baseTrainNumber));
    } else {
        box.setText(QStringLiteral("车次 %1 随基底车次同步，无法直接单独修改。")
                        .arg(childNumber));
    }
    box.setInformativeText(allowBaseUi
        ? QStringLiteral("请选择前往编辑基底车次，或解除同步后单独修改当前车次。")
        : QStringLiteral("可解除同步后单独修改当前车次。"));

    QPushButton* editBaseBtn = nullptr;
    if (allowBaseUi) {
        editBaseBtn = box.addButton(
            QStringLiteral("编辑基底车次 (%1)…").arg(base.baseTrainNumber),
            QMessageBox::ActionRole);
    }
    QPushButton* detachBtn = box.addButton(
        QStringLiteral("解除同步并继续编辑"),
        QMessageBox::AcceptRole);
    QPushButton* cancelBtn = box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(cancelBtn);
    box.exec();

    auto* clicked = box.clickedButton();
    if (editBaseBtn && clicked == editBaseBtn) {
        openBase(base.baseTrainId, base.baseOccId);
        return false;
    }
    if (clicked == detachBtn) {
        const auto res = bridge->execute(
            std::make_unique<app::SetTrainTemplateOptionsCommand>(
                train.id,
                train.isTemplateOnly,
                train.baseTrainId,
                false,
                train.baseTimeOffsetSeconds),
            false);
        if (!res.success) {
            reportHint(QtSessionBridge::toQString(res.errorMessage), true);
            return false;
        }
        reportHint(QStringLiteral("已解除车次 %1 的随基底同步").arg(childNumber), false);
        return true;
    }
    return false;
}

QModelIndex findAxisCellIndex(const QAbstractItemModel* model,
                              const QString& tidQ,
                              const QString& occQ,
                              int fieldType) {
    if (!model) return {};
    const int cols = model->columnCount();
    const int rows = model->rowCount();
    for (int c = 0; c < cols; ++c) {
        if (model->headerData(c, Qt::Horizontal, Qt::UserRole).toString() != tidQ) continue;
        for (int r = 0; r < rows; ++r) {
            const auto idx = model->index(r, c);
            if (idx.data(Qt::UserRole + 1).toString() == occQ &&
                idx.data(LineTimetableModel::FieldType).toInt() == fieldType) {
                return idx;
            }
        }
    }
    return {};
}

}  // namespace

void SchedulingWorkbench::onAxisTimetableCellDoubleClicked(int row, int col, bool track) {
    auto* table = axisTimetableTable_;
    if (!bridge_ || populating_ || !table->isVisible() || row < 0 || col < 0) return;
    QPersistentModelIndex cell(table->model()->index(row, col));
    if (!cell.isValid() || cell.data(Qt::UserRole + 2).toBool()) return;
    const QString tidQ = cell.data(Qt::UserRole).toString();
    const QString occQ = cell.data(Qt::UserRole + 1).toString();
    const auto tid = QtSessionBridge::fromQString(tidQ);
    const auto occ = QtSessionBridge::fromQString(occQ);
    if (tid.empty() || occ.empty()) return;
    const auto* docPtr = &bridge_->document();
    auto trainIt = docPtr->trains.find(tid);
    if (trainIt == docPtr->trains.end()) return;
    const int fieldType = cell.data(LineTimetableModel::FieldType).toInt();
    if (track) {
        const auto& train = trainIt->second;
        bool hasStop = false;
        for (const auto& rec : train.schedule.records) {
            if (rec.occurrenceId == occ && rec.stopType != core::StopType::None) {
                hasStop = true;
                break;
            }
        }
        if (!hasStop) return;
        if (train.syncWithBase) {
            if (!resolveSyncedBaseEditAction(
                    this, bridge_, train, occ,
                    [this](const QString& baseTid, const QString& baseOcc) {
                        emit openTimetableDialogRequested(baseTid, baseOcc);
                    },
                    [this](const QString& text, bool isError) {
                        emit statusHintChanged(text, isError);
                    })) {
                return;
            }
            docPtr = &bridge_->document();
            trainIt = docPtr->trains.find(tid);
            if (trainIt == docPtr->trains.end()) return;
        }
        for (auto rec : trainIt->second.schedule.records) {
            if (rec.occurrenceId != occ || rec.stopType == core::StopType::None) continue;
            if (TrackPickerDialog::pick(*docPtr, tid, rec, this))
                commitAxisTrack(tid, occ, rec.trackId, rec.platform);
            return;
        }
        return;
    }
    const auto* stop = findStop(*docPtr, trainIt->second, occ);
    if (!stop) {
        emit statusHintChanged(QStringLiteral("仅可编辑停车站的到发时刻"), true);
        return;
    }
    if (trainIt->second.syncWithBase) {
        if (!resolveSyncedBaseEditAction(
                this, bridge_, trainIt->second, occ,
                [this](const QString& baseTid, const QString& baseOcc) {
                    emit openTimetableDialogRequested(baseTid, baseOcc);
                },
                [this](const QString& text, bool isError) {
                    emit statusHintChanged(text, isError);
                })) {
            return;
        }
        docPtr = &bridge_->document();
        trainIt = docPtr->trains.find(tid);
        if (trainIt == docPtr->trains.end()) return;
        stop = findStop(*docPtr, trainIt->second, occ);
        if (!stop) return;
        if (!cell.isValid()) {
            cell = QPersistentModelIndex(findAxisCellIndex(table->model(), tidQ, occQ, fieldType));
            if (!cell.isValid()) return;
        }
    }
    const auto& train = trainIt->second;

    const auto& records = train.schedule.records;
    const bool arrival = fieldType != LineTimetableModel::Departure && stop != &records.front();
    const bool departure = fieldType != LineTimetableModel::Arrival && stop != &records.back();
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
            [this, edit, cell, tid, occ, original = *stop, first = stop == &records.front(), last = stop == &records.back(), arrival, departure, format] {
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
        if (changed.arrivalTime && changed.departureTime && *changed.departureTime < *changed.arrivalTime) {
            invalid(QStringLiteral("出发不能早于到达，跨日可用 25:00 表示次日 01:00"));
            return;
        }
        auto moveColumn = [this, step = edit->property("tabStep").toInt()] {
            if (!step) return;
            QKeyEvent tab(QEvent::KeyPress, step > 0 ? Qt::Key_Tab : Qt::Key_Backtab, Qt::NoModifier);
            QApplication::sendEvent(axisTimetableTable_, &tab);
        };
        edit->close();
        if (changed.arrivalTime == original.arrivalTime && changed.departureTime == original.departureTime)
            return moveColumn();

        // 在编辑事件返回后重查稳定 ID，拒绝覆盖刷新、切换工程或其他命令产生的新数据。
        QTimer::singleShot(0, this, [this, cell, tid, occ, original, changed, first, last, moveColumn] {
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
                (record == &it->second.schedule.records.front()) != first ||
                (record == &it->second.schedule.records.back()) != last ||
                it->second.syncWithBase) {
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
            if (!result.success) return emit statusHintChanged(QtSessionBridge::toQString(result.errorMessage), true);
            moveColumn();
            if (!warning.isEmpty()) emit statusHintChanged(QStringLiteral("已更新时刻，") + warning, true);
            else emit statusHintChanged(QStringLiteral("已更新线路时刻表"), false);
        });
    });
    edit->show();
    edit->setFocus();
    edit->selectAll();
    emit statusHintChanged(hint, false);
}

void SchedulingWorkbench::onCanvasTrainClicked(const QString& trainId) {
    if (syncingTrainSelection_) return;
    ScopedBoolGuard guard(syncingTrainSelection_);
    const auto tid = QtSessionBridge::fromQString(trainId);
    if (!switchEditingTrain(tid) || !lineTable_->syncWithDiagramEnabled() || lineTable_->isEditing()) return;
    if (!lineTable_->scrollToTrain(tid) &&
        std::any_of(displayData_.timetableColumns.begin(), displayData_.timetableColumns.end(),
                    [&](const auto& column) { return column.trainId == tid; }))
        emit statusHintChanged(QStringLiteral("该车次已被当前线路表筛选隐藏"), false);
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
        showEditorPage(leftTabs_->indexOf(stationTabWidget_));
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
    applyCanvasDrag(trainIdQ, occIdQ, isArrival, deltaSeconds, cascadeFollowing, false);
}

void SchedulingWorkbench::applyCanvasDrag(const QString& trainIdQ, const QString& occIdQ, bool isArrival,
                                          qint64 deltaSeconds, bool cascadeFollowing, bool preview) {
    if (!bridge_ || deltaSeconds == 0) {
        if (preview) lineTable_->clearDragPreview();
        return;
    }
    const core::TrainID trainId = QtSessionBridge::fromQString(trainIdQ);
    const core::OccurrenceID occId = QtSessionBridge::fromQString(occIdQ);
    const auto& doc = bridge_->document();
    auto trIt = doc.trains.find(trainId);
    if (trIt == doc.trains.end()) {
        if (preview) lineTable_->clearDragPreview();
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
        if (preview) lineTable_->clearDragPreview();
        return;
    }
    const std::size_t recIdx = *recIdxOpt;

    if (cascadeFollowing) {
        auto shiftRes = logic::TimetableService::shiftSchedule(
            sched, static_cast<int64_t>(deltaSeconds), recIdx, sched.records.size() - 1);
        if (!shiftRes.success) {
            if (preview) return lineTable_->clearDragPreview();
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

    if (preview) {
        LineTimetableModel::PreviewMap overrides;
        const auto end = cascadeFollowing ? sched.records.size() : recIdx + 1;
        for (auto i = recIdx; i < end; ++i) {
            const auto& rec = sched.records[i];
            overrides[rec.occurrenceId] = {rec.arrivalTime, rec.departureTime};
        }
        lineTable_->setDragPreview(trainId, overrides);
        return;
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
        const auto& train = it->second;
        const bool synced = train.syncWithBase;
        const auto base = synced ? findSyncedBaseInfo(doc, train, rec.occurrenceId) : SyncedBaseInfo{};
        QMenu menu(axisTimetableTable_);
    auto* compare = menu.addAction(isTrainPinnedForCompare(tid) ? QStringLiteral("取消图上高亮")
                                                              : QStringLiteral("加入图上高亮"));
        auto* pick = menu.addAction(QStringLiteral("选择停靠股道..."));
        auto* open = menu.addAction(QStringLiteral("打开完整时刻表编辑器..."));
        QAction* editBase = nullptr;
        QAction* detachSync = nullptr;
        if (synced) {
            menu.addSeparator();
            if (isTemplateTrainManualUiEnabled() && base.baseTrain != nullptr) {
                editBase = menu.addAction(
                    QStringLiteral("编辑基底模板车次 (%1)…").arg(base.baseTrainNumber));
            }
            detachSync = menu.addAction(QStringLiteral("解除随基底同步"));
        }
        auto* chosen = menu.exec(axisTimetableTable_->viewport()->mapToGlobal(pos));
        if (chosen == compare) {
            toggleTrainComparePin(tid);
        } else if (chosen == open) {
            emit openTimetableDialogRequested(trainText, occText);
        } else if (editBase && chosen == editBase) {
            emit openTimetableDialogRequested(base.baseTrainId, base.baseOccId);
        } else if (detachSync && chosen == detachSync) {
            const auto res = bridge_->execute(
                std::make_unique<app::SetTrainTemplateOptionsCommand>(
                    train.id,
                    train.isTemplateOnly,
                    train.baseTrainId,
                    false,
                    train.baseTimeOffsetSeconds),
                false);
            if (!res.success) {
                emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
            } else {
                emit statusHintChanged(
                    QStringLiteral("已解除车次 %1 的随基底同步")
                        .arg(QtSessionBridge::toQString(train.trainNumber)),
                    false);
            }
        } else if (chosen == pick) {
            if (synced) {
                if (!resolveSyncedBaseEditAction(
                        this, bridge_, train, rec.occurrenceId,
                        [this](const QString& baseTid, const QString& baseOcc) {
                            emit openTimetableDialogRequested(baseTid, baseOcc);
                        },
                        [this](const QString& text, bool isError) {
                            emit statusHintChanged(text, isError);
                        })) {
                    return;
                }
                const auto& latestDoc = bridge_->document();
                const auto latestIt = latestDoc.trains.find(tid);
                if (latestIt == latestDoc.trains.end()) return;
                for (auto latestRec : latestIt->second.schedule.records) {
                    if (latestRec.occurrenceId != rec.occurrenceId ||
                        latestRec.stopType == core::StopType::None) {
                        continue;
                    }
                    if (TrackPickerDialog::pick(latestDoc, tid, latestRec, this))
                        commitAxisTrack(tid, latestRec.occurrenceId, latestRec.trackId, latestRec.platform);
                    return;
                }
            } else if (TrackPickerDialog::pick(doc, tid, rec, this)) {
                commitAxisTrack(tid, rec.occurrenceId, rec.trackId, rec.platform);
            }
        }
        return;
    }
}

void SchedulingWorkbench::populateAxisTimetableTable() {
    if (!bridge_) return;
    ScopedBoolGuard guard(populating_);
    lineTable_->refresh(bridge_->document(), currentAxis_, displayData_,
                        !showSignalBoxesCheck_ || showSignalBoxesCheck_->isChecked());
}

}  // namespace railweave::gui
