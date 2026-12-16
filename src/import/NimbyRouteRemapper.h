#pragma once

#include "core/Data.h"
#include "import/NimbySaveTimetableImporter.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace railweave::import {

struct NimbyTrackCorridorIndex;

/// 映射到有效路网后的有序停站输入记录。
struct ResolvedInputStop {
    core::StationID stationId;
    std::string stationName;
    int64_t arrivalSec = 0;
    int64_t departureSec = 0;
    int rawStopIndex = -1;
    uint64_t primaryPlatformTrackId = 0;
    std::vector<uint64_t> viaTrackIdsFromPrev;
};

/// 相邻锚点停站间的最短路 BFS 结果缓存。
using SegmentRouteCache = std::unordered_map<std::string, std::optional<core::TrainRoute>>;

/// 纯拓扑折返拆趟结果。
struct TurnbackSplitResult {
    std::vector<std::vector<ResolvedInputStop>> legStopSlices;
    NimbyLineTopologyKind topologyKind = NimbyLineTopologyKind::OneWay;
};

/// 纯 C++17 时刻表路线重映射器：负责带联锁约束的单遍 BFS 重映射（含缓存）与纯拓扑折返拆趟。
class NimbyRouteRemapper {
public:
    /// 纯拓扑识别折返站，将有序停站切分为单程段并判定运行线拓扑形态。
    static TurnbackSplitResult splitStopsAtTurnbacks(
        std::vector<ResolvedInputStop> resolvedStops,
        int64_t cycleSeconds,
        bool splitRoundTripsAtTurnback);

    /// 为单程停站段在有效路网上执行带联锁约束的 BFS 重映射并生成相对基准时刻表。
    static bool buildLegRouteAndSchedule(const core::RailwayNetwork& net,
                                         const std::vector<ResolvedInputStop>& legStops,
                                         bool allowIgnoreDirFallback,
                                         bool hasSimulatedTimings,
                                         int legIndex,
                                         int64_t legStartOffsetFromLineSec,
                                         SegmentRouteCache& segCache,
                                         NimbyPlannedRouteLeg& outLeg,
                                         std::string& outErrorReason,
                                         const NimbyTrackCorridorIndex* corridorIndex = nullptr);
};

}  // namespace railweave::import
