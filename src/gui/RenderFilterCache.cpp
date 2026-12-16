#include "gui/RenderOptions.h"

namespace railweave::gui {

RenderFilterCache buildRenderFilterCache(const core::ProjectDocument& doc,
                                         const RenderOptions& opts) {
    RenderFilterCache cache;
    const auto& net = doc.railwayNetwork;

    for (const auto& [lineId, line] : net.lines()) {
        const bool lineVisible = (opts.hiddenLines.count(lineId) == 0);

        std::unordered_set<core::StationID> seenStations;
        seenStations.reserve(line.stationIds.size());
        for (const auto& sid : line.stationIds) {
            if (seenStations.insert(sid).second) {
                cache.stationLines[sid].push_back(lineId);
            }
        }

        std::unordered_set<core::SectionID> seenSections;
        seenSections.reserve(line.sectionIds.size());
        for (const auto& secId : line.sectionIds) {
            if (seenSections.insert(secId).second) {
                cache.sectionLines[secId].push_back(lineId);
                if (lineVisible) {
                    cache.primaryLineBySection.try_emplace(secId, lineId);
                }
            }
        }
    }

    if (!opts.hiddenLines.empty()) {
        for (const auto& [secId, lineIds] : cache.sectionLines) {
            if (lineIds.empty()) continue;
            bool anyVisible = false;
            for (const auto& lid : lineIds) {
                if (opts.hiddenLines.count(lid) == 0) {
                    anyVisible = true;
                    break;
                }
            }
            if (!anyVisible) {
                cache.hiddenSections.insert(secId);
            }
        }

        for (const auto& [sid, lineIds] : cache.stationLines) {
            if (lineIds.empty()) continue;
            bool anyVisible = false;
            for (const auto& lid : lineIds) {
                if (opts.hiddenLines.count(lid) == 0) {
                    anyVisible = true;
                    break;
                }
            }
            if (anyVisible) continue;

            bool hasVisibleConnectedSection = false;
            for (const auto* sec : net.getConnectedSections(sid)) {
                if (sec && cache.hiddenSections.count(sec->id) == 0) {
                    hasVisibleConnectedSection = true;
                    break;
                }
            }
            if (!hasVisibleConnectedSection) {
                cache.hiddenStations.insert(sid);
            }
        }
    }

    return cache;
}

}  // namespace railweave::gui
