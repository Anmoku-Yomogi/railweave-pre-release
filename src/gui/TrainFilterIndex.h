#pragma once

#include "core/Data.h"

#include <QString>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>

class QMenu;

namespace railweave::gui {

/// 列车筛选条件（供车次选择器与列车总览列表共用）。
struct TrainFilterCriteria {
    std::optional<core::LineID> lineId;
    std::optional<int> typeLevel;
    std::optional<core::NumberRangeID> numberRangeId;

    bool isActive() const {
        return lineId.has_value() || typeLevel.has_value() || numberRangeId.has_value();
    }

    void clear() {
        lineId.reset();
        typeLevel.reset();
        numberRangeId.reset();
    }

    bool operator==(const TrainFilterCriteria& o) const {
        return lineId == o.lineId && typeLevel == o.typeLevel && numberRangeId == o.numberRangeId;
    }
    bool operator!=(const TrainFilterCriteria& o) const { return !(*this == o); }
};

/// 预建线路区间/车站集合缓存，避免批量筛选列车时重复线性遍历 Line::sectionIds / Line::stationIds。
struct TrainFilterPrecomputed {
    bool hasLine = false;
    bool lineValid = false;
    std::unordered_set<core::SectionID> lineSectionIds;
    std::unordered_set<core::StationID> lineStationIds;
};

TrainFilterPrecomputed buildTrainFilterPrecomputed(const core::ProjectDocument& doc,
                                                   const TrainFilterCriteria& criteria);

/// 工具函数：获取种别实际生效等级、号段匹配与综合筛选判定。
int effectiveTrainTypeLevel(const core::ProjectDocument& doc, const core::TrainTypeID& typeId);
bool trainMatchesNumberRange(const std::string& trainNumber, const core::TrainNumberRange& range);
bool trainMatchesCriteria(const core::ProjectDocument& doc,
                          const core::Train& tr,
                          const TrainFilterCriteria& criteria,
                          const TrainFilterPrecomputed& precomputed);
QString formatTrainFilterSummary(const core::ProjectDocument& doc,
                                 const TrainFilterCriteria& criteria);

/// 构建漏斗筛选菜单（按线路 / 按种别等级 / 按车次号段 / 清除筛选）。
void populateTrainFilterMenu(QMenu* menu,
                             const core::ProjectDocument& doc,
                             const TrainFilterCriteria& current,
                             const std::function<void(TrainFilterCriteria)>& onChanged);

}  // namespace railweave::gui
