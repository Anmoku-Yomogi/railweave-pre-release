#include "import/NimbyNetDiaTagRules.h"
#include "import/NimbySaveStationImporter.h"

#include <algorithm>
#include <charconv>
#include <unordered_map>
#include <unordered_set>

namespace railweave::import {
namespace {

std::string trim(const std::string& text) {
    constexpr auto spaces = " \t\r\n\f\v";
    const auto start = text.find_first_not_of(spaces);
    return start == std::string::npos ? "" :
        text.substr(start, text.find_last_not_of(spaces) - start + 1);
}

std::string lower(std::string text) {
    for (auto& c : text)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return text;
}

std::string pathText(const std::vector<std::string>& parts) {
    std::string path;
    for (const auto& part : parts) {
        if (!path.empty()) path += " / ";
        path += part;
    }
    return path;
}

}  // namespace

const std::vector<NetDiaTagRuleDoc>& builtInNetDiaTagRuleDocs() {
    static const std::vector<NetDiaTagRuleDoc> docs{
        {"车站", "netdia / station / signalbox", "将新车站导入为独立信号场。", "Free 内置"},
        {"车站", "netdia / station / depot", "标记为列车所候选，供存车或折返规划参考。", "Free 内置"},
        {"车站", "netdia / station / level / <0..10>", "指定车站等级，优先于站台数量推算。", "Free 内置"},
        {"车站", "netdia / station / ignore", "默认取消勾选，仍可手动选中。", "Free 内置"},
        {"列车与线路", "netdia / train / type / <种别名>", "按种别名归类车种。",
         "预留规则。存档中的线路标签字段尚未核实，暂不自动归类。"}
    };
    return docs;
}

std::vector<std::vector<std::string>> extractNetDiaTagSegments(
    const std::vector<NimbyRawTag>& allTags, const std::vector<uint64_t>& entityTagIds) {
    if (entityTagIds.empty()) return {};
    std::unordered_map<uint64_t, const NimbyRawTag*> index;
    for (const auto& tag : allTags) index.emplace(tag.id, &tag);
    std::vector<std::vector<std::string>> paths;
    for (auto id : entityTagIds) {
        std::unordered_set<uint64_t> seen;
        std::vector<std::string> parts;
        while (id && seen.insert(id).second) {
            const auto it = index.find(id);
            if (it == index.end()) break;
            parts.push_back(trim(it->second->name));
            id = it->second->parentId;
        }
        if (id || parts.empty() || lower(parts.back()) != "netdia") continue;
        std::reverse(parts.begin(), parts.end());
        paths.push_back(std::move(parts));
    }
    return paths;
}

NetDiaStationTagResult evaluateStationNetDiaTags(
    const std::vector<NimbyRawTag>& allTags, const std::vector<uint64_t>& stationTagIds) {
    NetDiaStationTagResult result;
    for (const auto& p : extractNetDiaTagSegments(allTags, stationTagIds)) {
        if (p.size() < 3 || lower(p[1]) != "station") continue;
        const auto rule = lower(p[2]);
        if (p.size() == 3 && rule == "signalbox") result.asSignalBox = true;
        else if (p.size() == 3 && rule == "depot") result.asDepotCandidate = true;
        else if (p.size() == 3 && rule == "ignore") result.defaultIgnore = true;
        else if (p.size() == 4 && rule == "level") {
            unsigned level = 0;
            const auto end = p[3].data() + p[3].size();
            const auto parsed = std::from_chars(p[3].data(), end, level);
            if (parsed.ec != std::errc{} || parsed.ptr != end || level > 10) continue;
            result.overrideLevel = static_cast<int>(level);
        } else continue;
        result.matchedPaths.push_back(pathText(p));
    }
    auto add = [&](const std::string& text) {
        if (!result.summaryText.empty()) result.summaryText += " · ";
        result.summaryText += text;
    };
    if (result.asSignalBox) add("独立信号场（netdia标签）");
    if (result.asDepotCandidate) add("列车所候选（存车/折返）");
    if (result.overrideLevel) add("等级 " + std::to_string(*result.overrideLevel));
    if (result.defaultIgnore) add("默认跳过");
    return result;
}

NetDiaTrainTagResult evaluateTrainNetDiaTags(
    const std::vector<NimbyRawTag>& allTags, const std::vector<uint64_t>& tagIds) {
    NetDiaTrainTagResult result;
    for (const auto& p : extractNetDiaTagSegments(allTags, tagIds)) {
        if (p.size() != 4 || lower(p[1]) != "train" || lower(p[2]) != "type" || p[3].empty())
            continue;
        result.overrideTrainTypeName = p[3];
        result.matchedPaths.push_back(pathText(p));
        result.summaryText = "车种 " + p[3];
    }
    return result;
}

}  // namespace railweave::import
