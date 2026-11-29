#pragma once

#include "core/Data.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace railweave::logic {

struct NimbyParsedStop {
    std::optional<int> stopIndex;
    std::optional<core::ServiceTime> arrivalTime;
    std::optional<core::ServiceTime> departureTime;
    bool hasSquareMarker = false;
    bool isWaypoint = false;
    std::string primaryName;
    std::string englishName;
    std::string platform;
    std::string rawLine;
};

struct NimbyParsedTimetable {
    std::string trainNumberHint;
    std::string trainTypeHint;
    std::string directionHint;
    std::vector<std::string> headerLines;
    std::vector<NimbyParsedStop> stops;
    std::size_t skippedWaypointCount = 0;
    std::vector<std::string> warnings;
};

/// 纯 C++17 NIMBY Rails OCR 文本行解析器、滚动拼接器与批量分割器（零 Qt 依赖）。
class NimbyLineParser {
public:
    /// 对单行 OCR 文本做空白/标点规范化（如全角冒号转半角、粘连时间戳与 ▶/■ 分隔）。
    static std::string normalizeOcrLine(const std::string& rawLine);

    /// 尝试解析单行停站/路径点记录；若为表头或非停站行则返回 std::nullopt。
    static std::optional<NimbyParsedStop> parseStopLine(const std::string& rawLine);

    /// 解析单张截图对应的完整时刻表文本（跳过 路径点/Waypoint，应用末站 ■ 规则与跨午夜推算）。
    static NimbyParsedTimetable parseSingleTimetableText(const std::string& text);

    /// 拼接同一列车的连续滚动截图文本：去重重叠 [index]/站名行、校验重叠一致性并延后应用末站与跨午夜规则。
    static NimbyParsedTimetable stitchScrollingTimetables(
        const std::vector<std::string>& pageTexts);

    /// 批量模式：将每张图片 OCR 文本分别解析为独立的列车时刻表。
    static std::vector<NimbyParsedTimetable> splitBatchTimetables(
        const std::vector<std::string>& pageTexts);
};

}  // namespace railweave::logic
