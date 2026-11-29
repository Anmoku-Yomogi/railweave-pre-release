#pragma once

#include "core/Data.h"
#include "logic/NimbyLineParser.h"
#include "logic/StationMatcher.h"

#include <cstddef>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace railweave::logic {

struct NimbyIssue {
    enum class Severity {
        Info,
        Warning,
        Error
    };

    Severity severity = Severity::Info;
    std::string code;
    std::string message;
    std::optional<std::size_t> stopIndex;
};

struct NimbyResolvedStop {
    std::size_t parsedStopIndex = 0;
    NimbyParsedStop parsedStop;
    core::StationID matchedStationId;
    std::string matchedStationName;
    double matchScore = 0.0;
    bool exactNormalized = false;
    bool ambiguous = false;
    bool overridden = false;
    std::vector<StationMatchCandidate> candidates;
};

struct NimbyRouteMatchOptions {
    double minMatchScore = 0.55;
    std::size_t maxStationCandidates = 5;
    bool ignoreSectionDirection = false;
    core::TrainID trainIdPrefix = "ocr_train";
    core::ScheduleID scheduleIdPrefix = "ocr_sched";
};

struct NimbyRouteMatchResult {
    bool success = false;
    std::optional<core::Train> trainCandidate;
    std::vector<NimbyResolvedStop> resolvedStops;
    std::vector<NimbyIssue> issues;

    bool hasErrors() const;
    bool hasWarnings() const;
};

/// 纯 C++17 NIMBY Rails 时刻表路网匹配与列车重建器（零 Qt 依赖，支持跨 .oud2 拼接路网）。
class NimbyRouteMatcher {
public:
    static NimbyRouteMatchResult match(
        const core::ProjectDocument& doc,
        const NimbyParsedTimetable& parsed,
        const std::unordered_map<std::size_t, core::StationID>& userOverrides = {},
        const NimbyRouteMatchOptions& options = {});
};

}  // namespace railweave::logic
