#pragma once

#include "app/Commands.h"
#include "core/Data.h"
#include "import/NimbySaveTimetableImporter.h"
#include "import/NimbyTopoDiaTagRules.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <tuple>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace topodia::import {

/// NIMBY Rails 全局标签定义（支持父子层级）。
struct NimbyRawTag {
    uint64_t id = 0;
    uint64_t parentId = 0;
    std::string name;
};

/// 直接从 NIMBY Rails 二进制存档中解析出的原始车站记录（含身份、名称、坐标、站台轨数与标签）。
struct NimbyRawStation {
    std::string nimbyId;  ///< NIMBY 原始 16 进制对象 ID（如 "0x2000004fc0001"）
    std::string rawName;
    std::string mainName;
    std::string shortName;
    bool isUnnamedPlaceholder = false;
    double mercatorX = 0.0;
    double mercatorY = 0.0;
    double lon = 0.0;
    double lat = 0.0;
    int platformTrackNodeCount = 0;  ///< NIMBY 站台轨道端点节点数（每条站台轨占 2 个节点）
    int platformCount = 0;           ///< 推算站台股道数 = platformTrackNodeCount / 2
    int suggestedLevel = -1;         ///< 推算 TopoDia 车站等级 = clamp(platformCount - 1, 0, 10)；-1 表示不可用
    std::vector<uint64_t> tagIds;    ///< 车站挂载的 NIMBY 标签 ID 列表（去重保序）
};

/// 直接从 NIMBY Rails 二进制存档中解析出的原始物理轨道节点（含主链邻接、所属站台与道岔挂接）。
struct NimbyRawTrackNode {
    uint64_t trackId = 0;
    uint8_t stateCode = 0;  ///< 0=已建实体轨道，1=规划蓝图轨道
    double mercatorX = 0.0;
    double mercatorY = 0.0;
    double lon = 0.0;
    double lat = 0.0;
    uint64_t connA = 0;
    uint64_t connB = 0;
    uint64_t stationId = 0;       ///< 非 0 表示该节点为对应车站站台轨道
    uint64_t branchParentId = 0;  ///< 若为道岔分支起点，指向所汇入的主线 TrackID
    uint8_t branchSide = 0;       ///< 1=接入父节点 Port 0 (connA 侧)，2=接入父节点 Port 1 (connB 侧)，0=未知/几何推导
    std::vector<uint64_t> childBranchIds;
    uint32_t variant = 0;         ///< NIMBY 轨道样式/轨种变体 ID
    uint16_t levelCode = 0;       ///< NIMBY 轨道高程/层编码（0=地面，1/2=高架，200=地下隧道等）
    uint16_t platformIndex = 0;   ///< NIMBY 站台编号（由原始 uvarint platIdx / 2 解码）
    double branchT = -1.0;        ///< 在父轨 connA → connB 上的接入位置 [0,1]，负值表示未知
};

enum class NimbySignalKind : uint16_t {
    BlockSignal = 0,
    PathSignal = 6,
    BlockBalise = 8,
};

/// 存档中的 0x8 轨道信号。方向直接对应连接端口，与轨道记录头的 tdir 无关。
struct NimbyRawTrackSignal {
    uint64_t signalId = 0;
    uint64_t trackId = 0;
    NimbySignalKind kind = NimbySignalKind::BlockSignal;
    double t = 0.0;
    int8_t direction = 0;  ///< +1 = connA -> connB，-1 = connB -> connA

    bool isOneWayEnforcing() const {
        return kind == NimbySignalKind::BlockSignal;
    }
};

// GUI 包含本头文件时可能已定义同名 Qt 关键字宏。
#pragma push_macro("signals")
#undef signals
/// `.nimbyrails5` 存档读取摘要与车站/轨道集合。
struct NimbySaveParseResult {
    std::string saveRelease;
    bool verifiedRegistry = false;
    std::size_t fileSizeBytes = 0;
    std::size_t decompressedSizeBytes = 0;
    std::vector<NimbyRawStation> stations;
    std::vector<NimbyRawTag> tags;
    std::vector<NimbyRawTrackNode> trackNodes;
    std::size_t builtTrackNodeCount = 0;
    std::size_t plannedTrackNodeCount = 0;
    NimbyRawTimetableBundle timetables;
    std::vector<NimbyRawTrackSignal> signals;

    const std::vector<NimbyRawTrackSignal>& trackSignals() const { return signals; }
};
#pragma pop_macro("signals")

/// 导入规划参数（控制统一放大倍率、最小车站间距、增量对齐及轨道生成区间策略）。
struct NimbyStationImportOptions {
    bool autoSplitAlias = true;
    bool skipUnnamedPlaceholders = true;
    bool autoAlignToExisting = true;
    double uniformScaleMultiplier = 1.0;  ///< 在基准比例尺上的统一各向同性放大倍率
    double targetMedianSpacingPx = 120.0;
    double minStationSpacingPx = 0.0;     ///< 仅显式指定正值时推开密集车站
    core::Point2D fallbackCenter{0.0, 0.0};
    int defaultStationLevel = 0;
    bool autoInferLevelFromPlatforms = true;  ///< 按 NIMBY 站台股道数 - 1 自动推算车站等级

    bool importTrackSections = true;          ///< 按方案 A：依据 2-Port 轨道图 Voronoi 归约生成站间区间
    bool includePlannedTracks = false;        ///< 是否将 stateCode==1 规划蓝图轨道纳入连线计算
    bool importTrackWaypoints = true;         ///< 是否沿轨道中轴写入平滑折线路径点（SectionLayout::waypoints）
    bool autoCreateSignalBoxes = true;        ///< 是否自动识别野外三岔/立交分叉点并创建独立信号场与通行限制
    double waypointSimplifyTolerancePx = 3.5; ///< 路径点 Douglas-Peucker 抽稀容差（场景像素）
    app::DoubleTrackHandedness doubleTrackHandedness = app::DoubleTrackHandedness::Left;
    bool splitMultiTrackCorridors = true;     ///< 是否将真多复复线走廊拆分至多个平行复线 SectionNet
    int maxParallelCorridorPairs = 3;         ///< 单站对最多拆分的平行复线组数（默认 3 组 = 6 线）
    bool autoLayoutLabels = true;
    bool importStationYards = true;
    bool applyTopoDiaTags = true;
    using StationTagEvaluator = std::function<TopoDiaStationTagResult(
        const std::vector<NimbyRawTag>&, const std::vector<uint64_t>&,
        const TopoDiaStationTagResult&)>;
    StationTagEvaluator customStationTagEvaluator;
};

/// 按平行复线网细分的禁行进路项。
struct NimbyForbiddenNetLegTransition {
    core::StationID fromStationId;
    core::SectionNetID fromNetId;
    core::StationID toStationId;
    core::SectionNetID toNetId;
};

// 区间 ID 在创建命令时分配，规划阶段按 plannedSections 下标保存咽喉。
struct NimbyPlannedThroat {
    core::StationLayerID layerId;
    core::StationThroatSide side = core::StationThroatSide::Left;
    std::vector<core::StationTrackID> trackIds;
    // 保留另一侧的物理端点。单一区间只能绑定一侧，不可将这些端点反接。
    std::vector<core::StationTrackID> oppositeTrackIds;
};

struct NimbyPlannedStationYard {
    std::vector<core::StationTrackLayer> layers;
    std::vector<core::StationTrack> tracks;
    std::map<std::size_t, NimbyPlannedThroat> throats;
    struct Bypass {
        std::size_t a, b;
        int physicalTrackCount = 1;
        bool oneWay = false;  ///< 单向时仅允许从 a 到 b
    };
    std::vector<Bypass> bypasses;
};

/// 单个待评估车站的增量匹配与坐标落点计划。
struct NimbyPlannedStation {
    std::size_t rawIndex = 0;
    std::string nimbyId;
    core::StationID targetStationId;
    std::string rawName;
    std::string mainName;
    std::string shortName;
    bool isUnnamedPlaceholder = false;
    bool alreadyExists = false;
    std::string matchReason;
    core::Point2D projectedPos;
    core::Point2D finalPos;
    int platformCount = 0;
    int targetLevel = 0;
    bool selectedForImport = false;
    std::vector<uint64_t> tagIds;
    std::vector<std::pair<core::StationID, core::StationID>> forbiddenLegPairs;
    std::vector<NimbyForbiddenNetLegTransition> forbiddenNetLegTransitions;
    core::StationKind targetKind = core::StationKind::Station;
    bool isDepotCandidate = false;
    bool hasTagLevel = false;
    std::string topoDiaTagSummary;
    NimbyPlannedStationYard yard;
};

/// 方案 A 轨道图 Voronoi 归约得到的站间区间建线计划。
struct NimbyPlannedSectionEdge {
    core::StationID stationAId;
    core::StationID stationBId;
    std::string stationAName;
    std::string stationBName;
    int physicalTrackCount = 0;      ///< Voronoi 边界跨越的物理平行股道数
    double physicalLengthMeters = 0.0;
    std::vector<core::Point2D> waypoints;  ///< 按 stationA -> stationB 排序的场景路径点
    bool alreadyConnected = false;   ///< 既有 TopoDia 路网中两站之间（同网）已存在区间（增量跳过）
    int corridorBundleIndex = 0;     ///< 平行复线束下标（0=DefaultNet, 1=nimby_net_2, 2=nimby_net_3）
    core::SectionNetID targetNetId;  ///< 目标 SectionNet ID（空则默认 RailwayNetwork::kDefaultNetId）
    uint16_t representativeLevelCode = 0;         ///< 该束代表轨道高程/层编码
    std::vector<uint64_t> corridorTrackNodeIds;   ///< 归属本束走廊的物理轨道节点 TrackID 列表
    std::vector<uint64_t> endpointPlatformTracksA;  ///< A 端关联的站台轨道 TrackID 列表
    std::vector<uint64_t> endpointPlatformTracksB;  ///< B 端关联的站台轨道 TrackID 列表
    core::SectionDirection inferredDirection = core::SectionDirection::Bidirectional;
};

/// 轨道节点与站台到平行复线网（SectionNet）的归属索引，供时刻表精准配轨使用。
struct NimbyTrackCorridorIndex {
    static std::string makeStationPairKey(const core::StationID& a, const core::StationID& b) {
        return (a <= b) ? (a + "|" + b) : (b + "|" + a);
    }
    static std::string makePairPlatformKey(const core::StationID& a,
                                           const core::StationID& b,
                                           uint64_t platformTrackId) {
        return makeStationPairKey(a, b) + "|" + std::to_string(platformTrackId);
    }

    static std::string yardTrackKey(const core::StationID& id, uint64_t node) {
        return id + "|" + std::to_string(node);
    }
    std::unordered_map<std::string, core::StationTrackID> stationRawTrackToYardTrackId;
    std::unordered_map<uint64_t, core::SectionNetID> trackIdToNetId;
    std::unordered_map<std::string, std::vector<core::SectionNetID>> stationPairNets;
    std::unordered_map<std::string, core::SectionNetID> pairPlatformToNetId;
    using HopNets = std::unordered_map<std::string, core::SectionNetID>;
    // 以有序停站端点和完整经由序列去重，避免哈希碰撞或反向车次串用。
    static std::string makeSegmentKey(const core::StationID& a, const core::StationID& b,
                                      uint64_t start, uint64_t end,
                                      const std::vector<uint64_t>& via) {
        std::string key = a + "|" + b + "|" + std::to_string(start) + "|" + std::to_string(end);
        for (auto id : via) key += "|" + std::to_string(id);
        return key;
    }
    std::unordered_map<std::string, HopNets> segmentCorridorNets;
    // 物理追踪跨过的有序车站与信号场（含两端），仅用于导入时匹配多跳路径。
    std::unordered_map<std::string, std::vector<core::StationID>> segmentStationPaths;
};

/// 方案 A 自动识别生成的野外分叉独立信号场与进路禁止表规划。
struct NimbyPlannedSignalBox {
    core::StationID signalBoxId;
    std::string name;
    core::Point2D finalPos;
    bool alreadyExists = false;
    std::vector<std::pair<core::StationID, core::StationID>> forbiddenLegPairs;  ///< (入站/信号场, 禁行出站/信号场)
    std::vector<NimbyForbiddenNetLegTransition> forbiddenNetLegTransitions;      ///< 细分至 (入站, 入网) -> (出站, 出网) 的禁行进路
};

/// 将物理邻站和路网映射到实际创建的有向区间，供首次导入和同步共用。
class NimbyTransitionIndex {
public:
    explicit NimbyTransitionIndex(core::SectionNetID netId) : defaultNet_(std::move(netId)) {}
    void record(const core::Section& sec);
    void resolveRules(core::Station& station,
                      const std::vector<std::pair<core::StationID, core::StationID>>& pairs,
                      const std::vector<NimbyForbiddenNetLegTransition>& fine) const;
    void appendRules(app::MacroCommand& macro, core::Station station,
                     const std::vector<std::pair<core::StationID, core::StationID>>& pairs,
                     const std::vector<NimbyForbiddenNetLegTransition>& fine) const;

private:
    core::SectionNetID defaultNet_;
    std::map<std::pair<core::StationID, core::StationID>, std::vector<core::SectionID>> byPair_;
    std::map<std::tuple<core::StationID, core::StationID, core::SectionNetID>,
             std::vector<core::SectionID>> byNet_;
};

/// 完整车站与轨道区间增量导入计划。
struct NimbyImportPlan {
    std::vector<NimbyPlannedStation> items;
    std::size_t totalParsed = 0;
    std::size_t existingMatchedCount = 0;
    std::size_t incrementalNewCount = 0;
    std::size_t selectedImportCount = 0;
    bool alignedToExisting = false;
    int alignmentAnchorCount = 0;
    double effectivePixelsPerMeter = 0.0;
    int separatedCollisionPairs = 0;

    // 投影参数快照（供任意轨道节点复用一致的场景坐标变换）
    double projMeanMercX = 0.0;
    double projMeanMercY = 0.0;
    double projCosLat = 1.0;
    double projOriginLocalX = 0.0;
    double projOriginLocalY = 0.0;
    double projOriginSceneX = 0.0;
    double projOriginSceneY = 0.0;

    // 方案 A 区间生成规划结果
    std::vector<NimbyPlannedSectionEdge> plannedSections;
    std::size_t plannedNewSectionPairCount = 0;
    std::size_t plannedNewSectionEntityCount = 0;
    std::size_t plannedSingleTrackPairs = 0;
    std::size_t plannedDoubleTrackPairs = 0;
    std::size_t skippedExistingSectionPairs = 0;

    // 方案 A 野外分叉信号场与通行限制规划结果
    std::vector<NimbyPlannedSignalBox> plannedSignalBoxes;
    std::size_t plannedSignalBoxCount = 0;
    std::size_t plannedForbiddenTransitionPairCount = 0;

    // L1-2A 多复复线走廊拆分汇总与配轨索引
    std::size_t plannedMultiTrackCorridorCount = 0;  ///< 物理拆分出 >= 2 束平行网的站对数
    NimbyTrackCorridorIndex corridorIndex;
};

/// 纯 C++17 NIMBY Rails 存档车站与轨道直读及增量导入器（零 Qt 依赖）。
class NimbySaveStationImporter {
public:
    /// 首次导入和增量同步共用。以实际创建的区间 ID 接入站场咽喉和物理旁路。
    static void bindStationYard(core::Station& station, const NimbyPlannedStationYard& planned,
                                const std::vector<std::vector<core::SectionID>>& sectionIds,
                                core::RailwayNetwork& preview);

    /// 自动识别并拆分 `主站名/副站名` 与 `主站名 - 副站名`。
    static std::pair<std::string, std::string> splitStationNameAndAlias(
        const std::string& rawName);

    /// 判断站名是否为 NIMBY 自动编号/未命名占位名称。
    static bool isPlaceholderStationName(const std::string& name);

    /// 基于 NIMBY ID 生成稳定的 TopoDia 车站 ID（例如 "nimby_2000004fc0001"）。
    static core::StationID makeStableStationId(const std::string& nimbyHexId);

    /// 动态加载 libzstd 并解压单个 Zstd 帧。
    static core::OperationResult<std::vector<uint8_t>> decompressZstdFrame(
        const uint8_t* data,
        std::size_t size,
        const std::string& extraLibHint = {});

    /// 直接从已解压对象流解析全部车站坐标与轨道节点图。
    static core::OperationResult<NimbySaveParseResult> parseDecompressedPayload(
        const uint8_t* raw,
        std::size_t size,
        const std::string& saveRelease = {});

    /// 从 `.nimbyrails5` 文件字节流解析全部车站与轨道节点。
    static core::OperationResult<NimbySaveParseResult> parseSaveBytes(
        const uint8_t* data,
        std::size_t size,
        const std::string& extraLibHint = {});

    /// 从本地 `.nimbyrails5` 文件路径读取并解析全部车站与轨道节点（UTF-8 路径原生兼容）。
    static core::OperationResult<NimbySaveParseResult> parseSaveFile(
        const std::string& filePath,
        const std::string& extraLibHint = {});

    /// 基于当前工程路网构建仅车站部分的增量去重、统一缩放对齐与防重叠间隔导入计划。
    static NimbyImportPlan buildImportPlan(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const std::vector<NimbyRawStation>& rawStations,
        const NimbyStationImportOptions& options = {},
        const std::vector<NimbyRawTag>& tags = {});

    /// 基于完整解析结果（含轨道图）构建车站与方案 A 区间联合导入计划。
    static NimbyImportPlan buildImportPlan(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const NimbySaveParseResult& parseResult,
        const NimbyStationImportOptions& options = {});

    /// 仅重算方案 A 的轨道 Voronoi 区间规划（在车站勾选调整后快速更新区间预览）。
    static void rebuildPlannedSections(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const std::vector<NimbyRawTrackNode>& trackNodes,
        const NimbyStationImportOptions& options,
        NimbyImportPlan& plan,
        const NimbyRawTimetableBundle* timetables = nullptr,
        const std::vector<NimbyRawTrackSignal>* trackSignals = nullptr);

    /// 为选中的增量车站构建单步可撤销 MacroCommand（仅创建车站）。
    static std::unique_ptr<app::MacroCommand> buildImportStationsCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const NimbyImportPlan& plan,
        int defaultStationLevel = 0);

    /// 构建包含增量车站、信号场及方案 A 站间区间（含路径点）的单步可撤销 MacroCommand。
    static std::unique_ptr<app::MacroCommand> buildImportCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const NimbyImportPlan& plan,
        const NimbyStationImportOptions& options = {});

    /// 预演执行车站/轨道导入命令后的有效路网副本（供时刻表路线重映射使用，零二次 Voronoi 开销）。
    static core::RailwayNetwork buildEffectiveNetworkPreview(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const NimbyImportPlan& plan,
        const NimbyStationImportOptions& options = {});
};

}  // namespace topodia::import
