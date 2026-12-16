#pragma once

#include "core/Data.h"
#include "import/NimbySaveStationImporter.h"

#include <string>
#include <utility>
#include <vector>

namespace railweave::import {

/// 纯 C++17 NIMBY 车站布局规划器：负责站名别名拆分/规范化、墨卡托投影、既有锚点对齐与防重叠排斥。
class NimbyStationLayoutPlanner {
public:
    /// 自动识别并拆分 `主站名/副站名` 与 `主站名 - 副站名`。
    static std::pair<std::string, std::string> splitStationNameAndAlias(
        const std::string& rawName);

    /// 判断站名是否为 NIMBY 自动编号/未命名占位名称。
    static bool isPlaceholderStationName(const std::string& name);

    /// 基于当前工程路网构建仅车站部分的增量去重、统一缩放对齐与防重叠间隔导入计划。
    static NimbyImportPlan buildStationImportPlan(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const std::vector<NimbyRawStation>& rawStations,
        const NimbyStationImportOptions& options = {});
};

}  // namespace railweave::import
