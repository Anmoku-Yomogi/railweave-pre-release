#include "gui/TrackPickerDialog.h"
#include "gui/QtSessionBridge.h"
#include "logic/TimeUtils.h"
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace railweave::gui {
using Query = logic::StationTrackQuery;

TrackPickerDialog::TrackPickerDialog(
    const core::ProjectDocument& doc, const core::StationID& sid,
    const std::optional<core::SectionID>& in, const std::optional<core::SectionID>& out,
    core::StopType type, std::optional<Query::Window> window, const core::TrainID& tid,
    const core::OccurrenceID& occ, const std::optional<core::StationTrackID>& current,
    const std::string& legacy, QWidget* parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("选择停靠股道"));
    auto* layout = new QVBoxLayout(this);
    const auto* st = doc.railwayNetwork.getStation(sid);
    if (st && st->hasStationYard()) {
        options_ = Query::queryReachableTracks(doc, sid, in, out, type, window, tid, occ);
        if ((!current || current->empty()) && !legacy.empty()) {
            QString hint = QStringLiteral("原站台文本：") + QString::fromStdString(legacy);
            if (auto id = st->yard.suggestUniqueTrackMatch(legacy)) {
                if (auto* t = st->yard.findTrack(*id))
                    hint += QStringLiteral(" · 唯一匹配：") + QString::fromStdString(t->displayLabel());
            }
            auto* label = new QLabel(hint);
            label->setTextFormat(Qt::PlainText);
            layout->addWidget(label);
        }
        list_ = new QListWidget;
        layout->addWidget(list_);
        list_->addItem(QStringLiteral("（暂不指定）"));
        list_->setCurrentRow(0);
        for (const auto& opt : options_) {
            using Dir = core::StationTrackDirection;
            const QString dir = opt.direction == Dir::LeftToRight ? QStringLiteral("左→右")
                              : opt.direction == Dir::RightToLeft ? QStringLiteral("右→左")
                              : QStringLiteral("双向");
            QString badges;
            if (opt.capabilities.canStopPassenger) badges += QStringLiteral("客 ");
            if (opt.capabilities.canPassThrough) badges += QStringLiteral("通 ");
            if (opt.capabilities.canTurnback) badges += QStringLiteral("折 ");
            if (opt.capabilities.canStoreTrain) badges += QStringLiteral("存 ");
            if (st->isDepot()) {
                const bool compatible = core::isTrackCapabilityCompatibleForStop(st->kind, opt.capabilities, type);
                badges += !compatible ? tr("能力不匹配") :
                          type == core::StopType::Pass ? tr("可通过") : tr("可作业停车");
            }
            QString status = window ? QStringLiteral("空闲") : QStringLiteral("时刻未定");
            if (opt.releaseTimeSeconds) {
                QStringList names;
                for (const auto& o : opt.overlappingOccupancies)
                    names << QString::fromStdString(o.trainNumber);
                status = QStringLiteral("占用: %1 · 释放 %2").arg(names.join(QStringLiteral("、")),
                    QString::fromStdString(logic::TimeFormatter::formatServiceTime(
                        core::ServiceTime{*opt.releaseTimeSeconds}, false, logic::CrossMidnightStyle::Extended24)));
            }
            auto* item = new QListWidgetItem(QStringLiteral("[%1] %2    %3    %4    %5").arg(
                QString::fromStdString(opt.layerName), QString::fromStdString(opt.displayLabel),
                dir, badges, status), list_);
            if (opt.releaseTimeSeconds) item->setForeground(QColor("#e45622"));
            if (current == opt.trackId) list_->setCurrentItem(item);
        }
        connect(list_, &QListWidget::itemDoubleClicked, this, &QDialog::accept);
        resize(620, 330);
    } else {
        text_ = new QLineEdit(QString::fromStdString(legacy));
        text_->setPlaceholderText(QStringLiteral("股道/站台"));
        layout->addWidget(text_);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

std::optional<core::StationTrackID> TrackPickerDialog::selectedTrackId() const {
    if (!list_ || list_->currentRow() <= 0) return std::nullopt;
    return options_[list_->currentRow() - 1].trackId;
}

std::string TrackPickerDialog::selectedPlatformText() const {
    if (text_) return text_->text().toStdString();
    return selectedTrackId() ? options_[list_->currentRow() - 1].displayLabel : std::string{};
}

std::vector<logic::ReachableTrackOption> TrackPickerDialog::available(
    const core::ProjectDocument& doc, const core::TrainID& tid, const core::ScheduleRecord& rec) {
    auto it = doc.trains.find(tid);
    if (it == doc.trains.end() || rec.stopType == core::StopType::None) return {};
    const auto [in, out] = Query::findAdjacentSectionsForOccurrence(it->second.route, rec.occurrenceId);
    return Query::queryReachableTracks(doc, rec.stationId, in, out, rec.stopType,
                                       Query::recordOccupancyWindow(rec), tid, rec.occurrenceId);
}

bool TrackPickerDialog::pick(const core::ProjectDocument& doc, const core::TrainID& tid,
                             core::ScheduleRecord& rec, QWidget* parent) {
    auto it = doc.trains.find(tid);
    if (it == doc.trains.end() || rec.stopType == core::StopType::None) return false;
    const auto [in, out] = Query::findAdjacentSectionsForOccurrence(it->second.route, rec.occurrenceId);
    TrackPickerDialog dlg(doc, rec.stationId, in, out, rec.stopType, Query::recordOccupancyWindow(rec),
                          tid, rec.occurrenceId, rec.trackId, rec.platform, parent);
    if (dlg.exec() != Accepted) return false;
    rec.trackId = dlg.selectedTrackId();
    rec.platform = dlg.selectedPlatformText();
    return true;
}

bool TrackPickerDialog::assign(const core::ProjectDocument& doc, const core::TrainID& tid,
                               core::ScheduleRecord& rec, const std::optional<core::StationTrackID>& id) {
    const auto* st = doc.railwayNetwork.getStation(rec.stationId);
    if (!st || st->isSignalBox() || rec.stopType == core::StopType::None) return false;
    if (id) {
        for (const auto& opt : available(doc, tid, rec)) {
            if (opt.trackId != *id) continue;
            rec.trackId = id;
            rec.platform = opt.displayLabel;
            return true;
        }
        return false;
    }
    rec.trackId.reset();
    rec.platform.clear();
    return true;
}

void TrackPickerDialog::formatItem(QTableWidgetItem* item, const core::Station* st,
                                   const core::ScheduleRecord& rec) {
    const auto label = Query::resolveTrackDisplayLabel(st, rec);
    item->setText(QString::fromStdString(label));
    if (!st || !st->hasStationYard()) return;
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    if (rec.stopType == core::StopType::None) return;
    if (label.empty()) {
        item->setText(QStringLiteral("未指定"));
        item->setForeground(QColor("#999999"));
    } else if (!rec.trackId || rec.trackId->empty()) {
        item->setToolTip(QStringLiteral("旧文本记录，可双击选择精确股道"));
    }
}
}  // namespace railweave::gui
