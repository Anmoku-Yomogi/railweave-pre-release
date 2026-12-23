#pragma once

#include "core/Data.h"
#include "logic/TimeUtils.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace railweave::logic {

/// 时刻表骨架初始化模式。
enum class ScheduleInitMode {
    Blank,          ///< 全部为 None
    EndpointsOnly,  ///< 仅首末站为 Stop，中间为 None
    AllStop,        ///< 全部为 Stop
    ByStationLevel  ///< 中间站按 Station.level >= TrainType.defaultStopLevel 设为 Stop，否则 Pass；首末站强制 Stop
};

/// 时刻表填写完整度状态。
enum class TimetableCompleteness {
    Empty,    ///< 全部为 None
    Partial,  ///< 存在缺失的必填时刻
    Complete  ///< 所有非 None 记录均已填满必填时刻
};

/// 路径同步（reconcile）影响预览。
struct ReconcilePreview {
    std::size_t keptCount = 0;
    std::size_t addedCount = 0;
    std::size_t removedCount = 0;
    std::size_t removedFilledCount = 0;
};

/// 时刻表派生摘要信息（不持久化）。
struct TimetableSummary {
    std::optional<core::Duration> totalDuration;
    std::size_t stopCount = 0;
    std::size_t passCount = 0;
    TimetableCompleteness completeness = TimetableCompleteness::Empty;
    bool exceeds24Hours = false;
};

/// 车站时刻表只读视图单行记录。
struct StationTimetableEntry {
    core::TrainID trainId;
    std::string trainNumber;
    std::string trainTypeDiaName;
    std::string trainTypeColor;
    core::OccurrenceID occurrenceId;
    int visitNumber = 1;
    std::optional<core::ServiceTime> arrivalTime;
    std::optional<core::ServiceTime> departureTime;
    core::StopType stopType = core::StopType::None;
    std::string platform;
    std::string destinationName;
    std::string directionLabel;
    core::ServiceTime sortKey;
    core::StationID prevStationId;
    std::string prevStationName;
    core::StationID nextStationId;
    std::string nextStationName;
};

/// 时刻表核心业务逻辑服务（纯 C++17，无 Qt 依赖）。
class TimetableService {
public:
    /// 按指定初始化模式生成与路径对应的时刻表骨架。
    static core::Schedule initializeSchedule(const core::ProjectDocument& doc,
                                             const core::TrainRoute& route,
                                             const core::TrainTypeID& trainTypeId,
                                             ScheduleInitMode mode,
                                             const core::ScheduleID& scheduleId);

    /// 按首末站位置与 StopType 语义规范化单条记录的 arrivalTime / departureTime。
    static void normalizeRecord(core::ScheduleRecord& rec, bool isFirst, bool isLast);

    /// 切换单条记录的 StopType 并迁移/规范化时刻。
    static core::OperationResult<void> switchStopType(core::ScheduleRecord& rec,
                                                      core::StopType newType,
                                                      bool isFirst,
                                                      bool isLast,
                                                      bool isSignalBox = false);

    /// 切换单条记录的 StopType（基于路网自动识别独立信号场禁停约束）。
    static core::OperationResult<void> switchStopType(const core::RailwayNetwork& net,
                                                      core::ScheduleRecord& rec,
                                                      core::StopType newType,
                                                      bool isFirst,
                                                      bool isLast);

    /// 预览路径变更对现有时刻表的影响。
    static ReconcilePreview previewReconcile(const core::Schedule& oldSched,
                                             const core::TrainRoute& newRoute,
                                             const std::unordered_set<core::OccurrenceID>& keptOldIds);

    /// 按保留的 occurrenceId 集合将旧时刻表同步到新路径。
    static core::Schedule reconcileSchedule(const core::Schedule& oldSched,
                                            const core::TrainRoute& newRoute,
                                            const std::unordered_set<core::OccurrenceID>& keptOldIds);

    /// 计算单站停站时长（departure - arrival），无法计算或倒流时返回 nullopt。
    static std::optional<core::Duration> computeDwellTime(const core::ScheduleRecord& rec);

    /// 计算相邻两站区间运行时间（curr 的到达或通过时刻 - prev 的出发或通过时刻）。
    static std::optional<core::Duration> computeSectionRunTime(const core::ScheduleRecord& prev,
                                                               const core::ScheduleRecord& curr);

    /// 计算整张时刻表的派生统计摘要。
    static TimetableSummary computeSummary(const core::Schedule& sched);

    /// 平移 [startIdx, endIdx] 区间内的所有有效时刻（若任一结果 < 0 则整体拒绝）。
    static core::OperationResult<core::Schedule> shiftSchedule(const core::Schedule& sched,
                                                               int64_t deltaSeconds,
                                                               std::size_t startIdx,
                                                               std::size_t endIdx);

    /// 为指定行中的中间停车站设置统一停站时长，可选是否顺延后续时刻。
    static core::OperationResult<core::Schedule> applyUniformDwell(
        const core::Schedule& sched,
        const std::vector<std::size_t>& rowIndices,
        core::Duration dwell,
        bool cascadeFollowing);

    /// 对 [startIdx, endIdx] 范围内空白站按首末锚点时刻线性插值。
    static core::OperationResult<core::Schedule> interpolateLinear(const core::Schedule& sched,
                                                                   std::size_t startIdx,
                                                                   std::size_t endIdx);

    /// 编辑指定行停站时长并重算出发时刻，可选是否顺延后续时刻。
    static core::OperationResult<core::Schedule> editDwellTime(const core::Schedule& sched,
                                                               std::size_t rowIdx,
                                                               core::Duration newDwell,
                                                               bool cascadeFollowing);

    /// 编辑指定行与其前一站之间的区间运行时间并调整本站到达/通过时刻，可选是否顺延后续时刻。
    static core::OperationResult<core::Schedule> editSectionRunTime(const core::Schedule& sched,
                                                                    std::size_t rowIdx,
                                                                    core::Duration newRunTime,
                                                                    bool cascadeFollowing);

    /// 将首个停车站与末个停车站之间的 StopType::None 自动设为 StopType::Pass（通过）。
    static void autoFillPassBetweenStops(core::Schedule& sched);

    /// 直接填写到达时刻：自动将本站转为 Stop 并按默认停站时长补全出发时刻（末站除外），可选将两停站间空白站设为 Pass。
    static core::OperationResult<core::Schedule> applyQuickArrivalInput(
        const core::Schedule& sched,
        std::size_t rowIdx,
        core::ServiceTime arrivalTime,
        bool autoFillPass = true,
        core::Duration defaultDwell = core::Duration{60},
        const core::RailwayNetwork* net = nullptr);

    /// 直接填写出发/通过时刻：若原为 None 则在首站或中间站转为 Stop，可选将两停站间空白站设为 Pass。
    static core::OperationResult<core::Schedule> applyQuickDepartureInput(
        const core::Schedule& sched,
        std::size_t rowIdx,
        core::ServiceTime departureTime,
        bool autoFillPass = true,
        const core::RailwayNetwork* net = nullptr);

    /// 从 TSV 剪贴板文本（两列或三列）解析时刻并从 startRow 起写入当前时刻表。
    static core::OperationResult<core::Schedule> parseClipboardGrid(
        const std::string& tsvText,
        const core::Schedule& current,
        std::size_t startRow,
        bool autoCrossMidnight,
        const core::RailwayNetwork* net = nullptr);

    /// 将单趟列车时刻表导出为 CSV 字符串。
    static std::string exportTrainToCsv(const core::ProjectDocument& doc,
                                        const core::Train& train,
                                        bool includeSeconds,
                                        CrossMidnightStyle style);

    /// 针对单趟列车执行时刻表合法性检查（Basic / Structural / BusinessWarning）。
    static std::vector<core::ValidationResult> validateTrainTimetable(
        const core::ProjectDocument& doc,
        const core::Train& train,
        core::Duration longDwellThreshold = core::Duration(3600));
};

/// 车站时刻表只读查询服务（纯 C++17，无 Qt 依赖）。
class StationTimetableService {
public:
    /// 查询经过指定车站的所有列车访问记录并按时间排序。
    static std::vector<StationTimetableEntry> queryStation(const core::ProjectDocument& doc,
                                                           const core::StationID& stationId);
};

}  // namespace railweave::logic
