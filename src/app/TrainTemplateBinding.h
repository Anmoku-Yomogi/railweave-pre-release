#pragma once

#include "core/Data.h"

#include <algorithm>
#include <unordered_set>

namespace topodia::app::template_binding {

inline bool stationsMatch(const core::TrainRoute& route, const core::Schedule& schedule) {
    return std::equal(route.occurrences.begin(), route.occurrences.end(),
                      schedule.records.begin(), schedule.records.end(),
                      [](const auto& occurrence, const auto& record) {
                          return occurrence.stationId == record.stationId;
                      });
}

inline core::OperationResult<void> validate(const core::ProjectDocument& doc,
                                            const core::TrainID& childId,
                                            const core::TrainRoute& route,
                                            const core::TrainID& baseId) {
    using core::OperationResult;
    if (baseId == childId) {
        return OperationResult<void>::fail("SELF_BASE_TRAIN",
                                           "Train cannot use itself as base train.");
    }

    // Paused links still form part of the chain. Visit each ancestor at most once.
    std::unordered_set<core::TrainID> visited{childId};
    auto currentId = baseId;
    for (;;) {
        if (!visited.insert(currentId).second) {
            return OperationResult<void>::fail("BASE_TRAIN_CYCLE",
                                               "Circular base train reference: " + currentId);
        }
        const auto current = doc.trains.find(currentId);
        if (current == doc.trains.end()) {
            return OperationResult<void>::fail("BASE_TRAIN_NOT_FOUND",
                                               "Base train not found: " + currentId);
        }
        if (currentId == baseId && !stationsMatch(route, current->second.schedule)) {
            return OperationResult<void>::fail("BASE_TRAIN_STATION_MISMATCH",
                                               "Base train station count or order differs: " + baseId);
        }
        if (!current->second.baseTrainId) return OperationResult<void>::ok();
        currentId = *current->second.baseTrainId;
    }
}

}  // namespace topodia::app::template_binding
