#include "gui/LineTimetableWidget.h"
#include "gui/TrackPickerDialog.h"
#include <QMenu>
#include "gui/SchedulingWorkbench.h"

#include "app/Commands.h"
#include "app/TrainCommands.h"
#include "gui/AppSettings.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/RoutePanel.h"
#include "gui/SupportExtension.h"
#include "gui/TrainPanels.h"
#include "logic/TimetableService.h"

#include <QApplication>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>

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
            "QLineEdit { background: white; color: #1E293B; border: 1.5px solid #E60033;"
            " border-radius: 0px; padding: 0px 2px; selection-background-color: #334155; }"));
    }

    void setBuddyHint(QWidget* hint) { buddyHint_ = hint; }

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
        if (buddyHint_) {
            buddyHint_->setObjectName(QString());
            buddyHint_->hide();
            buddyHint_->deleteLater();
            buddyHint_.clear();
        }
        setObjectName(QString());
        deleteLater();
    }

private:
    QPointer<QWidget> buddyHint_;
};

const core::ScheduleRecord* findEditableRecord(const core::ProjectDocument& doc,
                                               const core::Train& train,
                                               const core::OccurrenceID& occurrence) {
    const auto& records = train.schedule.records;
    const auto it = std::find_if(records.begin(), records.end(), [&](const auto& rec) {
        return rec.occurrenceId == occurrence;
    });
    if (it == records.end() ||
        (it->stopType != core::StopType::Stop && it->stopType != core::StopType::Pass)) {
        return nullptr;
    }
    const auto* station = doc.railwayNetwork.getStation(it->stationId);
    return station && !station->isSignalBox() ? &*it : nullptr;
}

int64_t roundTimeStepLocal(int64_t sec, int64_t step) {
    if (sec <= 0) return 0;
    if (step <= 1) return sec;
    return ((sec + step / 2) / step) * step;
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
    if (tid.empty()) return;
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
    core::ScheduleRecord newEnd;
    const int extensionRow = occ.empty() ? lineTable_->model()->row(row).station : -1;
    if (occ.empty()) {
        if (!planAxisExtension(tid, extensionRow, false)) return;
        newEnd.stopType = core::StopType::Stop;
    }
    const auto* stop = occ.empty() ? &newEnd : findEditableRecord(*docPtr, trainIt->second, occ);
    if (!stop) {
        emit statusHintChanged(QStringLiteral("仅可编辑普通停车站或通过站的时刻"), true);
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
        stop = findEditableRecord(*docPtr, trainIt->second, occ);
        if (!stop) return;
        if (!cell.isValid()) {
            cell = QPersistentModelIndex(findAxisCellIndex(table->model(), tidQ, occQ, fieldType));
            if (!cell.isValid()) return;
        }
    }
    const auto& train = trainIt->second;

    const auto& records = train.schedule.records;
    const bool isPass = (stop->stopType == core::StopType::Pass);
    const bool isFirst = (stop == &records.front());
    const bool isLast = occ.empty() || (stop == &records.back());
    const bool isBlankMidPass = isPass && !isFirst && !isLast &&
                                !stop->arrivalTime.has_value() && !stop->departureTime.has_value();
    const bool arrival = occ.empty() || (!isPass && fieldType != LineTimetableModel::Departure && !isFirst);
    const bool departure = isPass || (fieldType != LineTimetableModel::Arrival && !isLast);
    if (!arrival && !departure) return;
    const bool allowSingleBlankCombined =
        !isPass && fieldType == LineTimetableModel::CombinedStop && arrival && departure &&
        !stop->arrivalTime.has_value() && !stop->departureTime.has_value();
    const QString format = isBlankMidPass
                               ? (fieldType == LineTimetableModel::Arrival
                                      ? QStringLiteral("到达")
                                      : (fieldType == LineTimetableModel::Departure
                                             ? QStringLiteral("出发")
                                             : QStringLiteral("到达 / 出发")))
                               : (isPass ? QStringLiteral("通过")
                                         : (arrival && departure ? QStringLiteral("到达 / 出发")
                                                                 : arrival ? QStringLiteral("到达")
                                                                           : QStringLiteral("出发")));
    const QString hint = isBlankMidPass
                             ? QStringLiteral("%1 · 输入时刻将本站转为停车（如 0750 或 0750 / 0751），Enter 保存，Esc 取消")
                                   .arg(QtSessionBridge::toQString(train.trainNumber))
                             : (allowSingleBlankCombined
                                    ? QStringLiteral("%1 · 输入到达时刻（如 0800 自动补停站）或“到达 / 出发”，Enter 保存，Esc 取消")
                                          .arg(QtSessionBridge::toQString(train.trainNumber))
                                    : QStringLiteral("%1 · 输入%2，支持 0730 或 07:30:15，Enter 保存，Esc 取消")
                                          .arg(QtSessionBridge::toQString(train.trainNumber), format));
    QStringList times;
    if (arrival) times << formatCompactTime(stop->arrivalTime);
    if (departure) times << formatCompactTime(stop->departureTime);
    table->scrollTo(cell);
    for (auto* oldHint : table->viewport()->findChildren<QLabel*>(QStringLiteral("axisTimeFormatHint"))) {
        oldHint->setObjectName(QString());
        oldHint->close();
    }
    auto* edit = new AxisTimeEditor(table->viewport());
    edit->setAccessibleName(format);
    edit->setToolTip(hint);
    edit->setPlaceholderText(format);
    edit->setText((allowSingleBlankCombined || isBlankMidPass) ? QString()
                                                               : times.join(QStringLiteral(" / ")));
    const QRect rect = table->visualRect(cell);
    edit->setGeometry(rect);

    const bool isDualTimeSlot =
        (isBlankMidPass && fieldType == LineTimetableModel::CombinedStop) ||
        (!isPass && arrival && departure);
    auto* hintLabel = new QLabel(
        isDualTimeSlot
            ? QStringLiteral("0800 或 0800/0802 · 跨日 25:00 · 清空回车删除")
            : QStringLiteral("0800 或 08:00 · 跨日 25:00 · 清空回车删除"),
        table->viewport());
    hintLabel->setObjectName(QStringLiteral("axisTimeFormatHint"));
    hintLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
    hintLabel->setAttribute(Qt::WA_DeleteOnClose);
    hintLabel->setStyleSheet(QStringLiteral(
        "QLabel#axisTimeFormatHint {"
        "  background: rgba(255, 255, 255, 248); color: #334155;"
        "  border: 1px solid #CBD5E1; border-radius: 6px;"
        "  padding: 3px 8px; font-size: 11px; }"));
    auto* hintShadow = new QGraphicsDropShadowEffect(hintLabel);
    hintShadow->setBlurRadius(10.0);
    hintShadow->setOffset(0.0, 2.0);
    hintShadow->setColor(QColor(15, 23, 42, 32));
    hintLabel->setGraphicsEffect(hintShadow);
    hintLabel->adjustSize();
    const QRect vp = table->viewport()->rect();
    constexpr int kHintGap = 3;
    int hy = rect.bottom() + 1 + kHintGap;
    if (hy + hintLabel->height() > vp.bottom() - 2) {
        hy = rect.top() - kHintGap - hintLabel->height();
    }
    hy = std::clamp(hy, vp.top() + 2, std::max(vp.top() + 2, vp.bottom() - hintLabel->height() - 2));
    const int hx = std::clamp(rect.left(), vp.left() + 2,
                              std::max(vp.left() + 2, vp.right() - hintLabel->width() - 2));
    hintLabel->move(hx, hy);
    edit->setBuddyHint(hintLabel);
    connect(edit, &QObject::destroyed, hintLabel, &QObject::deleteLater);
    connect(table->model(), &QAbstractItemModel::modelAboutToBeReset, edit, &QWidget::close);
    connect(table->model(), &QAbstractItemModel::layoutAboutToBeChanged, edit, &QWidget::close);
    for (auto* bar : {table->verticalScrollBar(), table->horizontalScrollBar()})
        connect(bar, &QScrollBar::valueChanged, edit, &QWidget::close);
    for (auto* header : {table->horizontalHeader(), table->verticalHeader()}) {
        connect(header, &QHeaderView::sectionResized, edit, &QWidget::close);
        connect(header, &QHeaderView::sectionMoved, edit, &QWidget::close);
    }
    connect(edit, &QLineEdit::returnPressed, this,
            [this, edit, cell, tid, occ, extensionRow, original = *stop, first = isFirst, last = isLast,
             isPass, isBlankMidPass, fieldType, arrival, departure, allowSingleBlankCombined, format] {
        if (!edit->isVisible() || !cell.isValid()) return;
        const auto fields = edit->text().split(QLatin1Char('/'));
        auto invalid = [this, edit](const QString& reason) {
            edit->selectAll();
            emit statusHintChanged(reason, true);
        };
        auto changed = original;
        const bool clearing = edit->text().trimmed().isEmpty();
        if (clearing) {
            if (occ.empty()) {
                edit->close();
                return;
            }
            if (arrival || isPass) changed.arrivalTime.reset();
            if (departure || isPass) changed.departureTime.reset();
        } else if (isBlankMidPass) {
            if (fields.size() == 1) {
                const auto parsed = logic::TimeParser::parseServiceTime(
                    QtSessionBridge::fromQString(fields.at(0).trimmed()));
                if (!parsed.success) {
                    invalid(QStringLiteral("时刻无效，请输入 0730、073015 或 07:30:15"));
                    return;
                }
                changed.stopType = core::StopType::Stop;
                if (fieldType == LineTimetableModel::Arrival) {
                    changed.arrivalTime = parsed.value;
                    changed.departureTime = std::nullopt;
                } else if (fieldType == LineTimetableModel::Departure) {
                    changed.arrivalTime = std::nullopt;
                    changed.departureTime = parsed.value;
                } else {
                    const int64_t dwellSec =
                        std::max<int64_t>(0, AppSettings::instance().defaultDwellSeconds());
                    changed.arrivalTime = parsed.value;
                    changed.departureTime = core::ServiceTime{parsed.value.seconds + dwellSec};
                }
            } else if (fields.size() == 2) {
                const auto parsedArr = logic::TimeParser::parseServiceTime(
                    QtSessionBridge::fromQString(fields.at(0).trimmed()));
                const auto parsedDep = logic::TimeParser::parseServiceTime(
                    QtSessionBridge::fromQString(fields.at(1).trimmed()));
                if (!parsedArr.success || !parsedDep.success) {
                    invalid(QStringLiteral("时刻无效，请输入 0730、073015 或 07:30:15"));
                    return;
                }
                changed.stopType = core::StopType::Stop;
                changed.arrivalTime = parsedArr.value;
                changed.departureTime = parsedDep.value;
            } else {
                invalid(QStringLiteral("请按“%1”格式输入时刻").arg(format));
                return;
            }
        } else if (allowSingleBlankCombined && fields.size() == 1) {
            const auto parsed = logic::TimeParser::parseServiceTime(
                QtSessionBridge::fromQString(fields.at(0).trimmed()));
            if (!parsed.success) {
                invalid(QStringLiteral("时刻无效，请输入 0730、073015 或 07:30:15"));
                return;
            }
            const int64_t dwellSec = std::max<int64_t>(0, AppSettings::instance().defaultDwellSeconds());
            changed.arrivalTime = parsed.value;
            changed.departureTime = core::ServiceTime{parsed.value.seconds + dwellSec};
        } else {
            if (fields.size() != int(arrival) + int(departure)) {
                invalid(QStringLiteral("请按“%1”格式输入时刻").arg(format));
                return;
            }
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
            if (isPass) {
                changed.arrivalTime = std::nullopt;
            }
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
        if (occ.empty()) {
            rerouteTrainAlongCurrentAxisToRow(tid, extensionRow, changed.arrivalTime, changed.departureTime, false);
            return;
        }
        if (changed.stopType == original.stopType &&
            changed.arrivalTime == original.arrivalTime &&
            changed.departureTime == original.departureTime)
            return moveColumn();

        // 在编辑事件返回后重查稳定 ID，拒绝覆盖刷新、切换工程或其他命令产生的新数据。
        QTimer::singleShot(0, this, [this, cell, tid, occ, original, changed, first, last, moveColumn,
                                     clearing, isPass, arrival, departure] {
            if (!bridge_ || !cell.isValid() || !axisTimetableTable_->isVisible()
                || QtSessionBridge::fromQString(cell.data(Qt::UserRole).toString()) != tid
                || QtSessionBridge::fromQString(cell.data(Qt::UserRole + 1).toString()) != occ) {
                emit statusHintChanged(QStringLiteral("线路时刻表已切换，未写入时刻"), true);
                return;
            }
            const auto& latest = bridge_->document();
            const auto it = latest.trains.find(tid);
            const auto* record = it == latest.trains.end() ? nullptr : findEditableRecord(latest, it->second, occ);
            if (!record || record->stationId != original.stationId ||
                record->stopType != original.stopType ||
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
            target.stopType = changed.stopType;
            target.arrivalTime = changed.arrivalTime;
            target.departureTime = changed.departureTime;
            logic::TimetableService::normalizeRecord(target, first, last);
            if (!clearing && target.stopType == core::StopType::Stop &&
                (target.arrivalTime.has_value() || target.departureTime.has_value())) {
                convertUntimedIntermediateStopsToPass(latest.railwayNetwork, schedule);
            }
            const QString warning = adjacentTimeWarning(schedule, index);
            const auto result = bridge_->execute(std::make_unique<app::ModifyScheduleCommand>(
                tid, std::move(schedule), "编辑线路时刻表到发时刻"), false);
            if (!result.success) return emit statusHintChanged(QtSessionBridge::toQString(result.errorMessage), true);
            moveColumn();
            if (clearing) {
                emit statusHintChanged(isPass || (arrival && departure) ? QStringLiteral("已清空该站时刻")
                                      : arrival ? QStringLiteral("已清空该站到达时刻")
                                                : QStringLiteral("已清空该站出发时刻"), false);
            } else if (!warning.isEmpty()) emit statusHintChanged(QStringLiteral("已更新时刻，") + warning, true);
            else emit statusHintChanged(QStringLiteral("已更新线路时刻表"), false);
        });
    });
    edit->show();
    hintLabel->show();
    hintLabel->raise();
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

std::vector<const core::Section*> SchedulingWorkbench::chooseAxisSections(
    const std::vector<std::size_t>& axisIndices, const core::SectionID* incoming,
    bool requireConnected) {
    const auto& net = bridge_->document().railwayNetwork;
    const auto stationCount = axisIndices.size();
    const bool oppositeDirection = axisIndices.front() > axisIndices.back();
    const auto firstIdx = std::min(axisIndices.front(), axisIndices.back());
    const auto lastIdx = std::max(axisIndices.front(), axisIndices.back());
    // 为每一跳收集按优先级排列的合法物理区间候选
    const std::size_t hopCount = stationCount - 1;
    std::vector<std::vector<const core::Section*>> hopCandidates(hopCount);
    for (std::size_t h = 0; h < hopCount; ++h) {
        const std::size_t k = oppositeDirection ? (lastIdx - 1 - h) : (firstIdx + h);
        const core::StationID& u = currentAxis_.occurrences[axisIndices[h]].stationId;
        const core::StationID& v = currentAxis_.occurrences[axisIndices[h + 1]].stationId;
        const core::Section* fwdSec = net.getSection(currentAxis_.sectionIds[k]);
        const core::SectionNetID preferredNet = fwdSec ? fwdSec->sectionNetId : core::SectionNetID{};

        auto& cands = hopCandidates[h];
        std::unordered_set<core::SectionID> seen;
        auto tryAdd = [&](const core::Section* sec) {
            if (!sec || !seen.insert(sec->id).second) return;
            if (net.canSectionLeaveStation(*sec, u) && net.canSectionEnterStation(*sec, v)) {
                cands.push_back(sec);
            }
        };

        if (!oppositeDirection) {
            tryAdd(fwdSec);
        } else {
            if (k < currentAxis_.oppositeSectionIds.size()) {
                for (const auto& oppId : currentAxis_.oppositeSectionIds[k]) {
                    tryAdd(net.getSection(oppId));
                }
            }
            tryAdd(fwdSec);
        }

        std::vector<const core::Section*> parallel = net.getSectionsBetween(u, v);
        std::sort(parallel.begin(), parallel.end(), [&](const core::Section* a, const core::Section* b) {
            const bool aPref = !preferredNet.empty() && a->sectionNetId == preferredNet;
            const bool bPref = !preferredNet.empty() && b->sectionNetId == preferredNet;
            if (aPref != bPref) return aPref;
            return a->id < b->id;
        });
        for (const core::Section* sec : parallel) {
            tryAdd(sec);
        }

        if (cands.empty()) {
            emit statusHintChanged(
                QStringLiteral("无法沿%1方向行驶：区间 %2 → %3 缺少可用物理通道")
                    .arg(oppositeDirection ? QStringLiteral("对向") : QStringLiteral("当前"),
                         stationDisplayName(u), stationDisplayName(v)),
                true);
            return {};
        }
    }

    // 优先选择全程满足中间节点进路连通性（forbiddenTransitions / 站场股道）的候选组合
    std::vector<const core::Section*> chosenSections(hopCount, nullptr);
    std::vector<std::unordered_set<std::size_t>> failedMemo(hopCount);
    std::function<bool(std::size_t, std::size_t)> searchValidChain =
        [&](std::size_t h, std::size_t prevCandIdx) -> bool {
        if (h == hopCount) return true;
        if (h > 0 && failedMemo[h].count(prevCandIdx) > 0) return false;
        const core::StationID& node = currentAxis_.occurrences[axisIndices[h]].stationId;
        const auto& cands = hopCandidates[h];
        for (std::size_t ci = 0; ci < cands.size(); ++ci) {
            if (!h && incoming && !net.isNodeTransitionAllowed(node, *incoming, cands[ci]->id, false))
                continue;
            if (h > 0) {
                const core::Section* prevSec = chosenSections[h - 1];
                if (!net.isNodeTransitionAllowed(node, prevSec->id, cands[ci]->id, false)) {
                    continue;
                }
            }
            chosenSections[h] = cands[ci];
            if (searchValidChain(h + 1, ci)) return true;
        }
        if (h > 0) failedMemo[h].insert(prevCandIdx);
        return false;
    };

    if (!searchValidChain(0, 0)) {
        if (requireConnected) {
            emit statusHintChanged(QStringLiteral("接续站或沿途站的进路不连通，无法沿当前纵轴改道"), true);
            return {};
        }
        for (std::size_t h = 0; h < hopCount; ++h) {
            const auto& cands = hopCandidates[h];
            const core::Section* picked = cands.front();
            if (h > 0) {
                const core::StationID& node = currentAxis_.occurrences[axisIndices[h]].stationId;
                for (const core::Section* sec : cands) {
                    if (net.isNodeTransitionAllowed(node, chosenSections[h - 1]->id, sec->id, false)) {
                        picked = sec;
                        break;
                    }
                }
            }
            chosenSections[h] = picked;
        }
    }
    return chosenSections;
}

std::optional<SchedulingWorkbench::AxisExtension> SchedulingWorkbench::planAxisExtension(
    const core::TrainID& tid, int target, bool allowOverwrite) {
    const auto& axis = currentAxis_.occurrences;
    if (!bridge_ || !hasValidAxis_ || target < 0 || target >= int(axis.size()) ||
        currentAxis_.sectionIds.size() + 1 != axis.size()) return std::nullopt;
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;
    const auto* end = net.getStation(axis[target].stationId);
    auto it = doc.trains.find(tid);
    if (!end || end->isSignalBox() || it == doc.trains.end() || it->second.syncWithBase)
        return std::nullopt;
    const auto& route = it->second.route;
    const auto& records = it->second.schedule.records;
    const auto n = records.size();
    if (n < 2 || route.occurrences.size() != n || route.sectionIds.size() + 1 != n)
        return std::nullopt;
    std::size_t first = n, last = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (records[i].occurrenceId != route.occurrences[i].occurrenceId) return std::nullopt;
        if (records[i].stopType == core::StopType::None) continue;
        first = std::min(first, i);
        last = i;
    }
    if (first == n) {
        first = 0;
        last = n - 1;
    }

    AxisExtension plan;
    int pivotRow = -1;
    for (std::size_t i = last + 1; i > first; --i) {
        const auto& id = route.occurrences[i - 1].stationId;
        const auto* st = net.getStation(id);
        if (st && !st->isSignalBox()) {
            for (int row = 0; row < int(axis.size()); ++row) {
                if (axis[row].stationId != id) continue;
                if (pivotRow >= 0) {
                    emit statusHintChanged(QStringLiteral("接续站在纵轴上重复，请在路径页指定改道位置"), true);
                    return std::nullopt;
                }
                pivotRow = row;
            }
        }
        if (pivotRow >= 0) {
            plan.pivot = i - 1;
            break;
        }
        if (!allowOverwrite) {
            emit statusHintChanged(QStringLiteral("该车次当前开往他线，如需改道请右键此格选择“沿当前纵轴延伸/改道至此站”"), false);
            return std::nullopt;
        }
    }
    if (pivotRow < 0 || pivotRow == target) {
        emit statusHintChanged(QStringLiteral("当前纵轴没有可用的接续站"), true);
        return std::nullopt;
    }
    plan.overwrites = plan.pivot < last;
    const int step = target > pivotRow ? 1 : -1;
    for (int row = pivotRow; row != target + step; row += step) {
        if (!net.getStation(axis[row].stationId)) return std::nullopt;
        plan.rows.push_back(row);
    }
    plan.sections = chooseAxisSections(plan.rows, plan.pivot ? &route.sectionIds[plan.pivot - 1] : nullptr, true);
    if (plan.sections.empty()) return std::nullopt;
    return plan;
}

bool SchedulingWorkbench::rerouteTrainAlongCurrentAxisToRow(
    const core::TrainID& tid, int target, std::optional<core::ServiceTime> arrival,
    std::optional<core::ServiceTime> departure, bool allowOverwrite) {
    const auto plan = planAxisExtension(tid, target, allowOverwrite);
    if (!plan) return false;
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;
    core::Train updated = doc.trains.at(tid);
    auto& route = updated.route;
    auto& records = updated.schedule.records;
    const auto pivot = plan->pivot;
    route.occurrences.resize(pivot + 1);
    route.sectionIds.resize(pivot);
    records.resize(pivot + 1);
    std::unordered_set<core::OccurrenceID> kept;
    for (const auto& ro : route.occurrences) kept.insert(ro.occurrenceId);
    auto& anchors = route.anchorOccurrenceIds;
    anchors.erase(std::remove_if(anchors.begin(), anchors.end(),
                  [&](const auto& id) { return !kept.count(id); }), anchors.end());
    logic::TimetableService::normalizeRecord(records.back(), pivot == 0, false);
    route.directions.clear();
    for (std::size_t i = 0; i < pivot; ++i) {
        const auto* sec = net.getSection(route.sectionIds[i]);
        if (!sec) return false;
        route.directions.push_back(sec->startStationId == route.occurrences[i].stationId
            ? core::TraversalDirection::StartToEnd : core::TraversalDirection::EndToStart);
    }
    for (std::size_t h = 0; h < plan->sections.size(); ++h) {
        const auto* sec = plan->sections[h];
        route.sectionIds.push_back(sec->id);
        route.directions.push_back(sec->startStationId == route.occurrences.back().stationId
            ? core::TraversalDirection::StartToEnd : core::TraversalDirection::EndToStart);
        core::ScheduleRecord rec;
        rec.stationId = currentAxis_.occurrences[plan->rows[h + 1]].stationId;
        rec.occurrenceId = bridge_->session().generateId("occ");
        const auto* step = net.getStation(rec.stationId);
        rec.stopType = (step->isSignalBox() || (step->isDepot() && h + 1 < plan->sections.size())) ? core::StopType::Pass : core::StopType::Stop;
        route.occurrences.push_back({rec.occurrenceId, rec.stationId});
        records.push_back(std::move(rec));
    }
    records.back().arrivalTime = arrival ? arrival : departure;
    records.back().departureTime = departure;
    logic::TimetableService::normalizeRecord(records.back(), false, true);
    if (arrival || departure) convertUntimedIntermediateStopsToPass(net, updated.schedule);
    const auto trainId = updated.id;
    const auto res = bridge_->execute(std::make_unique<app::ReplaceTrainCommand>(std::move(updated)), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return false;
    }
    planCache_.erase(trainId);
    if (trainId == currentTrainId_) loadPlanForTrain(trainId);
    return true;
}

core::TrainID SchedulingWorkbench::insertEmptyTrainOnAxis(bool oppositeDirection) {
    if (!bridge_ || !hasValidAxis_ || currentAxis_.occurrences.size() < 2 ||
        currentAxis_.sectionIds.size() + 1 != currentAxis_.occurrences.size()) {
        emit statusHintChanged(QStringLiteral("请先在线路图构建逻辑线路后再新增车次"), true);
        return {};
    }

    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;
    const std::size_t axisCount = currentAxis_.occurrences.size();

    // 剥离纵轴首尾独立信号场，确保起终点均为合法普通车站
    std::size_t firstIdx = axisCount;
    for (std::size_t i = 0; i < axisCount; ++i) {
        const auto* st = net.getStation(currentAxis_.occurrences[i].stationId);
        if (st && !st->isSignalBox()) {
            firstIdx = i;
            break;
        }
    }
    std::size_t lastIdx = 0;
    bool foundLast = false;
    for (std::size_t i = axisCount; i > 0; --i) {
        const auto* st = net.getStation(currentAxis_.occurrences[i - 1].stationId);
        if (st && !st->isSignalBox()) {
            lastIdx = i - 1;
            foundLast = true;
            break;
        }
    }
    if (firstIdx >= axisCount || !foundLast || firstIdx >= lastIdx) {
        emit statusHintChanged(QStringLiteral("当前纵轴有效客运站不足 2 站，无法插入空车次"), true);
        return {};
    }

    const std::size_t stationCount = lastIdx - firstIdx + 1;
    std::vector<std::size_t> axisIndices;
    axisIndices.reserve(stationCount);
    if (!oppositeDirection) {
        for (std::size_t i = firstIdx; i <= lastIdx; ++i) axisIndices.push_back(i);
    } else {
        for (std::size_t i = lastIdx + 1; i > firstIdx; --i) axisIndices.push_back(i - 1);
    }

    const auto chosenSections = chooseAxisSections(axisIndices, nullptr, false);
    if (chosenSections.empty()) return {};
    const auto hopCount = chosenSections.size();

    // 生成不重复车次号（新车1、新车2...）
    std::unordered_set<std::string> usedNumbers;
    usedNumbers.reserve(doc.trains.size() * 2 + 1);
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        usedNumbers.insert(tr.trainNumber);
    }
    std::string trainNumber;
    for (int seq = 1;; ++seq) {
        std::string cand = "新车" + std::to_string(seq);
        if (usedNumbers.count(cand) == 0) {
            trainNumber = std::move(cand);
            break;
        }
    }

    // 选择默认种别（优先 tt_local，否则按 ID 排序首个可用种别）
    core::TrainTypeID defaultTypeId;
    if (doc.trainTypes.count("tt_local") > 0) {
        defaultTypeId = "tt_local";
    } else if (!doc.trainTypes.empty()) {
        for (const auto& [typeId, _] : doc.trainTypes) {
            if (defaultTypeId.empty() || typeId < defaultTypeId) {
                defaultTypeId = typeId;
            }
        }
    }

    core::Train newTrain;
    newTrain.id = bridge_->session().generateId("tr");
    newTrain.trainNumber = trainNumber;
    newTrain.trainTypeId = defaultTypeId;
    newTrain.isTemplateOnly = false;
    newTrain.syncWithBase = false;
    newTrain.baseTrainId = std::nullopt;
    newTrain.baseTimeOffsetSeconds = 0;
    newTrain.schedule.id = bridge_->session().generateId("sched");

    newTrain.route.occurrences.reserve(stationCount);
    newTrain.schedule.records.reserve(stationCount);
    for (std::size_t i = 0; i < stationCount; ++i) {
        const core::StationID& stId = currentAxis_.occurrences[axisIndices[i]].stationId;
        const core::OccurrenceID occId = bridge_->session().generateId("occ");
        newTrain.route.occurrences.push_back(core::RouteOccurrence{occId, stId});

        const core::Station* st = net.getStation(stId);
        const bool isSig = (st != nullptr && st->isSignalBox());
        core::ScheduleRecord rec;
        rec.occurrenceId = occId;
        rec.stationId = stId;
        rec.stopType = (isSig || (st && st->isDepot() && i > 0 && i + 1 < axisIndices.size()))
                           ? core::StopType::Pass : core::StopType::Stop;
        newTrain.schedule.records.push_back(std::move(rec));
    }

    newTrain.route.sectionIds.reserve(hopCount);
    newTrain.route.directions.reserve(hopCount);
    for (std::size_t h = 0; h < hopCount; ++h) {
        const core::Section* sec = chosenSections[h];
        const core::StationID& u = newTrain.route.occurrences[h].stationId;
        newTrain.route.sectionIds.push_back(sec->id);
        newTrain.route.directions.push_back(sec->startStationId == u
                                                ? core::TraversalDirection::StartToEnd
                                                : core::TraversalDirection::EndToStart);
    }

    const core::TrainID newId = newTrain.id;
    const QString numQ = QtSessionBridge::toQString(newTrain.trainNumber);
    const auto res = bridge_->execute(
        std::make_unique<app::CreateTrainCommand>(std::move(newTrain)), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return {};
    }

    selectTrainForScheduling(newId);
    if (lineTable_) {
        lineTable_->scrollToTrain(newId);
    }
    emit statusHintChanged(
        oppositeDirection
            ? QStringLiteral("已沿对向方向插入空车次 %1（可双击单元格直接输入时刻）").arg(numQ)
            : QStringLiteral("已沿当前方向插入空车次 %1（可双击单元格直接输入时刻）").arg(numQ),
        false);
    return newId;
}

bool SchedulingWorkbench::setAxisCellStopType(const core::TrainID& tid,
                                              const core::OccurrenceID& occ,
                                              core::StopType stopType) {
    if (!bridge_ || tid.empty() || occ.empty()) return false;
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(tid);
    if (it == doc.trains.end()) return false;
    const core::Train& train = it->second;
    if (train.syncWithBase) {
        emit statusHintChanged(QStringLiteral("此车次随基底同步，请编辑基底车次或先解除同步"), true);
        return false;
    }

    core::Schedule schedule = train.schedule;
    const std::size_t n = schedule.records.size();
    std::optional<std::size_t> recIdxOpt;
    for (std::size_t i = 0; i < n; ++i) {
        if (schedule.records[i].occurrenceId == occ) {
            recIdxOpt = i;
            break;
        }
    }
    if (!recIdxOpt.has_value()) return false;

    const std::size_t idx = *recIdxOpt;
    const bool isFirst = (idx == 0);
    const bool isLast = (idx + 1 == n);
    auto& rec = schedule.records[idx];
    const core::Station* st = doc.railwayNetwork.getStation(rec.stationId);
    const bool isSignalBox = (st != nullptr && st->isSignalBox());

    if (isSignalBox && stopType == core::StopType::Stop) {
        emit statusHintChanged(QStringLiteral("独立信号场禁止设为停车"), true);
        return false;
    }
    if (isFirst && stopType == core::StopType::None) {
        emit statusHintChanged(QStringLiteral("始发站不能设为不经停"), true);
        return false;
    }
    if (isLast && stopType == core::StopType::None && (isSignalBox || n < 2)) {
        emit statusHintChanged(QStringLiteral("该站不能设为不经停"), true);
        return false;
    }

    const auto swRes = logic::TimetableService::switchStopType(
        rec, stopType, isFirst, isLast, isSignalBox);
    if (!swRes.success) {
        emit statusHintChanged(QtSessionBridge::toQString(swRes.errorMessage), true);
        return false;
    }
    if (stopType == core::StopType::None) {
        rec.arrivalTime = std::nullopt;
        rec.departureTime = std::nullopt;
        rec.trackId.reset();
        rec.platform.clear();
        if (isLast) {
            for (std::size_t i = idx; i > 1; --i) {
                const auto& prev = schedule.records[i - 1];
                if (prev.stopType != core::StopType::Stop || (!prev.arrivalTime && !prev.departureTime))
                    continue;
                const auto* station = doc.railwayNetwork.getStation(prev.stationId);
                if (station && !station->isSignalBox())
                    return trimTrainRouteEndpointOnAxis(tid, prev.occurrenceId, false);
                break;
            }
        }
    }

    const QString stName = stationDisplayName(rec.stationId);
    const auto res = bridge_->execute(
        std::make_unique<app::ModifyScheduleCommand>(tid, std::move(schedule), "调整停站状态"),
        false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return false;
    }

    const QString label = stopType == core::StopType::Stop ? QStringLiteral("停车")
                          : stopType == core::StopType::Pass ? QStringLiteral("通过")
                                                             : QStringLiteral("不经停");
    emit statusHintChanged(QStringLiteral("已将 %1 设为%2").arg(stName, label), false);
    return true;
}

bool SchedulingWorkbench::trimTrainRouteEndpointOnAxis(const core::TrainID& tid,
                                                       const core::OccurrenceID& occ,
                                                       bool asOrigin) {
    if (!bridge_ || tid.empty() || occ.empty()) return false;
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(tid);
    if (it == doc.trains.end()) return false;
    const core::Train& train = it->second;
    if (train.syncWithBase) {
        emit statusHintChanged(QStringLiteral("此车次随基底同步，请编辑基底车次或先解除同步"), true);
        return false;
    }

    const std::size_t n = train.route.occurrences.size();
    if (n < 2 || train.route.sectionIds.size() + 1 != n) {
        emit statusHintChanged(QStringLiteral("当前车次路径不完整，无法裁剪起终点"), true);
        return false;
    }

    std::optional<std::size_t> idxOpt;
    for (std::size_t i = 0; i < n; ++i) {
        if (train.route.occurrences[i].occurrenceId == occ) {
            idxOpt = i;
            break;
        }
    }
    if (!idxOpt.has_value()) return false;

    const std::size_t idx = *idxOpt;
    const core::StationID& targetStationId = train.route.occurrences[idx].stationId;
    const core::Station* st = doc.railwayNetwork.getStation(targetStationId);
    if (!st || st->isSignalBox()) {
        emit statusHintChanged(QStringLiteral("独立信号场不能设为始发站或终到站"), true);
        return false;
    }

    const std::size_t startIdx = asOrigin ? idx : 0;
    const std::size_t endIdx = asOrigin ? (n - 1) : idx;
    const std::size_t newCount = endIdx - startIdx + 1;
    if (asOrigin && idx == 0) {
        emit statusHintChanged(QStringLiteral("该站已是当前车次的始发站"), true);
        return false;
    }
    if (!asOrigin && idx + 1 == n) {
        emit statusHintChanged(QStringLiteral("该站已是当前车次的终到站"), true);
        return false;
    }
    if (newCount < 2) {
        emit statusHintChanged(QStringLiteral("裁剪后至少需要保留 2 个车站"), true);
        return false;
    }

    core::Train updated = train;
    updated.route.occurrences.assign(
        train.route.occurrences.begin() + static_cast<std::ptrdiff_t>(startIdx),
        train.route.occurrences.begin() + static_cast<std::ptrdiff_t>(endIdx + 1));
    updated.route.sectionIds.assign(
        train.route.sectionIds.begin() + static_cast<std::ptrdiff_t>(startIdx),
        train.route.sectionIds.begin() + static_cast<std::ptrdiff_t>(endIdx));
    if (train.route.directions.size() == n - 1) {
        updated.route.directions.assign(
            train.route.directions.begin() + static_cast<std::ptrdiff_t>(startIdx),
            train.route.directions.begin() + static_cast<std::ptrdiff_t>(endIdx));
    }

    std::unordered_set<core::OccurrenceID> keptOccIds;
    keptOccIds.reserve(newCount * 2);
    for (const auto& ro : updated.route.occurrences) {
        keptOccIds.insert(ro.occurrenceId);
    }
    updated.route.anchorOccurrenceIds.erase(
        std::remove_if(updated.route.anchorOccurrenceIds.begin(),
                       updated.route.anchorOccurrenceIds.end(),
                       [&](const core::OccurrenceID& id) { return keptOccIds.count(id) == 0; }),
        updated.route.anchorOccurrenceIds.end());

    std::unordered_map<core::OccurrenceID, core::ScheduleRecord> oldRecByOcc;
    oldRecByOcc.reserve(train.schedule.records.size() * 2 + 1);
    for (const auto& rec : train.schedule.records) {
        oldRecByOcc[rec.occurrenceId] = rec;
    }

    updated.schedule.records.clear();
    updated.schedule.records.reserve(newCount);
    for (std::size_t k = 0; k < newCount; ++k) {
        const auto& ro = updated.route.occurrences[k];
        core::ScheduleRecord rec;
        if (auto rIt = oldRecByOcc.find(ro.occurrenceId); rIt != oldRecByOcc.end()) {
            rec = rIt->second;
        } else {
            rec.occurrenceId = ro.occurrenceId;
            rec.stationId = ro.stationId;
            rec.stopType = core::StopType::Stop;
        }
        rec.occurrenceId = ro.occurrenceId;
        rec.stationId = ro.stationId;

        if (k == 0 && asOrigin) {
            if (!rec.departureTime.has_value() && rec.arrivalTime.has_value()) {
                rec.departureTime = rec.arrivalTime;
            }
            rec.stopType = core::StopType::Stop;
            rec.arrivalTime = std::nullopt;
        }
        if (k + 1 == newCount && !asOrigin) {
            if (!rec.arrivalTime.has_value() && rec.departureTime.has_value()) {
                rec.arrivalTime = rec.departureTime;
            }
            rec.stopType = core::StopType::Stop;
            rec.departureTime = std::nullopt;
        }
        logic::TimetableService::normalizeRecord(rec, k == 0, k + 1 == newCount);
        updated.schedule.records.push_back(std::move(rec));
    }

    const QString trainNum = QtSessionBridge::toQString(updated.trainNumber);
    const QString stName = stationDisplayName(targetStationId);
    const auto res = bridge_->execute(
        std::make_unique<app::ReplaceTrainCommand>(std::move(updated)), false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return false;
    }

    planCache_.erase(tid);
    if (tid == currentTrainId_) {
        loadPlanForTrain(tid);
    }
    emit statusHintChanged(
        asOrigin
            ? QStringLiteral("已将 %1 设为车次 %2 的始发站（已裁剪前序站）").arg(stName, trainNum)
            : QStringLiteral("已将 %1 设为车次 %2 的终到站（已裁剪后续站）").arg(stName, trainNum),
        false);
    return true;
}

bool SchedulingWorkbench::propagateAxisTimesFromCell(const core::TrainID& tid,
                                                     const core::OccurrenceID& occ,
                                                     bool forward) {
    if (!bridge_ || tid.empty() || occ.empty()) return false;
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(tid);
    if (it == doc.trains.end()) return false;
    const core::Train& train = it->second;
    if (train.syncWithBase) {
        emit statusHintChanged(QStringLiteral("此车次随基底同步，请编辑基底车次或先解除同步"), true);
        return false;
    }

    const std::size_t n = train.route.occurrences.size();
    if (n < 2 || train.route.sectionIds.size() + 1 != n || train.schedule.records.size() != n) {
        emit statusHintChanged(QStringLiteral("当前车次路径或时刻表不完整，无法推算时刻"), true);
        return false;
    }

    core::Schedule sched = train.schedule;
    std::optional<std::size_t> anchorIdxOpt;
    for (std::size_t i = 0; i < n; ++i) {
        if (sched.records[i].occurrenceId == occ) {
            anchorIdxOpt = i;
            break;
        }
    }
    if (!anchorIdxOpt.has_value()) return false;

    const std::size_t anchorIdx = *anchorIdxOpt;
    auto& anchorRec = sched.records[anchorIdx];
    if (!anchorRec.arrivalTime.has_value() && !anchorRec.departureTime.has_value()) {
        emit statusHintChanged(QStringLiteral("请先输入该站时刻，再执行顺推或倒推"), true);
        return false;
    }
    if (forward && anchorIdx + 1 == n) {
        emit statusHintChanged(QStringLiteral("该站已是终到站，没有后续车站可顺推"), true);
        return false;
    }
    if (!forward && anchorIdx == 0) {
        emit statusHintChanged(QStringLiteral("该站已是始发站，没有前序车站可倒推"), true);
        return false;
    }

    double factor = 1.0;
    if (const auto ttIt = doc.trainTypes.find(train.trainTypeId);
        ttIt != doc.trainTypes.end() && ttIt->second.runTimeFactor > 0.0) {
        factor = ttIt->second.runTimeFactor;
    }
    constexpr int64_t kFallbackRunSec = 180;
    constexpr int64_t kStopPenaltySec = 30;
    constexpr int64_t kRoundingStepSec = 30;
    const int64_t defaultDwellSec =
        std::max<int64_t>(0, AppSettings::instance().defaultDwellSeconds());

    auto computeHopRun = [&](std::size_t h) -> int64_t {
        const core::Section* sec = doc.railwayNetwork.getSection(train.route.sectionIds[h]);
        const int64_t baseSec = (sec && sec->baseRunTime && sec->baseRunTime->seconds > 0)
                                    ? sec->baseRunTime->seconds
                                    : kFallbackRunSec;
        int64_t rawRun = static_cast<int64_t>(std::llround(static_cast<double>(baseSec) * factor));
        if (sched.records[h].stopType == core::StopType::Stop) {
            rawRun += kStopPenaltySec / 2;
        }
        if (sched.records[h + 1].stopType == core::StopType::Stop) {
            rawRun += (kStopPenaltySec + 1) / 2;
        }
        return std::max<int64_t>(30, roundTimeStepLocal(rawRun, kRoundingStepSec));
    };

    const core::StationID anchorStationId = anchorRec.stationId;
    if (forward) {
        int64_t curT = 0;
        if (anchorRec.departureTime.has_value()) {
            curT = anchorRec.departureTime->seconds;
        } else {
            // 仅有到达时刻：首站或通过站直接沿用，中间停车站按默认停站时长补出发时刻
            if (anchorIdx == 0) {
                curT = anchorRec.arrivalTime->seconds;
                anchorRec.departureTime = core::ServiceTime{curT};
                anchorRec.arrivalTime = std::nullopt;
            } else if (anchorRec.stopType == core::StopType::Stop) {
                curT = std::max(anchorRec.arrivalTime->seconds,
                                roundTimeStepLocal(anchorRec.arrivalTime->seconds + defaultDwellSec,
                                                   kRoundingStepSec));
                anchorRec.departureTime = core::ServiceTime{curT};
            } else {
                curT = anchorRec.arrivalTime->seconds;
                anchorRec.departureTime = core::ServiceTime{curT};
                anchorRec.arrivalTime = std::nullopt;
            }
        }
        logic::TimetableService::normalizeRecord(anchorRec, anchorIdx == 0, anchorIdx + 1 == n);

        for (std::size_t i = anchorIdx + 1; i < n; ++i) {
            curT += computeHopRun(i - 1);
            auto& rec = sched.records[i];
            const core::Station* st = doc.railwayNetwork.getStation(rec.stationId);
            const bool isSig = (st != nullptr && st->isSignalBox());
            if (isSig && rec.stopType == core::StopType::Stop) {
                rec.stopType = core::StopType::Pass;
            }
            if (rec.stopType == core::StopType::None) {
                logic::TimetableService::normalizeRecord(rec, i == 0, i + 1 == n);
                continue;
            }
            if (i + 1 == n) {
                rec.arrivalTime = core::ServiceTime{roundTimeStepLocal(curT, kRoundingStepSec)};
                rec.departureTime = std::nullopt;
            } else if (rec.stopType == core::StopType::Pass || isSig) {
                const int64_t passT = roundTimeStepLocal(curT, kRoundingStepSec);
                rec.arrivalTime = std::nullopt;
                rec.departureTime = core::ServiceTime{passT};
                curT = passT;
            } else {
                const int64_t arrT = roundTimeStepLocal(curT, kRoundingStepSec);
                const int64_t depT = std::max(arrT, roundTimeStepLocal(arrT + defaultDwellSec,
                                                                       kRoundingStepSec));
                rec.arrivalTime = core::ServiceTime{arrT};
                rec.departureTime = core::ServiceTime{depT};
                curT = depT;
            }
            logic::TimetableService::normalizeRecord(rec, i == 0, i + 1 == n);
        }
    } else {
        int64_t curT = anchorRec.arrivalTime.has_value()
                           ? anchorRec.arrivalTime->seconds
                           : anchorRec.departureTime->seconds;
        for (std::size_t idx = anchorIdx; idx > 0; --idx) {
            const std::size_t i = idx - 1;
            curT = std::max<int64_t>(0, curT - computeHopRun(i));
            auto& rec = sched.records[i];
            const core::Station* st = doc.railwayNetwork.getStation(rec.stationId);
            const bool isSig = (st != nullptr && st->isSignalBox());
            if (isSig && rec.stopType == core::StopType::Stop) {
                rec.stopType = core::StopType::Pass;
            }
            if (rec.stopType == core::StopType::None) {
                logic::TimetableService::normalizeRecord(rec, i == 0, i + 1 == n);
                continue;
            }
            if (i == 0) {
                rec.arrivalTime = std::nullopt;
                rec.departureTime = core::ServiceTime{
                    std::max<int64_t>(0, roundTimeStepLocal(curT, kRoundingStepSec))};
            } else if (rec.stopType == core::StopType::Pass || isSig) {
                const int64_t passT = std::max<int64_t>(0, roundTimeStepLocal(curT, kRoundingStepSec));
                rec.arrivalTime = std::nullopt;
                rec.departureTime = core::ServiceTime{passT};
                curT = passT;
            } else {
                const int64_t depT = std::max<int64_t>(0, roundTimeStepLocal(curT, kRoundingStepSec));
                const int64_t arrT = std::max<int64_t>(
                    0, std::min(depT, roundTimeStepLocal(depT - defaultDwellSec, kRoundingStepSec)));
                rec.arrivalTime = core::ServiceTime{arrT};
                rec.departureTime = core::ServiceTime{depT};
                curT = arrT;
            }
            logic::TimetableService::normalizeRecord(rec, i == 0, i + 1 == n);
        }
    }

    const auto res = bridge_->execute(
        std::make_unique<app::ModifyScheduleCommand>(
            tid, std::move(sched), forward ? "从本站顺推后续时刻" : "从本站倒推前序时刻"),
        false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return false;
    }

    emit statusHintChanged(
        forward ? QStringLiteral("已从 %1 顺推后续各站时刻").arg(stationDisplayName(anchorStationId))
                : QStringLiteral("已从 %1 倒推前序各站时刻").arg(stationDisplayName(anchorStationId)),
        false);
    return true;
}

bool SchedulingWorkbench::editTrainInfoInline(const core::TrainID& tid,
                                              const std::string& number,
                                              const std::string& name,
                                              const core::TrainTypeID& typeId,
                                              const std::string& directionLabel,
                                              const std::string& formation) {
    if (!bridge_ || tid.empty()) return false;
    const QString trimmedNumQ = QtSessionBridge::toQString(number).trimmed();
    if (trimmedNumQ.isEmpty()) {
        emit statusHintChanged(QStringLiteral("车次号不能为空"), true);
        return false;
    }
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(tid);
    if (it == doc.trains.end()) return false;

    const core::TrainTypeID resolvedTypeId = typeId.empty() ? it->second.trainTypeId : typeId;
    if (!resolvedTypeId.empty() && doc.trainTypes.count(resolvedTypeId) == 0) {
        emit statusHintChanged(QStringLiteral("指定的列车种别不存在"), true);
        return false;
    }

    const std::string trimmedNum = QtSessionBridge::fromQString(trimmedNumQ);
    const auto res = bridge_->execute(
        std::make_unique<app::ModifyTrainCommand>(
            tid, trimmedNum, name, resolvedTypeId, formation, directionLabel),
        false);
    if (!res.success) {
        emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        return false;
    }

    emit statusHintChanged(QStringLiteral("已更新车次 %1 的基本信息").arg(trimmedNumQ), false);
    return true;
}

void SchedulingWorkbench::openEditTrainInfoDialog(const core::TrainID& tid) {
    if (!bridge_ || tid.empty()) return;
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(tid);
    if (it == doc.trains.end()) return;
    const core::Train train = it->second;

    auto contrastText = [](const QColor& bg) {
        const double lum = (0.299 * bg.red() + 0.587 * bg.green() + 0.114 * bg.blue()) / 255.0;
        return (lum < 0.55) ? QStringLiteral("#FFFFFF") : QStringLiteral("#0F172A");
    };

    QString routeSummary = QStringLiteral("未配置运行路径");
    if (train.route.occurrences.size() >= 2) {
        const QString origin = formatStationLabel(
            doc.railwayNetwork, train.route.occurrences.front().stationId, true);
        const QString dest = formatStationLabel(
            doc.railwayNetwork, train.route.occurrences.back().stationId, true);
        routeSummary = QStringLiteral("%1 → %2 · 共 %3 站")
                           .arg(origin, dest)
                           .arg(train.route.occurrences.size());
    }

    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("trainInfoCardDialog"));
    dlg.setWindowTitle(QStringLiteral("车次信息 — %1")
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

    // --- 核心信息表单区 ---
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
    if (const auto matchedRange = doc.findMostSpecificNumberRange(train.trainNumber)) {
        const int rIdx = rangeCombo->findData(QtSessionBridge::toQString(*matchedRange));
        if (rIdx >= 0) {
            QSignalBlocker blk(rangeCombo);
            rangeCombo->setCurrentIndex(rIdx);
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
            .arg(safeColor.name(), contrastText(safeColor)));

        const QString nameText = nameEdit->text().trimmed();
        const QString dirText = dirCombo->currentText().trimmed();
        QString titleText = nameText.isEmpty() ? typeName : QStringLiteral("%1 · %2").arg(nameText, typeName);
        if (!dirText.isEmpty()) {
            titleText += QStringLiteral(" [%1]").arg(dirText);
        }
        previewTitle->setText(titleText);
    };
    updatePreview();

    auto applyNumberRange = [&](bool warnIfEmpty) {
        const core::NumberRangeID rangeId =
            QtSessionBridge::fromQString(rangeCombo->currentData().toString());
        allocBtn->setEnabled(!rangeId.empty());
        if (rangeId.empty()) return;
        const auto& curDoc = bridge_->document();
        const auto allocRes = app::allocateUnusedTrainNumbers(curDoc, rangeId, 1);
        if (allocRes.success && !allocRes.value.empty()) {
            numberEdit->setText(QtSessionBridge::toQString(allocRes.value.front()));
        } else if (warnIfEmpty) {
            QMessageBox::warning(&dlg, QStringLiteral("号段分配失败"),
                                 QtSessionBridge::toQString(allocRes.errorMessage));
        }
        if (const auto effTypeId = curDoc.getEffectiveNumberRangeTrainTypeId(rangeId)) {
            const int tIdx = typeCombo->findData(QtSessionBridge::toQString(*effTypeId));
            if (tIdx >= 0) {
                typeCombo->setCurrentIndex(tIdx);
            }
        }
        updatePreview();
    };
    connect(rangeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg,
            [&](int) { applyNumberRange(false); });
    connect(allocBtn, &QPushButton::clicked, &dlg, [&]() { applyNumberRange(true); });
    connect(typeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg,
            [&](int) { updatePreview(); });
    connect(numberEdit, &QLineEdit::textChanged, &dlg, [&](const QString&) { updatePreview(); });
    connect(nameEdit, &QLineEdit::textChanged, &dlg, [&](const QString&) { updatePreview(); });
    connect(dirCombo, &QComboBox::currentTextChanged, &dlg, [&](const QString&) { updatePreview(); });

    form->addRow(QStringLiteral("所属号段:"), rangeRow);
    form->addRow(QStringLiteral("车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("列车种别:"), typeCombo);
    form->addRow(QStringLiteral("列车名称:"), nameEdit);
    form->addRow(QStringLiteral("方向标签:"), metaRow);

    QCheckBox* templateOnlyCheck = nullptr;
    QCheckBox* syncWithBaseCheck = nullptr;
    const bool showTemplateUi = isTemplateTrainManualUiEnabled();
    const bool hasBase = train.baseTrainId.has_value() && !train.baseTrainId->empty() &&
                         doc.trains.count(*train.baseTrainId) > 0;
    if (showTemplateUi) {
        templateOnlyCheck = new QCheckBox(QStringLiteral("仅作模板（不在运行图绘制）"), &dlg);
        templateOnlyCheck->setChecked(train.isTemplateOnly);
        syncWithBaseCheck = new QCheckBox(QStringLiteral("随基底同步"), &dlg);
        syncWithBaseCheck->setEnabled(hasBase);
        syncWithBaseCheck->setChecked(hasBase && train.syncWithBase);
        form->addRow(QString(), templateOnlyCheck);
        form->addRow(QString(), syncWithBaseCheck);
    }

    root->addLayout(form);

    // --- 底部操作栏 ---
    auto* footerRow = new QHBoxLayout();
    footerRow->setSpacing(8);
    auto* openTimetableBtn = new QPushButton(QStringLiteral("编辑停站时刻表…"), &dlg);
    openTimetableBtn->setObjectName(QStringLiteral("openTimetableFromCardBtn"));
    openTimetableBtn->setToolTip(QStringLiteral("关闭车次信息卡片并打开详细停站时刻表编辑器"));

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    if (auto* okBtn = buttons->button(QDialogButtonBox::Ok)) {
        okBtn->setText(QStringLiteral("保存"));
        okBtn->setDefault(true);
    }
    if (auto* cancelBtn = buttons->button(QDialogButtonBox::Cancel)) {
        cancelBtn->setText(QStringLiteral("取消"));
    }

    bool openTimetableAfterClose = false;
    auto hasBasicInfoChanged = [&]() -> bool {
        if (QtSessionBridge::fromQString(numberEdit->text().trimmed()) != train.trainNumber) return true;
        if (QtSessionBridge::fromQString(nameEdit->text().trimmed()) != train.trainName) return true;
        const core::TrainTypeID curType =
            QtSessionBridge::fromQString(typeCombo->currentData().toString());
        if (!curType.empty() && curType != train.trainTypeId) return true;
        if (QtSessionBridge::fromQString(dirCombo->currentText().trimmed()) != train.directionLabel) return true;
        if (QtSessionBridge::fromQString(formationEdit->text().trimmed()) != train.formation) return true;
        if (showTemplateUi) {
            if (templateOnlyCheck && templateOnlyCheck->isChecked() != train.isTemplateOnly) return true;
            if (syncWithBaseCheck && hasBase && syncWithBaseCheck->isChecked() != train.syncWithBase) return true;
        }
        return false;
    };

    connect(openTimetableBtn, &QPushButton::clicked, &dlg, [&]() {
        if (!hasBasicInfoChanged()) {
            openTimetableAfterClose = true;
            dlg.reject();
            return;
        }
        const auto choice = QMessageBox::question(
            &dlg,
            QStringLiteral("打开停站时刻表"),
            QStringLiteral("当前车次基本信息已修改，是否先保存再打开停站时刻表？"),
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
            QMessageBox::Save);
        if (choice == QMessageBox::Cancel) {
            return;
        }
        if (choice == QMessageBox::Save) {
            if (numberEdit->text().trimmed().isEmpty()) {
                QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("车次号不能为空。"));
                return;
            }
            openTimetableAfterClose = true;
            dlg.accept();
            return;
        }
        openTimetableAfterClose = true;
        dlg.reject();
    });

    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("车次号不能为空。"));
            return;
        }
        dlg.accept();
    });

    footerRow->addWidget(openTimetableBtn);
    footerRow->addStretch(1);
    footerRow->addWidget(buttons);
    root->addLayout(footerRow);

    const int execResult = dlg.exec();
    if (execResult != QDialog::Accepted) {
        if (openTimetableAfterClose) {
            emit openTimetableDialogRequested(QtSessionBridge::toQString(tid), QString());
        }
        return;
    }

    const std::string newNumber = QtSessionBridge::fromQString(numberEdit->text().trimmed());
    const std::string newName = QtSessionBridge::fromQString(nameEdit->text().trimmed());
    const core::TrainTypeID newTypeId =
        QtSessionBridge::fromQString(typeCombo->currentData().toString());
    const std::string newDir = QtSessionBridge::fromQString(dirCombo->currentText().trimmed());
    const std::string newFormation = QtSessionBridge::fromQString(formationEdit->text().trimmed());

    const bool newTemplateOnly =
        (templateOnlyCheck != nullptr) ? templateOnlyCheck->isChecked() : train.isTemplateOnly;
    const bool newSyncWithBase =
        (syncWithBaseCheck != nullptr && hasBase) ? syncWithBaseCheck->isChecked() : train.syncWithBase;
    const bool templateChanged =
        showTemplateUi &&
        (newTemplateOnly != train.isTemplateOnly || newSyncWithBase != train.syncWithBase);

    bool savedOk = false;
    if (!templateChanged) {
        savedOk = editTrainInfoInline(tid, newNumber, newName, newTypeId, newDir, newFormation);
    } else {
        const core::TrainTypeID resolvedTypeId = newTypeId.empty() ? train.trainTypeId : newTypeId;
        if (!resolvedTypeId.empty() && bridge_->document().trainTypes.count(resolvedTypeId) == 0) {
            emit statusHintChanged(QStringLiteral("指定的列车种别不存在"), true);
            return;
        }

        auto macro = std::make_unique<app::MacroCommand>("编辑车次信息: " + newNumber);
        macro->addCommand(std::make_unique<app::ModifyTrainCommand>(
            tid, newNumber, newName, resolvedTypeId, newFormation, newDir));
        macro->addCommand(std::make_unique<app::SetTrainTemplateOptionsCommand>(
            tid, newTemplateOnly, train.baseTrainId, newSyncWithBase, train.baseTimeOffsetSeconds));
        const auto res = bridge_->execute(std::move(macro), false);
        if (!res.success) {
            emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
            return;
        }
        emit statusHintChanged(
            QStringLiteral("已更新车次 %1 的信息与模板选项").arg(QtSessionBridge::toQString(newNumber)),
            false);
        savedOk = true;
    }

    if (savedOk && openTimetableAfterClose) {
        emit openTimetableDialogRequested(QtSessionBridge::toQString(tid), QString());
    }
}

bool SchedulingWorkbench::copyAxisTrain(const core::TrainID& trainId) {
    if (!bridge_) return false;
    const auto& trains = bridge_->document().trains;
    const auto it = trains.find(trainId);
    if (it == trains.end()) {
        emit statusHintChanged(QStringLiteral("无法复制，车次不存在"), true);
        return false;
    }
    copiedAxisTrainId_ = trainId;
    emit statusHintChanged(QStringLiteral("已复制车次 %1（可按 Ctrl+V 或右键粘贴生成新车次）")
                              .arg(QtSessionBridge::toQString(it->second.trainNumber)), false);
    return true;
}

bool SchedulingWorkbench::hasCopiedAxisTrain() const {
    return bridge_ && copiedAxisTrainId_ && bridge_->document().trains.count(*copiedAxisTrainId_);
}

namespace {
std::string nextAxisTrainNumber(const core::ProjectDocument& doc, const core::Train& source) {
    auto range = doc.findMostSpecificNumberRange(source.trainNumber);
    if (!range) {
        for (const auto* r : app::sortedNumberRangesHierarchical(doc)) {
            if (doc.getEffectiveNumberRangeTrainTypeId(r->id) == source.trainTypeId) {
                range = r->id;
                break;
            }
        }
    }
    if (range) {
        auto result = app::allocateUnusedTrainNumbers(doc, *range, 1);
        if (result.success && !result.value.empty()) return result.value.front();
    }

    std::unordered_set<std::string> used;
    for (const auto& entry : doc.trains) used.insert(entry.second.trainNumber);
    const auto number = QtSessionBridge::toQString(source.trainNumber).trimmed();
    // 前缀可能自身含数字，仅对末尾连续数字递增。
    auto pos = number.size();
    while (pos && number[pos - 1] >= u'0' && number[pos - 1] <= u'9') --pos;
    QString prefix;
    int seq, width;
    splitTrainNumberPrefix(number.mid(pos), prefix, seq, width);
    prefix.prepend(number.left(pos));
    QString digits = number.mid(pos);
    for (;;) {
        QString candidate;
        if (width < 10 && seq < std::numeric_limits<int>::max()) {
            candidate = formatTrainNumberWithSeq(prefix, ++seq, width);
        } else {
            // 超出 int 范围的长车次号逐位进位，保留前导零。
            auto i = digits.size();
            while (i && digits[i - 1] == u'9') digits[--i] = u'0';
            if (i) digits[i - 1] = QChar(digits.at(i - 1).unicode() + 1);
            else digits.prepend(u'1');
            candidate = prefix + digits;
        }
        auto value = QtSessionBridge::fromQString(candidate);
        if (!used.count(value)) return value;
    }
}
}  // namespace

core::TrainID SchedulingWorkbench::pasteAxisTrain() {
    if (!hasCopiedAxisTrain()) {
        emit statusHintChanged(QStringLiteral("请先复制车次，或重新复制已失效的源车次"), true);
        return {};
    }
    const auto srcId = *copiedAxisTrainId_;
    const auto& doc = bridge_->document();
    const auto number = nextAxisTrainNumber(doc, doc.trains.at(srcId));
    auto newId = duplicateTrain(srcId, number, 0, true);
    if (!newId.empty()) {
        if (lineTable_->pinnedOnlyEnabled()) lineTable_->setPinnedOnlyEnabled(false);
        const bool visible = lineTable_->scrollToTrain(newId);
        auto message = QStringLiteral("已粘贴生成新车次 %1（Ctrl+Z 可撤销）")
                           .arg(QtSessionBridge::toQString(number));
        if (!visible) message += QStringLiteral("，该车次未在当前纵轴或筛选范围内显示");
        emit statusHintChanged(message, false);
    }
    return newId;
}

void SchedulingWorkbench::addAxisClipboardActions(QMenu& menu, const core::TrainID& trainId) {
    if (!trainId.empty() && bridge_->document().trains.count(trainId))
        menu.addAction(QStringLiteral("复制车次 (Ctrl+C)"), this, [this, trainId] { copyAxisTrain(trainId); });
    auto* paste = menu.addAction(QStringLiteral("粘贴车次 (Ctrl+V)"), this, [this] { pasteAxisTrain(); });
    paste->setEnabled(hasCopiedAxisTrain());
}

void SchedulingWorkbench::onAxisHeaderMenu(const core::TrainID& trainId, const QPoint& globalPos) {
    if (!bridge_) return;
    QMenu menu(axisTimetableTable_);

    if (trainId.empty()) {
        addAxisClipboardActions(menu, {});
        menu.addSeparator();
        auto* insFwd = menu.addAction(QStringLiteral("插入空车次（沿当前方向）"));
        insFwd->setEnabled(hasValidAxis_);
        auto* insOpp = menu.addAction(QStringLiteral("插入空车次（沿对向方向）"));
        insOpp->setEnabled(hasValidAxis_);
        auto* chosen = menu.exec(globalPos);
        if (chosen == insFwd) insertEmptyTrainOnAxis(false);
        else if (chosen == insOpp) insertEmptyTrainOnAxis(true);
        return;
    }

    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(trainId);
    if (it == doc.trains.end()) return;
    const QString trainNumQ = QtSessionBridge::toQString(it->second.trainNumber);

    auto* editInfo = menu.addAction(QStringLiteral("编辑车次信息…"));
    menu.addSeparator();
    auto* showOnNetwork = menu.addAction(QStringLiteral("在线路图查看路径"));
    auto* openPlan = menu.addAction(QStringLiteral("自动推算排图…"));
    auto* configRoute = menu.addAction(QStringLiteral("配置进阶路径…"));
    auto* openFull = menu.addAction(QStringLiteral("打开完整时刻表编辑器…"));
    menu.addSeparator();
    auto* insFwd = menu.addAction(QStringLiteral("插入空车次（沿当前方向）"));
    insFwd->setEnabled(hasValidAxis_);
    auto* insOpp = menu.addAction(QStringLiteral("插入空车次（沿对向方向）"));
    insOpp->setEnabled(hasValidAxis_);
    menu.addSeparator();
    addAxisClipboardActions(menu, trainId);
    auto* duplicateAct = menu.addAction(QStringLiteral("复制车次并自定义…"));
    auto* batchAct = menu.addAction(QStringLiteral("批量排图…"));
    auto* compareAct = menu.addAction(isTrainPinnedForCompare(trainId)
                                          ? QStringLiteral("取消图上高亮")
                                          : QStringLiteral("加入图上高亮"));
    menu.addSeparator();
    auto* deleteAct = menu.addAction(QStringLiteral("删除车次"));

    auto* chosen = menu.exec(globalPos);
    if (!chosen) return;
    if (chosen == editInfo) {
        openEditTrainInfoDialog(trainId);
    } else if (chosen == showOnNetwork) {
        emit showTrainRouteOnNetworkRequested(QtSessionBridge::toQString(trainId));
    } else if (chosen == openPlan) {
        if (switchEditingTrain(trainId)) showSchedulePlanPage();
    } else if (chosen == configRoute) {
        if (switchEditingTrain(trainId)) {
            showRouteConfigPage();
            if (routePanel_) routePanel_->loadTrainForEditing(trainId);
        }
    } else if (chosen == openFull) {
        emit openTimetableDialogRequested(QtSessionBridge::toQString(trainId), QString());
    } else if (chosen == insFwd) {
        insertEmptyTrainOnAxis(false);
    } else if (chosen == insOpp) {
        insertEmptyTrainOnAxis(true);
    } else if (chosen == duplicateAct) {
        if (switchEditingTrain(trainId)) onDuplicateCurrentTrain();
    } else if (chosen == batchAct) {
        if (switchEditingTrain(trainId)) showBatchGeneratePage();
    } else if (chosen == compareAct) {
        toggleTrainComparePin(trainId);
    } else if (chosen == deleteAct) {
        const auto answer = QMessageBox::question(
            this,
            QStringLiteral("删除车次"),
            QStringLiteral("确定删除车次 %1？删除后可通过撤销恢复。").arg(trainNumQ),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (answer != QMessageBox::Yes) return;
        const auto res = bridge_->execute(
            std::make_unique<app::DeleteTrainCommand>(trainId), false);
        if (!res.success) {
            emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        } else {
            emit statusHintChanged(QStringLiteral("已删除车次 %1").arg(trainNumQ), false);
        }
    }
}

void SchedulingWorkbench::onAxisTrackMenu(const QPoint& pos) {
    if (!bridge_) return;
    const auto index = axisTimetableTable_->indexAt(pos);
    const QPoint globalPos = axisTimetableTable_->viewport()->mapToGlobal(pos);

    auto showEmptyAreaMenu = [&](const core::TrainID& tid = {}, int target = -1) {
        QMenu menu(axisTimetableTable_);
        addAxisClipboardActions(menu, tid);
        menu.addSeparator();
        QAction* extend = nullptr;
        if (!tid.empty() && target >= 0) {
            extend = menu.addAction(QStringLiteral("沿当前纵轴延伸/改道至此站"));
            menu.addSeparator();
        }
        auto* insFwd = menu.addAction(QStringLiteral("插入空车次（沿当前方向）"));
        insFwd->setEnabled(hasValidAxis_);
        auto* insOpp = menu.addAction(QStringLiteral("插入空车次（沿对向方向）"));
        insOpp->setEnabled(hasValidAxis_);
        auto* chosen = menu.exec(globalPos);
        if (chosen == insFwd) insertEmptyTrainOnAxis(false);
        else if (chosen == insOpp) insertEmptyTrainOnAxis(true);
        else if (extend && chosen == extend) {
            const auto plan = planAxisExtension(tid, target, true);
            if (!plan) return;
            if (plan->overwrites && QMessageBox::question(
                    this, QStringLiteral("确认改道"),
                    QStringLiteral("改道会移除接续站之后的运行站点及其时刻。是否继续？"),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
            rerouteTrainAlongCurrentAxisToRow(tid, target, std::nullopt, std::nullopt, plan->overwrites);
        }
    };

    if (!index.isValid()) {
        showEmptyAreaMenu();
        return;
    }

    const auto trainText = index.data(Qt::UserRole).toString();
    const auto occText = index.data(Qt::UserRole + 1).toString();
    if (occText.isEmpty()) {
        const auto id = QtSessionBridge::fromQString(trainText);
        const auto& trains = bridge_->document().trains;
        const auto it = trains.find(id);
        if (it != trains.end() && !it->second.syncWithBase && !index.data(LineTimetableModel::SignalBox).toBool())
            showEmptyAreaMenu(id, lineTable_->model()->row(index.row()).station);
        else
            showEmptyAreaMenu(id);
        return;
    }

    const core::TrainID tid = QtSessionBridge::fromQString(trainText);
    const core::OccurrenceID occ = QtSessionBridge::fromQString(occText);
    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(tid);
    if (it == doc.trains.end()) return;

    const core::Train& train = it->second;
    const auto& records = train.schedule.records;
    std::optional<std::size_t> recIdxOpt;
    for (std::size_t i = 0; i < records.size(); ++i) {
        if (records[i].occurrenceId == occ) {
            recIdxOpt = i;
            break;
        }
    }
    if (!recIdxOpt.has_value()) {
        showEmptyAreaMenu(tid);
        return;
    }

    const std::size_t recIdx = *recIdxOpt;
    const core::ScheduleRecord recSnapshot = records[recIdx];
    const bool isFirst = (recIdx == 0);
    const bool isLast = (recIdx + 1 == records.size());
    const core::Station* st = doc.railwayNetwork.getStation(recSnapshot.stationId);
    const bool isSignalBox = (st != nullptr && st->isSignalBox());
    const bool synced = train.syncWithBase;
    const auto base = synced ? findSyncedBaseInfo(doc, train, occ) : SyncedBaseInfo{};
    const bool hasAnyTime =
        recSnapshot.arrivalTime.has_value() || recSnapshot.departureTime.has_value();

    std::optional<std::size_t> routeIdxOpt;
    for (std::size_t i = 0; i < train.route.occurrences.size(); ++i) {
        if (train.route.occurrences[i].occurrenceId == occ) {
            routeIdxOpt = i;
            break;
        }
    }
    const std::size_t routeCount = train.route.occurrences.size();
    const bool canTrimOrigin = !isSignalBox && routeIdxOpt.has_value() && *routeIdxOpt > 0 &&
                               routeCount - *routeIdxOpt >= 2;
    const bool canTrimDest = !isSignalBox && routeIdxOpt.has_value() &&
                             *routeIdxOpt + 1 < routeCount && *routeIdxOpt + 1 >= 2;

    QMenu menu(axisTimetableTable_);
    addAxisClipboardActions(menu, tid);
    menu.addSeparator();
    auto* compare = menu.addAction(isTrainPinnedForCompare(tid) ? QStringLiteral("取消图上高亮")
                                                                : QStringLiteral("加入图上高亮"));
    menu.addSeparator();

    // 停站状态切换
    QMenu* stopMenu = menu.addMenu(QStringLiteral("停站状态"));
    auto* setStopAct = stopMenu->addAction(QStringLiteral("设为停车"));
    setStopAct->setCheckable(true);
    setStopAct->setChecked(recSnapshot.stopType == core::StopType::Stop);
    setStopAct->setEnabled(!isSignalBox);

    auto* setPassAct = stopMenu->addAction(QStringLiteral("设为通过"));
    setPassAct->setCheckable(true);
    setPassAct->setChecked(recSnapshot.stopType == core::StopType::Pass);
    setPassAct->setEnabled(isSignalBox || (!isFirst && !isLast));

    auto* setNoneAct = stopMenu->addAction(QStringLiteral("设为不经停（跳过）"));
    setNoneAct->setCheckable(true);
    setNoneAct->setChecked(recSnapshot.stopType == core::StopType::None);
    setNoneAct->setEnabled(!isSignalBox && !isFirst);

    // 快捷起终点裁剪
    auto* trimOriginAct = menu.addAction(QStringLiteral("设为始发站（裁去前序站）"));
    trimOriginAct->setEnabled(canTrimOrigin);
    auto* trimDestAct = menu.addAction(QStringLiteral("设为终到站（裁去后续站）"));
    trimDestAct->setEnabled(canTrimDest);

    menu.addSeparator();

    // 站内一键顺推/倒推
    auto* propFwdAct = menu.addAction(QStringLiteral("从本站顺推后续时刻"));
    propFwdAct->setEnabled(hasAnyTime && !isLast);
    auto* propBwdAct = menu.addAction(QStringLiteral("从本站倒推前序时刻"));
    propBwdAct->setEnabled(hasAnyTime && !isFirst);

    menu.addSeparator();

    auto* pick = menu.addAction(QStringLiteral("选择停靠股道..."));
    pick->setEnabled(!isSignalBox && recSnapshot.stopType != core::StopType::None);
    auto* open = menu.addAction(QStringLiteral("打开完整时刻表编辑器..."));

    menu.addSeparator();
    auto* insFwd = menu.addAction(QStringLiteral("插入空车次（沿当前方向）"));
    insFwd->setEnabled(hasValidAxis_);
    auto* insOpp = menu.addAction(QStringLiteral("插入空车次（沿对向方向）"));
    insOpp->setEnabled(hasValidAxis_);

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

    auto* chosen = menu.exec(globalPos);
    if (!chosen) return;

    auto ensureEditableIfSynced = [&]() -> bool {
        if (!synced) return true;
        const auto& latestDoc = bridge_->document();
        const auto latestIt = latestDoc.trains.find(tid);
        if (latestIt == latestDoc.trains.end()) return false;
        if (!latestIt->second.syncWithBase) return true;
        return resolveSyncedBaseEditAction(
            this, bridge_, latestIt->second, occ,
            [this](const QString& baseTid, const QString& baseOcc) {
                emit openTimetableDialogRequested(baseTid, baseOcc);
            },
            [this](const QString& text, bool isError) {
                emit statusHintChanged(text, isError);
            });
    };

    if (chosen == compare) {
        toggleTrainComparePin(tid);
    } else if (chosen == open) {
        emit openTimetableDialogRequested(trainText, occText);
    } else if (chosen == insFwd) {
        insertEmptyTrainOnAxis(false);
    } else if (chosen == insOpp) {
        insertEmptyTrainOnAxis(true);
    } else if (editBase && chosen == editBase) {
        emit openTimetableDialogRequested(base.baseTrainId, base.baseOccId);
    } else if (detachSync && chosen == detachSync) {
        const auto& latestDoc = bridge_->document();
        const auto latestIt = latestDoc.trains.find(tid);
        if (latestIt == latestDoc.trains.end()) return;
        const auto& latestTrain = latestIt->second;
        const auto res = bridge_->execute(
            std::make_unique<app::SetTrainTemplateOptionsCommand>(
                latestTrain.id,
                latestTrain.isTemplateOnly,
                latestTrain.baseTrainId,
                false,
                latestTrain.baseTimeOffsetSeconds),
            false);
        if (!res.success) {
            emit statusHintChanged(QtSessionBridge::toQString(res.errorMessage), true);
        } else {
            emit statusHintChanged(
                QStringLiteral("已解除车次 %1 的随基底同步")
                    .arg(QtSessionBridge::toQString(latestTrain.trainNumber)),
                false);
        }
    } else if (chosen == setStopAct) {
        if (ensureEditableIfSynced()) setAxisCellStopType(tid, occ, core::StopType::Stop);
    } else if (chosen == setPassAct) {
        if (ensureEditableIfSynced()) setAxisCellStopType(tid, occ, core::StopType::Pass);
    } else if (chosen == setNoneAct) {
        if (ensureEditableIfSynced()) setAxisCellStopType(tid, occ, core::StopType::None);
    } else if (chosen == trimOriginAct) {
        if (ensureEditableIfSynced()) trimTrainRouteEndpointOnAxis(tid, occ, true);
    } else if (chosen == trimDestAct) {
        if (ensureEditableIfSynced()) trimTrainRouteEndpointOnAxis(tid, occ, false);
    } else if (chosen == propFwdAct) {
        if (ensureEditableIfSynced()) propagateAxisTimesFromCell(tid, occ, true);
    } else if (chosen == propBwdAct) {
        if (ensureEditableIfSynced()) propagateAxisTimesFromCell(tid, occ, false);
    } else if (chosen == pick) {
        if (!ensureEditableIfSynced()) return;
        const auto& latestDoc = bridge_->document();
        const auto latestIt = latestDoc.trains.find(tid);
        if (latestIt == latestDoc.trains.end()) return;
        for (auto latestRec : latestIt->second.schedule.records) {
            if (latestRec.occurrenceId != occ ||
                latestRec.stopType == core::StopType::None) {
                continue;
            }
            if (TrackPickerDialog::pick(latestDoc, tid, latestRec, this))
                commitAxisTrack(tid, latestRec.occurrenceId, latestRec.trackId, latestRec.platform);
            return;
        }
    }
}

void SchedulingWorkbench::populateAxisTimetableTable() {
    if (!bridge_) return;
    ScopedBoolGuard guard(populating_);
    lineTable_->refresh(bridge_->document(), currentAxis_, displayData_,
                        !showSignalBoxesCheck_ || showSignalBoxesCheck_->isChecked(), showDepotsAction_->isChecked());
}

}  // namespace railweave::gui
