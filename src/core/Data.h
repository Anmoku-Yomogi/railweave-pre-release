#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace railweave::core {

// ============================================================================
// 二、通用基础约定：ID、时间类型与统一返回结果
// ============================================================================

using StationID = std::string;
using StationLayerID = std::string;
using StationTrackID = std::string;
using StationPlatformID = std::string;
using SectionID = std::string;
using SectionNetID = std::string;
using LineID = std::string;
using TrainTypeID = std::string;
using TrainID = std::string;
using OccurrenceID = std::string;
using ScheduleID = std::string;
using LayoutID = std::string;
using DiagramID = std::string;
using NumberRangeID = std::string;

/// 持续时间（非负秒数）：用于区间基准运行时间、最小追踪间隔、停站时长等。
struct Duration {
    int64_t seconds = 0;

    constexpr Duration() = default;
    constexpr explicit Duration(int64_t sec) : seconds(sec) {}

    constexpr bool isValid() const { return seconds >= 0; }

    constexpr bool operator==(const Duration& other) const { return seconds == other.seconds; }
    constexpr bool operator!=(const Duration& other) const { return seconds != other.seconds; }
    constexpr bool operator<(const Duration& other) const { return seconds < other.seconds; }
    constexpr bool operator<=(const Duration& other) const { return seconds <= other.seconds; }
    constexpr bool operator>(const Duration& other) const { return seconds > other.seconds; }
    constexpr bool operator>=(const Duration& other) const { return seconds >= other.seconds; }

    constexpr Duration operator+(const Duration& other) const {
        return Duration{seconds + other.seconds};
    }
    constexpr Duration operator-(const Duration& other) const {
        return Duration{seconds - other.seconds};
    }
};

/// 运营日绝对时刻（以运营日 00:00:00 为基准的秒数，允许 >= 86400 表示跨午夜）。
struct ServiceTime {
    int64_t seconds = 0;

    constexpr ServiceTime() = default;
    constexpr explicit ServiceTime(int64_t sec) : seconds(sec) {}

    constexpr bool isValid() const { return seconds >= 0; }

    constexpr bool operator==(const ServiceTime& other) const { return seconds == other.seconds; }
    constexpr bool operator!=(const ServiceTime& other) const { return seconds != other.seconds; }
    constexpr bool operator<(const ServiceTime& other) const { return seconds < other.seconds; }
    constexpr bool operator<=(const ServiceTime& other) const { return seconds <= other.seconds; }
    constexpr bool operator>(const ServiceTime& other) const { return seconds > other.seconds; }
    constexpr bool operator>=(const ServiceTime& other) const { return seconds >= other.seconds; }

    constexpr ServiceTime operator+(const Duration& delta) const {
        return ServiceTime{seconds + delta.seconds};
    }
    constexpr ServiceTime operator-(const Duration& delta) const {
        return ServiceTime{seconds - delta.seconds};
    }
    constexpr Duration operator-(const ServiceTime& other) const {
        return Duration{seconds - other.seconds};
    }

    /// 格式化为 HH:mm 或 HH:mm:ss（支持 >= 24:00 的跨午夜时间）。
    std::string format(bool includeSeconds = false) const;
};

/// 统一操作结果（替代异常或静默失败）。
template <typename T>
struct OperationResult {
    bool success = false;
    T value{};
    std::string errorCode;
    std::string errorMessage;

    static OperationResult<T> ok(T val) {
        return OperationResult<T>{true, std::move(val), {}, {}};
    }

    static OperationResult<T> fail(std::string code, std::string message) {
        return OperationResult<T>{false, T{}, std::move(code), std::move(message)};
    }
};

template <>
struct OperationResult<void> {
    bool success = false;
    std::string errorCode;
    std::string errorMessage;

    static OperationResult<void> ok() {
        return OperationResult<void>{true, {}, {}};
    }

    static OperationResult<void> fail(std::string code, std::string message) {
        return OperationResult<void>{false, std::move(code), std::move(message)};
    }
};

// ============================================================================
// 核心枚举定义
// ============================================================================

enum class SectionDirection {
    Bidirectional,  // 双向通行
    ForwardOnly,    // 仅 startStationId -> endStationId
    BackwardOnly    // 仅 endStationId -> startStationId
};

enum class TraversalDirection {
    StartToEnd,
    EndToStart
};

enum class LineStyleEnum {
    Solid,
    Dashed,
    Dotted,
    DashDot
};

enum class StopType {
    Stop,   // 停车
    Pass,   // 通过（统一使用 departureTime 记录通过时刻）
    None    // 无对应时刻
};

enum class NewEntityPolicy {
    AutoAdd,    // 新创建的实体自动加入此布局
    ManualAdd   // 新实体默认不自动加入此布局
};

enum class StationKind {
    Station = 0,    // 普通车站（可停站、可作起终点、支持站内信号场进路控制）
    SignalBox = 1,  // 独立信号场/线路所（不可停站、不可作起终点、仅 Pass/None）
    Depot = 2       // 列车所/车辆段（可作起终点与作业停车、默认禁无关列车自动穿行）
};

/// 节点进路判定用途（统一寻路、路径校验与转类预检语义）。
enum class NodeTransitionPurpose {
    AutoTransit = 0,       // 自动寻路/普通直通经过
    ExplicitPass = 1,      // 显式指定经由（Mandatory）
    ExplicitTurnback = 2   // 显式指定折返（Turnback）
};

/// 节点有向区间对进路限制（入区间 -> 出区间）。
struct SectionTransition {
    SectionID fromSectionId;
    SectionID toSectionId;

    bool operator==(const SectionTransition& o) const {
        return fromSectionId == o.fromSectionId && toSectionId == o.toSectionId;
    }
    bool operator!=(const SectionTransition& o) const { return !(*this == o); }
};

// ============================================================================
// 三、路网拓扑域
// ============================================================================

enum class StationTrackDirection { Bidirectional = 0, LeftToRight = 1, RightToLeft = 2 };
enum class StationTrackEndKind { Through = 0, DeadEndLeft = 1, DeadEndRight = 2 };
enum class StationThroatSide { Left = 0, Right = 1 };
enum class StationPlatformKind { Side = 0, Island = 1, Bay = 2 };

struct StationTrackCapabilities {
    bool canStopPassenger = true;
    bool canPassThrough = false;
    bool canTurnback = false;
    bool canStoreTrain = false;

    bool operator==(const StationTrackCapabilities& other) const {
        return canStopPassenger == other.canStopPassenger &&
               canPassThrough == other.canPassThrough &&
               canTurnback == other.canTurnback &&
               canStoreTrain == other.canStoreTrain;
    }
    bool operator!=(const StationTrackCapabilities& other) const { return !(*this == other); }
};

struct StationTrackLayer {
    StationLayerID id;
    std::string name;
    int order = 0;
    std::string notes;

    bool operator==(const StationTrackLayer& other) const {
        return id == other.id &&
               name == other.name &&
               order == other.order &&
               notes == other.notes;
    }
    bool operator!=(const StationTrackLayer& other) const { return !(*this == other); }
};

struct StationTrack {
    StationTrackID id;
    StationLayerID layerId;
    std::string code;
    std::string name;
    int order = 0;
    StationTrackCapabilities capabilities;
    StationTrackDirection direction = StationTrackDirection::Bidirectional;
    StationTrackEndKind endKind = StationTrackEndKind::Through;

    bool supportsSide(StationThroatSide side) const;
    std::string displayLabel() const;
    bool operator==(const StationTrack& other) const {
        return id == other.id &&
               layerId == other.layerId &&
               code == other.code &&
               name == other.name &&
               order == other.order &&
               capabilities == other.capabilities &&
               direction == other.direction &&
               endKind == other.endKind;
    }
    bool operator!=(const StationTrack& other) const { return !(*this == other); }
};

struct StationThroatAttachment {
    SectionID sectionId;
    StationLayerID layerId;
    StationThroatSide side = StationThroatSide::Left;
    int order = 0;

    bool operator==(const StationThroatAttachment& other) const {
        return sectionId == other.sectionId &&
               layerId == other.layerId &&
               side == other.side &&
               order == other.order;
    }
    bool operator!=(const StationThroatAttachment& other) const { return !(*this == other); }
};

struct StationThroatLink {
    SectionID sectionId;
    StationTrackID trackId;
    StationThroatSide side = StationThroatSide::Left;

    bool operator==(const StationThroatLink& other) const {
        return sectionId == other.sectionId &&
               trackId == other.trackId &&
               side == other.side;
    }
    bool operator!=(const StationThroatLink& other) const { return !(*this == other); }
};

struct StationYardLayout {
    std::vector<StationTrackLayer> layers;
    std::vector<StationTrack> tracks;
    std::vector<StationThroatAttachment> attachments;
    std::vector<StationThroatLink> links;

    bool isConfigured() const { return !tracks.empty(); }
    const StationTrackLayer* findLayer(const StationLayerID& id) const;
    const StationTrack* findTrack(const StationTrackID& id) const;
    std::optional<StationTrackID> suggestUniqueTrackMatch(const std::string& legacyPlatformText) const;
    bool operator==(const StationYardLayout& other) const {
        return layers == other.layers &&
               tracks == other.tracks &&
               attachments == other.attachments &&
               links == other.links;
    }
    bool operator!=(const StationYardLayout& other) const { return !(*this == other); }
};

struct StationPlatformAppearance {
    StationPlatformID id;
    std::string name;
    StationLayerID layerId;
    StationPlatformKind kind = StationPlatformKind::Island;
    std::vector<StationTrackID> trackIds;
    int order = 0;

    bool operator==(const StationPlatformAppearance& other) const {
        return id == other.id &&
               name == other.name &&
               layerId == other.layerId &&
               kind == other.kind &&
               trackIds == other.trackIds &&
               order == other.order;
    }
    bool operator!=(const StationPlatformAppearance& other) const { return !(*this == other); }
};

/// 根据节点类型返回新建股道的默认能力组合。
StationTrackCapabilities defaultTrackCapabilitiesForKind(StationKind kind);

/// 判断股道能力是否与指定停站语义兼容（区分普通站、列车所与独立信号场）。
bool isTrackCapabilityCompatibleForStop(StationKind kind,
                                        const StationTrackCapabilities& caps,
                                        StopType stopType);

/// 车站实体（仅描述自身属性，不保存坐标与全局线路顺序；同时作为独立信号场、列车所与站内信号场容器）。
struct Station {
    StationID id;
    std::string name;
    std::string shortName;
    int level = 0;  // 车站等级 0–10，0 为最低等级
    std::string notes;
    StationKind kind = StationKind::Station;
    std::vector<SectionTransition> forbiddenTransitions = {};
    StationYardLayout yard = {};
    std::vector<StationPlatformAppearance> platformAppearances = {}; // 仅用于展示
    std::optional<std::string> depotDataJson = std::nullopt;         // 可选列车所扩展 JSON 对象文本（空时不写出）

    bool isPassengerStation() const { return kind == StationKind::Station; }
    bool isSignalBox() const { return kind == StationKind::SignalBox; }
    bool isDepot() const { return kind == StationKind::Depot; }
    bool hasStationYard() const { return !isSignalBox() && yard.isConfigured(); }
    bool hasInterlockingRules() const { return isDepot() || !forbiddenTransitions.empty() || hasStationYard(); }
};

/// 项目级车站等级名称配置（索引 0–10 对应各等级规模名称）。
struct StationLevelConfig {
    static constexpr int kMinLevel = 0;
    static constexpr int kMaxLevel = 10;

    std::array<std::string, 11> levelNames = {
        "极小", "微", "较小", "小", "中下", "中等",
        "中上", "较大", "大", "特大", "枢纽"
    };

    const std::string& getName(int level) const;
    bool setName(int level, std::string name);
};

/// 物理区间（连接两站的一条独立物理通道/股道）。
struct Section {
    SectionID id;
    std::string name;
    StationID startStationId;
    StationID endStationId;
    std::optional<Duration> baseRunTime;  // 基准运行时间（仅用于估算，不参与 PathFinder 寻路）
    SectionDirection direction = SectionDirection::Bidirectional;
    SectionNetID sectionNetId;            // 区间归属的唯一权威字段
    std::optional<Duration> minHeadway;   // 最小追踪间隔（预留）
};

/// 区间逻辑管理集合（不持久化重复的 sectionIds）。
struct SectionNet {
    SectionNetID id;
    std::string name;
    bool isDoubleLine = true;  // true=复线网，false=单线网
    bool isDefault = false;    // 是否为系统默认创建的 DefaultNet
};

/// 有序逻辑线路。
struct Line {
    LineID id;
    std::string name;
    std::vector<StationID> stationIds;        // 长度为 N
    std::vector<SectionID> sectionIds;        // 长度必须为 N - 1（当 N >= 2）
    std::optional<LineID> parentLineId;       // 可选父线路 ID（用于支线归组）
    /// 可选对向复线区间列表：空表示仅单向/单轨；非空时长度必须等于 sectionIds.size()，
    /// 其中非空元素对应 stationIds[i+1] -> stationIds[i] 方向的对向区间（双向单线对应 nullopt）。
    std::vector<std::optional<SectionID>> reverseSectionIds;

    bool hasReverseTracks() const { return !reverseSectionIds.empty(); }

    bool containsSection(const SectionID& secId) const {
        for (const auto& s : sectionIds) {
            if (s == secId) return true;
        }
        for (const auto& rs : reverseSectionIds) {
            if (rs && *rs == secId) return true;
        }
        return false;
    }
};

/// 顶层铁路网络容器：唯一拓扑权威，维护派生运行时索引并提供统一查询接口。
class RailwayNetwork {
public:
    static constexpr const char* kDefaultNetId = "default";
    static constexpr const char* kDefaultNetName = "DefaultNet";

    RailwayNetwork();

    // --- 只读数据访问 ---
    const std::unordered_map<StationID, Station>& stations() const { return stations_; }
    const std::unordered_map<SectionID, Section>& sections() const { return sections_; }
    const std::unordered_map<SectionNetID, SectionNet>& sectionNets() const { return sectionNets_; }
    const std::unordered_map<LineID, Line>& lines() const { return lines_; }
    const StationLevelConfig& stationLevelConfig() const { return stationLevelConfig_; }
    StationLevelConfig& mutableStationLevelConfig() { return stationLevelConfig_; }

    // --- 统一拓扑查询接口 ---
    const Station* getStation(const StationID& id) const;
    const Section* getSection(const SectionID& id) const;
    const SectionNet* getSectionNet(const SectionNetID& id) const;
    const Line* getLine(const LineID& id) const;

    std::vector<const Section*> getConnectedSections(const StationID& stationId) const;
    std::vector<const Station*> getAdjacentStations(const StationID& stationId) const;
    std::vector<const Section*> getSectionsBetween(const StationID& a, const StationID& b) const;
    std::vector<const Section*> getSectionsInNet(const SectionNetID& sectionNetId) const;

    // --- 实体增删改接口（同步维护派生索引与基础约束） ---
    OperationResult<void> addStation(Station station);
    OperationResult<void> updateStation(const Station& station);
    OperationResult<void> removeStation(const StationID& id);

    OperationResult<void> addSection(Section section);
    OperationResult<void> updateSection(const Section& section);
    OperationResult<void> removeSection(const SectionID& id);

    OperationResult<void> addSectionNet(SectionNet net);
    OperationResult<void> updateSectionNet(const SectionNet& net);
    OperationResult<void> removeSectionNet(const SectionNetID& id);

    OperationResult<void> addLine(Line line);
    OperationResult<void> updateLine(const Line& line);
    OperationResult<void> removeLine(const LineID& id);

    /// 校验在指定 SectionNet 中放置/更新某 Section 是否符合单复线站间方向规则。
    OperationResult<void> validateSectionPlacementInNet(
        const Section& candidate,
        const SectionID* excludeSectionId = nullptr) const;

    /// 判断区间是否可合法驶入指定节点（节点为其物理方向终点之一）。
    bool canSectionEnterStation(const Section& sec, const StationID& stationId) const;

    /// 判断区间是否可合法驶离指定节点（节点为其物理方向起点之一）。
    bool canSectionLeaveStation(const Section& sec, const StationID& stationId) const;

    bool allowSignalBoxTurnback() const { return allowSignalBoxTurnback_; }
    void setAllowSignalBoxTurnback(bool allow) { allowSignalBoxTurnback_ = allow; }

    /// 显式选股道允许同侧跨邻站折返，直通寻路关闭该选项。
    std::vector<StationTrackID> getReachableTracks(
        const StationID& nodeId, const std::optional<SectionID>& inSecId,
        const std::optional<SectionID>& outSecId, bool requirePassengerStop = false,
        bool requirePassThrough = false, bool ignoreDirection = false,
        bool allowCrossNeighborTurnback = true) const;

    /// 按统一进路用途判定节点进出区间是否合法（支持普通站、信号场、列车所）。
    bool isNodeTransitionAllowed(const StationID& nodeId,
                                 const SectionID& inSecId,
                                 const SectionID& outSecId,
                                 NodeTransitionPurpose purpose,
                                 bool ignoreDirection = false) const;

    /// 配置站场的普通站按股道判定，其余节点沿用进路黑名单（向后兼容重载）。
    bool isNodeTransitionAllowed(const StationID& nodeId,
                                 const SectionID& inSecId,
                                 const SectionID& outSecId,
                                 bool allowSameSectionTurnback = false,
                                 bool ignoreDirection = false) const;

    /// 从权威映射表全量重建运行时派生索引（如反序列化加载后调用）。
    void rebuildIndices();

    /// 供反序列化器恢复原始状态并重建派生索引（随后交由 Validation 统一校验）。
    void loadRawState(std::unordered_map<StationID, Station> stations,
                      std::unordered_map<SectionID, Section> sections,
                      std::unordered_map<SectionNetID, SectionNet> sectionNets,
                      std::unordered_map<LineID, Line> lines,
                      StationLevelConfig levelConfig);

private:
    std::unordered_map<StationID, Station> stations_;
    std::unordered_map<SectionID, Section> sections_;
    std::unordered_map<SectionNetID, SectionNet> sectionNets_;
    std::unordered_map<LineID, Line> lines_;
    StationLevelConfig stationLevelConfig_;
    bool allowSignalBoxTurnback_ = false;

    // 运行时派生缓存（不持久化）
    std::unordered_map<StationID, std::vector<SectionID>> stationAdjacency_;
    std::unordered_map<SectionNetID, std::vector<SectionID>> netSectionsIndex_;
};

// ============================================================================
// 四、列车与时刻域
// ============================================================================

/// 列车种别（支持最多两层继承）。
struct TrainType {
    TrainTypeID id;
    std::string name;
    std::string diaName;                      // 时刻表简称
    std::optional<TrainTypeID> parentTypeId;  // 父种别 ID（两层上限）
    int level = 0;                            // 若有父种别则以父种别为准
    int defaultStopLevel = 0;                 // 自动排图默认停站等级阈值（预留）
    double runTimeFactor = 1.0;               // 运行时间缩放系数（预留）
    std::string color = "#000000";
    LineStyleEnum lineStyle = LineStyleEnum::Solid;
};

/// 路径上的单次车站访问节点（解决环线/折返多次过站问题）。
struct RouteOccurrence {
    OccurrenceID occurrenceId;
    StationID stationId;
};

/// 列车实际运行路径。
struct TrainRoute {
    std::vector<RouteOccurrence> occurrences;
    std::vector<SectionID> sectionIds;
    std::vector<TraversalDirection> directions;
    std::vector<OccurrenceID> anchorOccurrenceIds;  // 用户显式锁定的必经/折返节点 ID（可选持久化）
};

/// 统一推导路径中间节点 occIndex 的进路用途（供 Validation / RouteService / Commands 共用）。
NodeTransitionPurpose deduceRouteNodeTransitionPurpose(
    const RailwayNetwork& net,
    const TrainRoute& route,
    std::size_t occIndex,
    bool isExplicitTurnback = false,
    std::optional<StationKind> overrideNodeKind = std::nullopt);

/// 单站时刻记录。
struct ScheduleRecord {
    OccurrenceID occurrenceId;  // 绑定到 TrainRoute 中的具体某次访问
    StationID stationId;
    std::optional<ServiceTime> arrivalTime;
    std::optional<ServiceTime> departureTime;
    StopType stopType = StopType::None;
    std::string platform;       // 兼容原有自由文本
    std::optional<StationTrackID> trackId = std::nullopt;
};

/// 整趟列车时刻表。
struct Schedule {
    ScheduleID id;
    std::vector<ScheduleRecord> records;
};

/// 自定义列车车次号段（支持多层级父子号段嵌套，如 K1-K999 快速列车 下设 K1-K199 快速、K200-K399 特快）。
struct TrainNumberRange {
    NumberRangeID id;
    std::string label;                              // 用途/名称描述，如 "高铁" / "快速"
    std::string prefix;                             // 纯字母前缀（允许为空表示纯数字，如 "G"、"D"、"K"）
    int startNumber = 1;
    int endNumber = 499;
    int step = 1;
    int zeroPadWidth = 0;                           // 0 表示不补零；>0 表示最小数字位宽
    std::optional<TrainTypeID> defaultTrainTypeId;  // 可选关联默认种别（未指定时沿父链继承）
    std::optional<NumberRangeID> parentRangeId;     // 可选父号段 ID（支持任意深度嵌套）
};

/// NIMBY Rails 单个锚点停站的导入基线快照（用于 Stage 8 差异比对与受限安全写回）。
struct NimbyStopBaseline {
    OccurrenceID occurrenceId;     // 绑定 TrainRoute 中对应的锚点过站记录
    StationID stationId;           // 锚点车站 ID（用于拓扑偏离检测）
    int rawStopIndex = -1;         // 对应 NIMBY 0x6 原始停站下标（合成闭合末站为 -1）
    int64_t dwellSec = 0;          // 导入基线停站时长（秒，非负）
    int64_t runFromPrevSec = 0;    // 自上一锚点出发至本站到达的基线纯行驶时长（秒，首站为 0）

    bool operator==(const NimbyStopBaseline& other) const {
        return occurrenceId == other.occurrenceId &&
               stationId == other.stationId &&
               rawStopIndex == other.rawStopIndex &&
               dwellSec == other.dwellSec &&
               runFromPrevSec == other.runFromPrevSec;
    }
    bool operator!=(const NimbyStopBaseline& other) const { return !(*this == other); }
};

/// 列车源自 NIMBY Rails 存档的溯源与写回基线元数据。
struct NimbyTrainSourceMeta {
    std::string scheduleId;                               // NIMBY 路线模板 0x6 ID（如 "0x6000000490001"）
    std::string lineId;                                   // NIMBY 逻辑线路 0x4 ID（如 "0x4000000310001"）
    int legIndex = 0;                                     // 拓扑拆趟后的程序号（0 起）
    std::string operatingGroupId;                         // 排班组宿主 0x6 scheduleId（可能异于路线模板 scheduleId）
    int operatingEntryIndex = -1;                         // 排班组顶层 OperatingEntry 序号（模板为 -1）
    int operatingStackedIndex = -1;                       // 堆叠子指令序号（顶层或模板为 -1）
    int64_t operatingOrderId = 0;                         // OperatingEntry 原始顺序号 sequence/order_id（非负）
    int dispatchIndex = -1;                               // 同组展开班次序号（模板为 -1，派生车次自 0 起）
    int64_t importedTemplateCycleSec = 0;                 // 导入基线模板周期/总时长（秒，非负）
    std::optional<ServiceTime> importedFirstDeparture;    // 导入基线首站发车时刻（用于检测整体平移）
    std::vector<NimbyStopBaseline> importedStopBaselines; // 按锚点停站顺序记录的基线快照

    bool operator==(const NimbyTrainSourceMeta& other) const {
        return scheduleId == other.scheduleId &&
               lineId == other.lineId &&
               legIndex == other.legIndex &&
               operatingGroupId == other.operatingGroupId &&
               operatingEntryIndex == other.operatingEntryIndex &&
               operatingStackedIndex == other.operatingStackedIndex &&
               operatingOrderId == other.operatingOrderId &&
               dispatchIndex == other.dispatchIndex &&
               importedTemplateCycleSec == other.importedTemplateCycleSec &&
               importedFirstDeparture == other.importedFirstDeparture &&
               importedStopBaselines == other.importedStopBaselines;
    }
    bool operator!=(const NimbyTrainSourceMeta& other) const { return !(*this == other); }
};

/// 独立列车实体（已移除 Vehicle 实体，编组信息退化为纯文本备注）。
struct Train {
    TrainID id;
    std::string trainNumber;
    std::string trainName;
    TrainTypeID trainTypeId;
    std::string formation;      // 可选编组/车辆备注
    TrainRoute route;
    Schedule schedule;
    std::string directionLabel; // 仅用于界面筛选或分组展示

    bool isTemplateOnly = false;             // true 时仅作模板基底，不在运行图与车站时刻表绘出
    std::optional<TrainID> baseTrainId;      // 可选父/基底列车 ID
    bool syncWithBase = false;               // true 时随基底列车同步更新停站与偏移时刻
    int64_t baseTimeOffsetSeconds = 0;       // 相对基底列车首站发车时刻的时间偏移（秒）
    std::optional<NimbyTrainSourceMeta> nimbySource; // 可选 NIMBY Rails 存档溯源元数据
};

// ============================================================================
// 五、图形布局、运行图映射与工程结构
// ============================================================================

struct Point2D {
    double x = 0.0;
    double y = 0.0;
};

using Offset2D = Point2D;

struct StationLayout {
    StationID stationId;
    Point2D pos;           // 场景坐标（Scene Coordinates）
    Offset2D labelOffset;
    bool visible = true;
    bool locked = false;   // true 时禁止画布拖拽与批量排版移动
};

struct SectionLayout {
    SectionID sectionId;
    std::vector<Point2D> waypoints = {};  // 从起站到终站的有序路径点（场景绝对坐标），空时为直线
    double parallelOffset = 0.0;
    std::string color = "#000000";
    bool visible = true;
};

struct LineLayout {
    LineID lineId;
    std::string color = "#000000";
    double width = 2.0;
    bool visible = true;
    bool useParentColor = false;  // true 时（且所属 Line 存在 parentLineId）继承父线路标志色，保留自身 color 便于取消后恢复
};

struct LayoutConfig {
    double minX = -1000.0;
    double minY = -1000.0;
    double maxX = 1000.0;
    double maxY = 1000.0;
    double defaultZoom = 1.0;
    bool showGrid = true;
    double gridSize = 40.0;
    bool snapToGrid = false;
    double scrollX = 0.0;
    double scrollY = 0.0;
};

/// 单个独立线路图布局文档。
struct NetworkLayout {
    LayoutID id;
    std::string name;
    LayoutConfig layoutConfig;
    NewEntityPolicy newEntityPolicy = NewEntityPolicy::AutoAdd;
    std::unordered_map<StationID, StationLayout> stationLayouts;
    std::unordered_map<SectionID, SectionLayout> sectionLayouts;
    std::unordered_map<LineID, LineLayout> lineLayouts;
};

/// 运行图展示路径。
struct DiagramRoute {
    std::vector<RouteOccurrence> occurrences;
    std::vector<SectionID> sectionIds;
};

struct DiagramViewState {
    double zoomX = 1.0;
    double zoomY = 1.0;
    double scrollX = 0.0;
    double scrollY = 0.0;
};

/// 单个运行图视图配置。
struct DiagramConfig {
    DiagramID id;
    std::string name;
    DiagramRoute diagramRoute;
    ServiceTime timeStart{0};
    ServiceTime timeEnd{86400};
    DiagramViewState viewState;
};

/// 工程内“引出新车站”等快速构建默认区间类型。
enum class DefaultBranchSectionType {
    Bidirectional = 0,
    DoubleTrack = 1,
    ForwardOnly = 2,
    BackwardOnly = 3
};

/// 随工程存档持久化的编辑器默认偏好。
struct ProjectEditorDefaults {
    DefaultBranchSectionType defaultBranchSectionType = DefaultBranchSectionType::Bidirectional;
    int defaultNewStationLevel = 0;  // 0..10

    bool allowSignalBoxTurnback = false;

    bool operator==(const ProjectEditorDefaults& other) const {
        return defaultBranchSectionType == other.defaultBranchSectionType &&
               defaultNewStationLevel == other.defaultNewStationLevel &&
               allowSignalBoxTurnback == other.allowSignalBoxTurnback;
    }
    bool operator!=(const ProjectEditorDefaults& other) const { return !(*this == other); }
};

/// 工程级 NIMBY Rails 存档绑定与增量同步状态。
struct NimbySyncBinding {
    std::string boundSavePath;                        // 绑定的 .nimbyrails5 UTF-8 路径（空表示未绑定）
    bool autoWatchSave = false;                       // 是否开启后台目录监听
    std::string lastSaveRelease;                      // 最近同步的存档版本（如 "1.19.10"）
    std::string lastSyncFingerprint;                  // 最近同步存档指纹（大小/时间戳/帧头摘要）
    std::vector<std::string> ignoredNimbyScheduleIds; // 差异同步中显式忽略的 0x6 scheduleId 列表

    bool isBound() const { return !boundSavePath.empty(); }
    bool isEmpty() const {
        return boundSavePath.empty() && !autoWatchSave &&
               lastSaveRelease.empty() && lastSyncFingerprint.empty() &&
               ignoredNimbyScheduleIds.empty();
    }
    bool operator==(const NimbySyncBinding& other) const {
        return boundSavePath == other.boundSavePath &&
               autoWatchSave == other.autoWatchSave &&
               lastSaveRelease == other.lastSaveRelease &&
               lastSyncFingerprint == other.lastSyncFingerprint &&
               ignoredNimbyScheduleIds == other.ignoredNimbyScheduleIds;
    }
    bool operator!=(const NimbySyncBinding& other) const { return !(*this == other); }
};

/// 工程文件顶层聚合对象。
struct ProjectDocument {
    int schemaVersion = 1;
    RailwayNetwork railwayNetwork;
    std::unordered_map<TrainTypeID, TrainType> trainTypes;
    std::unordered_map<TrainID, Train> trains;
    std::unordered_map<LayoutID, NetworkLayout> networkLayouts;
    std::unordered_map<DiagramID, DiagramConfig> diagramConfigs;
    std::unordered_map<NumberRangeID, TrainNumberRange> trainNumberRanges;
    ProjectEditorDefaults editorDefaults;
    NimbySyncBinding nimbySyncBinding;

    /// 获取列车种别实际生效等级（若存在父种别则返回父种别等级）。
    std::optional<int> getEffectiveTrainTypeLevel(const TrainTypeID& typeId) const;
    std::string getEffectiveTrainTypeColor(const TrainTypeID& typeId) const;
    LineStyleEnum getEffectiveTrainTypeLineStyle(const TrainTypeID& typeId) const;

    /// 多层级车次号段辅助查询（沿 parentRangeId 继承与最深最窄子号段匹配）。
    std::optional<TrainTypeID> getEffectiveNumberRangeTrainTypeId(
        const NumberRangeID& rangeId) const;
    int getNumberRangeDepth(const NumberRangeID& rangeId) const;
    bool isNumberRangeDescendantOf(const NumberRangeID& candidateId,
                                   const NumberRangeID& ancestorId) const;
    std::optional<NumberRangeID> findMostSpecificNumberRange(const std::string& trainNumber) const;

    /// 逻辑线路层级与标志色继承辅助查询。
    bool isLineDescendantOf(const LineID& candidateId, const LineID& ancestorId) const;
    std::string getEffectiveLineColor(const NetworkLayout& layout, const LineID& lineId) const;
    std::string getEffectiveLineColor(const LayoutID& layoutId, const LineID& lineId) const;
};

// ============================================================================
// 六 & 七、数据变更事件与分级校验结构（纯 C++ 定义）
// ============================================================================

struct DataChangedEvent {
    enum class EntityType {
        Station,
        StationLevelConfig,
        Section,
        SectionNet,
        Line,
        TrainType,
        Train,
        Schedule,
        Layout,
        DiagramConfig,
        TrainNumberRange,
        ProjectDefaults,
        NimbySyncBinding
    };

    enum class ChangeType {
        Created,
        Modified,
        Deleted
    };

    EntityType entity = EntityType::Station;
    ChangeType change = ChangeType::Modified;
    std::string entityId;
};

enum class ValidationSeverity {
    Basic,
    Structural,
    Global,
    BusinessWarning
};

struct ValidationResult {
    ValidationSeverity severity = ValidationSeverity::Basic;
    std::string errorCode;
    std::string message;
    std::vector<std::string> relatedEntityIds;
};

}  // namespace railweave::core
