#pragma once

#include "core/Data.h"

#include <cstddef>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace railweave::logic {

enum class ViaKind {
    Mandatory,
    Turnback
};

struct WaypointItem {
    core::StationID stationId;
    ViaKind kind = ViaKind::Mandatory;
    std::optional<core::SectionID> requiredSectionId;
};

struct RouteConstraints {
    std::unordered_set<core::SectionNetID> allowedNets;
    std::unordered_set<core::SectionNetID> forbiddenNets;
    std::unordered_set<core::StationID> avoidStations;
    std::unordered_set<core::SectionID> avoidSections;
    std::vector<core::SectionNetID> preferredNets;
    bool ignoreDirection = false;
};

struct RouteRequest {
    core::StationID origin;
    std::vector<WaypointItem> vias;
    core::StationID destination;
    RouteConstraints constraints;
    bool unorderedVias = false;
    bool allowRoundTripLoop = false;
    std::size_t maxCandidates = 5;
    std::size_t maxTotalHops = 500;
    bool allowSignalBoxEndpoints = false;
};

struct RouteCandidate {
    core::TrainRoute route;
    std::vector<bool> hopHasAlternatives;
    std::vector<bool> occurrenceIsAutoFilled;
    std::vector<std::size_t> turnbackIndices;
    std::size_t totalHops = 0;
};

struct ReachabilityInfo {
    bool reachable = false;
    std::string reasonCode;
    std::string reasonMessage;
};

/// 纯 C++17 路径搜索器：基于无权 BFS 与 Yen K 短路径，支持方向规则、平行区间决策、约束与途经点。
class PathFinder {
public:
    using ViaKind = railweave::logic::ViaKind;
    using WaypointItem = railweave::logic::WaypointItem;
    using RouteConstraints = railweave::logic::RouteConstraints;
    using RouteRequest = railweave::logic::RouteRequest;
    using RouteCandidate = railweave::logic::RouteCandidate;
    using ReachabilityInfo = railweave::logic::ReachabilityInfo;

    /// 搜索候选路径（按总区间数升序，先按站序去重）。
    static core::OperationResult<std::vector<RouteCandidate>> findRoutes(
        const core::RailwayNetwork& net,
        const RouteRequest& req);

    /// 判断从 from 到 to 在给定约束下的可达性及阻断原因。
    static ReachabilityInfo checkReachability(
        const core::RailwayNetwork& net,
        const core::StationID& from,
        const core::StationID& to,
        const RouteConstraints& constraints = {});

    /// 为新途经站在 currentReq 中寻找绕行增量最小的插入位置（返回 vias 中的插入下标）。
    static std::optional<std::size_t> findOptimalViaInsertIndex(
        const core::RailwayNetwork& net,
        const RouteRequest& currentReq,
        const core::StationID& newVia);
};

}  // namespace railweave::logic
