#pragma once

#include "core/Data.h"
#include "logic/StationYardTemplates.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace topodia::app {

/// 统一命令基类（纯 C++17，不依赖 Qt）。
class EditorCommand {
public:
    /// 普通失败必须保持文档不变且允许重试。若无法保证，返回此错误并停止后续写入。
    static constexpr const char* kRecoveryFailed = "COMMAND_RECOVERY_FAILED";

    virtual ~EditorCommand() = default;

    virtual std::string description() const = 0;
    virtual int commandId() const { return -1; }

    virtual core::OperationResult<void> execute(core::ProjectDocument& doc) = 0;
    virtual core::OperationResult<void> undo(core::ProjectDocument& doc) = 0;

    /// 支持连续同类微调（如拖动车站/控制点）合并为单步撤销。
    virtual bool mergeWith(const EditorCommand* other) {
        (void)other;
        return false;
    }

    const std::vector<core::DataChangedEvent>& events() const { return events_; }
    const std::vector<core::DataChangedEvent>& undoEvents() const { return undoEvents_; }

protected:
    std::vector<core::DataChangedEvent> events_;
    std::vector<core::DataChangedEvent> undoEvents_;
};

/// 复合命令：正序执行所有子命令，逆序撤回，支持失败回滚。
class MacroCommand : public EditorCommand {
public:
    explicit MacroCommand(std::string desc);

    void addCommand(std::unique_ptr<EditorCommand> cmd);
    bool isEmpty() const { return children_.empty(); }
    std::size_t size() const { return children_.size(); }

    std::string description() const override { return description_; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::OperationResult<void> compensate(core::ProjectDocument& doc, std::size_t failedIndex,
                                           bool undoing, core::OperationResult<void> failure);
    std::string description_;
    std::vector<std::unique_ptr<EditorCommand>> children_;
};

// ============================================================================
// 车站命令
// ============================================================================

class CreateStationCommand : public EditorCommand {
public:
    CreateStationCommand(core::Station station,
                         core::LayoutID activeLayoutId,
                         core::Point2D pos);

    std::string description() const override { return "创建车站: " + station_.name; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::Station station_;
    core::LayoutID activeLayoutId_;
    core::Point2D pos_;
    std::vector<core::LayoutID> modifiedLayoutIds_;
};

struct StationTrackUsageRef {
    core::TrainID trainId;
    std::string trainNumber;
    core::OccurrenceID occurrenceId;
    core::StopType stopType = core::StopType::None;
};

std::vector<StationTrackUsageRef> collectStationTrackUsages(
    const core::ProjectDocument& doc, const core::StationID& stationId,
    const core::StationTrackID& trackId);

struct BatchApplyYardTemplatesSummary {
    int updatedStationCount = 0;
    int skippedExistingYardCount = 0;
    int skippedUnconfiguredLevelCount = 0;
};

std::unique_ptr<MacroCommand> buildBatchApplyStationYardTemplatesCommand(
    const core::ProjectDocument& doc,
    const core::LayoutID& layoutId,
    const std::unordered_map<int, const logic::StationYardTemplate*>& templateByLevel,
    BatchApplyYardTemplatesSummary* outSummary = nullptr, bool applyPlatformAppearances = false);

using TrackReassignments = std::unordered_map<core::StationTrackID, std::optional<core::StationTrackID>>;

class UpdateStationYardCommand : public EditorCommand {
public:
    UpdateStationYardCommand(core::Station updatedStation, TrackReassignments deletedTrackReassignments,
                             bool syncPlatformTextOnReassign = true);
    std::string description() const override { return "编辑站内股道"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::Station updated_;
    TrackReassignments reassignments_;
    bool syncText_;
    std::optional<core::Station> previous_;
    std::unordered_map<core::TrainID, core::Schedule> previousSchedules_;
};

class ModifyStationCommand : public EditorCommand {
public:
    explicit ModifyStationCommand(core::Station updated);

    std::string description() const override { return "修改车站属性: " + updated_.name; }
    int commandId() const override { return 102; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;
    bool mergeWith(const EditorCommand* other) override;

private:
    core::Station updated_;
    std::optional<core::Station> previous_;
};

class RemapStationSectionRefsCommand : public EditorCommand {
public:
    RemapStationSectionRefsCommand(core::StationID stationId,
                                   std::unordered_map<core::SectionID, core::SectionID> sectionMap,
                                   std::string customDesc = {});
    RemapStationSectionRefsCommand(core::StationID stationId, core::SectionID oldSectionId,
                                   core::SectionID newSectionId, std::string customDesc = {});
    std::string description() const override { return description_; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::StationID stationId_;
    std::unordered_map<core::SectionID, core::SectionID> sectionMap_;
    std::string description_;
    std::optional<core::Station> previous_;
    bool applied_ = false;
};

class MoveStationCommand : public EditorCommand {
public:
    MoveStationCommand(core::LayoutID layoutId,
                       std::unordered_map<core::StationID, core::Point2D> newPositions,
                       std::string customDesc = {});

    std::string description() const override;
    int commandId() const override { return 103; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;
    bool mergeWith(const EditorCommand* other) override;

private:
    core::LayoutID layoutId_;
    std::unordered_map<core::StationID, core::Point2D> newPositions_;
    std::unordered_map<core::StationID, core::Point2D> oldPositions_;
    std::string customDesc_;
};

class MoveStationLabelCommand : public EditorCommand {
public:
    MoveStationLabelCommand(core::LayoutID layoutId,
                            core::StationID stationId,
                            core::Offset2D newOffset);

    std::string description() const override { return "调整车站标签位置"; }
    int commandId() const override { return 104; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;
    bool mergeWith(const EditorCommand* other) override;

private:
    core::LayoutID layoutId_;
    core::StationID stationId_;
    core::Offset2D newOffset_;
    core::Offset2D oldOffset_;
};

class BatchMoveStationLabelsCommand : public EditorCommand {
public:
    BatchMoveStationLabelsCommand(
        core::LayoutID layoutId,
        std::vector<std::pair<core::StationID, core::Offset2D>> moves,
        std::string customDesc = {});

    std::string description() const override {
        return customDesc_.empty() ? "批量调整车站标签位置" : customDesc_;
    }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LayoutID layoutId_;
    std::vector<std::pair<core::StationID, core::Offset2D>> moves_;
    std::vector<std::pair<core::StationID, core::Offset2D>> oldOffsets_;
    std::string customDesc_;
};

class AutoLayoutStationLabelsCommand : public EditorCommand {
public:
    AutoLayoutStationLabelsCommand(core::LayoutID layoutId,
                                   std::vector<core::StationID> targetStationIds);
    std::string description() const override { return "站名防重叠排版"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LayoutID layoutId_;
    std::vector<core::StationID> targetStationIds_;
    std::unique_ptr<EditorCommand> moves_;
};

class SetStationVisibleCommand : public EditorCommand {
public:
    SetStationVisibleCommand(core::LayoutID layoutId,
                             core::StationID stationId,
                             bool visible);

    std::string description() const override {
        return visible_ ? "在当前布局显示车站" : "在当前布局隐藏车站";
    }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LayoutID layoutId_;
    core::StationID stationId_;
    bool visible_ = true;
    bool oldVisible_ = true;
};

class SetStationLockedCommand : public EditorCommand {
public:
    SetStationLockedCommand(core::LayoutID layoutId,
                            core::StationID stationId,
                            bool locked);

    std::string description() const override {
        return locked_ ? "锁定车站坐标" : "解锁车站坐标";
    }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LayoutID layoutId_;
    core::StationID stationId_;
    bool locked_ = false;
    bool oldLocked_ = false;
};

class ModifyStationLevelConfigCommand : public EditorCommand {
public:
    explicit ModifyStationLevelConfigCommand(core::StationLevelConfig newConfig);

    std::string description() const override { return "修改车站规模等级名称"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::StationLevelConfig newConfig_;
    core::StationLevelConfig oldConfig_;
};

class ModifyProjectEditorDefaultsCommand : public EditorCommand {
public:
    explicit ModifyProjectEditorDefaultsCommand(core::ProjectEditorDefaults newDefaults);

    std::string description() const override { return "修改工程默认编辑配置"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::ProjectEditorDefaults newDefaults_;
    core::ProjectEditorDefaults oldDefaults_;
};

class ModifyNimbySyncBindingCommand : public EditorCommand {
public:
    explicit ModifyNimbySyncBindingCommand(core::NimbySyncBinding newBinding);

    std::string description() const override { return "更新 NIMBY 存档同步绑定"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::NimbySyncBinding newBinding_;
    core::NimbySyncBinding oldBinding_;
};

// ============================================================================
// 区间命令
// ============================================================================

class CreateSectionCommand : public EditorCommand {
public:
    CreateSectionCommand(core::Section section,
                         core::LayoutID activeLayoutId,
                         double parallelOffset = 0.0,
                         std::string color = "#E60033",
                         std::vector<core::Point2D> waypoints = {});

    std::string description() const override { return "创建区间"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::Section section_;
    core::LayoutID activeLayoutId_;
    double parallelOffset_ = 0.0;
    std::string color_;
    std::vector<core::Point2D> waypoints_;
    std::vector<core::LayoutID> modifiedLayoutIds_;
    std::vector<std::tuple<core::LayoutID, core::SectionID, double>> previousPeerOffsets_;
};

/// 按无向站对自动重排平行区间偏移（消除视觉重叠，单线退化时归零居中，增删平行线时对称居中）。
class RebalanceParallelSectionsCommand : public EditorCommand {
public:
    RebalanceParallelSectionsCommand(core::StationID stationA,
                                     core::StationID stationB,
                                     double spacing = 8.0,
                                     bool forceRecenterSingle = true,
                                     bool forceRecenterGroup = true);

    std::string description() const override { return "重排平行区间视觉偏移"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::StationID stationA_;
    core::StationID stationB_;
    double spacing_ = 8.0;
    bool forceRecenterSingle_ = true;
    bool forceRecenterGroup_ = true;
    std::vector<std::tuple<core::LayoutID, core::SectionID, double>> previousOffsets_;
};

class DeleteSectionRawCommand : public EditorCommand {
public:
    explicit DeleteSectionRawCommand(core::SectionID sectionId);

    std::string description() const override { return "删除区间"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::SectionID sectionId_;
    std::optional<core::Section> previous_;
    std::unordered_map<core::LayoutID, core::SectionLayout> previousLayouts_;
    std::vector<core::Station> prevStationTransitions_;
};

class ModifySectionCommand : public EditorCommand {
public:
    explicit ModifySectionCommand(core::Section updated);

    std::string description() const override { return "修改区间属性"; }
    int commandId() const override { return 202; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;
    bool mergeWith(const EditorCommand* other) override;

private:
    core::Section updated_;
    std::optional<core::Section> previous_;
    std::vector<core::Station> prevStationTransitions_;
};

class ChangeSectionNetCommand : public EditorCommand {
public:
    ChangeSectionNetCommand(core::SectionID sectionId, core::SectionNetID targetNetId);

    std::string description() const override { return "更改区间所属 SectionNet"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::SectionID sectionId_;
    core::SectionNetID targetNetId_;
    core::SectionNetID oldNetId_;
};

class FlipSectionDirectionCommand : public EditorCommand {
public:
    explicit FlipSectionDirectionCommand(core::SectionID sectionId);

    std::string description() const override { return "反转区间方向"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::SectionID sectionId_;
    core::SectionDirection oldDir_ = core::SectionDirection::Bidirectional;
    std::vector<core::Station> prevStationTransitions_;
};

class ModifySectionLayoutCommand : public EditorCommand {
public:
    ModifySectionLayoutCommand(core::LayoutID layoutId,
                               core::SectionID sectionId,
                               core::SectionLayout newLayout,
                               std::string customDesc = {});

    std::string description() const override {
        return customDesc_.empty() ? "修改区间图形布局" : customDesc_;
    }
    int commandId() const override { return 205; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;
    bool mergeWith(const EditorCommand* other) override;

private:
    core::LayoutID layoutId_;
    core::SectionID sectionId_;
    core::SectionLayout newLayout_;
    core::SectionLayout oldLayout_;
    bool hadOldLayout_ = false;
    std::string customDesc_;
};

// ============================================================================
// SectionNet 命令
// ============================================================================

class CreateSectionNetCommand : public EditorCommand {
public:
    explicit CreateSectionNetCommand(core::SectionNet net);

    std::string description() const override { return "新建 SectionNet: " + net_.name; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::SectionNet net_;
};

class ModifySectionNetCommand : public EditorCommand {
public:
    explicit ModifySectionNetCommand(core::SectionNet updated);

    std::string description() const override { return "修改 SectionNet: " + updated_.name; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::SectionNet updated_;
    std::optional<core::SectionNet> previous_;
};

class DeleteSectionNetCommand : public EditorCommand {
public:
    explicit DeleteSectionNetCommand(core::SectionNetID netId);

    std::string description() const override { return "删除 SectionNet"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::SectionNetID netId_;
    std::optional<core::SectionNet> previous_;
};

// ============================================================================
// 逻辑线路（Line）命令
// ============================================================================

/// 为新建逻辑线路挑选一个与当前工程已有线路标志色不重复的醒目颜色（#RRGGBB）。
std::string pickNextDistinctLineColor(const core::ProjectDocument& doc,
                                      const core::LayoutID& activeLayoutId);

class CreateLineCommand : public EditorCommand {
public:
    CreateLineCommand(core::Line line,
                      core::LayoutID activeLayoutId,
                      std::string color = "",
                      double width = 3.0);

    std::string description() const override { return "创建线路: " + line_.name; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::Line line_;
    core::LayoutID activeLayoutId_;
    std::string color_;
    std::string resolvedColor_;
    double width_ = 3.0;
    std::vector<core::LayoutID> modifiedLayoutIds_;
};

class EditLineCommand : public EditorCommand {
public:
    explicit EditLineCommand(core::Line updated);

    std::string description() const override { return "编辑线路: " + updated_.name; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::Line updated_;
    std::optional<core::Line> previous_;
};

class DeleteLineCommand : public EditorCommand {
public:
    explicit DeleteLineCommand(core::LineID lineId);

    std::string description() const override { return "删除线路"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LineID lineId_;
    std::optional<core::Line> previous_;
    std::unordered_map<core::LayoutID, core::LineLayout> previousLayouts_;
    std::unordered_map<core::LineID, std::optional<core::LineID>> clearedChildParents_;
};

class ModifyLineLayoutCommand : public EditorCommand {
public:
    ModifyLineLayoutCommand(core::LayoutID layoutId,
                            core::LineID lineId,
                            core::LineLayout updated);

    std::string description() const override { return "修改线路样式"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LayoutID layoutId_;
    core::LineID lineId_;
    core::LineLayout updated_;
    core::LineLayout oldLayout_;
    bool hadOld_ = false;
};

// ============================================================================
// 多布局（NetworkLayout）命令
// ============================================================================

class CreateLayoutCommand : public EditorCommand {
public:
    explicit CreateLayoutCommand(core::NetworkLayout layout);

    std::string description() const override { return "创建布局: " + layout_.name; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::NetworkLayout layout_;
};

class ModifyLayoutCommand : public EditorCommand {
public:
    ModifyLayoutCommand(core::LayoutID layoutId,
                        std::string newName,
                        core::NewEntityPolicy newPolicy,
                        core::LayoutConfig newConfig);

    std::string description() const override { return "修改布局属性: " + newName_; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LayoutID layoutId_;
    std::string newName_;
    core::NewEntityPolicy newPolicy_ = core::NewEntityPolicy::AutoAdd;
    core::LayoutConfig newConfig_;

    std::string oldName_;
    core::NewEntityPolicy oldPolicy_ = core::NewEntityPolicy::AutoAdd;
    core::LayoutConfig oldConfig_;
};

class DeleteLayoutCommand : public EditorCommand {
public:
    explicit DeleteLayoutCommand(core::LayoutID layoutId);

    std::string description() const override { return "删除布局"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LayoutID layoutId_;
    std::optional<core::NetworkLayout> previous_;
};

class AddStationToLayoutCommand : public EditorCommand {
public:
    AddStationToLayoutCommand(core::LayoutID layoutId, core::StationLayout stationLayout);

    std::string description() const override { return "添加车站到当前布局"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LayoutID layoutId_;
    core::StationLayout stationLayout_;
    std::optional<core::StationLayout> previous_;
};

class RemoveStationFromLayoutCommand : public EditorCommand {
public:
    RemoveStationFromLayoutCommand(core::LayoutID layoutId, core::StationID stationId);

    std::string description() const override { return "从当前布局移除车站"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LayoutID layoutId_;
    core::StationID stationId_;
    std::optional<core::StationLayout> previous_;
};

class AddSectionToLayoutCommand : public EditorCommand {
public:
    AddSectionToLayoutCommand(core::LayoutID layoutId, core::SectionLayout sectionLayout);

    std::string description() const override { return "添加区间到当前布局"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LayoutID layoutId_;
    core::SectionLayout sectionLayout_;
    std::optional<core::SectionLayout> previous_;
};

class RemoveSectionFromLayoutCommand : public EditorCommand {
public:
    RemoveSectionFromLayoutCommand(core::LayoutID layoutId, core::SectionID sectionId);

    std::string description() const override { return "从当前布局移除区间"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::LayoutID layoutId_;
    core::SectionID sectionId_;
    std::optional<core::SectionLayout> previous_;
};

// ============================================================================
// 运行图视图配置（DiagramConfig）命令
// ============================================================================

class CreateDiagramConfigCommand : public EditorCommand {
public:
    explicit CreateDiagramConfigCommand(core::DiagramConfig config);

    std::string description() const override { return "新建运行图视图: " + config_.name; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::DiagramConfig config_;
};

class ModifyDiagramConfigCommand : public EditorCommand {
public:
    explicit ModifyDiagramConfigCommand(core::DiagramConfig updated);

    std::string description() const override { return "修改运行图视图: " + updated_.name; }
    int commandId() const override { return 402; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;
    bool mergeWith(const EditorCommand* other) override;

private:
    core::DiagramConfig updated_;
    std::optional<core::DiagramConfig> previous_;
};

class DeleteDiagramConfigCommand : public EditorCommand {
public:
    explicit DeleteDiagramConfigCommand(core::DiagramID diagramId);

    std::string description() const override { return "删除运行图视图"; }
    core::OperationResult<void> execute(core::ProjectDocument& doc) override;
    core::OperationResult<void> undo(core::ProjectDocument& doc) override;

private:
    core::DiagramID diagramId_;
    std::optional<core::DiagramConfig> previous_;
};

// ============================================================================
// 级联删除与便利复合命令构造器
// ============================================================================

struct DeletionImpact {
    std::vector<core::SectionID> affectedSectionIds;
    std::vector<core::LineID> affectedLineIds;
    std::vector<core::TrainID> affectedTrainIds;
};

DeletionImpact inspectStationDeletionImpact(const core::ProjectDocument& doc,
                                            const core::StationID& stationId);

DeletionImpact inspectSectionDeletionImpact(const core::ProjectDocument& doc,
                                            const core::SectionID& sectionId);

struct StationDowngradeImpact {
    std::vector<core::TrainID> endpointTrainIds;  // 以该站为始发/终到站的车次（阻断降级）
    std::vector<core::TrainID> stoppingTrainIds;  // 仅中途停靠该站的车次（可转为通过）
};

StationDowngradeImpact inspectStationDowngradeImpact(const core::ProjectDocument& doc,
                                                     const core::StationID& stationId);

struct StationKindConversionImpact {
    std::vector<core::TrainID> endpointTrainIds;       // 以该节点为始发/终到站的车次（转信号场时阻断）
    std::vector<core::TrainID> stoppingTrainIds;       // 中途停靠该节点的车次（转信号场时可转为通过）
    std::vector<core::TrainID> illegalTransitTrainIds; // 非锚点穿行且转库后无法通过 AutoTransit 的车次（转库时阻断）
    std::vector<core::TrainID> trackReferenceTrainIds; // 时刻表引用该节点股道 trackId 的车次（转信号场时清理）
};

StationKindConversionImpact inspectStationKindConversionImpact(
    const core::ProjectDocument& doc,
    const core::StationID& stationId,
    core::StationKind targetKind);

/// 支持普通车站、独立信号场、列车所三类节点六方向安全互转（一步可撤销）。
core::OperationResult<std::unique_ptr<MacroCommand>> buildConvertStationKindCommand(
    const core::ProjectDocument& doc,
    const core::StationID& stationId,
    core::StationKind targetKind,
    int upgradedStationLevel = 0,
    bool convertStoppingTrainsToPass = false);

/// 根据当前路网拓扑为逻辑线路填充或清空逐跳对向复线（reverseSectionIds）。
void populateLineReverseSections(const core::RailwayNetwork& net,
                                 core::Line& line,
                                 bool includeReverse);

/// 彻底删除车站（级联删除关联区间、清理受影响列车路径、线路引用及全部布局记录）。
std::unique_ptr<MacroCommand> buildCascadeDeleteStationCommand(
    const core::ProjectDocument& doc,
    const core::StationID& stationId,
    bool clearAffectedTrains = true);

/// 彻底删除区间（清理受影响列车路径、线路引用及全部布局记录）。
std::unique_ptr<MacroCommand> buildCascadeDeleteSectionCommand(
    const core::ProjectDocument& doc,
    const core::SectionID& sectionId,
    bool deleteAffectedLines = false,
    bool clearAffectedTrains = true);

enum class DoubleTrackHandedness {
    Left = 0,
    Right = 1
};

/// 计算指定单/双向区间在给定复线默认方向（左行/右行）下的标准横向偏移。
inline double doubleTrackOffsetForDirection(core::SectionDirection dir,
                                            DoubleTrackHandedness handedness,
                                            double halfSpacing = 4.0) {
    const double fwdSign = (handedness == DoubleTrackHandedness::Left) ? -1.0 : 1.0;
    if (dir == core::SectionDirection::ForwardOnly) return fwdSign * halfSpacing;
    if (dir == core::SectionDirection::BackwardOnly) return -fwdSign * halfSpacing;
    return 0.0;
}

/// 一步创建对向双线（ForwardOnly + BackwardOnly，带默认对称平行偏移）。
std::unique_ptr<MacroCommand> buildCreateDoubleTrackCommand(
    const core::ProjectDocument& doc,
    const core::StationID& fromStationId,
    const core::StationID& toStationId,
    const core::SectionNetID& sectionNetId,
    const core::SectionID& forwardSectionId,
    const core::SectionID& backwardSectionId,
    const std::string& baseName,
    std::optional<core::Duration> baseRunTime,
    const core::LayoutID& activeLayoutId,
    DoubleTrackHandedness handedness = DoubleTrackHandedness::Right);

/// 在既有区间中间插入新车站并自动拆分该区间及更新关联线路。
std::unique_ptr<MacroCommand> buildSplitSectionWithStationCommand(
    const core::ProjectDocument& doc,
    const core::SectionID& targetSectionId,
    const core::StationID& newStationId,
    const std::string& newStationName,
    const core::Point2D& pos,
    const core::SectionID& leftSectionId,
    const core::SectionID& rightSectionId,
    const core::LayoutID& activeLayoutId,
    int newStationLevel = 0);

struct SplitSectionIdsSpec {
    core::SectionID targetSectionId;
    core::SectionID leftSectionId;
    core::SectionID rightSectionId;
};

/// 将两站间选中的 1~K 条（或全部）平行区间统一拆入同一座新建独立信号场，自动更新线路、列车路径时刻与端点进路引用。
core::OperationResult<std::unique_ptr<MacroCommand>> buildSplitSectionsWithSignalBoxCommand(
    const core::ProjectDocument& doc,
    const std::vector<SplitSectionIdsSpec>& specs,
    const core::StationID& signalBoxId,
    const std::string& signalBoxName,
    std::optional<core::Point2D> explicitPos,
    const core::LayoutID& activeLayoutId);

enum class TrackConvertMode {
    Bidirectional = 0,
    ForwardOnly = 1,
    BackwardOnly = 2,
    DoubleTrack = 3
};

/// 批量修改/转换选中区间的单复线制式、方向、所属 SectionNet 与运行时间，同步迁移两端节点进路限制。
core::OperationResult<std::unique_ptr<MacroCommand>> buildConvertSectionGroupCommand(
    const core::ProjectDocument& doc,
    const std::vector<core::SectionID>& sectionIds,
    TrackConvertMode mode,
    const core::SectionNetID& targetNetId,
    std::optional<core::Duration> overrideRunTime,
    const std::optional<core::StationID>& preferredStart,
    const core::LayoutID& activeLayoutId,
    const std::function<core::SectionID()>& allocateSectionId,
    DoubleTrackHandedness handedness = DoubleTrackHandedness::Right);

/// 克隆选中车站及其内部连接区间（复制粘贴便利功能）。
std::unique_ptr<MacroCommand> buildPasteSelectionCommand(
    const core::ProjectDocument& doc,
    const core::LayoutID& activeLayoutId,
    const std::vector<core::StationID>& sourceStationIds,
    const std::unordered_map<core::StationID, core::StationID>& newStationIds,
    const std::unordered_map<core::SectionID, core::SectionID>& newSectionIds,
    const core::Offset2D& pasteOffset = {40.0, 40.0});

}  // namespace topodia::app
