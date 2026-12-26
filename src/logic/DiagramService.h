#pragma once

#include "core/Data.h"
#include "logic/ConflictChecker.h"
#include "logic/PathFinder.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace railweave::logic {

enum class TrainRelationKind { Conflict, NormalMeeting, Overtake };

struct TrainRelationEvent {
    core::TrainID relatedTrainId;
    TrainRelationKind kind = TrainRelationKind::NormalMeeting;
    std::string locationName;
    int64_t timeSeconds = 0;
    std::string reason;
    core::StationID stationId;
    core::SectionID sectionId;
};

struct TrainRelationSummary {
    core::TrainID relatedTrainId;
    TrainRelationKind primaryKind = TrainRelationKind::NormalMeeting;
    std::vector<TrainRelationEvent> events;
};

/// 运行图展示轴构建模式。
enum class DiagramAxisMode {
    ByLine,
    ByTrain,
    CustomOriginDest
};

/// 运行图纵轴（站序路径轴）定义。
struct DiagramAxis {
    DiagramAxisMode mode = DiagramAxisMode::ByLine;
    std::string title;
    std::vector<core::RouteOccurrence> occurrences;
    std::vector<core::SectionID> sectionIds;                     ///< 长度为 N - 1（N >= 2）
    std::vector<core::TraversalDirection> directions;            ///< 轴正方向（0 -> N-1）每跳遍历方向
    std::vector<bool> hopIsBidirectionalSingleTrack;             ///< 对应区间是否为 Bidirectional 双向单线
    std::vector<std::vector<core::SectionID>> oppositeSectionIds;///< 非双向单线时，站对间的反向可用区间 ID
    bool inverted = false;
};

/// 运行图投影渲染开关。
struct DiagramRenderOptions {
    bool includeOppositeTrack = true;       ///< 同时绘制复线对向车道（双向单线无论此开关如何均会绘制）
    bool includeOtherParallelNets = false;  ///< 是否包含同站对下其余 SectionNet 的平行区间
    bool proportionalY = true;              ///< 按基准运行时间比例分配站间距（否则等距）
    bool showSignalBoxes = true;            ///< 是否在运行图纵轴与时刻表展示独立信号场行
    int64_t fallbackHopRunSeconds = 180;    ///< 无 baseRunTime 时的默认站间距权重（秒）
    core::ServiceTime timeStart{0};
    core::ServiceTime timeEnd{86400};
    std::unordered_set<core::TrainTypeID> hiddenTrainTypes;
    bool checkHeadway = true;
    int64_t safetyHeadwaySeconds = 0;
    bool checkPlatformOverlap = false;
    bool showDepots = true;                 ///< 是否在运行图纵轴与时刻表展示列车所行
};

/// 运行图纵轴单站展示元数据。
struct DiagramStationRow {
    std::size_t index = 0;
    core::OccurrenceID occurrenceId;
    core::StationID stationId;
    std::string stationName;
    std::string shortName;
    int level = 0;
    bool isSignalBox = false;
    double yNormalized = 0.0;
    int64_t cumulativeRunSeconds = 0;
    bool nextHopBidirectionalSingle = false;
    bool nextHopHasOppositeTrack = false;
    core::SectionID nextHopSectionId{};
    core::SectionNetID nextHopSectionNetId{};
    std::string nextHopSectionNetName{};
    bool nextHopHasParallelNets = false;
    bool isDepot = false;
};

/// 运行线上单个时空坐标点。
struct DiagramPoint {
    int64_t timeSeconds = 0;
    std::size_t stationIndex = 0;
    double yNormalized = 0.0;
    core::StopType stopType = core::StopType::None;
    core::OccurrenceID occurrenceId;
    bool isArrival = false;
    core::SectionID incomingSectionId{};  ///< 到达该点的实际物理区间，起点和停站线为空
};

/// 单趟列车在运行图上连续匹配的运行线段。
struct DiagramTrainSegment {
    std::vector<DiagramPoint> points;
    bool isOppositeDirection = false;
    bool startsOutsideAxis = false;
    bool endsOutsideAxis = false;
    std::string originLabel;
    std::string destinationLabel;
};

/// 单趟列车在运行图中的全部可绘制运行线。
struct DiagramTrainRun {
    core::TrainID trainId;
    std::string trainNumber;
    std::string trainName;
    core::TrainTypeID trainTypeId;
    std::string trainTypeDiaName;
    std::string colorHex;
    core::LineStyleEnum lineStyle = core::LineStyleEnum::Solid;
    std::string directionLabel;
    bool mostlyOpposite = false;
    std::vector<DiagramTrainSegment> segments;
};

/// 同区间时空占用/追踪间隔冲突提示。
struct DiagramConflict {
    core::SectionID sectionId;
    std::size_t hopIndex = 0;
    core::TrainID trainA;
    core::TrainID trainB;
    int64_t startSeconds = 0;
    int64_t endSeconds = 0;
    std::string reason;
    bool isStationConflict = false;
    GlobalConflictType type = GlobalConflictType::SingleTrackHeadOn;
    int64_t trainAEnterSeconds = 0;
    int64_t trainALeaveSeconds = 0;
    int64_t trainBEnterSeconds = 0;
    int64_t trainBLeaveSeconds = 0;
    bool trainAReverse = false;
    bool trainBReverse = false;
};

/// 与当前运行图纵轴严格对齐的时刻表矩阵单元格。
struct AxisTimetableCell {
    std::optional<core::ServiceTime> arrival;
    std::optional<core::ServiceTime> departure;
    core::StopType stopType = core::StopType::None;
    std::string platform;
    core::OccurrenceID occurrenceId;
    std::optional<core::StationTrackID> trackId;
};

/// 列车连续在轴区段及进/出轴外线起终点摘要（支持环线/折返多次进出纵轴）。
struct AxisTimetableSpan {
    std::size_t enterAxisRow = 0;
    std::size_t exitAxisRow = 0;
    bool startsOutsideAxis = false;
    bool endsOutsideAxis = false;
    bool isOppositeDirection = false;
    std::string originStationName;
    std::string destinationStationName;
};

/// 与当前运行图纵轴严格对齐的单列列车时刻列表。
struct AxisTimetableColumn {
    core::TrainID trainId;
    std::string trainNumber;
    std::string trainTypeDiaName;
    std::string colorHex;
    bool isOppositeDirection = false;
    int64_t sortTimeSeconds = 0;
    std::vector<AxisTimetableCell> cells;  ///< 与 DiagramDisplayData.stationRows 长度严格一致
    core::StationID originStationId;
    std::string originStationName;
    core::StationID destinationStationId;
    std::string destinationStationName;
    bool isPartialOnAxis = false;
    std::vector<AxisTimetableSpan> spans;
};

/// 运行图与纵轴时刻表的统一投影输出（纯 C++17，无 Qt 依赖）。
struct DiagramDisplayData {
    DiagramAxis axis;
    std::vector<DiagramStationRow> stationRows;
    std::vector<DiagramTrainRun> trainRuns;
    std::vector<DiagramConflict> conflicts;
    std::vector<AxisTimetableColumn> timetableColumns;
    int64_t minDataTimeSeconds = 0;
    int64_t maxDataTimeSeconds = 86400;
    bool hasAnyTimedData = false;
};

/// 单站自定义排图规则（对应 TrainRoute 的某一次过站）。
struct StationStopRule {
    core::OccurrenceID occurrenceId;
    core::StationID stationId;
    core::StopType stopType = core::StopType::Stop;
    std::optional<int64_t> customDwellSeconds;      ///< 为空时使用 TrainSchedulePlan::defaultDwellSeconds
    std::optional<int64_t> overrideRunTimeSeconds;  ///< 行 i(>=1) 覆盖第 i-1 跳（上一站->本站）运行时分（秒）
    std::string platform;
    bool lockExistingTimes = false;                 ///< true 时保留该站已有时刻，不被重算覆盖
    std::optional<core::StationTrackID> trackId = std::nullopt;
};

/// 列车自定义排图参数计划。
struct TrainSchedulePlan {
    bool anchorByArrival = false;             ///< false=以始发时刻正向推算；true=以终到时刻反向倒推
    core::ServiceTime anchorTime{8 * 3600};   ///< 基准时刻
    int64_t defaultDwellSeconds = 60;         ///< 默认停站时长（秒）
    int64_t fallbackSectionRunSeconds = 180;  ///< 区间无 baseRunTime 时的默认运行时分（秒）
    double runTimeFactorOverride = 0.0;       ///< >0 时覆盖 TrainType::runTimeFactor
    int64_t stopAccelDecelPenaltySeconds = 30;///< 单站停靠附加起停时分总计（前后各计一半）
    int64_t roundingSeconds = 30;             ///< 时刻取整粒度（1 / 15 / 30 / 60 秒）
    std::vector<StationStopRule> stationRules;
};

/// 运行图纵轴构建、轨道投影与自定义单站排图服务（纯 C++17，无 Qt 依赖）。
class DiagramService {
public:
    static std::vector<SchedulePreviewOverride> expandPreviewWithSyncedChildren(
        const core::ProjectDocument& doc, const core::TrainID& baseTrainId,
        const core::Schedule& baseSchedule);
    static std::vector<DiagramTrainRun> buildPreviewTrainRuns(
        const core::ProjectDocument& doc, const DiagramAxis& axis,
        const std::vector<SchedulePreviewOverride>& overrides,
        const DiagramRenderOptions& opts = {});

    static std::vector<TrainRelationSummary> analyzeRelatedTrains(
        const core::ProjectDocument& doc, const DiagramDisplayData& displayData,
        const core::TrainID& targetTrainId);

    /// 按逻辑线路构建运行图纵轴。
    static core::OperationResult<DiagramAxis> buildAxisFromLine(
        const core::RailwayNetwork& net,
        const core::LineID& lineId);

    /// 按单趟列车实际径路构建运行图纵轴。
    static core::OperationResult<DiagramAxis> buildAxisFromTrain(
        const core::RailwayNetwork& net,
        const core::Train& train);

    /// 按自定义起终点（及可选途经点/约束）调用 PathFinder 寻路生成候选纵轴列表。
    static core::OperationResult<std::vector<DiagramAxis>> buildAxesFromCustomEndpoints(
        const core::RailwayNetwork& net,
        const PathFinder::RouteRequest& req);

    /// 倒置运行图纵轴（反转起终点、站点序列、行进方向并优先切换复线对向主区间）。
    static DiagramAxis invertAxis(const core::RailwayNetwork& net, const DiagramAxis& axis);

    /// 按当前轴序切换一跳的线网。目标不可用或区间未变化时返回 false。
    static bool switchAxisHopSectionNet(const core::RailwayNetwork& net,
                                        DiagramAxis& axis,
                                        std::size_t hopIndex,
                                        const core::SectionNetID& targetNetId);

    /// 仅切换存在目标平行区间的跳，返回实际变更数。
    static std::size_t switchAxisAllParallelHopsToNet(const core::RailwayNetwork& net,
                                                     DiagramAxis& axis,
                                                     const core::SectionNetID& targetNetId);

    /// 将工程中的所有列车、区间特性、冲突及对齐时刻表投影为运行图展示数据。
    static DiagramDisplayData buildDisplayData(const core::ProjectDocument& doc,
                                               const DiagramAxis& axis,
                                               const DiagramRenderOptions& opts = {});

    /// 根据列车当前路径与已有时刻构建可编辑的排图计划草稿。
    static TrainSchedulePlan buildDefaultSchedulePlan(const core::ProjectDocument& doc,
                                                      const core::Train& train);

    /// 为排图计划批量应用停站预设（0=全停, 1=按种别停站阈值, 2=按指定站级>=minStationLevel, 3=仅首末停站其余通过）。
    static void applyStopPresetToPlan(const core::ProjectDocument& doc,
                                      TrainSchedulePlan& plan,
                                      int presetMode,
                                      int minStationLevel = 0);

    /// 根据单站停站设定、定制停站时长与运行参数计算生成完整的列车时刻表。
    static core::OperationResult<core::Schedule> generateScheduleFromPlan(
        const core::ProjectDocument& doc,
        const core::Train& train,
        const TrainSchedulePlan& plan);
};

}  // namespace railweave::logic
