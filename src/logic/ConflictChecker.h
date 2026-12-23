#pragma once

#include "core/Data.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace railweave::logic {

/// 全局路网冲突类型。
enum class GlobalConflictType {
    SingleTrackHeadOn,  ///< 单线/双向区间对向占用冲突
    HeadwayViolation,   ///< 同向追踪间隔不足
    IllegalOvertake,    ///< 区间内非法越行（无中间站）
    PlatformOverlap     ///< 同站同股道/站台停靠重叠
};

/// 单条全局冲突记录。
struct GlobalConflict {
    std::string conflictKey;
    GlobalConflictType type = GlobalConflictType::SingleTrackHeadOn;
    core::SectionID sectionId;
    core::StationID stationId;
    core::TrainID trainA;
    core::TrainID trainB;
    core::OccurrenceID occA;
    core::OccurrenceID occB;
    int64_t startSeconds = 0;
    int64_t endSeconds = 0;
    std::string description;
};

/// 全局冲突扫描选项。
enum class ConflictAnalysisLevel { Light = 0, Medium = 1, Heavy = 2 };

struct ConflictCheckOptions {
    bool checkPlatformOverlap = false;
    int64_t defaultMinHeadwaySeconds = 180;
    std::unordered_set<std::string> ignoredConflictKeys;
    bool checkHeadway = true;
};

/// 列车在单个物理区间上的有效时空占用片段（含未填时刻 Pass 站线性插值）。
struct TrainSectionTraversal {
    core::TrainID trainId;
    std::size_t routeHopIndex = 0;
    core::SectionID sectionId;
    core::StationID fromStationId;
    core::StationID toStationId;
    core::OccurrenceID fromOccurrenceId;
    core::OccurrenceID toOccurrenceId;
    bool isStartToEnd = true;
    int64_t enterSeconds = 0;
    int64_t leaveSeconds = 0;
};

/// 全路网区间与车站冲突扫描服务（纯 C++17，无 Qt 依赖）。
class ConflictChecker {
public:
    static ConflictCheckOptions optionsForLevel(
        ConflictAnalysisLevel level, int64_t safetyHeadwaySeconds = 180,
        std::unordered_set<std::string> ignoredKeys = {});

    /// 提取单趟列车经 Pass 线性插值后的全部有效区间占用片段。
    static std::vector<TrainSectionTraversal> extractTrainTraversals(
        const core::ProjectDocument& doc,
        const core::Train& train,
        int64_t fallbackHopRunSeconds = 180);

    /// 全量扫描路网中所有非模板列车的冲突。
    static std::vector<GlobalConflict> checkAll(
        const core::ProjectDocument& doc,
        const ConflictCheckOptions& opts = {});

    /// 增量扫描指定区间与车站集合内的冲突（用于 DataChangedEvent 快速局部刷新）。
    static std::vector<GlobalConflict> checkSections(
        const core::ProjectDocument& doc,
        const std::unordered_set<core::SectionID>& sectionIds,
        const std::unordered_set<core::StationID>& stationIds,
        const ConflictCheckOptions& opts = {});
};

}  // namespace railweave::logic
