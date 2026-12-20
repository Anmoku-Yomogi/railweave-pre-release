#pragma once

#include "core/Data.h"

#include <cstdint>
#include <string>
#include <vector>

namespace railweave::logic {

/// 单线/走廊会车与越行分析事件类型。
enum class MeetingEventKind {
    StationMeet,       ///< 车站合法会车
    SectionCollision,  ///< 区间对向冲突（需在邻近合规车站让行）
    SameDirOvertake    ///< 同向越行（含站内越行与区间非法越行）
};

/// 建议的会车/避让候选车站。
struct CandidateMeetingStation {
    core::StationID stationId;
    std::string stationName;
    int stationLevel = 0;
    int64_t waitSeconds = 0;
    bool trainNeedsHoldIsA = true;
};

/// 单条会车与越行分析结果。
struct MeetingAnalysisRow {
    MeetingEventKind kind = MeetingEventKind::StationMeet;
    core::SectionID sectionId;
    core::StationID stationId;
    core::TrainID trainA;
    core::TrainID trainB;
    int64_t timeSeconds = 0;
    std::string summary;
    std::vector<CandidateMeetingStation> candidateStations;
};

/// 单线双向走廊会车、区间冲突避让站推荐与越行分析服务（纯 C++17，无 Qt 依赖）。
class MeetingAnalyzer {
public:
    /// 按逻辑线路分析全线会车、单线冲突与越行事件。
    static core::OperationResult<std::vector<MeetingAnalysisRow>> analyzeLine(
        const core::ProjectDocument& doc,
        const core::LineID& lineId,
        int minStationLevel = 0);

    /// 按显式走廊站序与区间序分析会车、单线冲突与越行事件。
    static std::vector<MeetingAnalysisRow> analyzeCorridor(
        const core::ProjectDocument& doc,
        const std::vector<core::StationID>& stationIds,
        const std::vector<core::SectionID>& sectionIds,
        int minStationLevel = 0);
};

}  // namespace railweave::logic
