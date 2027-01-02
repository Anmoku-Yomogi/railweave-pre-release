#pragma once

#include "app/Commands.h"
#include "core/Data.h"
#include "logic/RouteService.h"
#include "logic/TimetableService.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <unordered_set>
#include <vector>

namespace topodia::app {

// ============================================================================
// 列车种别（TrainType）命令
// ============================================================================

class CreateTrainTypeCommand : public EditorCommand {
public:
    explicit CreateTrainTypeCommand(core::TrainType trainType);

    std::string description() const override { return "新建列车种别: " + trainType_.name; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainType trainType_;
};

class ModifyTrainTypeCommand : public EditorCommand {
public:
    explicit ModifyTrainTypeCommand(core::TrainType updated);

    std::string description() const override { return "修改列车种别: " + updated_.name; }
    int commandId() const override { return 502; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;
    bool mergeWith(const EditorCommand* other) override;

private:
    core::TrainType updated_;
    std::optional<core::TrainType> previous_;
};

/// 删除种别，并安全迁移引用它的列车与子种别（promoteChildrenToRoot=true 时子种别升为一级，否则一并迁移或报错）。
class DeleteTrainTypeCommand : public EditorCommand {
public:
    DeleteTrainTypeCommand(core::TrainTypeID targetId,
                           std::optional<core::TrainTypeID> migrateTrainsToId = std::nullopt,
                           bool promoteChildrenToRoot = true);

    std::string description() const override { return "删除列车种别"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainTypeID targetId_;
    std::optional<core::TrainTypeID> migrateTrainsToId_;
    bool promoteChildrenToRoot_ = true;

    std::optional<core::TrainType> removedType_;
    std::vector<std::pair<core::TrainID, core::TrainTypeID>> migratedTrains_;
    std::vector<core::NumberRangeID> affectedRanges_;
    std::vector<core::TrainType> previousChildren_;
};

class ResetDefaultTrainTypesCommand : public EditorCommand {
public:
    ResetDefaultTrainTypesCommand() = default;

    std::string description() const override { return "恢复默认列车种别预设"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    std::unordered_map<core::TrainTypeID, core::TrainType> previousTypes_;
    std::vector<std::pair<core::NumberRangeID, core::TrainTypeID>> clearedRangeBindings_;
};

// ============================================================================
// 列车与路径（Train & TrainRoute）命令
// ============================================================================

class CreateTrainCommand : public EditorCommand {
public:
    explicit CreateTrainCommand(core::Train train);

    std::string description() const override { return "新建列车: " + train_.trainNumber; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::Train train_;
};

/// 普通导入专用。按原始顺序校验与通知，完整车次只归命令或工程一方所有。
class ImportTrainsCommand final : public EditorCommand {
public:
    void addTrain(core::Train&& train);
    std::string description() const override { return "导入列车及其时刻表"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    std::unordered_map<core::TrainID, core::Train> pending_;
    std::vector<core::TrainID> ids_;
    std::optional<core::Train> firstDuplicate_;
    bool applied_ = false;
};

class ModifyTrainCommand : public EditorCommand {
public:
    ModifyTrainCommand(core::TrainID trainId,
                       std::string trainNumber,
                       std::string trainName,
                       core::TrainTypeID trainTypeId,
                       std::string formation,
                       std::string directionLabel);

    std::string description() const override { return "修改列车信息: " + trainNumber_; }
    int commandId() const override { return 602; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;
    bool mergeWith(const EditorCommand* other) override;

private:
    core::TrainID trainId_;
    std::string trainNumber_;
    std::string trainName_;
    core::TrainTypeID trainTypeId_;
    std::string formation_;
    std::string directionLabel_;

    std::string oldNumber_;
    std::string oldName_;
    core::TrainTypeID oldTypeId_;
    std::string oldFormation_;
    std::string oldDirLabel_;
    std::vector<std::pair<core::TrainID, core::TrainTypeID>> oldSyncedChildrenTypes_;
};

class DeleteTrainCommand : public EditorCommand {
public:
    explicit DeleteTrainCommand(core::TrainID trainId);

    std::string description() const override { return "删除列车"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainID trainId_;
    std::optional<core::Train> previous_;
    std::vector<std::pair<core::TrainID, bool>> detachedChildrenSync_;
};

/// 原子替换整趟列车实体（含路径、时刻表、模板派生字段与 NIMBY 溯源元数据）。
class ReplaceTrainCommand : public EditorCommand {
public:
    explicit ReplaceTrainCommand(core::Train newTrain);

    std::string description() const override { return "更新列车: " + newTrain_.trainNumber; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::Train newTrain_;
    std::optional<core::Train> oldTrain_;
};

/// 设置列车的模板模式与基底继承关系（仅作模板、所属基底车次、是否随基底同步、基准时间偏移）。
class SetTrainTemplateOptionsCommand : public EditorCommand {
public:
    SetTrainTemplateOptionsCommand(core::TrainID trainId,
                                   bool isTemplateOnly,
                                   std::optional<core::TrainID> baseTrainId,
                                   bool syncWithBase,
                                   int64_t baseTimeOffsetSeconds);

    std::string description() const override { return "更新列车模板与派生选项"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainID trainId_;
    bool isTemplateOnly_ = false;
    std::optional<core::TrainID> baseTrainId_;
    bool syncWithBase_ = false;
    int64_t baseTimeOffsetSeconds_ = 0;

    bool oldTemplateOnly_ = false;
    std::optional<core::TrainID> oldBaseTrainId_;
    bool oldSyncWithBase_ = false;
    int64_t oldBaseTimeOffsetSeconds_ = 0;
    std::optional<core::Schedule> oldScheduleIfResynced_;
    std::optional<core::TrainTypeID> oldTrainTypeIfResynced_;
};

/// 设置或替换列车运行路径：执行 RouteDiff 对齐并同步保留/清理时刻表，整体可一步撤销。
class SetTrainRouteCommand : public EditorCommand {
public:
    SetTrainRouteCommand(core::TrainID trainId,
                         core::TrainRoute newRoute,
                         bool reconcileSchedule = true,
                         std::string customDesc = {},
                         bool initNewRecordsAsStop = false);

    std::string description() const override {
        return customDesc_.empty() ? "设置列车路径" : customDesc_;
    }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainID trainId_;
    core::TrainRoute newRoute_;
    bool reconcileSchedule_ = true;
    bool initNewRecordsAsStop_ = false;
    std::string customDesc_;

    core::TrainRoute oldRoute_;
    core::Schedule oldSchedule_;
};

class ClearTrainRouteCommand : public EditorCommand {
public:
    explicit ClearTrainRouteCommand(core::TrainID trainId);

    std::string description() const override { return "清空列车路径与时刻"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainID trainId_;
    core::TrainRoute oldRoute_;
    core::Schedule oldSchedule_;
};

/// 区间拆入中间节点（车站/信号场）时，无损展开受影响列车路径与时刻记录。
class MigrateTrainForSectionSplitCommand : public EditorCommand {
public:
    MigrateTrainForSectionSplitCommand(
        core::TrainID trainId,
        core::StationID insertedNodeId,
        std::unordered_map<core::SectionID, std::pair<core::SectionID, core::SectionID>> splitMap,
        core::StopType insertedStopType = core::StopType::Pass);

    std::string description() const override { return "同步迁移列车路径与时刻"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainID trainId_;
    core::StationID insertedNodeId_;
    std::unordered_map<core::SectionID, std::pair<core::SectionID, core::SectionID>> splitMap_;
    core::StopType insertedStopType_ = core::StopType::Pass;

    core::TrainRoute oldRoute_;
    core::Schedule oldSchedule_;
};

// ============================================================================
// 时刻表（Schedule）命令
// ============================================================================

class ModifyScheduleCommand : public EditorCommand {
public:
    ModifyScheduleCommand(core::TrainID trainId,
                          core::Schedule newSchedule,
                          std::string customDesc = {});

    std::string description() const override {
        return customDesc_.empty() ? "修改时刻表" : customDesc_;
    }
    int commandId() const override { return 701; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;
    bool mergeWith(const EditorCommand* other) override;

private:
    core::TrainID trainId_;
    core::Schedule newSchedule_;
    core::Schedule oldSchedule_;
    std::string customDesc_;
    std::vector<std::pair<core::TrainID, core::Schedule>> oldSyncedChildren_;
};

class InitializeScheduleCommand : public EditorCommand {
public:
    InitializeScheduleCommand(core::TrainID trainId, logic::ScheduleInitMode mode);

    std::string description() const override { return "初始化时刻表骨架"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainID trainId_;
    logic::ScheduleInitMode mode_;
    core::Schedule oldSchedule_;
    std::vector<std::pair<core::TrainID, core::Schedule>> oldSyncedChildren_;
};

class ShiftScheduleCommand : public EditorCommand {
public:
    ShiftScheduleCommand(core::TrainID trainId,
                         int64_t deltaSeconds,
                         std::size_t startIdx,
                         std::size_t endIdx);

    std::string description() const override { return "平移列车时刻"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainID trainId_;
    int64_t deltaSeconds_ = 0;
    std::size_t startIdx_ = 0;
    std::size_t endIdx_ = 0;
    core::Schedule oldSchedule_;
    std::vector<std::pair<core::TrainID, core::Schedule>> oldSyncedChildren_;
};

class FillInterpolationCommand : public EditorCommand {
public:
    FillInterpolationCommand(core::TrainID trainId,
                             std::size_t startIdx,
                             std::size_t endIdx);

    std::string description() const override { return "线性插值填充空白时刻"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainID trainId_;
    std::size_t startIdx_ = 0;
    std::size_t endIdx_ = 0;
    core::Schedule oldSchedule_;
    std::vector<std::pair<core::TrainID, core::Schedule>> oldSyncedChildren_;
};

// ============================================================================
// 自定义车次号段（TrainNumberRange）命令与分配器
// ============================================================================

class CreateTrainNumberRangeCommand : public EditorCommand {
public:
    explicit CreateTrainNumberRangeCommand(core::TrainNumberRange range);

    std::string description() const override { return "新建车次号段: " + range_.label; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainNumberRange range_;
};

class ModifyTrainNumberRangeCommand : public EditorCommand {
public:
    explicit ModifyTrainNumberRangeCommand(core::TrainNumberRange updated);

    std::string description() const override { return "修改车次号段: " + updated_.label; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::TrainNumberRange updated_;
    std::optional<core::TrainNumberRange> previous_;
};

class DeleteTrainNumberRangeCommand : public EditorCommand {
public:
    explicit DeleteTrainNumberRangeCommand(core::NumberRangeID rangeId);

    std::string description() const override { return "删除车次号段"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::NumberRangeID rangeId_;
    std::optional<core::TrainNumberRange> previous_;
    std::vector<core::NumberRangeID> reparentedChildIds_;
};

// ============================================================================
// 便利构建器：默认种别/号段预设、号段分配、时间段批量生成、复制/反向复制列车
// ============================================================================

std::vector<core::TrainType> defaultTrainTypePresets();
std::vector<core::TrainNumberRange> defaultTrainNumberRanges();

enum class TrainNumberParity { Any, Odd, Even };

class RenumberTrainCommand : public EditorCommand {
public:
    RenumberTrainCommand(core::TrainID id, std::string number)
        : trainId_(std::move(id)), newTrainNumber_(std::move(number)) {}
    std::string description() const override { return "修改车次号 " + newTrainNumber_; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;
private:
    core::TrainID trainId_;
    std::string newTrainNumber_, previousTrainNumber_;
};

struct BatchRenumberFilter {
    std::optional<core::LineID> lineId;
    std::string nimbyScheduleId;
    std::optional<core::TrainTypeID> trainTypeId;
    std::string directionLabel;
    std::unordered_set<core::TrainID> excludedTrainIds;
};

struct BatchRenumberOptions {
    core::NumberRangeID numberRangeId;
    TrainNumberParity parity = TrainNumberParity::Any;
    std::optional<int> stepOverride;
};

struct BatchRenumberItem {
    core::TrainID trainId;
    std::string trainName, trainTypeName, directionLabel;
    std::optional<core::ServiceTime> firstDeparture;
    std::string oldTrainNumber, newTrainNumber;
    bool excluded = false, changed = false;
    std::string issue;
};

struct BatchRenumberPlan {
    std::vector<BatchRenumberItem> items;
    std::size_t eligibleCount = 0, excludedCount = 0, changedCount = 0;
    std::size_t shortageCount = 0, remainingCapacity = 0;
    std::vector<std::string> issues;
    bool hasBlockingIssues() const { return shortageCount || !issues.empty(); }
};

BatchRenumberPlan buildBatchRenumberPlan(const core::ProjectDocument& doc,
    const BatchRenumberFilter& filter, const BatchRenumberOptions& options);
core::OperationResult<std::unique_ptr<MacroCommand>> buildBatchRenumberCommand(
    const core::ProjectDocument& doc, const BatchRenumberPlan& plan);

struct TrainNumberAllocation {
    std::vector<std::string> numbers;
    std::size_t shortageCount = 0;
    std::size_t remainingCapacity = 0;
};

TrainNumberAllocation scanTrainNumbers(
    const core::TrainNumberRange& range, const std::unordered_set<std::string>& reserved,
    std::size_t count, TrainNumberParity parity = TrainNumberParity::Any,
    std::optional<int> stepOverride = {});

std::string formatTrainNumberInRange(const core::TrainNumberRange& range, int num);
std::string formatTrainNumberRangeDisplay(const core::TrainNumberRange& range);

/// 按多层级树形先序排列所有车次号段（顶层按前缀/起止排序，子号段紧随其父号段之后）。
std::vector<const core::TrainNumberRange*> sortedNumberRangesHierarchical(
    const core::ProjectDocument& doc);

/// 生成带缩进前缀的多层级号段展示文案（例如 "  └ K1-K199 / 快速"）。
std::string formatTrainNumberRangeTreeLabel(const core::ProjectDocument& doc,
                                            const core::TrainNumberRange& range);

/// 从指定号段中按顺序扫描并分配 count 个尚未被现有列车占用的车次号。
core::OperationResult<std::vector<std::string>> allocateUnusedTrainNumbers(
    const core::ProjectDocument& doc,
    const core::NumberRangeID& rangeId,
    std::size_t count,
    std::optional<int> stepOverride = std::nullopt);

enum class BatchNumberingMode {
    SequentialFromBase,  ///< 基底车次末尾数字顺延 (+1)
    FromNumberRange,     ///< 使用自定义号段分配未占用车次号
    CustomPrefix         ///< 自定义前缀 + 起始编号 + 步长
};

/// 根据起止时刻与发车间隔批量生成子车次（支持设为仅模板、顺延车次号、随基底停站同步）。
core::OperationResult<std::unique_ptr<MacroCommand>> buildBatchGenerateByTimeRangeCommand(
    const core::ProjectDocument& doc,
    const core::TrainID& baseTrainId,
    core::ServiceTime startTime,
    core::ServiceTime endTime,
    int64_t intervalSeconds,
    BatchNumberingMode numberingMode,
    const std::vector<core::TrainID>& generatedTrainIds,
    const core::NumberRangeID& numberRangeId = {},
    const std::string& customPrefix = {},
    int customStartSeq = 1,
    int seqStep = 1,
    bool markBaseAsTemplateOnly = false,
    bool syncChildrenWithBase = true,
    bool linkToBase = true);  ///< false 时独立复制，不标记原车，也不保留基底关系。

/// 复制单趟列车（生成新 TrainID、新 occurrenceId 集合，可选平移 deltaSeconds）。
core::OperationResult<core::Train> buildDuplicatedTrain(
    const core::Train& source,
    const core::TrainID& newTrainId,
    const std::string& newTrainNumber,
    int64_t deltaSeconds = 0);

/// 构造批量复制列车的复合命令（每间隔 intervalSeconds 生成一趟，车次号递增）。
std::unique_ptr<MacroCommand> buildBatchDuplicateTrainsCommand(
    const core::Train& source,
    const std::vector<core::TrainID>& newTrainIds,
    const std::vector<std::string>& newTrainNumbers,
    int64_t intervalSeconds);

/// 构造反向复制列车（通过 RouteService::reverseRoute 生成反向路径）。
core::OperationResult<std::unique_ptr<EditorCommand>> buildReverseDuplicateTrainCommand(
    const core::ProjectDocument& doc,
    const core::Train& source,
    const core::TrainID& newTrainId,
    const std::string& newTrainNumber,
    bool mirrorClearedSchedule = true);

}  // namespace topodia::app
