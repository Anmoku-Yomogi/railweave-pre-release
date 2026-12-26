#pragma once

#include "app/Commands.h"
#include "core/Data.h"
#include "import/NimbySaveStationImporter.h"
#include "import/NimbySaveTimetableImporter.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace railweave::import {

/// 增量同步四态差异分类。
enum class SyncDiffCategory {
    Added,
    Modified,
    Unchanged,
    RemovedInSave
};

/// 单个车站的差异比对项。
struct NimbyStationDiffItem {
    std::string nimbyId;
    core::StationID stationId;
    SyncDiffCategory category = SyncDiffCategory::Unchanged;
    bool selected = false;
    std::string oldName;
    std::string newName;
    std::string oldShortName;
    std::string newShortName;
    int oldLevel = 0;
    int newLevel = 0;
    std::string changeSummary;
    std::size_t stationPlanIndex = static_cast<std::size_t>(-1);
};

/// 检测既有直连区间 A—B 在新存档中被新站 C 拆分为 A—C—B 的无损拆分建议。
struct NimbySplitSectionProposal {
    core::SectionID existingSectionId;
    core::StationID endpointA;
    core::StationID endpointB;
    core::StationID insertedStationId;
    std::string insertedStationName;
    bool selected = true;
    std::string summary;
};

enum class NimbyDispatchMatchState { Preserved, NewDispatch, Ambiguous };

struct NimbyDispatchCandidateInfo {
    core::TrainID trainId;
    std::string trainNumber, trainName;
    int legIndex = 0;
    std::string operatingGroupId;
    int operatingEntryIndex = -1, operatingStackedIndex = -1;
    int64_t operatingOrderId = 0, baselineDepartureSec = 0;
};

struct NimbyDispatchMatchEntry {
    int legIndex = 0;
    std::size_t dispatchListIndex = 0;
    std::string matchKey;
    NimbyDispatchMatchState state = NimbyDispatchMatchState::NewDispatch;
    core::TrainID matchedTrainId;
    std::string preservedTrainNumber, assignedTrainNumber;
    int64_t newDepartureSec = 0;
    std::vector<NimbyDispatchCandidateInfo> candidateExistingTrains;
    std::string matchReason = "新增班次";
};

struct NimbySyncNumberingOptions {
    // 空 ID 表示已明确选择作为新增班次。
    std::unordered_map<std::string, core::TrainID> ambiguousResolutions;
    NimbyNumberingConfigSet numberingConfig;
};

/// 单条运行线时刻表的差异比对项。
struct NimbyTimetableDiffItem {
    std::string scheduleId;
    std::string lineId;
    std::string lineName;
    std::string lineCode;
    SyncDiffCategory category = SyncDiffCategory::Unchanged;
    bool selected = false;
    std::string changeSummary;
    std::vector<core::TrainID> matchedTemplateTrainIds;
    std::vector<core::TrainID> matchedDerivedTrainIds;
    std::vector<NimbyDispatchMatchEntry> dispatchMatches;
    std::vector<core::TrainID> removedTrainIds;
    std::size_t preservedCount = 0, newDispatchCount = 0, ambiguousCount = 0, removedDispatchCount = 0;
    std::size_t timetablePlanIndex = static_cast<std::size_t>(-1);
};

/// 完整的 NIMBY Rails 存档四态差异增量同步预演计划。
struct NimbySyncDiffPlan {
    std::string savePath;
    std::string saveRelease;
    std::string saveFingerprint;
    NimbyImportPlan stationPlan;
    NimbyTimetableImportPlan timetablePlan;
    std::unordered_map<core::SectionID, core::SectionNetID> previewSectionNetById;
    std::vector<NimbyStationDiffItem> stationItems;
    std::vector<NimbySplitSectionProposal> splitProposals;
    std::vector<NimbyTimetableDiffItem> timetableItems;

    NimbySyncNumberingOptions numberingOptions;
    NimbyNumberingAssignmentPlan numberingPlan;
    std::unordered_map<std::string, NimbyLegNumberingRule> inferredRules;

    std::size_t addedStationCount = 0;
    std::size_t modifiedStationCount = 0;
    std::size_t removedStationCount = 0;
    std::size_t addedSectionPairCount = 0;
    std::size_t splitProposalCount = 0;
    std::size_t addedLineCount = 0;
    std::size_t modifiedLineCount = 0;
    std::size_t removedLineCount = 0;

    std::size_t totalChangesCount() const {
        return addedStationCount + modifiedStationCount + removedStationCount +
               addedSectionPairCount + splitProposalCount +
               addedLineCount + modifiedLineCount + removedLineCount;
    }
};

/// 纯 C++17 NIMBY Rails 存档四态差异比对与增量同步命令构建引擎（零 Qt 依赖）。
class NimbySaveSyncDiff {
public:
    /// 对比当前工程文档与解析后的 NIMBY 存档，生成车站、区间拆分与运行线四态差异计划。
    static NimbySyncDiffPlan buildSyncDiffPlan(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const NimbySaveParseResult& parsedSave,
        const NimbyStationImportOptions& stationOpts = {},
        const NimbyTimetableImportOptions& timetableOpts = {},
        const std::string& savePath = {},
        const NimbySyncNumberingOptions& numbering = {},
        const std::unordered_map<core::StationID, bool>& stationOverrides = {});

    /// 勾选、人工绑定或号段规则变化后，仅重算班次和号码。
    static void refreshDispatchPlan(const core::ProjectDocument& doc, NimbySyncDiffPlan& plan,
                                    const NimbyTimetableImportOptions& options = {});

    /// 根据用户勾选后的差异计划构建单步可撤销原子 MacroCommand。
    static std::unique_ptr<app::MacroCommand> buildIncrementalSyncCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const NimbySyncDiffPlan& diffPlan,
        const NimbyStationImportOptions& stationOpts = {},
        const NimbyTimetableImportOptions& timetableOpts = {},
        const std::string& savePath = {},
        bool updateBinding = true,
        bool autoWatchSave = false,
        const std::optional<NimbySyncNumberingOptions>& numbering = {},
        std::vector<std::string>* issues = nullptr);
};

}  // namespace railweave::import
