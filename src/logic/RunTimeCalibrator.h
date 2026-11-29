#pragma once

#include "core/Data.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace railweave::logic {

/// 区间基准运行时间标定聚合策略。
enum class CalibrationAggregate {
    Median,   ///< 取实测样本中位数
    Minimum   ///< 取实测样本最小值
};

/// 单个物理区间的运行时间标定预览项。
struct SectionCalibrationEntry {
    core::SectionID sectionId;
    std::string sectionName;
    std::optional<core::Duration> oldBaseRunTime;
    core::Duration proposedBaseRunTime;
    std::size_t sampleCount = 0;
    int64_t minSampleSec = 0;
    int64_t medianSampleSec = 0;
};

/// 根据既有列车实际运行时分标定路网区间 baseRunTime 的纯 C++ 服务。
class RunTimeCalibrator {
public:
    /// 统计指定源列车（若为空则取全部非模板列车）在各物理区间的实测运行时分并生成标定预览。
    static std::vector<SectionCalibrationEntry> previewCalibration(
        const core::ProjectDocument& doc,
        const std::vector<core::TrainID>& sourceTrainIds,
        CalibrationAggregate mode = CalibrationAggregate::Median);
};

}  // namespace railweave::logic
