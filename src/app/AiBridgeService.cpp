#include "app/AiBridgeService.h"

#include "app/TrainCommands.h"
#include "core/Persistence.h"
#include "core/Validation.h"
#include "logic/RouteService.h"
#include "logic/StationTrackQuery.h"
#include "logic/TimetableService.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace railweave::app {
namespace {
using namespace core;
using namespace logic;
using J = json::JsonValue;
using O = json::JsonObject;
using A = json::JsonArray;
using Doc = ProjectDocument;
using Policy = AiBridgeAccessPolicy;
using Validator = validation::ProjectValidator;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::invalid_argument(message);
}

const J& field(const O& args, const char* key) {
    static const J missing;
    auto it = args.find(key);
    return it == args.end() ? missing : it->second;
}

std::string str(const O& args, const std::string& key, const std::string& fallback = {}) {
    const auto& v = field(args, key.c_str());
    return v.isString() ? v.asString() : fallback;
}

std::string required(const O& args, const std::string& key) {
    auto value = str(args, key);
    require(!value.empty(), "缺少参数 " + key);
    return value;
}

int64_t number(const O& args, const std::string& key, int64_t fallback = 0) {
    return field(args, key.c_str()).asInt(fallback);
}

template<typename T>
J optionalValue(const std::optional<T>& v) {
    return v ? J(*v) : J();
}

J timeText(const std::optional<ServiceTime>& t) {
    return t ? J(t->format(true)) : J();
}

J seconds(const std::optional<Duration>& d) {
    return d ? J(d->seconds) : J();
}

template<typename T>
A arrayOf(const T& items) {
    return A(items.begin(), items.end());
}

template<typename Map>
std::vector<std::string> sortedIds(const Map& map) {
    std::vector<std::string> ids;
    for (const auto& pair : map) ids.push_back(pair.first);
    std::sort(ids.begin(), ids.end());
    return ids;
}

std::string stationName(const Doc& doc, const std::string& id) {
    const auto* station = doc.railwayNetwork.getStation(id);
    return station ? station->name : id;
}

const char* stationKind(const Station& s) {
    return s.isSignalBox() ? "signalbox" : s.isDepot() ? "depot" : "station";
}

const char* stopName(StopType type) {
    return type == StopType::Stop ? "stop" : type == StopType::Pass ? "pass" : "none";
}

O tool(const std::string& name, const std::string& description, const std::string& keys,
       A requiredKeys = {}) {
    O properties;
    std::istringstream input(keys);
    for (std::string key; input >> key;) {
        static const std::unordered_set<std::string> ints{
            "minLevel","limit","offset","shiftSeconds","defaultDwellSeconds","index"};
        O property{{"type", ints.count(key) ? "integer" : "string"}};
        if (key == "viaStationIds") property = {{"type","array"},{"items",O{{"type","string"}}}};
        if (key == "stops" || key == "updates") {
            J row = tool("", "", "index stationId occurrenceId stopType arrival departure trackId platform");
            property = {{"type","array"},{"items",*row.find("inputSchema")}};
        }
        if (key == "departureTime" || key == "arrival" || key == "departure")
            property = {{"type",A{"string","integer","null"}},{"description","HH:mm[:ss] 或秒数"}};
        if (key == "index") property["description"] = "从 0 开始，重复站请用 index 或 occurrenceId";
        if (key == "lineDirection") property["enum"] = A{"forward","backward"};
        if (key == "kind") property["enum"] = A{"station","signalbox","depot"};
        if (key == "stopType") property["enum"] = A{"stop","pass","none"};
        properties[key] = property;
    }
    return {{"name",name},{"description",description},{"inputSchema",O{
        {"type","object"},{"properties",properties},{"required",requiredKeys},{"additionalProperties",false}}}};
}

A tools(const Policy& policy, const AiExternalToolProvider& provider) {
    A list{
        tool("get_project_summary","工程计数与权限",""),
        tool("list_stations","查询车站、信号场、列车所","kind minLevel query"),
        tool("get_station_yard","查看站场层、股道与咽喉","stationId",{"stationId"}),
        tool("list_sections_and_nets","平行线网与区间运行秒数",""),
        tool("list_lines","线路站序与正反向区间",""),
        tool("list_train_types_and_ranges","列车种别与号段",""),
        tool("list_trains","查询非模板车次，默认 50 条，最多 200 条","lineId trainTypeId query limit offset"),
        tool("get_train_timetable","按 ID 或车次号查看路径、时刻与校验","trainId trainNumber"),
        tool("find_route_and_tracks","查询前三条路径，可指定站和相邻区间查看股道占用",
             "originStationId destinationStationId viaStationIds queryStationId inSectionId outSectionId",
             {"originStationId","destinationStationId"}),
        tool("list_conflicts","筛选运行冲突","trainId stationId sectionId limit"),
        tool("list_pending_proposals","查询待审提案",""),
        tool("propose_create_train","提议新建一趟独立列车，指定线路或起终点，需人工合并",
             "trainNumber trainName trainTypeId directionLabel formation lineId lineDirection "
             "originStationId destinationStationId viaStationIds departureTime defaultDwellSeconds stops summary",
             {"trainNumber"}),
        tool("propose_update_train_schedule","提议修改单车，以 trainId 或车次号定位，改号须提供 trainId",
             "trainId trainNumber trainName trainTypeId formation directionLabel shiftSeconds updates summary")
    };
    if (provider.listExtraTools)
        for (auto& extra : provider.listExtraTools(policy)) list.push_back(std::move(extra));
    for (auto& item : list)
        item["inputSchema"]["properties"]["timetableId"] = O{
            {"type","string"},{"description","预留：多时刻表 ID（当前默认主时刻表）"}};
    return list;
}

void validateArgs(const O& args, const J& schema) {
    const auto& props = schema.find("properties")->asObject();
    for (const auto& key : schema.find("required")->asArray()) required(args,key.asString());
    for (const auto& [key,value] : args) {
        require(props.count(key), "不支持参数 " + key);
        const auto& spec = props.at(key);
        const auto& type = *spec.find("type");
        require(type.isArray() ? (value.isInt() || value.isString() || value.isNull()) :
                type.asString() == "array" ? value.isArray() :
                type.asString() == "integer" ? value.isInt() : value.isString(), "参数类型错误 " + key);
        if (auto* choices = spec.find("enum")) {
            const auto& options = choices->asArray();
            require(std::any_of(options.begin(), options.end(), [&](const J& v) {
                return v.asString() == value.asString();
            }), "不支持的选项 " + key);
        }
        if (value.isArray()) {
            for (const auto& v : value.asArray()) {
                if (key == "viaStationIds") require(v.isString(), "途经站 ID 应为字符串");
                else {
                    require(v.isObject(), "逐站修改应为对象");
                    validateArgs(v.asObject(), *spec.find("items"));
                }
            }
        }
    }
}

const Train& lookupTrain(const Doc& doc, const O& args) {
    auto id = str(args,"trainId");
    if (!id.empty()) {
        auto it = doc.trains.find(id);
        require(it != doc.trains.end() && !it->second.isTemplateOnly, "找不到可用车次");
        return it->second;
    }
    auto trainNumber = required(args,"trainNumber");
    const Train* result = nullptr;
    for (const auto& [key,t] : doc.trains) {
        if (!t.isTemplateOnly && t.trainNumber == trainNumber) {
            require(!result, "重号，请使用 trainId");
            result = &t;
        }
    }
    require(result, "找不到车次");
    return *result;
}

O trainSummary(const Doc& doc, const Train& t) {
    const auto& records = t.schedule.records;
    O result{{"trainId",t.id},{"trainNumber",t.trainNumber},{"trainName",t.trainName},
             {"trainTypeId",t.trainTypeId},{"directionLabel",t.directionLabel},{"formation",t.formation},
             {"stopCount",int64_t(TimetableService::computeSummary(t.schedule).stopCount)}};
    if (!records.empty()) {
        result["originStationId"] = records.front().stationId;
        result["origin"] = stationName(doc,records.front().stationId);
        result["destinationStationId"] = records.back().stationId;
        result["destination"] = stationName(doc,records.back().stationId);
        result["departure"] = timeText(records.front().departureTime);
        result["arrival"] = timeText(records.back().arrivalTime);
    }
    return result;
}

O pathInfo(const Doc& doc, const TrainRoute& route) {
    A stations, directions;
    for (auto& occ : route.occurrences)
        stations.emplace_back(O{{"stationId",occ.stationId},{"name",stationName(doc,occ.stationId)},
                                {"occurrenceId",occ.occurrenceId}});
    for (auto d : route.directions) directions.emplace_back(d == TraversalDirection::StartToEnd ? "forward" : "backward");
    return {{"stations",stations},{"sectionIds",arrayOf(route.sectionIds)},{"directions",directions}};
}

O timetable(const Doc& doc, const Train& t) {
    auto result = trainSummary(doc,t);
    result["route"] = pathInfo(doc,t.route);
    A stops, issues;
    for (auto& r : t.schedule.records) {
        stops.emplace_back(O{{"stationId",r.stationId},{"stationName",stationName(doc,r.stationId)},
            {"occurrenceId",r.occurrenceId},{"stopType",stopName(r.stopType)},
            {"arrival",timeText(r.arrivalTime)},{"departure",timeText(r.departureTime)},
            {"trackId",optionalValue(r.trackId)},{"platform",r.platform}});
    }
    for (auto& issue : TimetableService::validateTrainTimetable(doc,t)) issues.emplace_back(issue.message);
    result["stops"] = stops;
    result["validationIssues"] = issues;
    return result;
}

std::vector<RouteCandidate> routes(const Doc& doc, const O& args) {
    RouteRequest request;
    request.origin = required(args,"originStationId");
    request.destination = required(args,"destinationStationId");
    request.maxCandidates = 3;
    if (args.count("viaStationIds")) {
        const auto& vias = args.at("viaStationIds").asArray();
        require(vias.size() <= request.maxTotalHops, "途经站过多");
        for (const auto& via : vias) request.vias.push_back({via.asString(),ViaKind::Mandatory,{}});
    }
    auto result = PathFinder::findRoutes(doc.railwayNetwork,request);
    require(result.success && !result.value.empty(), "无可用路径 " + result.errorMessage);
    return std::move(result.value);
}

O routeQuery(const Doc& doc, const O& args) {
    A paths;
    for (auto& c : routes(doc,args)) {
        auto path = pathInfo(doc,c.route);
        A yards;
        const auto query = str(args,"queryStationId");
        const auto in = str(args,"inSectionId"), out = str(args,"outSectionId");
        for (auto& occ : c.route.occurrences) {
            if (query.empty() && in.empty() && out.empty()) break;
            if (!query.empty() && query != occ.stationId) continue;
            auto adj = StationTrackQuery::findAdjacentSectionsForOccurrence(c.route,occ.occurrenceId);
            if (query.empty() && ((!in.empty() && adj.first != in) || (!out.empty() && adj.second != out))) continue;
            if (!in.empty()) adj.first = in;
            if (!out.empty()) adj.second = out;
            A tracks;
            for (auto& t : StationTrackQuery::queryReachableTracks(doc,occ.stationId,adj.first,adj.second,
                    StopType::Stop,StationTrackQuery::Window{0,std::numeric_limits<int64_t>::max()}, {}, {}, true)) {
                A occupancies;
                for (auto& v : t.overlappingOccupancies)
                    occupancies.emplace_back(O{{"trainId",v.trainId},{"trainNumber",v.trainNumber},
                                               {"start",v.startSeconds},{"end",v.endSeconds}});
                tracks.emplace_back(O{{"trackId",t.trackId},{"label",t.displayLabel},
                                      {"canStop",t.capabilityCompatible},{"occupancies",occupancies}});
            }
            yards.emplace_back(O{{"stationId",occ.stationId},{"tracks",tracks}});
        }
        path["yards"] = yards;
        paths.emplace_back(path);
    }
    return {{"routes",paths}};
}

O yardInfo(const Station& station) {
    A layers, tracks, attachments, links;
    for (auto& l : station.yard.layers) layers.emplace_back(O{{"layerId",l.id},{"name",l.name},{"order",l.order}});
    for (auto& t : station.yard.tracks) {
        const auto& cap = t.capabilities;
        tracks.emplace_back(O{{"trackId",t.id},{"layerId",t.layerId},{"code",t.code},{"name",t.name},
            {"direction",t.direction == StationTrackDirection::Bidirectional ? "both" :
                t.direction == StationTrackDirection::LeftToRight ? "leftToRight" : "rightToLeft"},
            {"endKind",t.endKind == StationTrackEndKind::Through ? "through" :
                t.endKind == StationTrackEndKind::DeadEndLeft ? "deadEndLeft" : "deadEndRight"},
            {"canStopPassenger",cap.canStopPassenger},{"canPassThrough",cap.canPassThrough},
            {"canTurnback",cap.canTurnback},{"canStoreTrain",cap.canStoreTrain}});
    }
    for (auto& a : station.yard.attachments)
        attachments.emplace_back(O{{"sectionId",a.sectionId},{"layerId",a.layerId},{"order",a.order},
                                   {"side",a.side == StationThroatSide::Left ? "left" : "right"}});
    for (auto& l : station.yard.links)
        links.emplace_back(O{{"sectionId",l.sectionId},{"trackId",l.trackId},
                             {"side",l.side == StationThroatSide::Left ? "left" : "right"}});
    return {{"stationId",station.id},{"name",station.name},{"layers",layers},{"tracks",tracks},
            {"attachments",attachments},{"links",links}};
}

O proposalInfo(const AiChangeProposal& p) {
    return {{"proposalId",p.id},{"title",p.title},{"kind",int(p.kind)},{"status","pending_review"},
            {"hasBlockingErrors",p.hasBlockingErrors},{"validationIssues",arrayOf(p.validationIssues)},
            {"resolvedConflictCount",p.resolvedConflictCount},{"introducedConflictCount",p.introducedConflictCount},
            {"conflictSummaryLines",arrayOf(p.conflictSummaryLines)}};
}

ConflictCheckOptions options(const Policy& policy) {
    return ConflictChecker::optionsForLevel(policy.conflictLevel,policy.safetyHeadwaySeconds);
}

O queryTool(const std::string& name, const O& args, const Doc& doc, const Policy& policy,
            const std::vector<AiChangeProposal>& pending) {
    const auto& net = doc.railwayNetwork;
    A rows, other;
    const auto query = str(args,"query");
    const auto limit = std::clamp<int64_t>(number(args,"limit",50),1,200);
    if (name == "get_project_summary") {
        int stations = 0, boxes = 0, depots = 0, trains = 0;
        for (auto& [id,s] : net.stations()) {
            stations += s.isPassengerStation();
            boxes += s.isSignalBox();
            depots += s.isDepot();
        }
        for (auto& [id,t] : doc.trains) trains += !t.isTemplateOnly;
        return {{"stations",stations},{"signalBoxes",boxes},{"depots",depots},{"trains",trains},
                {"sections",int64_t(net.sections().size())},{"nets",int64_t(net.sectionNets().size())},
                {"lines",int64_t(net.lines().size())},{"trainTypes",int64_t(doc.trainTypes.size())},
                {"numberRanges",int64_t(doc.trainNumberRanges.size())},
                {"conflicts",int64_t(ConflictChecker::checkAll(doc,options(policy)).size())},
                {"mode",policy.allowWriteProposals ? "propose_write" : "read_only"}};
    }
    if (name == "list_stations") {
        for (auto& id : sortedIds(net.stations())) {
            auto& s = net.stations().at(id);
            if (args.count("kind") && str(args,"kind") != stationKind(s)) continue;
            if (s.level < number(args,"minLevel") || (s.name.find(query) == std::string::npos &&
                s.shortName.find(query) == std::string::npos && id.find(query) == std::string::npos)) continue;
            rows.emplace_back(O{{"stationId",id},{"name",s.name},{"shortName",s.shortName},
                {"kind",stationKind(s)},{"level",s.level},{"hasYard",s.hasStationYard()},
                {"connectedSections",int64_t(net.getConnectedSections(id).size())}});
        }
        return {{"stations",rows}};
    }
    if (name == "get_station_yard") {
        auto* s = net.getStation(required(args,"stationId"));
        require(s,"车站不存在");
        return yardInfo(*s);
    }
    if (name == "list_sections_and_nets") {
        for (auto& [id,n] : net.sectionNets())
            other.emplace_back(O{{"netId",id},{"name",n.name},{"isDoubleLine",n.isDoubleLine},{"isDefault",n.isDefault}});
        for (auto& [id,s] : net.sections())
            rows.emplace_back(O{{"sectionId",id},{"name",s.name},{"startStationId",s.startStationId},
                {"startName",stationName(doc,s.startStationId)},{"endStationId",s.endStationId},
                {"endName",stationName(doc,s.endStationId)},{"netId",s.sectionNetId},
                {"direction",s.direction == SectionDirection::Bidirectional ? "both" :
                    s.direction == SectionDirection::ForwardOnly ? "forward" : "backward"},
                {"baseRunSeconds",seconds(s.baseRunTime)},{"minHeadwaySeconds",seconds(s.minHeadway)}});
        return {{"sections",rows},{"nets",other}};
    }
    if (name == "list_lines") {
        for (auto& [id,l] : net.lines()) {
            A names, segments;
            for (auto& sid : l.stationIds) names.emplace_back(stationName(doc,sid));
            for (size_t i=0; i<l.sectionIds.size(); ++i) {
                auto* s = net.getSection(l.sectionIds[i]);
                auto* rev = i < l.reverseSectionIds.size() && l.reverseSectionIds[i] ?
                    net.getSection(*l.reverseSectionIds[i]) :
                    (s && s->direction == SectionDirection::Bidirectional ? s : nullptr);
                segments.emplace_back(O{{"sectionId",l.sectionIds[i]},{"baseRunSeconds",s ? seconds(s->baseRunTime) : J()},
                    {"reverseSectionId",rev ? J(rev->id) : J()},{"reverseRunSeconds",rev ? seconds(rev->baseRunTime) : J()}});
            }
            rows.emplace_back(O{{"lineId",id},{"name",l.name},{"parentLineId",optionalValue(l.parentLineId)},
                {"stationIds",arrayOf(l.stationIds)},{"stationNames",names},{"segments",segments}});
        }
        return {{"lines",rows}};
    }
    if (name == "list_train_types_and_ranges") {
        for (auto& [id,t] : doc.trainTypes) {
            A defaults;
            for (auto& [key,r] : doc.trainNumberRanges)
                if (doc.getEffectiveNumberRangeTrainTypeId(key) == id) defaults.emplace_back(key);
            rows.emplace_back(O{{"trainTypeId",id},{"name",t.name},{"diaName",t.diaName},
                {"parentTypeId",optionalValue(t.parentTypeId)},{"runTimeFactor",t.runTimeFactor},{"defaultRangeIds",defaults}});
        }
        for (auto& [id,r] : doc.trainNumberRanges)
            other.emplace_back(O{{"rangeId",id},{"name",r.label},{"prefix",r.prefix},{"start",r.startNumber},
                {"end",r.endNumber},{"step",r.step},{"parentRangeId",optionalValue(r.parentRangeId)},
                {"defaultTrainTypeId",optionalValue(r.defaultTrainTypeId)}});
        return {{"trainTypes",rows},{"numberRanges",other}};
    }
    if (name == "list_trains") {
        int64_t matched = 0;
        const auto line = str(args,"lineId"), type = str(args,"trainTypeId");
        for (auto& id : sortedIds(doc.trains)) {
            const auto& t = doc.trains.at(id);
            if (t.isTemplateOnly || (!type.empty() && t.trainTypeId != type) ||
                (t.trainNumber.find(query) == std::string::npos && t.trainName.find(query) == std::string::npos)) continue;
            if (!line.empty()) {
                auto ids = RouteService::describeRoute(net,t.route).coveredLineIds;
                if (std::find(ids.begin(),ids.end(),line) == ids.end()) continue;
            }
            if (matched++ >= number(args,"offset") && int64_t(rows.size()) < limit)
                rows.emplace_back(trainSummary(doc,t));
        }
        return {{"trains",rows},{"total",matched}};
    }
    if (name == "get_train_timetable") return timetable(doc,lookupTrain(doc,args));
    if (name == "find_route_and_tracks") return routeQuery(doc,args);
    if (name == "list_conflicts") {
        const auto train = str(args,"trainId"), station = str(args,"stationId"), section = str(args,"sectionId");
        for (auto& c : ConflictChecker::checkAll(doc,options(policy))) {
            if ((!train.empty() && train != c.trainA && train != c.trainB) ||
                (!station.empty() && station != c.stationId) || (!section.empty() && section != c.sectionId)) continue;
            rows.emplace_back(O{{"trainA",c.trainA},{"trainB",c.trainB},{"stationId",c.stationId},
                {"sectionId",c.sectionId},{"start",c.startSeconds},{"end",c.endSeconds},{"description",c.description}});
            if (int64_t(rows.size()) >= limit) break;
        }
        return {{"conflicts",rows}};
    }
    if (name == "list_pending_proposals") {
        for (auto& p : pending) rows.emplace_back(proposalInfo(p));
        return {{"proposals",rows}};
    }
    throw std::invalid_argument("未知工具 " + name);
}

std::optional<ServiceTime> parseTime(const J& v) {
    if (v.isNull() || (v.isString() && v.asString().empty())) return {};
    if (v.isInt()) {
        require(v.asInt() >= 0 && v.asInt() <= std::numeric_limits<int>::max(),"时刻超出范围");
        return ServiceTime{v.asInt()};
    }
    auto time = TimeParser::parseServiceTime(v.asString());
    require(time.success,time.errorMessage);
    return time.value;
}

TrainRoute createRoute(const Doc& doc, const O& args) {
    if (!args.count("lineId")) return routes(doc,args).front().route;
    require(!args.count("originStationId") && !args.count("destinationStationId") && !args.count("viaStationIds"),
            "请选择线路或起终点其中一种方式");
    auto* line = doc.railwayNetwork.getLine(required(args,"lineId"));
    require(line && line->stationIds.size() >= 2,"线路不存在或站数不足");
    LineSpan span{line->id,line->stationIds.front(),line->stationIds.back()};
    if (str(args,"lineDirection") == "backward") std::swap(span.fromStationId,span.toStationId);
    auto route = RouteService::buildFromLineSpan(doc.railwayNetwork,span);
    require(route.success,route.errorMessage);
    return route.value.route;
}

size_t resolveRow(const Schedule& schedule, const O& edit) {
    std::optional<size_t> match;
    for (size_t i=0; i<schedule.records.size(); ++i) {
        auto& r = schedule.records[i];
        if ((edit.count("index") && number(edit,"index") != int64_t(i)) ||
            (edit.count("stationId") && str(edit,"stationId") != r.stationId) ||
            (edit.count("occurrenceId") && str(edit,"occurrenceId") != r.occurrenceId)) continue;
        require(!match,"停站定位不唯一，请指定 index 或 occurrenceId");
        match = i;
    }
    require(match.has_value(),"未找到指定停站");
    return *match;
}

void editSchedule(Train& train, const Doc& doc, const O& args, bool create) {
    auto& schedule = train.schedule;
    if (!create && args.count("shiftSeconds")) {
        const auto delta = number(args,"shiftSeconds");
        require(delta >= std::numeric_limits<int>::min() && delta <= std::numeric_limits<int>::max(),"平移超出范围");
        auto shifted = TimetableService::shiftSchedule(schedule,delta,0,schedule.records.size()-1);
        require(shifted.success,shifted.errorMessage);
        schedule = std::move(shifted.value);
    }
    auto& records = schedule.records;
    std::vector<const O*> edits(records.size());
    for (auto& v : field(args,create ? "stops" : "updates").asArray()) {
        auto& edit = v.asObject();
        const size_t i = resolveRow(schedule,edit);
        require(!edits[i],"同一停站重复指定");
        edits[i] = &edit;
    }
    auto clock = parseTime(field(args,"departureTime"));
    const auto dwell = number(args,"defaultDwellSeconds",60);
    require(dwell >= 0 && dwell <= std::numeric_limits<int>::max(),"停站秒数超出范围");
    const auto type = doc.trainTypes.find(train.trainTypeId);
    const double factor = type == doc.trainTypes.end() ? 1.0 : type->second.runTimeFactor;
    for (size_t i=0; i<records.size(); ++i) {
        if (!create && !edits[i]) continue;
        auto& r = records[i];
        static const O empty;
        const auto& edit = edits[i] ? *edits[i] : empty;
        if (edit.count("stopType")) {
            const auto stop = str(edit,"stopType");
            r.stopType = stop == "stop" ? StopType::Stop : stop == "pass" ? StopType::Pass : StopType::None;
        }
        if (create && i && clock) {
            auto* section = doc.railwayNetwork.getSection(train.route.sectionIds.at(i-1));
            const double run = section && section->baseRunTime ? section->baseRunTime->seconds * factor : 180;
            require(run >= 0 && run <= std::numeric_limits<int>::max(),"区间基准时分无效");
            clock->seconds += std::llround(run);
            r.arrivalTime = clock;
        }
        if (edit.count("arrival")) r.arrivalTime = parseTime(edit.at("arrival"));
        if (create) {
            if (r.arrivalTime) clock = r.arrivalTime;
            if (clock && i && i+1 < records.size() && r.stopType == StopType::Stop) clock->seconds += dwell;
            r.departureTime = clock;
        }
        if (edit.count("departure")) r.departureTime = parseTime(edit.at("departure"));
        if (edit.count("trackId")) {
            r.trackId = str(edit,"trackId");
            if (r.trackId->empty()) r.trackId.reset();
        }
        if (edit.count("platform")) r.platform = str(edit,"platform");
        if (r.departureTime) clock = r.departureTime;
        TimetableService::normalizeRecord(r,i == 0,i+1 == records.size());
    }
    if (create) require(!records.empty() && records.front().departureTime.has_value(),
                        "请给出 departureTime 或首站出发时间");
}

AiChangeProposal makeProposal(const std::string& name, const O& args, const Doc& doc, uint64_t seq) {
    AiChangeProposal p;
    p.sourceTool = name;
    const bool create = name == "propose_create_train";
    Train train;
    if (create) {
        train.id = "ai_train_" + std::to_string(seq);
        while (doc.trains.count(train.id)) train.id += "_";
        train.route = createRoute(doc,args);
        if (!doc.trainTypes.empty()) train.trainTypeId = sortedIds(doc.trainTypes).front();
    } else {
        p.kind = AiProposalKind::UpdateTrain;
        train = lookupTrain(doc,args);
        p.originalTrain = train;
    }
    train.trainNumber = str(args,"trainNumber",train.trainNumber);
    train.trainName = str(args,"trainName",train.trainName);
    train.formation = str(args,"formation",train.formation);
    train.directionLabel = str(args,"directionLabel",train.directionLabel);
    train.trainTypeId = str(args,"trainTypeId",train.trainTypeId);
    if (create) train.schedule = TimetableService::initializeSchedule(doc,train.route,train.trainTypeId,
        ScheduleInitMode::AllStop,"sched_" + train.id);
    editSchedule(train,doc,args,create);
    p.title = (create ? "新建车次 " : "调整车次 ") + train.trainNumber;
    p.summary = str(args,"summary",p.title);
    p.candidateTrain = std::move(train);
    return p;
}

std::string trainSnapshot(const Train& train) {
    Doc snapshot;
    snapshot.trains.emplace(train.id,train);
    return persistence::ProjectWriter::serializeToString(snapshot,0).value;
}

J resultContent(const J& data, bool error = false) {
    return O{{"content",A{O{{"type","text"},{"text",data.dump(0)}}}},{"isError",error}};
}
}  // namespace

std::string AiBridgeService::exportCompactAiContextText(const Doc& doc, ConflictAnalysisLevel level,
                                                       int64_t safetyHeadwaySeconds) {
    std::ostringstream out;
    const auto& net = doc.railwayNetwork;
    const auto conflicts = ConflictChecker::checkAll(doc,ConflictChecker::optionsForLevel(level,safetyHeadwaySeconds));
    out << "TopoDia 工程概览 | 站点 " << net.stations().size() << " 区间 " << net.sections().size()
        << " 线路 " << net.lines().size() << " 冲突 " << conflicts.size() << "\n平行线网\n";
    for (auto& [id,n] : net.sectionNets()) out << id << ' ' << n.name << (n.isDoubleLine ? " 双线" : " 单线") << '\n';
    out << "车站/信号场/列车所 (等级)\n";
    for (auto& id : sortedIds(net.stations())) {
        auto& s = net.stations().at(id);
        out << id << ' ' << s.name << ' ' << stationKind(s) << " L" << s.level << '\n';
    }
    out << "逻辑线路 (区间基准秒)\n";
    for (auto& [id,l] : net.lines()) {
        out << id << ' ' << l.name;
        for (size_t i=0; i<l.stationIds.size(); ++i) {
            out << ' ' << stationName(doc,l.stationIds[i]);
            if (i < l.sectionIds.size()) {
                auto* s = net.getSection(l.sectionIds[i]);
                if (s) out << "-" << (s->baseRunTime ? std::to_string(s->baseRunTime->seconds) : "?") << "→";
            }
        }
        out << '\n';
    }
    out << "种别\n";
    for (auto& [id,t] : doc.trainTypes) out << id << ' ' << t.name << ' ' << t.diaName << " ×" << t.runTimeFactor << '\n';
    out << "号段\n";
    for (auto& [id,r] : doc.trainNumberRanges)
        out << id << ' ' << r.label << ' ' << r.prefix << r.startNumber << '-' << r.endNumber << '/' << r.step << '\n';
    out << "车次\n";
    for (auto& id : sortedIds(doc.trains)) {
        auto& t = doc.trains.at(id);
        if (t.isTemplateOnly) continue;
        out << id << ' ' << t.trainNumber << ' ' << t.trainName << ' ' << t.trainTypeId;
        auto& records = t.schedule.records;
        if (!records.empty())
            out << ' ' << stationName(doc,records.front().stationId) << timeText(records.front().departureTime).asString()
                << "→" << stationName(doc,records.back().stationId) << timeText(records.back().arrivalTime).asString();
        out << '\n';
    }
    out << "冲突摘要 (前 20 条)\n";
    for (size_t i=0; i<std::min<size_t>(20,conflicts.size()); ++i) out << conflicts[i].description << '\n';
    return out.str();
}

void AiBridgeService::revalidateProposal(AiChangeProposal& p, const Doc& doc, const Policy& policy) const {
    if (p.kind == AiProposalKind::CustomMacro) {
        // The extension owns its preview (including the selected conflict analysis level).
        // An empty layout asks it to check against the layout captured at submission.
        if (!p.customCommandBuilder) {
            p.hasBlockingErrors = true;
            p.validationIssues = {"提案缺少命令构造器"};
        } else if (auto cmd = p.customCommandBuilder(doc,{}); !cmd || cmd->isEmpty()) {
            p.hasBlockingErrors = true;
            p.validationIssues = {"提案依赖的工程数据已改变或命令为空，请重新提交"};
        }
        return;
    }
    p.hasBlockingErrors = false;
    p.validationIssues.clear();
    p.conflictSummaryLines.clear();
    p.introducedConflictCount = p.resolvedConflictCount = 0;
    auto block = [&](std::string message) {
        p.hasBlockingErrors = true;
        p.validationIssues.push_back(std::move(message));
    };
    if (!p.candidateTrain || p.candidateTrain->isTemplateOnly) return block("仅支持非模板车次");
    const auto& train = *p.candidateTrain;
    const auto current = doc.trains.find(train.id);
    if (p.kind == AiProposalKind::CreateTrain) {
        if (current != doc.trains.end() || train.baseTrainId || train.syncWithBase)
            return block("必须新建独立车次，且 ID 不可重复");
    } else {
        if (current == doc.trains.end() || current->second.isTemplateOnly || !p.originalTrain ||
            p.originalTrain->id != train.id) return block("目标车次已不存在或不可修改");
        if (trainSnapshot(current->second) != trainSnapshot(*p.originalTrain))
            return block("目标车次已改变，请重新提交提案以免覆盖后续编辑");
    }
    Doc sandbox = doc;
    sandbox.trains[train.id] = train;
    auto issues = Validator::validateAll(sandbox);
    auto timings = TimetableService::validateTrainTimetable(sandbox,train);
    issues.insert(issues.end(),timings.begin(),timings.end());
    p.hasBlockingErrors = Validator::hasBlockingErrors(issues);
    for (auto& issue : issues) {
        auto& ids = issue.relatedEntityIds;
        if (issue.severity == ValidationSeverity::BusinessWarning &&
            std::find(ids.begin(),ids.end(),train.id) == ids.end()) continue;
        p.validationIssues.push_back(issue.errorCode + " " + issue.message);
    }
    if (p.hasBlockingErrors) return;
    const auto before = ConflictChecker::checkAll(doc,options(policy));
    const auto after = ConflictChecker::checkAll(sandbox,options(policy));
    auto differences = [&](const auto& from, const auto& to, const char* prefix, int& count) {
        std::unordered_set<std::string> keys;
        for (auto& c : to) keys.insert(c.conflictKey);
        for (auto& c : from) {
            if (keys.count(c.conflictKey)) continue;
            ++count;
            p.conflictSummaryLines.push_back(prefix + c.description);
        }
    };
    differences(before,after,"消除 ",p.resolvedConflictCount);
    differences(after,before,"新增 ",p.introducedConflictCount);
}

bool AiBridgeService::updatePendingProposal(const AiChangeProposal& updated, const Doc& doc, const Policy& policy) {
    for (auto& p : pendingProposals_) {
        if (p.id != updated.id || p.kind != updated.kind || !updated.candidateTrain || !p.candidateTrain ||
            updated.candidateTrain->id != p.candidateTrain->id) continue;
        p.candidateTrain = updated.candidateTrain;
        p.title = (p.kind == AiProposalKind::CreateTrain ? "新建车次 " : "调整车次 ") + p.candidateTrain->trainNumber;
        revalidateProposal(p,doc,policy);
        return true;
    }
    return false;
}

std::unique_ptr<MacroCommand> AiBridgeService::buildMergeProposalCommand(const std::string& proposalId,
        const Doc& doc, const LayoutID& layout, std::string* errorOut) const {
    if (errorOut) errorOut->clear();
    for (auto& proposal : pendingProposals_) {
        if (proposal.id != proposalId) continue;
        auto p = proposal;
        revalidateProposal(p,doc,{});
        if (p.hasBlockingErrors) {
            if (errorOut) *errorOut = p.validationIssues.empty() ? "提案校验失败" : p.validationIssues.front();
            return {};
        }
        if (p.kind == AiProposalKind::CustomMacro) {
            auto cmd = p.customCommandBuilder(doc,layout);
            if (!cmd || cmd->isEmpty()) {
                if (errorOut) *errorOut = "工程或当前布局已改变，无法安全合并，请重新提交";
                return {};
            }
            Doc sandbox = doc;
            auto result = cmd->execute(sandbox);
            if (!result.success) {
                if (errorOut) *errorOut = result.errorMessage;
                return {};
            }
            const auto issues = Validator::validateAll(sandbox);
            if (Validator::hasBlockingErrors(issues)) {
                if (errorOut) *errorOut = "当前工程无法通过合并校验，请重新提交提案";
                return {};
            }
            // Preview execution retains undo state. Only hand a fresh command to the session.
            auto fresh = p.customCommandBuilder(doc,layout);
            if (!fresh || fresh->isEmpty()) {
                if (errorOut) *errorOut = "无法重建提案命令，请重新提交";
                return {};
            }
            return fresh;
        }
        auto cmd = std::make_unique<MacroCommand>("合并 AI 提案: " + p.title);
        if (p.kind == AiProposalKind::CreateTrain) cmd->addCommand(std::make_unique<CreateTrainCommand>(*p.candidateTrain));
        else cmd->addCommand(std::make_unique<ReplaceTrainCommand>(*p.candidateTrain));
        return cmd;
    }
    if (errorOut) *errorOut = "提案不存在或不可用";
    return {};
}

bool AiBridgeService::removePendingProposal(const std::string& id) {
    for (auto it=pendingProposals_.begin(); it!=pendingProposals_.end(); ++it) {
        if (it->id != id) continue;
        pendingProposals_.erase(it);
        return true;
    }
    return false;
}

J AiBridgeService::handleJsonRpcRequest(const J& request, const Doc& doc, const LayoutID& layout,
                                       const Policy& policy, uint64_t revision) {
    const auto& rpc = request.asObject();
    const auto method = str(rpc,"method");
    O response{{"jsonrpc","2.0"},{"id",field(rpc,"id")}};
    auto error = [&](int code, const std::string& message) {
        response["error"] = O{{"code",code},{"message",message}};
        return response;
    };
    if (str(rpc,"jsonrpc") != "2.0" || method.empty()) return error(-32600,"Invalid Request");
    // Null signals a notification to the HTTP transport. Never stage an unacknowledged write.
    if (!rpc.count("id") || method.rfind("notifications/",0) == 0) return J{};
    if (method == "initialize") {
        response["result"] = O{{"protocolVersion","2025-03-26"},
            {"capabilities",O{{"tools",O{{"listChanged",false}}}}},
            {"serverInfo",O{{"name","TopoDia"},{"version","1.1.0"}}}};
    } else if (method == "ping") response["result"] = O{};
    else if (method == "tools/list") response["result"] = O{{"tools",tools(policy,provider_)}};
    else if (method == "tools/call") {
        const auto& params = field(rpc,"params").asObject();
        const auto name = str(params,"name");
        if (name.empty() || (params.count("arguments") && !params.at("arguments").isObject()))
            return error(-32602,"Invalid params");
        const auto& args = field(params,"arguments").asObject();
        try {
            auto stage = [&](AiChangeProposal p) {
                require(policy.allowWriteProposals,"当前为只读模式，请先允许 AI 提交修改提案");
                p.id = "ai_prop_" + std::to_string(nextProposalSeq_++);
                p.baseDocumentRevision = revision;
                revalidateProposal(p,doc,policy);
                pendingProposals_.push_back(std::move(p));
                return pendingProposals_.back().id;
            };
            bool builtin = false;
            for (auto& entry : tools(policy,{})) {
                if (entry.find("name")->asString() != name) continue;
                builtin = true;
                validateArgs(args,*entry.find("inputSchema"));
                break;
            }
            J data;
            if (name == "propose_create_train" || name == "propose_update_train_schedule") {
                require(policy.allowWriteProposals,"当前为只读模式，请先允许 AI 提交修改提案");
                stage(makeProposal(name,args,doc,nextProposalSeq_));
                data = proposalInfo(pendingProposals_.back());
            } else if (builtin) data = queryTool(name,args,doc,policy,pendingProposals_);
            else {
                auto extra = provider_.callExtraTool ? provider_.callExtraTool(name,args,doc,layout,policy,stage) : std::nullopt;
                require(extra.has_value(),"未知工具 " + name);
                data = *extra;
            }
            response["result"] = resultContent(data);
        } catch (const std::exception& ex) {
            response["result"] = resultContent(O{{"error",ex.what()}},true);
        }
    } else return error(-32601,"Method not found");
    return response;
}

}  // namespace railweave::app
