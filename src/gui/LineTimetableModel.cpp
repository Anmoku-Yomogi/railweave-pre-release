#include "gui/LineTimetableModel.h"
#include "logic/ConflictChecker.h"
#include "logic/StationTrackQuery.h"
#include <QApplication>
#include <QPalette>
#include <algorithm>
#include <unordered_set>
namespace railweave::gui {
using P = LinePreferences;
static QString q(const std::string& s) { return QString::fromStdString(s); }
static QString timeText(const std::optional<core::ServiceTime>& t) {
    return t ? q(logic::TimeFormatter::formatServiceTime(*t, t->seconds % 60 != 0,
                                                         logic::CrossMidnightStyle::Extended24))
             : QString{};
}
bool LineFilter::matches(const logic::AxisTimetableColumn& col,
                         const std::vector<logic::DiagramStationRow>& stations) const {
    if (pinnedOnly && !pinnedTrains.isEmpty())
        return pinnedTrains.contains(q(col.trainId));
    if (direction && col.isOppositeDirection != (direction == 2))
        return false;
    if (!type.isEmpty() && type != q(col.trainTypeDiaName))
        return false;
    if (via.isEmpty() && from.isEmpty() && to.isEmpty() && !window)
        return true;
    bool passed = via.isEmpty(), start = from.isEmpty(), end = to.isEmpty(), early = false, late = false;
    for (size_t i = 0; i < col.cells.size() && i < stations.size(); ++i) {
        const auto& cell = col.cells[i];
        if (cell.stopType == core::StopType::None)
            continue;
        auto id = q(stations[i].stationId);
        passed |= via == id && (!stops || cell.stopType == core::StopType::Stop);
        start |= from == id;
        end |= to == id;
        if (window)
            for (auto t : {cell.arrival, cell.departure})
                if (t) {
                    early |= t->seconds <= window->second;
                    late |= t->seconds >= window->first;
                }
    }
    return passed && start && end && (!window || (early && late));
}
void LineTimetableModel::setSource(const core::ProjectDocument& doc, const logic::DiagramAxis& axis,
                                   const logic::DiagramDisplayData& d, const LineLayout& l) {
    beginResetModel();
    source.stationRows = d.stationRows;
    source.timetableColumns = d.timetableColumns;
    for (auto& col : source.timetableColumns) {
        auto markDepot = [&](const core::StationID& id, std::string& name) {
            const auto* station = doc.railwayNetwork.getStation(id);
            if (station && station->isDepot()) name = "[库] " + name;
        };
        markDepot(col.originStationId, col.originStationName);
        markDepot(col.destinationStationId, col.destinationStationName);
    }
    info.clear();
    warnings.clear();
    tracks.clear();
    codes.clear();
    std::unordered_set<core::StationID> ids;
    for (auto& s : stations())
        ids.insert(s.stationId);
    std::unordered_set<core::SectionID> sections(axis.sectionIds.begin(), axis.sectionIds.end());
    for (auto& group : axis.oppositeSectionIds)
        sections.insert(group.begin(), group.end());
    auto opts = AppSettings::instance().conflictOptions();
    for (auto& key : AppSettings::instance().ignoredConflictKeys())
        opts.ignoredConflictKeys.insert(key.toStdString());
    if (!ids.empty())
        for (auto& c : logic::ConflictChecker::checkSections(doc, sections, ids, opts)) {
            for (auto key : {Key{c.trainA, c.occA}, Key{c.trainB, c.occB}}) {
                auto& msg = warnings[key];
                if (!msg.isEmpty())
                    msg += "\n";
                msg += q(c.description);
            }
        }
    for (auto& col : trains()) {
        auto it = doc.trains.find(col.trainId);
        auto& t = info[col.trainId];
        if (it == doc.trains.end())
            continue;
        t.name = q(it->second.trainName);
        if (auto id = doc.findMostSpecificNumberRange(it->second.trainNumber)) {
            const auto& range = doc.trainNumberRanges.at(*id);
            auto label = q(range.label).trimmed();
            auto limits =
                q(range.prefix) + QString::number(range.startNumber) + "-" + QString::number(range.endNumber);
            t.range = label.isEmpty() || label.size() > 6 ? limits : label;
            t.rangeTip = (label + " " + limits).trimmed();
        }
        const auto& recs = it->second.schedule.records;
        if (recs.empty())
            continue;
        t.first = recs.front().occurrenceId;
        t.last = recs.back().occurrenceId;
        bool foundActive = false;
        for (const auto& rec : recs) {
            if (rec.stopType == core::StopType::None) continue;
            if (!foundActive) t.first = rec.occurrenceId;
            t.last = rec.occurrenceId;
            foundActive = true;
        }
        for (auto& r : recs)
            if (r.trackId && ids.count(r.stationId)) {
                Key key{col.trainId, r.occurrenceId};
                auto station = doc.railwayNetwork.getStation(r.stationId);
                tracks[key] = q(logic::StationTrackQuery::resolveTrackDisplayLabel(station, r));
                auto track = station ? station->yard.findTrack(*r.trackId) : nullptr;
                codes[key] = track ? q(track->code).trimmed() : QString{};
            }
    }
    layout = l;
    rebuild();
    endResetModel();
}
void LineTimetableModel::apply(const LineLayout& l) {
    beginResetModel();
    layout = l;
    rebuild();
    endResetModel();
}
void LineTimetableModel::rebuild() {
    rows.clear();
    columns.clear();
    badges.clear();
    bool named = false, outside = false;
    for (int i = 0; i < int(trains().size()); ++i) {
        auto& col = trains()[i];
        if (!layout.filter.matches(col, stations()))
            continue;
        columns.push_back(i);
        named |= !info.at(col.trainId).name.isEmpty();
        for (auto& sp : col.spans)
            outside |= sp.endsOutsideAxis && sp.exitAxisRow + 1 == stations().size();
    }
    trackFlags.assign(stations().size(), layout.prefs.tracks);
    showTracks = false;
    if (layout.expanded) {
        rows.push_back({-1, NumberRange});
        if (named || layout.density != P::Compact)
            rows.push_back({-1, Name});
        rows.push_back({-1, Origin});
        rows.push_back({-1, Destination});
    }
    std::vector<bool> visible(stations().size());
    for (int i = 0; i < int(stations().size()); ++i) {
        auto& s = stations()[i];
        auto id = q(s.stationId);
        if (s.isSignalBox) {
            visible[i] = layout.signalsVisible;
            showTracks |= visible[i] && trackFlags[i];
            rows.push_back({i, CombinedStop});
            continue;
        }
        auto& p = layout.prefs;
        auto rule = p.levels[std::clamp(s.level, 0, 10)];
        if (p.mode == P::Custom)
            rule = layout.overrides.value(id, rule);
        if (p.mode == P::ArrivalOnly)
            rule = P::Arrive;
        if (p.mode == P::DepartureOnly)
            rule = P::Depart;
        if (rule == P::Hidden)
            continue;
        visible[i] = !s.isDepot || layout.depotsVisible;
        bool both = rule == P::Both || rule == P::BothTracks || layout.unfolded.contains(id);
        rows.push_back({i, both || rule == P::Arrive    ? Arrival
                           : p.mode == P::DepartureOnly ? Departure
                                                        : CombinedStop});
        trackFlags[i] = p.tracks || rule == P::BothTracks;
        showTracks |= visible[i] && trackFlags[i];
        if (both)
            rows.push_back({i, Departure});
    }
    if (outside)
        rows.push_back({-1, Outside});
    for (int c = 0; c < columnCount(); ++c) {
        auto& col = column(c);
        for (auto& sp : col.spans) {
            int step = sp.exitAxisRow >= sp.enterAxisRow && !col.isOppositeDirection ? 1 : -1;
            auto add = [&](int base, int delta, QString text) {
                int n = base + delta;
                while (n >= 0 && n < int(visible.size()) && !visible[n])
                    n += delta;
                if (n < 0 || n >= int(col.cells.size()) || col.cells[n].stopType != core::StopType::None)
                    n = base;
                badges[{c, n}] += (step > 0 ? "↘ " : "↗ ") + text;
            };
            if (sp.startsOutsideAxis && sp.enterAxisRow > 0)
                add(int(sp.enterAxisRow), -step, q(sp.originStationName) + "发");
            if (sp.endsOutsideAxis && sp.exitAxisRow + 1 < stations().size())
                add(int(sp.exitAxisRow), step, "往" + q(sp.destinationStationName));
        }
    }
}
LineTimetableModel::StationSpan LineTimetableModel::stationRowSpan(int r) const {
    if (r < 0 || r >= rowCount() || row(r).station < 0)
        return {};
    int i = row(r).station;
    if (r > 0 && row(r - 1).station == i)
        return {r - 1, 2, 1};
    return {r, r + 1 < rowCount() && row(r + 1).station == i ? 2 : 1, 0};
}
QVariant LineTimetableModel::headerData(int n, Qt::Orientation o, int role) const {
    if (n < 0 || n >= (o == Qt::Horizontal ? columnCount() : rowCount()))
        return {};
    if (o == Qt::Horizontal) {
        auto& col = column(n);
        if (role == TrainId)
            return q(col.trainId);
        if (role == Qt::DisplayRole)
            return q(col.trainNumber) + "\n" + q(col.trainTypeDiaName);
        if (role == Qt::ForegroundRole) {
            QColor color(q(col.colorHex));
            auto palette = QApplication::palette();
            if (!color.isValid() || std::abs(color.lightness() - palette.button().color().lightness()) < 110)
                return palette.buttonText();
            return color;
        }
        if (role == Qt::ToolTipRole) {
            QStringList spans;
            for (auto& sp : col.spans)
                if (sp.enterAxisRow < stations().size() && sp.exitAxisRow < stations().size())
                    spans << q(stations()[sp.enterAxisRow].stationName) + " → " +
                                 q(stations()[sp.exitAxisRow].stationName);
            return QString("%1 %2 %3\n全程 %4 → %5\n号段 %7\n本表 %6\n双击编辑车次信息（种别/号段/车次号）")
                .arg(q(col.trainNumber), q(col.trainTypeDiaName), info.at(col.trainId).name,
                     q(col.originStationName), q(col.destinationStationName), spans.join("、"),
                     info.at(col.trainId).rangeTip);
        }
        return {};
    }
    auto [i, f] = row(n);
    if (role == FieldType)
        return int(f);
    if (i < 0) {
        if (role != Qt::DisplayRole)
            return {};
        switch (f) {
        case NumberRange:
            return "号段";
        case Name:
            return "列车名";
        case Origin:
            return "始发站";
        case Destination:
            return "终到站";
        default:
            return "终到站 (轴外)";
        }
    }
    auto& s = stations()[i];
    auto id = q(s.stationId);
    if (role == Unfolded)
        return layout.unfolded.contains(id);
    if (role == TrainId || role == StationId)
        return id;
    if (role == Depot) return s.isDepot;
    if (role == SignalBox)
        return s.isSignalBox;
    if (role == Qt::ToolTipRole)
        return q(s.stationName) +
               (s.isSignalBox ? "（独立信号场 · 禁止停站）" : "（点击临时展开，右键设置）") +
               (s.nextHopBidirectionalSingle ? " 双向单线" : "") +
               (s.nextHopSectionNetName.empty() ? QString{}
                                                : "\n下一区间线网: " + q(s.nextHopSectionNetName));
    if (role == Qt::DisplayRole) {
        return (s.isSignalBox ? "[信] " : s.isDepot ? "[库] " : "") + q(s.stationName) +
               (s.nextHopBidirectionalSingle ? " [单]" : "");
    }
    return {};
}
void LineTimetableModel::setSchedulePreview(const MultiPreviewMap& overrides) {
    auto old = std::move(schedulePreview);
    schedulePreview = overrides;
    if (!rowCount() || hasDragPreview()) return;
    for (int c = 0; c < columnCount(); ++c) {
        const auto& id = column(c).trainId;
        if (old.count(id) || schedulePreview.count(id))
            emit dataChanged(index(0, c), index(rowCount() - 1, c),
                             {Qt::DisplayRole, Seconds, Dot, DragPreview, Qt::ToolTipRole});
    }
}

void LineTimetableModel::clearSchedulePreview() {
    if (hasSchedulePreview()) setSchedulePreview({});
}

void LineTimetableModel::setDragPreview(const core::TrainID& id, const PreviewMap& overrides) {
    const auto old = previewTrain;
    const bool togglePlan = preview.empty() != overrides.empty();
    previewTrain = id;
    preview = overrides;
    if (!rowCount()) return;
    for (int c = 0; c < columnCount(); ++c) {
        if (column(c).trainId == old || column(c).trainId == id ||
            (togglePlan && schedulePreview.count(column(c).trainId)))
            emit dataChanged(index(0, c), index(rowCount() - 1, c),
                             {Qt::DisplayRole, Seconds, Dot, DragPreview, Qt::ToolTipRole});
    }
}

void LineTimetableModel::clearDragPreview() {
    if (hasDragPreview()) setDragPreview({}, {});
}

QVariant LineTimetableModel::data(const QModelIndex& idx, int role) const {
    if (!idx.isValid())
        return {};
    auto [i, f] = row(idx.row());
    auto& col = column(idx.column());
    if (role == TrainId)
        return q(col.trainId);
    if (role == FieldType)
        return int(f);
    if (role == Qt::TextAlignmentRole)
        return int(Qt::AlignCenter);
    if (i < 0) {
        if (role != Qt::DisplayRole && role != Raw && role != Qt::ToolTipRole)
            return {};
        if (f == NumberRange)
            return role == Qt::DisplayRole ? info.at(col.trainId).range : info.at(col.trainId).rangeTip;
        if (f == Name)
            return info.at(col.trainId).name;
        if (f == Destination)
            return q(col.destinationStationName);
        for (auto& sp : col.spans) {
            if (f == Origin && sp.startsOutsideAxis && !sp.enterAxisRow)
                return "自 " + q(sp.originStationName) + "发";
            if (f == Outside && sp.endsOutsideAxis && sp.exitAxisRow + 1 == stations().size())
                return "往 " + q(sp.destinationStationName) + "行";
        }
        return f == Origin ? q(col.originStationName) : QString{};
    }
    const auto& s = stations()[i];
    if (role == StationId)
        return q(s.stationId);
    if (role == Depot) return s.isDepot;
    if (role == SignalBox)
        return s.isSignalBox;
    if (i >= int(col.cells.size()))
        return {};
    const auto& cell = col.cells[i];
    if (role == Occurrence)
        return q(cell.occurrenceId);
    Key key{col.trainId, cell.occurrenceId};
    if (role == TrackShort) {
        if (cell.stopType == core::StopType::None)
            return {};
        return codes.count(key) ? codes.at(key) : q(cell.platform).trimmed();
    }
    if (role == Conflict)
        return warnings.count(key) ? warnings.at(key) : QString{};
    if (role != Qt::DisplayRole && role != Qt::ToolTipRole && role != Raw && role != DragPreview && role != Dot && role != Seconds &&
        role != Missing)
        return {};
    bool none = cell.stopType == core::StopType::None, pass = cell.stopType == core::StopType::Pass,
         jp = layout.prefs.japanese;
    auto& t = info.at(col.trainId);
    bool first = !t.first.empty() && cell.occurrenceId == t.first,
         last = !t.last.empty() && cell.occurrenceId == t.last;
    bool arr = f == Arrival || (f == CombinedStop && last);
    const PreviewMap* cells = nullptr;
    if (hasDragPreview()) {
        if (col.trainId == previewTrain) cells = &preview;
    } else if (auto plan = schedulePreview.find(col.trainId); plan != schedulePreview.end()) {
        cells = &plan->second;
    }
    const DragPreviewCell* candidate = nullptr;
    if (cells) {
        auto it = cells->find(cell.occurrenceId);
        if (it != cells->end()) candidate = &it->second;
    }
    if (role == DragPreview) return candidate != nullptr;
    const bool usePreview = candidate && (role == Qt::DisplayRole || role == Seconds || role == Dot);
    if (usePreview && !hasDragPreview() && candidate->scheduleStopType) {
        none = *candidate->scheduleStopType == core::StopType::None;
        pass = *candidate->scheduleStopType == core::StopType::Pass;
    }
    const auto& arrival = usePreview ? candidate->arrival : cell.arrival;
    const auto& departure = usePreview ? candidate->departure : cell.departure;
    auto value = arr ? arrival : departure;
    if (pass && !value)
        value = arr ? departure : arrival;
    bool na = !pass && (arr ? first : last);
    bool missing = !none && !pass && !na && !value;
    if (role == Missing)
        return missing;
    if (role == Dot)
        return f == CombinedStop && !pass && arrival && departure && arrival != departure;
    if (role == Seconds)
        return layout.density == P::Compact && !none && !na && value && value->seconds % 60 != 0;
    QString track = tracks.count(key) ? tracks.at(key) : q(cell.platform);
    QString kind = none ? "未经过" : pass ? "通" : "停";
    if (role == Raw) {
        if (none)
            return kind;
        QString real = f == CombinedStop && cell.arrival && cell.departure
                           ? timeText(cell.arrival) + " / " + timeText(cell.departure)
                           : timeText(value);
        return (kind + " " + real + (track.isEmpty() ? QString{} : " 股道 " + track)).trimmed();
    }
    QString badge;
    auto b = badges.find({idx.column(), i});
    if (b != badges.end() && stationRowSpan(idx.row()).offset == 0)
        badge = b->second;
    if (role == Qt::ToolTipRole) {
        QString times = "到达 " + timeText(cell.arrival) + " / 出发 " + timeText(cell.departure);
        if (candidate && !hasDragPreview())
            times = "原时刻 " + times + "\n预览 到达 " + timeText(candidate->arrival) +
                    " / 出发 " + timeText(candidate->departure);
        return (kind + " " + badge + "\n" + times + "\n股道 " + track + "\n" +
                data(idx, Conflict).toString()).trimmed();
    }
    if (none) {
        if (!badge.isEmpty())
            return badge;
        if (!jp)
            return QStringLiteral("—");
        int firstActive = -1;
        int lastActive = -1;
        for (int rowIdx = 0; rowIdx < int(col.cells.size()); ++rowIdx) {
            if (col.cells[rowIdx].stopType != core::StopType::None) {
                if (firstActive < 0)
                    firstActive = rowIdx;
                lastActive = rowIdx;
            }
        }
        return (firstActive >= 0 && i > firstActive && i < lastActive)
                   ? QStringLiteral("||")
                   : QStringLiteral("=");
    }
    if (na) {
        if (!none && !pass && last && f == Departure)
            return QStringLiteral("〇");
        return jp ? "=" : "·";
    }
    if (missing)
        return jp ? "…" : "停?";
    QString text = timeText(value);
    if (layout.density == P::Compact)
        text.remove(':');
    if (pass)
        text = (jp ? "ㇾ" : "通 ") + text;
    return (badge + " " + text).trimmed();
}
QString LineTimetableModel::tsv(const QModelIndexList& list) const {
    if (list.empty())
        return {};
    int left = columnCount(), right = 0, top = rowCount(), bottom = 0;
    QSet<QModelIndex> selected;
    for (auto& x : list) {
        selected.insert(x);
        left = std::min(left, x.column());
        right = std::max(right, x.column());
        top = std::min(top, x.row());
        bottom = std::max(bottom, x.row());
    }
    QStringList lines;
    for (int r = top; r <= bottom; ++r) {
        QStringList fields;
        for (int c = left; c <= right; ++c) {
            auto x = index(r, c);
            fields << (selected.contains(x) ? x.data(Raw).toString() : QString{});
        }
        lines << fields.join('\t');
    }
    return lines.join('\n');
}
} // namespace railweave::gui
