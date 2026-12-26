#include "support/import/NimbyCustomTagRules.h"
#include "core/Json.h"

#include <algorithm>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace railweave::import {
namespace {

using Path = std::vector<std::string>;
using Mode = CustomStationTagMatchMode;
using Action = CustomStationTagAction;

std::string trim(const std::string& text) {
    constexpr auto space = " \t\r\n\v\f";
    const auto first = text.find_first_not_of(space);
    return first == std::string::npos ? "" :
        text.substr(first, text.find_last_not_of(space) - first + 1);
}

std::string lower(std::string text) {
    for (auto& c : text)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return text;
}

std::string join(const Path& path) {
    std::string result;
    for (const auto& part : path) {
        if (!result.empty()) result += " / ";
        result += part;
    }
    return result;
}

Path patternParts(const CustomStationTagRule& rule) {
    Path parts;
    std::size_t start = 0;
    while (true) {
        const auto end = rule.pattern.find_first_of("/\\", start);
        auto part = trim(rule.pattern.substr(start, end - start));
        if (part.empty()) return {};
        parts.push_back(lower(std::move(part)));
        if (end == std::string::npos) return parts;
        if (rule.matchMode == Mode::LeafName) return {};
        start = end + 1;
    }
}

bool matches(const Path& parts, Mode mode, const Path& path) {
    if (parts.empty() || path.empty()) return false;
    if (mode == Mode::LeafName) return parts.front() == lower(trim(path.back()));
    return parts.size() == path.size() &&
        std::equal(parts.begin(), parts.end(), path.begin(), [](const auto& a, const auto& b) {
            return a == lower(trim(b));
        });
}

}  // namespace

std::vector<Path> extractAllTagSegments(const std::vector<NimbyRawTag>& allTags,
                                        const std::vector<uint64_t>& entityTagIds) {
    if (entityTagIds.empty()) return {};
    std::unordered_map<uint64_t, const NimbyRawTag*> index;
    for (const auto& tag : allTags) index.emplace(tag.id, &tag);
    std::vector<Path> paths;
    for (auto id : entityTagIds) {
        std::unordered_set<uint64_t> seen;
        Path path;
        while (id && seen.insert(id).second) {
            auto it = index.find(id);
            if (it == index.end()) break;
            path.push_back(trim(it->second->name));
            if (path.back().empty()) break;
            id = it->second->parentId;
        }
        if (id || path.empty()) continue;  // 环、缺失父级或空段都不是完整路径。
        std::reverse(path.begin(), path.end());
        paths.push_back(std::move(path));
    }
    return paths;
}

std::vector<std::string> customTagChoices(const std::vector<NimbyRawTag>& allTags, Mode mode) {
    std::vector<uint64_t> ids;
    for (const auto& tag : allTags) ids.push_back(tag.id);
    std::map<std::string, std::string> choices;
    for (const auto& path : extractAllTagSegments(allTags, ids)) {
        const auto text = mode == Mode::LeafName ? path.back() : join(path);
        choices.emplace(lower(text), text);
    }
    std::vector<std::string> result;
    for (const auto& entry : choices) result.push_back(entry.second);
    return result;
}

bool isValidCustomTagPattern(const CustomStationTagRule& rule) {
    return !patternParts(rule).empty();
}

bool matchesCustomStationTagRule(const CustomStationTagRule& rule,
                                 const std::vector<Path>& tagPaths) {
    if (!rule.enabled) return false;
    const auto parts = patternParts(rule);
    return std::any_of(tagPaths.begin(), tagPaths.end(), [&](const Path& path) {
        return matches(parts, rule.matchMode, path);
    });
}

TopoDiaStationTagResult evaluateCustomAndBuiltInStationTags(
    const std::vector<CustomStationTagRule>& rules, const std::vector<NimbyRawTag>& allTags,
    const std::vector<uint64_t>& stationTagIds, const TopoDiaStationTagResult& builtIn) {
    if (rules.empty() || stationTagIds.empty()) return builtIn;
    const auto paths = extractAllTagSegments(allTags, stationTagIds);
    if (paths.empty()) return builtIn;
    auto result = builtIn;
    const CustomStationTagRule *kind = nullptr, *level = nullptr, *ignore = nullptr;
    for (const auto& rule : rules) {
        if (!rule.enabled) continue;
        const auto parts = patternParts(rule);
        if (parts.empty()) continue;
        for (const auto& path : paths) {
            if (!matches(parts, rule.matchMode, path)) continue;
            const auto text = join(path);
            if (std::find(result.matchedPaths.begin(), result.matchedPaths.end(), text)
                == result.matchedPaths.end()) result.matchedPaths.push_back(text);
            switch (rule.action) {
                case Action::SetSignalBox:
                case Action::SetDepot:
                    if (!kind) kind = &rule;
                    break;
                case Action::SetLevel:
                    if (!level) level = &rule;
                    break;
                case Action::DefaultIgnore:
                    if (!ignore) ignore = &rule;
                    break;
            }
        }
    }
    if (!kind && !level && !ignore) return builtIn;
    if (kind) {
        result.asSignalBox = kind->action == Action::SetSignalBox;
        result.asDepotCandidate = kind->action == Action::SetDepot;
    }
    if (level) result.overrideLevel = std::clamp(level->targetLevel, 0, 10);
    if (ignore) result.defaultIgnore = true;

    result.summaryText.clear();
    auto add = [&](const std::string& text, const CustomStationTagRule* source) {
        if (!result.summaryText.empty()) result.summaryText += " · ";
        result.summaryText += text;
        result.summaryText += source ? "（自定义：" + trim(source->pattern) + "）" : "（topodia 标签）";
    };
    if (result.asSignalBox) add("独立信号场", kind);
    if (result.asDepotCandidate)
        add(result.asSignalBox ? "已忽略互斥的 depot 标签" : "列车所", kind);
    if (result.overrideLevel) add("等级 " + std::to_string(*result.overrideLevel), level);
    if (result.defaultIgnore) add("默认跳过", ignore);
    return result;
}

std::string serializeCustomTagRulesJson(const std::vector<CustomStationTagRule>& rules) {
    json::JsonArray array;
    for (const auto& rule : rules) {
        array.emplace_back(json::JsonObject{
            {"id", rule.id}, {"enabled", rule.enabled},
            {"matchMode", static_cast<int>(rule.matchMode)}, {"pattern", rule.pattern},
            {"action", static_cast<int>(rule.action)}, {"targetLevel", rule.targetLevel},
            {"notes", rule.notes}});
    }
    return json::JsonValue(std::move(array)).dump(2);
}

bool parseCustomTagRulesJson(const std::string& jsonText,
                             std::vector<CustomStationTagRule>& outRules, std::string* outError) {
    if (outError) outError->clear();
    auto fail = [&](const std::string& message) {
        if (outError) *outError = message;
        return false;
    };
    json::JsonValue root;
    std::string error;
    if (!json::JsonValue::parse(jsonText, root, error)) return fail(error);
    if (!root.isArray()) return fail("规则文件应为 JSON 数组。");
    std::vector<CustomStationTagRule> parsed;
    for (const auto& item : root.asArray()) {
        const auto prefix = "第 " + std::to_string(parsed.size() + 1) + " 条规则";
        if (!item.isObject()) return fail(prefix + "应为对象。");
        const auto* id = item.find("id");
        const auto* enabled = item.find("enabled");
        const auto* mode = item.find("matchMode");
        const auto* pattern = item.find("pattern");
        const auto* action = item.find("action");
        const auto* level = item.find("targetLevel");
        const auto* notes = item.find("notes");
        if (!id || !id->isString() || !enabled || !enabled->isBool() ||
            !mode || !mode->isInt() || mode->asInt() < 0 || mode->asInt() > 1 ||
            !pattern || !pattern->isString() || !action || !action->isInt() ||
            action->asInt() < 0 || action->asInt() > 3 ||
            !level || !level->isInt() || level->asInt() < 0 || level->asInt() > 10 ||
            !notes || !notes->isString()) return fail(prefix + "字段缺失、类型错误或数值越界。");
        CustomStationTagRule rule{id->asString(), enabled->asBool(), static_cast<Mode>(mode->asInt()),
            pattern->asString(), static_cast<Action>(action->asInt()),
            static_cast<int>(level->asInt()), notes->asString()};
        if (!isValidCustomTagPattern(rule)) return fail(prefix + "标签路径无效。");
        parsed.push_back(std::move(rule));
    }
    outRules = std::move(parsed);
    return true;
}

}  // namespace railweave::import
