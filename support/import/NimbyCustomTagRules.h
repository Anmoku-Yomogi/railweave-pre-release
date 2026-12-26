#pragma once

#include "import/NimbySaveStationImporter.h"

namespace railweave::import {

enum class CustomStationTagMatchMode { FullPath = 0, LeafName = 1 };
enum class CustomStationTagAction { SetSignalBox = 0, SetDepot = 1, SetLevel = 2, DefaultIgnore = 3 };

struct CustomStationTagRule {
    std::string id;
    bool enabled = true;
    CustomStationTagMatchMode matchMode = CustomStationTagMatchMode::FullPath;
    std::string pattern;
    CustomStationTagAction action = CustomStationTagAction::SetDepot;
    int targetLevel = 0;
    std::string notes;
};

std::vector<std::vector<std::string>> extractAllTagSegments(
    const std::vector<NimbyRawTag>& allTags, const std::vector<uint64_t>& entityTagIds);
std::vector<std::string> customTagChoices(const std::vector<NimbyRawTag>& allTags,
                                          CustomStationTagMatchMode mode);
bool isValidCustomTagPattern(const CustomStationTagRule& rule);
bool matchesCustomStationTagRule(const CustomStationTagRule& rule,
                                 const std::vector<std::vector<std::string>>& tagPaths);
TopoDiaStationTagResult evaluateCustomAndBuiltInStationTags(
    const std::vector<CustomStationTagRule>& rules, const std::vector<NimbyRawTag>& allTags,
    const std::vector<uint64_t>& stationTagIds, const TopoDiaStationTagResult& builtIn);

std::string serializeCustomTagRulesJson(const std::vector<CustomStationTagRule>& rules);
bool parseCustomTagRulesJson(const std::string& jsonText,
                             std::vector<CustomStationTagRule>& outRules,
                             std::string* outError = nullptr);

}  // namespace railweave::import
