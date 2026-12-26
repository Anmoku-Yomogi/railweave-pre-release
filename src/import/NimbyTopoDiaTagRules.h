#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace railweave::import {

struct NimbyRawTag;

struct TopoDiaTagRuleDoc {
    std::string scope;
    std::string tagPath;
    std::string effect;
    std::string status;
};

struct TopoDiaStationTagResult {
    bool asSignalBox = false;
    bool asDepotCandidate = false;
    bool defaultIgnore = false;
    std::optional<int> overrideLevel;
    std::vector<std::string> matchedPaths;
    std::string summaryText;
};

struct TopoDiaTrainTagResult {
    std::optional<std::string> overrideTrainTypeName;
    std::vector<std::string> matchedPaths;
    std::string summaryText;
};

const std::vector<TopoDiaTagRuleDoc>& builtInTopoDiaTagRuleDocs();
std::vector<std::vector<std::string>> extractTopoDiaTagSegments(
    const std::vector<NimbyRawTag>& allTags, const std::vector<uint64_t>& entityTagIds);
TopoDiaStationTagResult evaluateStationTopoDiaTags(
    const std::vector<NimbyRawTag>& allTags, const std::vector<uint64_t>& stationTagIds);
TopoDiaTrainTagResult evaluateTrainTopoDiaTags(
    const std::vector<NimbyRawTag>& allTags, const std::vector<uint64_t>& tagIds);

}  // namespace railweave::import
