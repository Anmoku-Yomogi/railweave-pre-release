#pragma once

#include "app/Commands.h"
#include "core/Data.h"
#include "import/NimbySaveTimetableImporter.h"

#include <cstddef>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace railweave::import {

/// 去除首尾 ASCII 空白字符（空格、制表符、回车、换行）。
std::string trimAscii(const std::string& s);

/// 基于 NIMBY 16 进制对象 ID 生成稳定的 TopoDia 车站 ID（如 "nimby_2000004fc0001"）。
core::StationID makeStableStationId(const std::string& nimbyHexId);

/// 从运行线名称与代号推导运行图短名称（优先短代号，否则取前至多 4 个 UTF-8 字符）。
std::string deriveShortDiaName(const std::string& name, const std::string& code);

/// 检查给定区间是否允许从 from 站开往 to 站。
bool isSectionDirAllowed(const core::Section& sec,
                         const core::StationID& from,
                         const core::StationID& to);

/// 从已规划单程车次原型提取锚点停站基线列表（供写回对比与增量同步差异检测共用）。
std::vector<core::NimbyStopBaseline> buildLegStopBaselines(const NimbyPlannedRouteLeg& leg);

/// 车次 ID 与车次号唯一分配器（供首次导入与增量同步共用）。
struct NimbyTrainIdAllocator {
    std::unordered_set<core::TrainID> usedTrainIds;
    std::unordered_set<std::string> usedTrainNumbers;
    std::size_t nextTrainSeq = 1;

    static NimbyTrainIdAllocator fromDocument(const core::ProjectDocument& doc);

    core::TrainID allocTrainId(const char* prefix);
    std::string allocIndependentNumber(const NimbyPlannedTimetableLine& line, std::size_t legIndex);
    std::string allocUniqueTrainNumber(const std::string& baseCode, int seqHint);
};

/// 为单条 NIMBY 运行线构建全部基底模板列车与全天派生班次（含完整 NimbyTrainSourceMeta）。
void buildPlannedLineTrains(const NimbyPlannedTimetableLine& item,
                            const core::TrainTypeID& typeId,
                            const NimbyTimetableImportOptions& options,
                            NimbyTrainIdAllocator& allocator,
                            std::vector<core::Train>& outTemplates,
                            std::vector<core::Train>& outRuns,
                            const std::vector<core::TrainID>& reuseTplIds = {},
                            const std::vector<core::TrainID>& reuseRunIds = {},
                            const std::function<void(core::TrainRoute&)>& routeTransform = {},
    const NimbyNumberingAssignmentPlan* numberingPlan = nullptr);

/// 为单条 NIMBY 运行线构建基底模板与派生班次并直接追加 CreateTrainCommand 到 MacroCommand。
void appendPlannedLineTrainCommands(
    const NimbyPlannedTimetableLine& item,
    const core::TrainTypeID& typeId,
    const NimbyTimetableImportOptions& options,
    NimbyTrainIdAllocator& allocator,
    app::MacroCommand& macro,
    int* outTemplatesCreated = nullptr,
    int* outDispatchedCreated = nullptr,
    const std::function<void(core::TrainRoute&)>& routeTransform = {},
    const NimbyNumberingAssignmentPlan* numberingPlan = nullptr);

}  // namespace railweave::import
