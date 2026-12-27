#include "logic/StationYardTemplates.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <unordered_set>

namespace railweave::logic {
using namespace core;
namespace {
using Role = StationYardTemplateWiringRole;
using Target = StationYardTemplateTargetKind;
using Spec = StationYardTemplateTrackSpec;
using Direction = StationTrackDirection;
using End = StationTrackEndKind;
using Side = StationThroatSide;

std::vector<StationYardTemplate> makeTemplates() {
    std::vector<StationYardTemplate> templates;
    auto add = [&](std::string id, std::string name, std::string category, std::string description,
                   std::vector<Spec> tracks, Target target = Target::Station) {
        for (std::size_t i = 0; i < tracks.size(); ++i)
            if (tracks[i].code.empty()) tracks[i].code = std::to_string(i + 1);
        templates.push_back({id, name, category, description, target, true, false,
                             {{"地面层", std::move(tracks)}}, {}});
    };
    const StationTrackCapabilities passenger{true, true, true, false};
    const StationTrackCapabilities passing{false, true, false, false};
    const StationTrackCapabilities loop{true, false, true, false};
    const auto storage = defaultTrackCapabilitiesForKind(StationKind::Depot);
    const Spec through{"", "到发", Direction::Bidirectional, End::Through, passenger, Role::BidirectionalThrough};
    const Spec terminal{"", "终到折返", Direction::Bidirectional, End::DeadEndRight,
                        {true, false, true, true}, Role::DeadEndTerminal};
    const Spec dead{"", "存车折返", Direction::Bidirectional, End::DeadEndRight, storage, Role::DeadEndStorage};
    const Spec store{"", "存车折返", Direction::Bidirectional, End::Through, storage, Role::BidirectionalThrough};
    add("free_single_2_passing", "单线 2 线会让站", "单线车站", "两条双向股道均可办客、通过和折返。",
        {through, through});
    add("free_single_3_turnback", "单线 3 线会让折返站", "单线车站", "两条贯通线，另设一条尽头折返线。",
        {through, through, terminal});
    add("free_double_2_basic", "复线 2 台 2 线标准小站", "复线车站", "上下行各一条正线，均可办客。",
        {{"", "正线", Direction::LeftToRight, End::Through, passenger, Role::MainForward},
         {"", "正线", Direction::RightToLeft, End::Through, passenger, Role::MainBackward}});
    add("free_double_4_passing", "复线 2 台 4 线待避站", "复线车站", "内侧正线通过，外侧到发线办客和折返。",
        {{"", "到发", Direction::LeftToRight, End::Through, loop, Role::LoopForward},
         {"", "正线", Direction::LeftToRight, End::Through, passing, Role::MainForward},
         {"", "正线", Direction::RightToLeft, End::Through, passing, Role::MainBackward},
         {"", "到发", Direction::RightToLeft, End::Through, loop, Role::LoopBackward}});
    auto island = through;
    island.wiringRole = Role::AllConnected;
    add("free_double_4_turnback", "复线双岛 4 线折返站", "复线车站", "两侧外线全连通，支持跨线和双向折返。",
        std::vector<Spec>(4, island));
    add("free_terminal_4", "尽头式 4 线终到站", "尽头终到站", "四条尽头线均可办客、折返和存车。",
        std::vector<Spec>(4, terminal));
    add("free_depot_4_deadend", "4 线尽头存车场", "列车所", "四条尽头线供存车和折返。",
        std::vector<Spec>(4, dead), Target::Depot);
    add("free_depot_6_deadend", "6 线尽头存车场", "列车所", "六条尽头线供存车和折返。",
        std::vector<Spec>(6, dead), Target::Depot);
    add("free_depot_4_through", "贯通式 4 线存车场（含通过线）", "列车所", "三条存车折返线，另设 P1 双向通过线。",
        {store, store, store, {"P1", "通过线", Direction::Bidirectional, End::Through, passing,
                               Role::BidirectionalThrough}}, Target::Depot);
    return templates;
}

struct Unit { double x, y; };
double dot(Unit a, Unit b) { return a.x * b.x + a.y * b.y; }

void mapPlatforms(const StationYardTemplate& tpl, StationYardTemplateApplyResult& result) {
    if (tpl.platformAppearances.empty()) return;
    const auto& yard = result.yard;
    std::unordered_map<std::string, std::size_t> layers;
    std::vector<std::unordered_map<std::string, StationTrackID>> refs(yard.layers.size());
    for (std::size_t i = 0, offset = 0; i < yard.layers.size(); ++i) {
        const auto index = std::to_string(i);
        layers.emplace(index, i);
        layers.emplace(yard.layers[i].id, i);
        const auto& tracks = tpl.layers[i].tracks;
        for (std::size_t j = 0; j < tracks.size(); ++j) {
            const auto& id = yard.tracks[offset++].id;
            refs[i]["L" + index + ":" + std::to_string(j)] = id;
            if (!tracks[j].code.empty()) refs[i].emplace(tracks[j].code, id);
        }
    }
    // 名称即使恰好是其他层的序号，也不能覆盖便携引用。
    for (std::size_t i = 0; i < yard.layers.size(); ++i)
        if (!yard.layers[i].name.empty()) layers.emplace(yard.layers[i].name, i);
    for (const auto& source : tpl.platformAppearances) {
        const auto layer = layers.find(source.layerId);
        if (layer == layers.end()) continue;
        const auto i = layer->second;
        const auto k = result.platformAppearances.size();
        StationPlatformAppearance group{"tpl_plat_" + std::to_string(k), source.name,
            yard.layers[i].id, source.kind, {}, static_cast<int>(k)};
        std::unordered_set<StationTrackID> seen;
        for (const auto& ref : source.trackIds) {
            const auto track = refs[i].find(ref);
            if (track != refs[i].end() && seen.insert(track->second).second)
                group.trackIds.push_back(track->second);
        }
        if (!group.trackIds.empty()) result.platformAppearances.push_back(std::move(group));
    }
}
}  // namespace

const std::vector<StationYardTemplate>& builtInFreeStationYardTemplates() {
    static const auto templates = makeTemplates();
    return templates;
}

const StationYardTemplate* findBuiltInFreeStationYardTemplate(const std::string& id) {
    for (const auto& tpl : builtInFreeStationYardTemplates())
        if (tpl.id == id) return &tpl;
    return nullptr;
}

bool isTemplateApplicableToStation(const StationYardTemplate& tpl, StationKind kind) {
    return (kind == StationKind::Station && tpl.targetKind != Target::Depot) ||
           (kind == StationKind::Depot && tpl.targetKind != Target::Station);
}

std::vector<StationThroatAttachment> deriveDefaultThroatAttachments(
    const ProjectDocument& doc, const LayoutID& layoutId, const StationID& id,
    const StationLayerID& defaultLayerId) {
    auto sections = doc.railwayNetwork.getConnectedSections(id);
    const auto layout = doc.networkLayouts.find(layoutId);
    std::map<StationID, Unit> units;
    auto neighbor = [&](const auto* sec) -> const StationID& {
        return sec->startStationId == id ? sec->endStationId : sec->startStationId;
    };
    if (layout != doc.networkLayouts.end() && layout->second.stationLayouts.count(id)) {
        const auto& positions = layout->second.stationLayouts;
        const auto& from = positions.at(id).pos;
        for (auto* sec : sections) {
            const auto& other = neighbor(sec);
            if (!positions.count(other)) continue;
            const auto& to = positions.at(other).pos;
            const double dx = to.x - from.x, dy = to.y - from.y;
            const double length = std::hypot(dx, dy);
            if (length > 0) units[other] = {dx / length, dy / length};
        }
    }
    // 以夹角最大的两个邻站确定纵轴，统一朝右（垂直时朝下）。
    Unit axis{1, 0};
    double best = 2;
    for (auto i = units.begin(); i != units.end(); ++i) {
        for (auto j = std::next(i); j != units.end(); ++j) {
            const double cosine = dot(i->second, j->second);
            if (cosine >= best) continue;
            best = cosine;
            const double dx = j->second.x - i->second.x, dy = j->second.y - i->second.y;
            const double length = std::hypot(dx, dy);
            axis = length > 1e-9 ? Unit{dx / length, dy / length} : Unit{1, 0};
        }
    }
    if (axis.x < -1e-6 || (std::abs(axis.x) <= 1e-6 && axis.y < 0)) axis = {-axis.x, -axis.y};
    auto key = [&](const auto* sec) {
        const auto it = units.find(neighbor(sec));
        const double perp = it == units.end() ? 0 : dot(it->second, {-axis.y, axis.x});
        return std::make_tuple(perp, neighbor(sec), sec->id);
    };
    std::sort(sections.begin(), sections.end(), [&](auto* a, auto* b) {
        return units.empty() ? a->id < b->id : key(a) < key(b);
    });
    std::unordered_map<StationID, Side> sides;
    std::vector<StationThroatAttachment> result;
    for (auto* sec : sections) {
        Side side = sec->endStationId == id ? Side::Left : Side::Right;
        if (auto it = units.find(neighbor(sec)); it != units.end()) {
            const double proj = dot(it->second, axis);
            side = (units.size() == 1 ? proj < 0 : proj <= 0) ? Side::Left : Side::Right;
        }
        side = sides.emplace(neighbor(sec), side).first->second;
        result.push_back({sec->id, defaultLayerId, side, static_cast<int>(result.size())});
    }
    return result;
}

StationYardTemplateApplyResult applyStationYardTemplate(
    const ProjectDocument& doc, const LayoutID& layoutId, const Station& station,
    const StationYardTemplate& tpl, const std::vector<StationThroatAttachment>* existingAttachmentsOverride) {
    StationYardTemplateApplyResult result;
    auto& yard = result.yard;
    if (tpl.layers.empty() || !isTemplateApplicableToStation(tpl, station.kind)) {
        yard = station.yard;
        return result;
    }
    for (std::size_t i = 0; i < tpl.layers.size(); ++i)
        yard.layers.push_back({"tpl_layer_" + std::to_string(i), tpl.layers[i].name, static_cast<int>(i), {}});
    if (existingAttachmentsOverride) {
        yard.attachments = *existingAttachmentsOverride;
        for (auto& port : yard.attachments) {
            const auto* old = station.yard.findLayer(port.layerId);
            const auto index = old ? std::max(0, old->order) : 0;
            port.layerId = yard.layers[index % yard.layers.size()].id;
        }
    } else {
        yard.attachments = deriveDefaultThroatAttachments(doc, layoutId, station.id, yard.layers.front().id);
    }
    const auto& network = doc.railwayNetwork;
    const auto* original = network.getStation(station.id);
    std::unordered_map<std::string, StationTrackID> byCode;
    for (std::size_t i = 0; i < tpl.layers.size(); ++i) {
        const auto& specs = tpl.layers[i].tracks;
        const auto& layer = yard.layers[i].id;
        bool left = false, right = false;
        for (const auto& port : yard.attachments)
            if (port.layerId == layer) (port.side == Side::Left ? left : right) = true;
        const bool flip = !left && right && std::all_of(specs.begin(), specs.end(),
            [](const Spec& s) { return s.endKind == End::DeadEndRight; });
        const auto first = yard.tracks.size();
        for (std::size_t j = 0; j < specs.size(); ++j) {
            const auto& spec = specs[j];
            auto id = "tpl_trk_" + std::to_string(i + 1) + "_" + std::to_string(j + 1) + "_" + spec.code;
            // 改派命令要求新股道与工程原股道、当前草稿股道的 ID 均不重叠。
            while (station.yard.findTrack(id) || (original && original->yard.findTrack(id))) id += "_";
            yard.tracks.push_back({id, layer, spec.code, spec.name, static_cast<int>(j), spec.capabilities,
                                   spec.direction, flip ? End::DeadEndLeft : spec.endKind});
            if (!spec.code.empty()) byCode.emplace(spec.code, id);
        }
        for (const auto& port : yard.attachments) {
            if (port.layerId != layer) continue;
            const auto* sec = network.getSection(port.sectionId);
            if (!sec) continue;
            const bool enter = network.canSectionEnterStation(*sec, station.id);
            const bool leave = network.canSectionLeaveStation(*sec, station.id);
            const bool forward = port.side == Side::Left ? enter : leave;
            const bool backward = port.side == Side::Left ? leave : enter;
            const auto count = yard.links.size();
            const StationTrack* fallback = nullptr;
            for (std::size_t j = 0; j < specs.size(); ++j) {
                const auto& track = yard.tracks[first + j];
                if (!track.supportsSide(port.side)) continue;
                if (!fallback && (track.direction == Direction::Bidirectional ||
                    (track.direction == Direction::LeftToRight ? forward : backward))) fallback = &track;
                // 双向区间同时满足两个方向，允许单线接入复线站。
                bool connect = true;
                switch (specs[j].wiringRole) {
                case Role::MainForward: case Role::LoopForward: case Role::BypassForward:
                    connect = forward;
                    break;
                case Role::MainBackward: case Role::LoopBackward: case Role::BypassBackward:
                    connect = backward;
                    break;
                default: break;
                }
                if (connect) yard.links.push_back({port.sectionId, track.id, port.side});
            }
            if (yard.links.size() == count && fallback)
                yard.links.push_back({port.sectionId, fallback->id, port.side});
        }
    }
    mapPlatforms(tpl, result);
    for (const auto& old : station.yard.tracks) {
        const auto it = byCode.find(old.code);
        if (it == byCode.end()) {
            result.reassignments[old.id] = std::nullopt;
            ++result.clearedTrackCount;
        } else {
            result.reassignments[old.id] = it->second;
            ++result.matchedTrackCount;
        }
    }
    if (!result.reassignments.empty()) {
        for (const auto& entry : doc.trains) {
            bool affected = false;
            for (const auto& rec : entry.second.schedule.records) {
                if (rec.stationId != station.id || !rec.trackId) continue;
                auto it = result.reassignments.find(*rec.trackId);
                if (it == result.reassignments.end()) continue;
                affected = true;
                if (!it->second) ++result.clearedRecordCount;
            }
            if (affected) ++result.affectedTrainCount;
        }
    }
    return result;
}

}  // namespace railweave::logic
