#pragma once

#include "app/Commands.h"
#include "app/TrainCommands.h"
#include "core/Data.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace railweave::import {

struct NimbyTrackCorridorIndex;

/// NIMBY Rails 存档单条运行线上的有序停站及相对运行时刻。
struct NimbyRawTimetableStop {
    std::string stationNimbyId;
    int64_t arrivalSec = 0;    ///< 相对运行起点的累计到达秒数
    int64_t departureSec = 0;  ///< 相对运行起点的累计出发秒数
    uint64_t primaryPlatformTrackId = 0;               ///< 主停靠站台轨道 TrackID（0x1，0 表示未知）
    std::vector<uint64_t> viaTrackIdsFromPrev = {};    ///< 自上一停站至本站之间经由的显式 Waypoint TrackID 列表
};

/// 从 `.nimbyrails5` 中直读的单个运行线模板（0x6 路由段 + 精确停站时刻）。
struct NimbyRawLineTimetable {
    std::string scheduleId;  ///< 所属 0x6 Schedule/路由模板 ID
    std::string lineId;      ///< 绑定的 0x4 Line ID（由 1-entry 自引用组关联得出，可能为空）
    std::string name;
    std::string code;
    std::string colorHex;    ///< 已转换为 #RRGGBB；若无自带颜色则为空
    int64_t cycleSeconds = 0;
    std::vector<NimbyRawTimetableStop> stops;
};

/// NIMBY Rails 排班指令列表中的单条发车指令（含堆叠子指令）。
struct NimbyRawOperatingEntry {
    std::string lineId;
    int64_t timeSeconds = 0;
    uint8_t daysMask = 0x7F;
    int offsetGroupIndex = 0;
    std::optional<int> repeatCount;
    bool repeatIsMax = false;
    int timingEvent = 2;     ///< 0=arrive-exact, 2=depart-exact, 4=arrive-by
    int enterSelector = 1;
    int exitSelector = 1;
    int timingSelector = 1;
    std::vector<NimbyRawOperatingEntry> stackedEntries;
    bool continueIntoNext = false;
    int64_t orderId = 0;
};

/// 偏移分布组配置（mode: 0=fixed, 2=manual-duration, 4=line-duration）。
struct NimbyRawOffsetDistribution {
    int mode = 0;
    int64_t fixedIntervalSeconds = 0;
    int64_t manualDurationSeconds = 0;
    std::string durationLineId;
};

/// 单个时刻表容器（0x6 Schedule）对应的排班指令组与偏移组规则。
struct NimbyRawOperatingGroup {
    std::string scheduleId;
    std::string scheduleName;
    std::string groupName;
    std::vector<NimbyRawOperatingEntry> entries;
    std::vector<NimbyRawOffsetDistribution> distributions;
    std::string primaryDurationLineId;
};

/// 时刻表容器到已分配编组车辆数的绑定关系。
struct NimbyRawScheduleAssignment {
    std::string scheduleId;
    int trainCount = 0;
    std::vector<std::string> lineIds;
};

/// `.nimbyrails5` 中解析出的全套运行线时刻表与排班原始数据束。
struct NimbyRawTimetableBundle {
    std::vector<NimbyRawLineTimetable> lineTimetables;
    std::vector<NimbyRawOperatingGroup> operatingGroups;
    std::vector<NimbyRawScheduleAssignment> assignments;
    std::unordered_map<std::string, std::string> scheduleColorHexById;
};

/// 时刻表导入选项（零命名假设：完全基于路网拓扑与二进制排班结构）。
struct NimbyTimetableImportOptions {
    bool importTimetables = true;
    bool expandScheduledDispatches = true;  ///< 自动展开基底模板 + 全天派生班次
    bool splitRoundTripsAtTurnback = true;  ///< 纯拓扑识别折返站，自动拆分往返为去程/回程
    int operatingDayBit = 0;                ///< 0..6 对应周一..周日；-1 表示合并全部运行日（去重）
    bool allowIgnoreDirectionFallback = true;
    int maxDispatchesPerLeg = 200;
    bool createTemplateTrains = true;  ///< false 时每程直接生成独立车次，不保留模板或同步关系。
};

/// 按纯路网停站拓扑划分的运行线形态。
enum class NimbyLineTopologyKind {
    OneWay,          ///< 单程直通
    RoundTripSplit,  ///< 含原路折返且已按拓扑拆分为去程/回程等单程段
    Circular,        ///< 纯闭环（首末同站且中途无原路折返）
    Incomplete       ///< 路网缺站、路径不通或不足两站
};

/// 单趟车次展开后的单次发车班次及其排班指令溯源信息。
struct NimbyPlannedDispatch {
    int64_t offsetSec = 0;
    std::string operatingGroupId;
    int operatingEntryIndex = -1;
    int operatingStackedIndex = -1;
    int64_t operatingOrderId = 0;
    int dispatchIndex = -1;
};

/// 拆段并在有效路网上寻路重建后的单个可运行单程车次原型。
struct NimbyPlannedRouteLeg {
    int legIndex = 0;
    int64_t legStartOffsetFromLineSec = 0;  ///< 该趟相对原始 NIMBY 运行线发车的偏移秒数
    std::string originStationName;
    std::string destStationName;
    int matchedStopCount = 0;
    core::TrainRoute route;
    core::Schedule baseSchedule;              ///< 首站出发时刻归零为 00:00:00 的相对基准时刻表
    std::vector<NimbyPlannedDispatch> plannedDispatches;  ///< 已排序去重的全天各班次发车及排班溯源记录 [0, 172800)
    std::vector<int> anchorRawStopIndices;    ///< 各锚点停站对应 rawLine.stops 原始下标（闭合合成末站为 -1）
    std::vector<int64_t> anchorDwellsSec;     ///< 各锚点停站基线停站时长（秒）
    std::vector<int64_t> anchorRunFromPrevSec;  ///< 各锚点自上一锚点出发至本站到达的基线行驶时长（秒）
    bool usedDirectionFallback = false;

    std::size_t dispatchCount() const { return plannedDispatches.size(); }
    bool hasDispatches() const { return !plannedDispatches.empty(); }
    int64_t dispatchOffsetAt(std::size_t idx) const { return plannedDispatches[idx].offsetSec; }
};

/// 单条 NIMBY 运行线在 TopoDia 中的种别与车次导入预览项。
struct NimbyPlannedTimetableLine {
    std::size_t rawIndex = 0;
    std::string scheduleId;
    std::string lineId;
    std::string name;
    std::string code;
    std::string targetTrainTypeName;
    std::string targetTrainTypeColor;  ///< #RRGGBB
    NimbyLineTopologyKind topologyKind = NimbyLineTopologyKind::OneWay;
    int rawStopCount = 0;
    int matchedStopCount = 0;
    int64_t cycleSeconds = 0;
    bool hasSimulatedTimings = false;
    bool hasScheduledDispatches = false;
    bool selectedForImport = false;
    bool routeValid = false;
    std::string statusText;
    std::vector<NimbyPlannedRouteLeg> legs;
};

inline bool expandsDispatches(const NimbyTimetableImportOptions& options,
                              const NimbyPlannedTimetableLine& line,
                              const NimbyPlannedRouteLeg& leg) {
    return options.expandScheduledDispatches && line.hasSimulatedTimings && leg.hasDispatches();
}

/// 每程需分号的正式车次数。独立模式未展开班次时保留一趟原始行程。
inline std::size_t plannedRunCount(const NimbyTimetableImportOptions& options,
                                   const NimbyPlannedTimetableLine& line,
                                   const NimbyPlannedRouteLeg& leg) {
    if (expandsDispatches(options, line, leg)) return leg.dispatchCount();
    return options.createTemplateTrains ? 0 : 1;
}

/// 完整时刻表导入预演计划。
struct NimbyTimetableImportPlan {
    std::vector<NimbyPlannedTimetableLine> items;
    std::size_t totalParsedLines = 0;
    std::size_t routableLineCount = 0;
    std::size_t selectedLineCount = 0;
    std::size_t plannedNewTrainTypeCount = 0;
    std::size_t plannedTemplateTrainCount = 0;
    std::size_t plannedDispatchedTrainCount = 0;
};

enum class NimbyLegNumberingMode { UseExistingRange, CreateNewRange, AutoSequential, KeepOriginal };

struct NimbyLegNumberingRule {
    NimbyLegNumberingMode mode = NimbyLegNumberingMode::KeepOriginal;
    core::NumberRangeID rangeId;
    app::TrainNumberParity parity = app::TrainNumberParity::Any;
    std::string directionGroupLabel;
    std::string autoPrefix;
    int autoStartNumber = 1;
    int autoStep = 1;
    int autoZeroPadWidth = 0;
    bool excludeFromImport = false;
};

struct NimbyNumberingConfigSet {
    std::unordered_map<std::string, NimbyLegNumberingRule> ruleByLegKey;
    std::vector<core::TrainNumberRange> pendingNewRanges;
};

struct NimbyLegNumberingPreview {
    bool excluded = false;
    std::string directionLabel;
    std::size_t dispatchCount = 0, shortageCount = 0, unmatchedDispatchCount = 0;
    std::size_t remainingCapacity = 0;
    std::optional<core::TrainNumberRange> range;
    std::optional<core::TrainTypeID> effectiveTypeId;
    std::vector<std::string> assignedNumbersByDispatchIdx, orderedPreviewNumbers;
    std::string issue;
};

struct NimbyNumberingAssignmentPlan {
    std::unordered_map<std::string, NimbyLegNumberingPreview> legs;
    std::vector<core::TrainNumberRange> pendingNewRanges;
    std::size_t totalDispatchCount = 0, totalShortageCount = 0;
    std::size_t totalDuplicateCount = 0, totalUnmatchedCount = 0;
    std::vector<std::string> issues;
};

struct NimbyNumberingValidation {
    bool ok = true;
    std::vector<std::string> occupiedNumbers, affectedLegKeys, reasons;
};

inline std::string numberingKey(const NimbyPlannedTimetableLine& line,
                                const NimbyPlannedRouteLeg& leg) {
    return line.scheduleId + "#" + std::to_string(leg.legIndex);
}

NimbyNumberingAssignmentPlan buildTimetableNumberingPlan(
    const core::ProjectDocument&, const NimbyTimetableImportPlan&,
    const NimbyTimetableImportOptions&, const NimbyNumberingConfigSet&);
NimbyNumberingValidation validateNumberingPlanBeforeCommit(
    const core::ProjectDocument&, const NimbyNumberingAssignmentPlan&);

/// 纯 C++17 NIMBY Rails 二进制时刻表直读与路网重映射导入器（零 Qt 依赖）。
class NimbySaveTimetableImporter {
public:
    /// 从已解压存档字节流解析全部运行线时刻表、排班指令组与配车分配。
    static void parseTimetablePayload(const uint8_t* raw,
                                      std::size_t size,
                                      NimbyRawTimetableBundle& outBundle);

    /// 基于当前有效路网（含即将导入的车站、区间与信号场进路）规划列车种别、拓扑拆趟与全天班次。
    static NimbyTimetableImportPlan buildTimetablePlan(
        const core::ProjectDocument& doc,
        const core::RailwayNetwork& effectiveNetwork,
        const NimbyRawTimetableBundle& bundle,
        const NimbyTimetableImportOptions& options = {},
        const std::unordered_map<std::string, std::string>& trainTypeOverrides = {},
        const std::unordered_map<std::string, bool>& selectionOverrides = {},
        const NimbyTrackCorridorIndex* corridorIndex = nullptr);

    /// 将勾选的列车种别、基底模板及全天派生车次追加进单步可撤销 MacroCommand。
    static void appendImportCommands(const core::ProjectDocument& doc,
                                     const NimbyTimetableImportPlan& plan,
                                     const NimbyTimetableImportOptions& options,
                                     app::MacroCommand& macro,
                                     int* outTrainTypesCreated = nullptr,
                                     int* outTemplatesCreated = nullptr,
                                     int* outDispatchedCreated = nullptr,
                                     const NimbyNumberingAssignmentPlan* numberingPlan = nullptr);
};

}  // namespace railweave::import
