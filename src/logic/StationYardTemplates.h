#pragma once

#include "core/Data.h"

namespace railweave::logic {

enum class StationYardTemplateTargetKind {
    Station = 0,
    Depot = 1,
    Both = 2,
};

enum class StationYardTemplateWiringRole {
    MainForward = 0,        ///< 正向正线（左进右出）
    MainBackward,           ///< 反向正线（右进左出）
    LoopForward,            ///< 正向到发/待避线（左进右出）
    LoopBackward,           ///< 反向到发/待避线（右进左出）
    BidirectionalThrough,   ///< 双向贯通线（左右两侧均连通）
    DeadEndStorage,         ///< 尽头存车/折返线（接入开放侧全部外线）
    DeadEndTerminal,        ///< 尽头客运终到线（接入开放侧全部外线）
    BypassForward,          ///< 正向无站台通过线（左进右出）
    BypassBackward,         ///< 反向无站台通过线（右进左出）
    AllConnected,           ///< 两侧全连通（如双岛折返站）
};

struct StationYardTemplateTrackSpec {
    std::string code;
    std::string name;
    core::StationTrackDirection direction = core::StationTrackDirection::Bidirectional;
    core::StationTrackEndKind endKind = core::StationTrackEndKind::Through;
    core::StationTrackCapabilities capabilities;
    StationYardTemplateWiringRole wiringRole = StationYardTemplateWiringRole::BidirectionalThrough;
};

struct StationYardTemplateLayerSpec {
    std::string name;
    std::vector<StationYardTemplateTrackSpec> tracks;
};

struct StationYardTemplate {
    std::string id;
    std::string name;
    std::string category;
    std::string description;
    StationYardTemplateTargetKind targetKind = StationYardTemplateTargetKind::Station;
    bool isBuiltIn = true;
    bool isSupportOnly = false;
    std::vector<StationYardTemplateLayerSpec> layers;
    std::vector<core::StationPlatformAppearance> platformAppearances;  ///< 层序号及层内股道引用，套用时转换为实际 ID
};

struct StationYardTemplateApplyResult {
    core::StationYardLayout yard;
    std::unordered_map<core::StationTrackID, std::optional<core::StationTrackID>> reassignments;
    int matchedTrackCount = 0;    ///< 旧股道按 code 成功同名承接的数量
    int clearedTrackCount = 0;    ///< 旧股道无法同名承接将被清空的数量
    int affectedTrainCount = 0;   ///< 涉及引用变更的列车数
    int clearedRecordCount = 0;   ///< 股道绑定将被清空的经停记录数
    std::vector<core::StationPlatformAppearance> platformAppearances;
};

const std::vector<StationYardTemplate>& builtInFreeStationYardTemplates();
const StationYardTemplate* findBuiltInFreeStationYardTemplate(const std::string& id);
bool isTemplateApplicableToStation(const StationYardTemplate& tpl, core::StationKind kind);

std::vector<core::StationThroatAttachment> deriveDefaultThroatAttachments(
    const core::ProjectDocument& doc, const core::LayoutID& layoutId,
    const core::StationID& stationId, const core::StationLayerID& defaultLayerId);

StationYardTemplateApplyResult applyStationYardTemplate(
    const core::ProjectDocument& doc, const core::LayoutID& layoutId,
    const core::Station& station, const StationYardTemplate& tpl,
    const std::vector<core::StationThroatAttachment>* existingAttachmentsOverride = nullptr);

}  // namespace railweave::logic
