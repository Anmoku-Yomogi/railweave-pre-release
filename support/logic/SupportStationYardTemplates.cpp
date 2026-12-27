#include "support/logic/SupportStationYardTemplates.h"

#include "core/Json.h"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <unordered_set>

namespace railweave::logic {
using namespace core;
using namespace json;
namespace {
using Role = StationYardTemplateWiringRole;
using Target = StationYardTemplateTargetKind;
using Direction = StationTrackDirection;
using End = StationTrackEndKind;
using Kind = StationPlatformKind;
using Layer = StationYardTemplateLayerSpec;
using Templates = std::vector<StationYardTemplate>;

StationPlatformAppearance pairPlatform(int first, int layer = 0, Kind kind = Kind::Island) {
    const auto a = std::to_string(first), b = std::to_string(first + 1);
    return {"pair_" + a, a + "-" + b + (kind == Kind::Bay ? "号港湾站台" : "号岛式站台"),
            std::to_string(layer), kind, {a, b}, (first - 1) / 2};
}

Templates makeTemplates() {
    const StationTrackCapabilities main{true, true, true, false}, loop{true, false, true, false},
        bypass{false, true, false, false}, storage{false, false, true, true};
    const auto forward = Direction::LeftToRight, backward = Direction::RightToLeft;
    Layer hub{"地面层", {
        {"1", "到发", forward, End::Through, loop, Role::LoopForward},
        {"2", "到发", forward, End::Through, loop, Role::LoopForward},
        {"3", "正线", forward, End::Through, bypass, Role::BypassForward},
        {"4", "正线", backward, End::Through, bypass, Role::BypassBackward},
        {"5", "到发", backward, End::Through, loop, Role::LoopBackward},
        {"6", "到发", backward, End::Through, loop, Role::LoopBackward}}};
    auto express = hub;
    express.tracks[0].name = express.tracks[5].name = "慢线到发";
    express.tracks[1] = {"2", "快线到发", forward, End::Through, main, Role::MainForward};
    express.tracks[4] = {"5", "快线到发", backward, End::Through, main, Role::MainBackward};
    express.tracks[2].name = express.tracks[3].name = "快线通过";
    auto crossLayer = [&](const char* name, const char* a, const char* b) {
        return Layer{name, {{a, "正线", forward, End::Through, main, Role::MainForward},
                            {b, "正线", backward, End::Through, main, Role::MainBackward}}};
    };
    Layer terminal{"地面层", {}}, depot{"运用库（6 线）", {}}, service{"检修与通过区（4 线）", {}};
    for (int i = 1; i <= 6; ++i) {
        terminal.tracks.push_back({std::to_string(i), "终到折返", Direction::Bidirectional,
            End::DeadEndRight, {true, false, true, true}, Role::DeadEndTerminal});
        depot.tracks.push_back({std::to_string(i), "存车折返", Direction::Bidirectional,
            End::DeadEndRight, storage, Role::DeadEndStorage});
    }
    for (int i = 7; i <= 9; ++i)
        service.tracks.push_back({std::to_string(i), "存车折返", Direction::Bidirectional,
            End::Through, storage, Role::BidirectionalThrough});
    service.tracks.push_back({"P1", "通过线", Direction::Bidirectional, End::Through, bypass,
                              Role::BidirectionalThrough});
    auto islands = std::vector<StationPlatformAppearance>{pairPlatform(1), pairPlatform(5)};
    islands.back().order = 1;
    return {
        {"support_double_6_hub", "复线 2 岛 6 线大型待避站", "复线枢纽",
         "中间两条正线专供通过，两侧各有两条办客、折返线。", Target::Station, true, true, {hub}, islands},
        {"support_quad_6_express", "复复线快慢线 2 岛 4 线 + 2 通过线", "复复线车站",
         "快慢车同台换乘，另设两条快车通过线。", Target::Station, true, true, {express}, islands},
        {"support_two_level_cross", "双层（地面+高架）十字换乘站", "立体枢纽",
         "地面和高架各设一座岛式站台，可按线路分配外线层次。", Target::Station, true, true,
         {crossLayer("地面层", "1", "2"), crossLayer("高架层", "3", "4")}, {pairPlatform(1), pairPlatform(3, 1)}},
        {"support_terminal_6_hub", "大型 6 线尽头枢纽终到站", "尽头枢纽",
         "六条双向尽头线均可办客、折返和存车。", Target::Station, true, true, {terminal},
         {pairPlatform(1, 0, Kind::Bay), pairPlatform(3, 0, Kind::Bay), pairPlatform(5, 0, Kind::Bay)}},
        {"support_depot_10_dual", "大型 10 线双区列车所", "列车所",
         "运用库设六条尽头线，检修与通过区设三条存车线及一条通过线。", Target::Depot,
         true, true, {depot, service}, {}}
    };
}

Role inferRole(const StationTrack& track) {
    const auto& caps = track.capabilities;
    if (track.endKind != End::Through)
        return caps.canStopPassenger ? Role::DeadEndTerminal : Role::DeadEndStorage;
    if (track.direction == Direction::Bidirectional) return Role::BidirectionalThrough;
    const bool forward = track.direction == Direction::LeftToRight;
    if (!caps.canPassThrough) return forward ? Role::LoopForward : Role::LoopBackward;
    if (!caps.canStopPassenger) return forward ? Role::BypassForward : Role::BypassBackward;
    return forward ? Role::MainForward : Role::MainBackward;
}

template<class T>
std::vector<T> ordered(std::vector<T> items) {
    std::stable_sort(items.begin(), items.end(), [](const T& a, const T& b) { return a.order < b.order; });
    return items;
}
}  // namespace

const Templates& builtInSupportStationYardTemplates() {
    static const auto templates = makeTemplates();
    return templates;
}

StationYardTemplate extractStationYardTemplateFromStation(
    const Station& station, const std::string& id, const std::string& name,
    const std::string& category, const std::string& description, Target targetKind) {
    StationYardTemplate tpl{id, name, category, description, targetKind, false, true, {}, {}};
    std::unordered_map<StationLayerID, std::size_t> layers;
    std::unordered_map<StationTrackID, std::pair<std::size_t, std::string>> refs;
    for (const auto& layer : ordered(station.yard.layers)) {
        layers.emplace(layer.id, tpl.layers.size());
        tpl.layers.push_back({layer.name, {}});
    }
    for (const auto& track : ordered(station.yard.tracks)) {
        const auto layer = layers.find(track.layerId);
        if (layer == layers.end()) continue;
        const auto i = layer->second;
        auto& tracks = tpl.layers[i].tracks;
        refs[track.id] = {i, "L" + std::to_string(i) + ":" + std::to_string(tracks.size())};
        tracks.push_back({track.code, track.name, track.direction, track.endKind, track.capabilities, inferRole(track)});
    }
    for (auto group : ordered(station.platformAppearances)) {
        const auto layer = layers.find(group.layerId);
        if (layer == layers.end()) continue;
        group.layerId = std::to_string(layer->second);
        std::vector<StationTrackID> portable;
        for (const auto& track : group.trackIds) {
            const auto it = refs.find(track);
            if (it != refs.end() && it->second.first == layer->second) portable.push_back(it->second.second);
        }
        if (portable.empty()) continue;
        group.trackIds = std::move(portable);
        tpl.platformAppearances.push_back(std::move(group));
    }
    return tpl;
}

std::string serializeCustomYardTemplatesJson(const Templates& templates) {
    JsonArray items;
    for (const auto& tpl : templates) {
        JsonArray layers, groups;
        for (const auto& layer : tpl.layers) {
            JsonArray tracks;
            for (const auto& track : layer.tracks) {
                const auto& caps = track.capabilities;
                tracks.emplace_back(JsonObject{
                    {"code", track.code}, {"name", track.name}, {"direction", int(track.direction)},
                    {"endKind", int(track.endKind)}, {"wiringRole", int(track.wiringRole)},
                    {"capabilities", JsonObject{{"canStopPassenger", caps.canStopPassenger},
                        {"canPassThrough", caps.canPassThrough}, {"canTurnback", caps.canTurnback},
                        {"canStoreTrain", caps.canStoreTrain}}}});
            }
            layers.emplace_back(JsonObject{{"name", layer.name}, {"tracks", std::move(tracks)}});
        }
        for (const auto& group : tpl.platformAppearances) {
            JsonArray refs(group.trackIds.begin(), group.trackIds.end());
            groups.emplace_back(JsonObject{{"id", group.id}, {"name", group.name}, {"layerId", group.layerId},
                {"kind", int(group.kind)}, {"trackIds", std::move(refs)}, {"order", group.order}});
        }
        items.emplace_back(JsonObject{{"id", tpl.id}, {"name", tpl.name}, {"category", tpl.category},
            {"description", tpl.description}, {"targetKind", int(tpl.targetKind)}, {"layers", std::move(layers)},
            {"platformAppearances", std::move(groups)}});
    }
    return JsonValue(JsonObject{{"version", 1}, {"templates", std::move(items)}}).dump();
}

namespace {
const JsonValue& required(const JsonValue& obj, const char* key, JsonValue::Type type) {
    const auto* field = obj.find(key);
    if (!field || field->type() != type)
        throw std::invalid_argument(std::string("缺少字段或类型错误：") + key);
    return *field;
}

const std::string& text(const JsonValue& obj, const char* key) {
    return required(obj, key, JsonValue::Type::String).asString();
}

const JsonArray& array(const JsonValue& obj, const char* key) {
    return required(obj, key, JsonValue::Type::Array).asArray();
}

int number(const JsonValue& obj, const char* key, int maximum) {
    const auto value = required(obj, key, JsonValue::Type::Int).asInt();
    if (value < 0 || value > maximum)
        throw std::invalid_argument(std::string("字段超出范围：") + key);
    return static_cast<int>(value);
}

StationYardTemplateTrackSpec parseTrack(const JsonValue& obj) {
    const auto& caps = required(obj, "capabilities", JsonValue::Type::Object);
    auto flag = [&](const char* key) { return required(caps, key, JsonValue::Type::Bool).asBool(); };
    return {text(obj, "code"), text(obj, "name"),
            Direction(number(obj, "direction", int(Direction::RightToLeft))),
            End(number(obj, "endKind", int(End::DeadEndRight))),
            {flag("canStopPassenger"), flag("canPassThrough"), flag("canTurnback"), flag("canStoreTrain")},
            Role(number(obj, "wiringRole", int(Role::AllConnected)))};
}

StationYardTemplate parseTemplate(const JsonValue& obj) {
    StationYardTemplate tpl{text(obj, "id"), text(obj, "name"), text(obj, "category"), text(obj, "description"),
        Target(number(obj, "targetKind", int(Target::Both))), false, true, {}, {}};
    if (tpl.name.find_first_not_of(" \t\r\n") == std::string::npos)
        throw std::invalid_argument("模板名称不能为空");
    bool hasTracks = false;
    for (const auto& item : array(obj, "layers")) {
        Layer layer{text(item, "name"), {}};
        for (const auto& track : array(item, "tracks")) layer.tracks.push_back(parseTrack(track));
        hasTracks |= !layer.tracks.empty();
        tpl.layers.push_back(std::move(layer));
    }
    if (!hasTracks) throw std::invalid_argument("模板至少需要一层和一条股道");
    for (const auto& item : array(obj, "platformAppearances")) {
        StationPlatformAppearance group{text(item, "id"), text(item, "name"), text(item, "layerId"),
            Kind(number(item, "kind", int(Kind::Bay))), {}, number(item, "order", std::numeric_limits<int>::max())};
        for (const auto& ref : array(item, "trackIds")) {
            if (!ref.isString() || ref.asString().empty()) throw std::invalid_argument("站台股道引用无效");
            group.trackIds.push_back(ref.asString());
        }
        if (group.trackIds.empty() || group.layerId.empty()) throw std::invalid_argument("站台缺少层或股道引用");
        tpl.platformAppearances.push_back(std::move(group));
    }
    return tpl;
}
}  // namespace

OperationResult<Templates> parseCustomYardTemplatesJson(const std::string& jsonText) {
    using Result = OperationResult<Templates>;
    JsonValue root;
    std::string error;
    if (!JsonValue::parse(jsonText, root, error))
        return Result::fail("YARD_TEMPLATE_INVALID_JSON", "无法解析站场模板 JSON：" + error);
    const auto* version = root.find("version");
    if (!version || !version->isInt() || version->asInt() != 1)
        return Result::fail("YARD_TEMPLATE_VERSION", "站场模板缺少版本号或版本不受支持（仅支持版本 1）。");
    Templates templates;
    try {
        for (const auto& item : array(root, "templates")) templates.push_back(parseTemplate(item));
    } catch (const std::invalid_argument& ex) {
        return Result::fail("YARD_TEMPLATE_INVALID_FIELD",
            "第 " + std::to_string(templates.size() + 1) + " 个站场模板格式错误：" + ex.what());
    }
    // 先保留所有显式 ID，避免为前面的空项分配后面已有的 ID。
    std::unordered_set<std::string> used;
    for (const auto& tpl : builtInFreeStationYardTemplates()) used.insert(tpl.id);
    for (const auto& tpl : builtInSupportStationYardTemplates()) used.insert(tpl.id);
    for (auto& tpl : templates)
        if (!tpl.id.empty() && !used.insert(tpl.id).second) tpl.id.clear();
    std::size_t next = 1;
    for (auto& tpl : templates) {
        if (!tpl.id.empty()) continue;
        do { tpl.id = "custom_yard_" + std::to_string(next++); } while (!used.insert(tpl.id).second);
    }
    return Result::ok(std::move(templates));
}

}  // namespace railweave::logic
