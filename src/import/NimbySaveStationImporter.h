#pragma once

#include "app/Commands.h"
#include "core/Data.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace railweave::import {

/// 直接从 NIMBY Rails 二进制存档中解析出的原始车站记录（含身份、名称、坐标与站台轨数）。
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
    int suggestedLevel = -1;         ///< 推算 NetDia 车站等级 = clamp(platformCount - 1, 0, 10)；-1 表示不可用
};

/// `.nimbyrails5` 存档读取摘要与车站集合。
struct NimbySaveParseResult {
    std::string saveRelease;
    bool verifiedRegistry = false;
    std::size_t fileSizeBytes = 0;
    std::size_t decompressedSizeBytes = 0;
    std::vector<NimbyRawStation> stations;
};

/// 导入规划参数（控制统一放大倍率、最小车站间距与增量对齐策略）。
struct NimbyStationImportOptions {
    bool autoSplitAlias = true;
    bool skipUnnamedPlaceholders = true;
    bool autoAlignToExisting = true;
    double uniformScaleMultiplier = 1.0;  ///< 在基准比例尺上的统一各向同性放大倍率
    double targetMedianSpacingPx = 120.0;
    double minStationSpacingPx = 42.0;    ///< 最小车站像素间隔（<=0 关闭防重叠推开）
    core::Point2D fallbackCenter{0.0, 0.0};
    int defaultStationLevel = 0;
    bool autoInferLevelFromPlatforms = true;  ///< 按 NIMBY 站台股道数 - 1 自动推算车站等级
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
};

/// 完整车站增量导入计划。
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
};

/// 纯 C++17 NIMBY Rails 存档车站直读与增量导入器（零 Qt 依赖）。
class NimbySaveStationImporter {
public:
    /// 自动识别并拆分 `主站名/副站名` 与 `主站名 - 副站名`。
    static std::pair<std::string, std::string> splitStationNameAndAlias(
        const std::string& rawName);

    /// 判断站名是否为 NIMBY 自动编号/未命名占位名称。
    static bool isPlaceholderStationName(const std::string& name);

    /// 基于 NIMBY ID 生成稳定的 NetDia 车站 ID（例如 "nimby_2000004fc0001"）。
    static core::StationID makeStableStationId(const std::string& nimbyHexId);

    /// 动态加载 libzstd 并解压单个 Zstd 帧。
    static core::OperationResult<std::vector<uint8_t>> decompressZstdFrame(
        const uint8_t* data,
        std::size_t size,
        const std::string& extraLibHint = {});

    /// 直接从已解压对象流解析全部车站坐标与名称。
    static core::OperationResult<NimbySaveParseResult> parseDecompressedPayload(
        const uint8_t* raw,
        std::size_t size,
        const std::string& saveRelease = {});

    /// 从 `.nimbyrails5` 文件字节流解析全部车站。
    static core::OperationResult<NimbySaveParseResult> parseSaveBytes(
        const uint8_t* data,
        std::size_t size,
        const std::string& extraLibHint = {});

    /// 从本地 `.nimbyrails5` 文件路径读取并解析全部车站（UTF-8 路径原生兼容）。
    static core::OperationResult<NimbySaveParseResult> parseSaveFile(
        const std::string& filePath,
        const std::string& extraLibHint = {});

    /// 基于当前工程路网构建增量去重、统一缩放对齐与防重叠间隔后的导入计划。
    static NimbyImportPlan buildImportPlan(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const std::vector<NimbyRawStation>& rawStations,
        const NimbyStationImportOptions& options = {});

    /// 为选中的增量车站构建单步可撤销 MacroCommand（仅创建车站，不导入任何区间/线路/列车）。
    static std::unique_ptr<app::MacroCommand> buildImportStationsCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const NimbyImportPlan& plan,
        int defaultStationLevel = 0);
};

}  // namespace railweave::import
