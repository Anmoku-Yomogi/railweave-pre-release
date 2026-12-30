#pragma once

#include "core/Data.h"
#include "logic/ConflictChecker.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace topodia::logic {

/// 辅助排图建议中的单列车时刻调整增量。
struct ScheduleEditDelta {
    core::TrainID trainId;
    core::Schedule updatedSchedule;
    std::string summary;
    int64_t baseOffsetDeltaSeconds = 0;
};

struct AssistFixBudgetOptions {
    int maxBacktrackStops = 12;
    int maxCandidateEvaluations = 24;  ///< <=0 不限制候选数
    int timeBudgetMs = 2500;           ///< <=0 不限时
    std::optional<int> precomputedBaselineConflictCount;
};

/// 冲突消解候选方案。
struct FixProposal {
    std::string title;
    std::string rationale;
    int conflictsBefore = 0;
    int conflictsAfter = 0;
    int netReduction = 0;
    std::vector<ScheduleEditDelta> edits;
};

/// 新开行/改点列车的候选发车时刻窗口。
struct TimeWindowCandidate {
    core::ServiceTime departureTime;
    int conflictCount = 0;
    std::string summary;
};

/// 辅助排图与冲突消解沙箱计算服务（纯 C++17，无 Qt 依赖）。
class AssistScheduler {
public:
    /// 为目标冲突生成 1..5 个沙箱验证后的消解建议，按净冲突减少量降序、扰动最小升序排列。
    static std::vector<FixProposal> generateConflictFixes(
        const core::ProjectDocument& doc,
        const GlobalConflict& targetConflict,
        const std::unordered_set<core::TrainID>& lockedTrainIds,
        const ConflictCheckOptions& opts = {},
        bool nimbyWriteBackCompatible = false,
        const AssistFixBudgetOptions& budget = {});

    /// 在指定发车时间窗内按步长搜索低冲突或零冲突的开行时刻候选。
    static std::vector<TimeWindowCandidate> findConflictFreeSlots(
        const core::ProjectDocument& doc,
        const core::TrainRoute& route,
        const core::TrainTypeID& trainTypeId,
        core::ServiceTime startTime,
        core::ServiceTime endTime,
        int64_t stepSeconds = 300,
        const ConflictCheckOptions& opts = {});
};

}  // namespace topodia::logic
