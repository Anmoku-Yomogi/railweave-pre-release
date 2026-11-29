#pragma once

#include "core/Data.h"
#include "logic/PathFinder.h"

#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace railweave::logic {

struct LineSpan {
    core::LineID lineId;
    core::StationID fromStationId;
    core::StationID toStationId;
};

struct RouteDiff {
    std::vector<std::pair<core::OccurrenceID, core::OccurrenceID>> kept;
    std::vector<core::OccurrenceID> added;
    std::vector<core::OccurrenceID> removed;
};

struct RouteDescription {
    core::StationID originStationId;
    core::StationID destinationStationId;
    std::size_t hopCount = 0;
    std::vector<core::SectionNetID> usedSectionNets;
    std::vector<core::StationID> repeatedStations;
    std::vector<core::LineID> coveredLineIds;
    std::unordered_map<core::OccurrenceID, int> visitOrderPerOccurrence;
};

/// 纯 C++17 路径构造、对齐、校验与线路辅助服务。
class RouteService {
public:
    using LineSpan = railweave::logic::LineSpan;
    using RouteDiff = railweave::logic::RouteDiff;
    using RouteDescription = railweave::logic::RouteDescription;

    /// 沿指定线路生成子段路径（支持逆向自动映射到对向可用区间，可选回退到 PathFinder）。
    static core::OperationResult<PathFinder::RouteCandidate> buildFromLineSpan(
        const core::RailwayNetwork& net,
        const LineSpan& span,
        bool fallbackToPathFinder = false);

    /// 多线路子段在接轨站处依次拼接，接轨站不重复生成 RouteOccurrence。
    static core::OperationResult<PathFinder::RouteCandidate> buildFromLineSequence(
        const core::RailwayNetwork& net,
        const std::vector<LineSpan>& spans,
        bool fallbackToPathFinder = false);

    /// 逐站构造路径：相邻站不直连时自动调用 PathFinder 补全并标记 occurrenceIsAutoFilled。
    static core::OperationResult<PathFinder::RouteCandidate> buildFromStations(
        const core::RailwayNetwork& net,
        const std::vector<core::StationID>& stationIds,
        const PathFinder::RouteConstraints& constraints = {});

    /// 根据 RouteRequest 调用 PathFinder 生成首条候选路径。
    static core::OperationResult<PathFinder::RouteCandidate> buildFromWaypoints(
        const core::RailwayNetwork& net,
        const PathFinder::RouteRequest& req);

    /// 生成反向路径（逐段映射到可反向通行的区间）。
    static core::OperationResult<core::TrainRoute> reverseRoute(
        const core::RailwayNetwork& net,
        const core::TrainRoute& route);

    /// 局部替换 oldRoute 中 [fromOccId, toOccId] 区段，并输出新旧 occurrenceId 对齐差异。
    static core::OperationResult<core::TrainRoute> replaceSegment(
        const core::RailwayNetwork& net,
        const core::TrainRoute& oldRoute,
        const core::OccurrenceID& fromOccId,
        const core::OccurrenceID& toOccId,
        const core::TrainRoute& replacement,
        RouteDiff& diffOut);

    /// 基于 stationId 与前后区间上下文的 LCS 对齐：保留匹配项原 occurrenceId，新增项分配不冲突新 ID。
    static RouteDiff alignAndDiff(
        const core::TrainRoute& oldRoute,
        core::TrainRoute& newRouteInOut);

    /// 分级校验 TrainRoute（Basic / Structural / BusinessWarning）。
    static std::vector<core::ValidationResult> validateRoute(
        const core::RailwayNetwork& net,
        const core::TrainRoute& route,
        const std::unordered_set<core::OccurrenceID>& turnbackOccs = {});

    /// 派生路径摘要描述（首末站、区间数、使用路网、重复站、覆盖线路、各 occurrence 访问次序）。
    static RouteDescription describeRoute(
        const core::RailwayNetwork& net,
        const core::TrainRoute& route);

    /// 从无重复车站的路径生成一条 Line（存在重复站则拒绝）。
    static core::OperationResult<core::Line> buildLineFromRoute(
        const core::TrainRoute& route,
        const core::LineID& lineId,
        const std::string& name);

    /// 查找两条线路的接轨站（公共车站）。
    static std::vector<core::StationID> findJunctionStations(
        const core::RailwayNetwork& net,
        const core::LineID& lineA,
        const core::LineID& lineB);

    /// 派生路径相对于指定线路的方向标签（"顺向" / "逆向" / ""）。
    static std::string deriveDirectionLabel(
        const core::RailwayNetwork& net,
        const core::TrainRoute& route,
        const core::LineID& lineId);
};

}  // namespace railweave::logic
