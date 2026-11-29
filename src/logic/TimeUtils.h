#pragma once

#include "core/Data.h"

#include <cstdint>
#include <string>

namespace railweave::logic {

/// 跨午夜时刻显示风格。
enum class CrossMidnightStyle {
    Extended24,  ///< 延续 24 小时制（如 24:10）
    DaySuffix    ///< 次日后缀制（如 00:10(+1)）
};

/// 时刻与时长字符串解析器（纯 C++17，无 Qt 依赖）。
class TimeParser {
public:
    /// 宽松解析运营时刻：支持 830 / 0830 / 8:30 / 08:30:15 / 24:10 / 1:05+1 / 00:10(+1) / 01:00+2。
    static core::OperationResult<core::ServiceTime> parseServiceTime(const std::string& input);

    /// 解析非负持续时间：支持 "5" (5分钟)、"05:30" (mm:ss)、"1:05:30" (h:mm:ss)。
    static core::OperationResult<core::Duration> parseDuration(const std::string& input);

    /// 解析带符号的时间偏移秒数：支持 "+5"、"-05:30"、"+1:00:00"、"10" (分钟)。
    static core::OperationResult<int64_t> parseSignedShiftSeconds(const std::string& input);
};

/// 时刻与时长字符串格式化器（纯 C++17，无 Qt 依赖）。
class TimeFormatter {
public:
    /// 格式化运营时刻。
    static std::string formatServiceTime(core::ServiceTime time,
                                         bool includeSeconds = false,
                                         CrossMidnightStyle style = CrossMidnightStyle::Extended24);

    /// 格式化持续时间：< 1h 显示 mm:ss；>= 1h 且 includeHoursIfNeeded 为 true 时显示 h:mm:ss，否则显示 mm:ss。
    static std::string formatDuration(core::Duration dur, bool includeHoursIfNeeded = true);
};

}  // namespace railweave::logic
