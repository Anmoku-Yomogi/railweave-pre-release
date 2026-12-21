#pragma once
#include "core/Data.h"
#include <utility>

namespace railweave::logic {

struct TrackOccupancySnapshot {
    core::TrainID trainId;
    std::string trainNumber;
    core::OccurrenceID occurrenceId;
    int64_t startSeconds = 0;
    int64_t endSeconds = 0;
};

struct ReachableTrackOption {
    core::StationTrackID trackId;
    core::StationLayerID layerId;
    std::string layerName;
    std::string code;
    std::string name;
    std::string displayLabel;
    core::StationTrackDirection direction = core::StationTrackDirection::Bidirectional;
    core::StationTrackEndKind endKind = core::StationTrackEndKind::Through;
    core::StationTrackCapabilities capabilities;
    bool capabilityCompatible = true;
    std::vector<TrackOccupancySnapshot> overlappingOccupancies;
    std::optional<int64_t> releaseTimeSeconds;
};

class StationTrackQuery {
public:
    using Sections = std::pair<std::optional<core::SectionID>, std::optional<core::SectionID>>;
    using Window = std::pair<int64_t, int64_t>;

    static Sections findAdjacentSectionsForOccurrence(const core::TrainRoute&, const core::OccurrenceID&);
    static std::optional<Window> recordOccupancyWindow(const core::ScheduleRecord&);
    static std::vector<ReachableTrackOption> queryReachableTracks(
        const core::ProjectDocument&, const core::StationID&, const std::optional<core::SectionID>& in,
        const std::optional<core::SectionID>& out, core::StopType, std::optional<Window> target,
        const core::TrainID& excludeTrain = {}, const core::OccurrenceID& excludeOcc = {},
        bool includeCapabilityIncompatible = false);
    static std::string resolveTrackDisplayLabel(const core::Station*, const core::ScheduleRecord&);
};
}  // namespace railweave::logic
