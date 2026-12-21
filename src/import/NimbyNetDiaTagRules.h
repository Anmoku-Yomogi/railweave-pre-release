#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace railweave::import {

struct NimbyRawTag;

struct NetDiaTagRuleDoc {
    std::string scope;
    std::string tagPath;
    std::string effect;
    std::string status;
};

struct NetDiaStationTagResult {
    bool asSignalBox = false;
    bool asDepotCandidate = false;
    bool defaultIgnore = false;
    std::optional<int> overrideLevel;
    std::vector<std::string> matchedPaths;
    std::string summaryText;
};

struct NetDiaTrainTagResult {
    std::optional<std::string> overrideTrainTypeName;
    std::vector<std::string> matchedPaths;
    std::string summaryText;
};

const std::vector<NetDiaTagRuleDoc>& builtInNetDiaTagRuleDocs();
std::vector<std::vector<std::string>> extractNetDiaTagSegments(
    const std::vector<NimbyRawTag>& allTags, const std::vector<uint64_t>& entityTagIds);
NetDiaStationTagResult evaluateStationNetDiaTags(
    const std::vector<NimbyRawTag>& allTags, const std::vector<uint64_t>& stationTagIds);
NetDiaTrainTagResult evaluateTrainNetDiaTags(
    const std::vector<NimbyRawTag>& allTags, const std::vector<uint64_t>& tagIds);

}  // namespace railweave::import
