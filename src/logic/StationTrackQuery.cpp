#include "logic/StationTrackQuery.h"
#include <algorithm>
#include <unordered_map>

namespace railweave::logic {

StationTrackQuery::Sections StationTrackQuery::findAdjacentSectionsForOccurrence(
    const core::TrainRoute& route, const core::OccurrenceID& occ) {
    Sections sections;
    for (std::size_t i = 0; i < route.occurrences.size(); ++i) {
        if (route.occurrences[i].occurrenceId != occ) continue;
        if (i && i <= route.sectionIds.size()) sections.first = route.sectionIds[i - 1];
        if (i < route.sectionIds.size()) sections.second = route.sectionIds[i];
        break;
    }
    return sections;
}

std::optional<StationTrackQuery::Window> StationTrackQuery::recordOccupancyWindow(
    const core::ScheduleRecord& rec) {
    const auto& a = rec.arrivalTime;
    const auto& d = rec.departureTime;
    if (rec.stopType == core::StopType::Pass && d) return Window{d->seconds, d->seconds};
    if (rec.stopType != core::StopType::Stop || (!a && !d)) return std::nullopt;
    const auto start = (a ? a : d)->seconds;
    const auto end = (d ? d : a)->seconds;
    if (end < start) return std::nullopt;
    return Window{start, end};
}

std::vector<ReachableTrackOption> StationTrackQuery::queryReachableTracks(
    const core::ProjectDocument& doc, const core::StationID& id,
    const std::optional<core::SectionID>& in, const std::optional<core::SectionID>& out,
    core::StopType type, std::optional<Window> target, const core::TrainID& excludeTrain,
    const core::OccurrenceID& excludeOcc, bool includeIncompatible) {
    const auto* station = doc.railwayNetwork.getStation(id);
    if (!station || !station->hasStationYard()) return {};
    const bool requirePassengerStop =
        !includeIncompatible && type == core::StopType::Stop && station->isPassengerStation();
    const bool requirePassThrough = !includeIncompatible && type == core::StopType::Pass;
    std::vector<ReachableTrackOption> options;
    std::unordered_map<core::StationTrackID, std::size_t> index;
    for (const auto& key : doc.railwayNetwork.getReachableTracks(
             id, in, out, requirePassengerStop, requirePassThrough, false)) {
        const auto* t = station->yard.findTrack(key);
        if (!t) continue;
        const bool compatible =
            core::isTrackCapabilityCompatibleForStop(station->kind, t->capabilities, type);
        if (!includeIncompatible && !compatible) continue;
        index.emplace(key, options.size());
        auto& opt = options.emplace_back();
        opt.trackId = key;
        opt.layerId = t->layerId;
        if (const auto* layer = station->yard.findLayer(t->layerId)) opt.layerName = layer->name;
        opt.code = t->code;
        opt.name = t->name;
        opt.displayLabel = t->displayLabel();
        opt.direction = t->direction;
        opt.endKind = t->endKind;
        opt.capabilities = t->capabilities;
        opt.capabilityCompatible = compatible;
    }
    if (!target || options.empty()) return options;
    const auto [a, b] = *target;
    for (const auto& entry : doc.trains) {
        const auto& train = entry.second;
        if (train.isTemplateOnly) continue;
        for (const auto& rec : train.schedule.records) {
            if (rec.stationId != id || !rec.trackId ||
                (train.id == excludeTrain && rec.occurrenceId == excludeOcc)) continue;
            const auto it = index.find(*rec.trackId);
            if (it == index.end()) continue;
            const auto window = recordOccupancyWindow(rec);
            if (!window) continue;
            const auto [s, e] = *window;
            if (!(s < b && a < e) && !(s == e && a <= s && s <= b) &&
                !(a == b && s <= a && a <= e)) continue;
            auto& opt = options[it->second];
            opt.overlappingOccupancies.push_back({train.id, train.trainNumber, rec.occurrenceId, s, e});
            opt.releaseTimeSeconds = std::max(opt.releaseTimeSeconds.value_or(e), e);
        }
    }
    return options;
}

std::string StationTrackQuery::resolveTrackDisplayLabel(
    const core::Station* station, const core::ScheduleRecord& rec) {
    if (station && rec.trackId && !rec.trackId->empty()) {
        if (const auto* t = station->yard.findTrack(*rec.trackId)) return t->displayLabel();
    }
    return rec.platform;
}
}  // namespace railweave::logic
