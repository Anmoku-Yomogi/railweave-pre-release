#include "app/AiBridgeService.h"

#include "app/TrainCommands.h"
#include "core/Persistence.h"
#include "core/Validation.h"
#include "logic/RouteService.h"
#include "logic/StationTrackQuery.h"
#include "logic/TimetableService.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <limits>
#include <map>
#include <tuple>
#include <unordered_map>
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
        if (key == "includeWarnings" || key == "clearAll")
            property = {{"type","boolean"},{"default",key == "includeWarnings"}};
        if (key == "hasYard" || key == "hasConflict") property = {{"type","boolean"}};
        if (key == "summaryOnly" || key == "includeHealthOverview" || key == "includePassStops" || key == "includeRoute")
            property = {{"type","boolean"},{"default",key == "includePassStops" || key == "includeRoute"}};
        if (key == "offset") property = {{"type","integer"},{"minimum",0},{"default",0}};
        if (key == "minConnectedSections") property = {{"type","integer"},{"minimum",0}};
        if (key == "occupancyStartTime" || key == "occupancyEndTime")
            property = {{"type",A{"string","integer"}},{"minimum",0},{"description","HH:mm[:ss] 或秒数"}};
        if (key == "maxOccupanciesPerTrack")
            property = {{"type","integer"},{"default",30},{"minimum",1},{"maximum",200}};
        if (key == "limit") {
            bool large = name == "list_stations" || name == "list_sections_and_nets";
            property = {{"type","integer"},{"default",large ? 100 : 50},{"minimum",1},{"maximum",large ? 300 : 200}};
        }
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

bool isReadTool(const std::string& name) {
    return name.rfind("propose_",0) != 0 && name != "discard_pending_proposal";
}

A tools(const Policy& policy, const AiExternalToolProvider& provider) {
    A list{
        tool("get_project_summary","工程计数与权限","includeHealthOverview"),
        tool("list_stations","查询车站、信号场、列车所","kind minLevel query limit offset hasYard minConnectedSections"),
        tool("get_station_yard","查看站场层、股道与咽喉（返回顶层 layers、tracks、attachments、links）","stationId",{"stationId"}),
        tool("list_sections_and_nets","平行线网与区间运行秒数","netId stationId query summaryOnly limit offset"),
        tool("list_lines","线路站序与正反向区间",""),
        tool("list_train_types_and_ranges","列车种别与号段",""),
        tool("list_trains","查询车次，默认 50 条，最多 200 条","lineId trainTypeId query limit offset stationId sectionId hasConflict"),
        tool("get_train_timetable","按 ID 或车次号查看路径与时刻，validationIssues 仅含单车结构校验，跨车冲突请查 list_conflicts","trainId trainNumber includePassStops includeRoute"),
        tool("find_route_and_tracks","查询前三条路径，可指定站和相邻区间查看股道占用",
             "originStationId destinationStationId viaStationIds queryStationId inSectionId outSectionId occupancyStartTime occupancyEndTime maxOccupanciesPerTrack",
             {"originStationId","destinationStationId"}),
        tool("list_conflicts","按当前软件设置的冲突级别筛选运行冲突","trainId stationId sectionId limit offset"),
        tool("list_pending_proposals","查询待审提案",""),
        tool("get_diagnostics_and_recent_errors","查询工程校验、最近软件报错与待审提案错误","includeWarnings limit offset errorCode"),
        tool("discard_pending_proposal","撤回指定待审提案或清空全部草稿，需提案写入权限","proposalId clearAll"),
        tool("propose_create_train","提议新建一趟独立列车，指定线路或起终点，需人工合并",
             "trainNumber trainName trainTypeId directionLabel formation lineId lineDirection "
             "originStationId destinationStationId viaStationIds departureTime defaultDwellSeconds stops summary",
             {"trainNumber"}),
        tool("propose_update_train_schedule","提议修改单车，以 trainId 或车次号定位，改号须提供 trainId",
             "trainId trainNumber trainName trainTypeId formation directionLabel shiftSeconds updates summary")
    };
    if (provider.listExtraTools)
        for (auto& extra : provider.listExtraTools(policy)) list.push_back(std::move(extra));
    for (auto& item : list) {
        item["inputSchema"]["properties"]["timetableId"] = O{
            {"type","string"},{"description","预留：多时刻表 ID（当前默认主时刻表）"}};
        if (isReadTool(item.find("name")->asString()))
            item["inputSchema"]["properties"]["includePendingDraft"] = O{
                {"type","boolean"},{"default",true},{"description","叠加待审草稿，关闭时仅查询正式工程"}};
    }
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
                type.asString() == "boolean" ? value.isBool() :
                type.asString() == "integer" ? value.isInt() : value.isString(), "参数类型错误 " + key);
        if (key == "offset" || key == "minConnectedSections") require(value.asInt() >= 0,"参数不能为负 " + key);
        if (key == "occupancyStartTime" || key == "occupancyEndTime")
            require(value.isInt() || (value.isString() && !value.asString().empty()),"缺少时刻 " + key);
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
    auto trainNumber = str(args,"trainNumber");
    require(!trainNumber.empty(),"缺少参数 trainId 或 trainNumber");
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

O timetable(const Doc& doc, const Train& t, const O& args) {
    auto result = trainSummary(doc,t);
    if (field(args,"includeRoute").asBool(true)) result["route"] = pathInfo(doc,t.route);
    A stops, issues;
    for (auto& r : t.schedule.records) {
        if (r.stopType == StopType::Pass && !field(args,"includePassStops").asBool(true)) continue;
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

std::optional<ServiceTime> parseTime(const J& v);

O routeQuery(const Doc& doc, const O& args) {
    const auto query = str(args,"queryStationId");
    const auto in = str(args,"inSectionId"), out = str(args,"outSectionId");
    const auto start = parseTime(field(args,"occupancyStartTime"));
    const auto end = parseTime(field(args,"occupancyEndTime"));
    const StationTrackQuery::Window window{start ? start->seconds : 0,
        end ? end->seconds : std::numeric_limits<int64_t>::max()};
    require(window.first <= window.second,"占用结束时间不能早于开始时间");
    const auto limit = size_t(std::clamp<int64_t>(number(args,"maxOccupanciesPerTrack",30),1,200));
    auto trackDetails = [&](const StationID& id, const StationTrackQuery::Sections& adj) {
        A tracks;
        for (auto& t : StationTrackQuery::queryReachableTracks(doc,id,adj.first,adj.second,
                StopType::Stop,window,{}, {},true)) {
            auto& hits = t.overlappingOccupancies;
            const auto count = std::min(limit,hits.size());
            std::partial_sort(hits.begin(),hits.begin()+count,hits.end(),[](const auto& a,const auto& b) {
                return std::tie(a.startSeconds,a.endSeconds,a.trainId,a.occurrenceId) <
                       std::tie(b.startSeconds,b.endSeconds,b.trainId,b.occurrenceId);
            });
            A occupancies;
            for (size_t i=0;i<count;++i) {
                const auto& v = hits[i];
                occupancies.emplace_back(O{{"trainId",v.trainId},{"trainNumber",v.trainNumber},
                                            {"start",v.startSeconds},{"end",v.endSeconds}});
            }
            const auto& cap = t.capabilities;
            tracks.emplace_back(O{{"trackId",t.trackId},{"label",t.displayLabel},{"canStop",t.capabilityCompatible},
                {"canStopPassenger",cap.canStopPassenger},{"canPassThrough",cap.canPassThrough},
                {"canTurnback",cap.canTurnback},{"canStoreTrain",cap.canStoreTrain},
                {"totalOccupancies",int64_t(hits.size())},{"truncated",hits.size()>limit},{"occupancies",occupancies}});
        }
        return tracks;
    };
    O result;
    if (!query.empty()) {
        require(doc.railwayNetwork.getStation(query),"车站不存在");
        result["queriedStationYard"] = O{{"stationId",query},{"stationName",stationName(doc,query)},
                                          {"tracks",trackDetails(query,{})}};
    }
    A paths;
    for (auto& c : routes(doc,args)) {
        auto path = pathInfo(doc,c.route);
        A yards, reachable;
        std::unordered_set<std::string> seen;
        for (auto& occ : c.route.occurrences) {
            if (query.empty() && in.empty() && out.empty()) break;
            if (!query.empty() && query != occ.stationId) continue;
            auto adj = StationTrackQuery::findAdjacentSectionsForOccurrence(c.route,occ.occurrenceId);
            if ((!in.empty() && adj.first != in) || (!out.empty() && adj.second != out)) continue;
            if (query.empty()) {
                yards.emplace_back(O{{"stationId",occ.stationId},{"tracks",trackDetails(occ.stationId,adj)}});
            } else {
                auto ids = doc.railwayNetwork.getReachableTracks(query,adj.first,adj.second,false,false,false);
                for (const auto& id : ids) if (seen.insert(id).second) reachable.emplace_back(id);
                yards.emplace_back(O{{"stationId",query},{"occurrenceId",occ.occurrenceId},{"reachableTrackIds",arrayOf(ids)}});
            }
        }
        if (!query.empty()) path["reachableTrackIds"] = std::move(reachable);
        path["yards"] = std::move(yards);
        paths.emplace_back(std::move(path));
    }
    result["routes"] = std::move(paths);
    return result;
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
            {"isHighRisk",p.isHighRisk},{"highRiskReason",p.highRiskReason},
            {"sourceTool",p.sourceTool},{"createdEntities",p.createdEntities},
            {"dependsOnEarlierPending",p.dependsOnEarlierPending},{"lastMergeError",p.lastMergeError},
            {"hasBlockingErrors",p.hasBlockingErrors},{"validationIssues",arrayOf(p.validationIssues)},
            {"resolvedConflictCount",p.resolvedConflictCount},{"introducedConflictCount",p.introducedConflictCount},
            {"conflictSummaryLines",arrayOf(p.conflictSummaryLines)}};
}

ConflictCheckOptions options(const Policy& policy) {
    return ConflictChecker::optionsForLevel(policy.conflictLevel,policy.safetyHeadwaySeconds);
}

struct Page {
    int64_t offset, limit, total = 0;
    explicit Page(const O& args, bool large = false)
        : offset(number(args,"offset")),
          limit(std::clamp<int64_t>(number(args,"limit",large ? 100 : 50),1,large ? 300 : 200)) {}
    bool take() {
        const auto index = total++;
        return index >= offset && index-offset < limit;
    }
    O finish(O result, const char* key = "total") const {
        result[key] = total;
        result["offset"] = offset;
        result["appliedLimit"] = limit;
        result["hasMore"] = total-offset > limit;
        return result;
    }
};

const char* conflictType(GlobalConflictType type) {
    switch (type) {
    case GlobalConflictType::SingleTrackHeadOn: return "single_track_head_on";
    case GlobalConflictType::HeadwayViolation: return "headway_violation";
    case GlobalConflictType::IllegalOvertake: return "illegal_overtake";
    case GlobalConflictType::PlatformOverlap: return "platform_overlap";
    }
    return "unknown";
}

void increment(O& counts, const std::string& key) {
    auto& count = counts[key];
    count = count.asInt()+1;
}

struct SectionCounts {
    int64_t total = 0, run = 0, headway = 0;
    void add(const Section& s) {
        ++total;
        run += !s.baseRunTime;
        headway += !s.minHeadway;
    }
    void append(O& result) const {
        result["missingBaseRunSecondsCount"] = run;
        result["missingMinHeadwaySecondsCount"] = headway;
    }
};

O healthOverview(const Doc& doc, const std::vector<GlobalConflict>& conflicts) {
    const auto& net = doc.railwayNetwork;
    std::unordered_map<std::string,std::vector<std::string>> edges;
    std::unordered_map<std::string,int> names;
    std::map<std::pair<std::string,std::string>,int> directions;
    int duplicates = 0, isolated = 0, asymmetric = 0;
    for (const auto& [id,s] : net.stations()) {
        edges.try_emplace(id);
        duplicates += ++names[s.name] == 2;
    }
    SectionCounts missing;
    for (const auto& [id,s] : net.sections()) {
        missing.add(s);
        const auto& a = s.startStationId;
        const auto& b = s.endStationId;
        if (!edges.count(a) || !edges.count(b)) continue;
        edges[a].push_back(b);
        edges[b].push_back(a);
        if (a != b) directions[std::minmax(a,b)] |= s.direction == SectionDirection::Bidirectional ? 3 :
            ((a < b) == (s.direction == SectionDirection::ForwardOnly) ? 1 : 2);
    }
    for (const auto& entry : directions) asymmetric += entry.second != 3;
    std::unordered_set<std::string> visited;
    std::vector<int64_t> sizes;
    for (const auto& [id,neighbors] : edges) {
        isolated += neighbors.empty();
        if (!visited.insert(id).second) continue;
        std::vector<std::string> queue{id};
        for (size_t i=0;i<queue.size();++i)
            for (const auto& next : edges.at(queue[i]))
                if (visited.insert(next).second) queue.push_back(next);
        sizes.push_back(int64_t(queue.size()));
    }
    const auto count = int64_t(sizes.size());
    std::sort(sizes.begin(),sizes.end(),std::greater<>());
    if (sizes.size()>10) sizes.resize(10);
    O types{{"single_track_head_on",0},{"headway_violation",0},{"illegal_overtake",0},{"platform_overlap",0}}, warnings;
    for (const auto& c : conflicts) increment(types,conflictType(c.type));
    for (const auto& issue : Validator::validateBusinessWarnings(doc)) increment(warnings,issue.errorCode);
    O result{{"connectedComponents",O{{"count",count},{"topComponentSizes",arrayOf(sizes)}}},
        {"isolatedStationCount",isolated},{"duplicateStationNameCount",duplicates},{"asymmetricSectionCount",asymmetric},
        {"conflictCountsByType",types},{"warningCountsByCode",warnings}};
    missing.append(result);
    return result;
}

O queryTool(const std::string& name, const O& args, const Doc& doc, const Policy& policy,
            const std::vector<AiChangeProposal>& pending, const AiExternalToolProvider& provider) {
    const auto& net = doc.railwayNetwork;
    A rows, other;
    const auto query = str(args,"query");
    Page page(args,name == "list_stations" || name == "list_sections_and_nets");
    if (name == "get_project_summary") {
        int stations = 0, boxes = 0, depots = 0, trains = 0;
        for (auto& [id,s] : net.stations()) {
            stations += s.isPassengerStation();
            boxes += s.isSignalBox();
            depots += s.isDepot();
        }
        for (auto& [id,t] : doc.trains) trains += !t.isTemplateOnly;
        const auto conflicts = ConflictChecker::checkAll(doc,options(policy));
        O result{{"stations",stations},{"signalBoxes",boxes},{"depots",depots},{"trains",trains},
                {"sections",int64_t(net.sections().size())},{"nets",int64_t(net.sectionNets().size())},
                {"lines",int64_t(net.lines().size())},{"trainTypes",int64_t(doc.trainTypes.size())},
                {"numberRanges",int64_t(doc.trainNumberRanges.size())},
                {"conflicts",int64_t(conflicts.size())},
                {"allowDangerousOperations",policy.allowWriteProposals && policy.allowDangerousOperations},
                {"mode",policy.allowWriteProposals ? "propose_write" : "read_only"}};
        if (field(args,"includeHealthOverview").asBool()) result["healthOverview"] = healthOverview(doc,conflicts);
        return result;
    }
    if (name == "list_stations") {
        for (auto& id : sortedIds(net.stations())) {
            auto& s = net.stations().at(id);
            if (args.count("kind") && str(args,"kind") != stationKind(s)) continue;
            if (s.level < number(args,"minLevel") || (s.name.find(query) == std::string::npos &&
                s.shortName.find(query) == std::string::npos && id.find(query) == std::string::npos)) continue;
            if (args.count("hasYard") && field(args,"hasYard").asBool() != s.hasStationYard()) continue;
            const auto connected = int64_t(net.getConnectedSections(id).size());
            if (connected < number(args,"minConnectedSections") || !page.take()) continue;
            rows.emplace_back(O{{"stationId",id},{"name",s.name},{"shortName",s.shortName},
                {"kind",stationKind(s)},{"level",s.level},{"hasYard",s.hasStationYard()},
                {"connectedSections",connected}});
        }
        return page.finish({{"stations",rows}});
    }
    if (name == "get_station_yard") {
        auto* s = net.getStation(required(args,"stationId"));
        require(s,"车站不存在");
        return yardInfo(*s);
    }
    if (name == "list_sections_and_nets") {
        const auto netId = str(args,"netId"), station = str(args,"stationId");
        const bool summary = field(args,"summaryOnly").asBool();
        SectionCounts total;
        std::unordered_map<std::string,SectionCounts> counts;
        for (const auto& id : sortedIds(net.sections())) {
            const auto& s = net.sections().at(id);
            if (!netId.empty() && netId != s.sectionNetId) continue;
            if (!station.empty() && station != s.startStationId && station != s.endStationId) continue;
            if (!query.empty() && id.find(query) == std::string::npos && s.name.find(query) == std::string::npos &&
                stationName(doc,s.startStationId).find(query) == std::string::npos &&
                stationName(doc,s.endStationId).find(query) == std::string::npos) continue;
            if (summary) {
                total.add(s);
                counts[s.sectionNetId].add(s);
            }
            if (!page.take() || summary) continue;
            rows.emplace_back(O{{"sectionId",id},{"name",s.name},{"startStationId",s.startStationId},
                {"startName",stationName(doc,s.startStationId)},{"endStationId",s.endStationId},
                {"endName",stationName(doc,s.endStationId)},{"netId",s.sectionNetId},
                {"direction",s.direction == SectionDirection::Bidirectional ? "both" :
                    s.direction == SectionDirection::ForwardOnly ? "forward" : "backward"},
                {"baseRunSeconds",seconds(s.baseRunTime)},{"minHeadwaySeconds",seconds(s.minHeadway)}});
        }
        for (const auto& id : sortedIds(net.sectionNets())) {
            if (!netId.empty() && id != netId) continue;
            const auto& n = net.sectionNets().at(id);
            O item{{"netId",id},{"name",n.name},{"isDoubleLine",n.isDoubleLine},{"isDefault",n.isDefault}};
            if (summary) {
                item["sectionCount"] = counts[id].total;
                counts[id].append(item);
            }
            other.emplace_back(std::move(item));
        }
        O result{{"sections",rows},{"nets",other},{"summaryOnly",summary}};
        if (summary) total.append(result);
        return page.finish(std::move(result),"totalSections");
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
        std::unordered_map<std::string,int> counts;
        for (const auto& [id,t] : doc.trains) if (!t.isTemplateOnly) ++counts[t.trainTypeId];
        for (auto& [id,t] : doc.trainTypes) {
            A defaults;
            for (auto& [key,r] : doc.trainNumberRanges)
                if (doc.getEffectiveNumberRangeTrainTypeId(key) == id) defaults.emplace_back(key);
            rows.emplace_back(O{{"trainTypeId",id},{"name",t.name},{"diaName",t.diaName},{"trainCount",counts[id]},
                {"parentTypeId",optionalValue(t.parentTypeId)},{"runTimeFactor",t.runTimeFactor},{"defaultRangeIds",defaults}});
        }
        for (auto& [id,r] : doc.trainNumberRanges)
            other.emplace_back(O{{"rangeId",id},{"name",r.label},{"prefix",r.prefix},{"start",r.startNumber},
                {"end",r.endNumber},{"step",r.step},{"parentRangeId",optionalValue(r.parentRangeId)},
                {"defaultTrainTypeId",optionalValue(r.defaultTrainTypeId)}});
        return {{"trainTypes",rows},{"numberRanges",other}};
    }
    if (name == "list_trains") {
        const auto station = str(args,"stationId"), section = str(args,"sectionId");
        std::unordered_set<std::string> involved;
        if (args.count("hasConflict")) {
            for (const auto& c : ConflictChecker::checkAll(doc,options(policy))) {
                involved.insert(c.trainA);
                involved.insert(c.trainB);
            }
        }
        const auto line = str(args,"lineId"), type = str(args,"trainTypeId");
        for (auto& id : sortedIds(doc.trains)) {
            const auto& t = doc.trains.at(id);
            if (t.isTemplateOnly || (!type.empty() && t.trainTypeId != type) ||
                (t.trainNumber.find(query) == std::string::npos && t.trainName.find(query) == std::string::npos)) continue;
            if (args.count("hasConflict") && bool(involved.count(id)) != field(args,"hasConflict").asBool()) continue;
            if (!station.empty() && std::none_of(t.route.occurrences.begin(),t.route.occurrences.end(),
                    [&](const auto& occ) { return occ.stationId == station; })) continue;
            if (!section.empty() && std::find(t.route.sectionIds.begin(),t.route.sectionIds.end(),section)
                    == t.route.sectionIds.end()) continue;
            if (!line.empty()) {
                auto ids = RouteService::describeRoute(net,t.route).coveredLineIds;
                if (std::find(ids.begin(),ids.end(),line) == ids.end()) continue;
            }
            if (!page.take()) continue;
            auto item = trainSummary(doc,t);
            if (provider.decorateTrainJson) provider.decorateTrainJson(doc,t,item);
            rows.emplace_back(std::move(item));
        }
        return page.finish({{"trains",rows}});
    }
    if (name == "get_train_timetable") {
        const auto& t = lookupTrain(doc,args);
        auto item = timetable(doc,t,args);
        if (provider.decorateTrainJson) provider.decorateTrainJson(doc,t,item);
        return item;
    }
    if (name == "find_route_and_tracks") return routeQuery(doc,args);
    if (name == "list_conflicts") {
        const auto train = str(args,"trainId"), station = str(args,"stationId"), section = str(args,"sectionId");
        for (auto& c : ConflictChecker::checkAll(doc,options(policy))) {
            if ((!train.empty() && train != c.trainA && train != c.trainB) ||
                (!station.empty() && station != c.stationId) || (!section.empty() && section != c.sectionId)) continue;
            if (!page.take()) continue;
            rows.emplace_back(O{{"type",conflictType(c.type)},{"conflictKey",c.conflictKey},{"trainA",c.trainA},{"trainB",c.trainB},{"stationId",c.stationId},
                {"sectionId",c.sectionId},{"start",c.startSeconds},{"end",c.endSeconds},{"description",c.description}});
        }
        const auto level = policy.conflictLevel;
        O result{{"conflicts",rows},{"safetyHeadwaySeconds",policy.safetyHeadwaySeconds},
            {"level",level == ConflictAnalysisLevel::Light ? "light" : level == ConflictAnalysisLevel::Medium ? "medium" : "heavy"}};
        if (!station.empty() && level != ConflictAnalysisLevel::Heavy)
            result["note"] = "当前冲突检测级别不包含车站股道冲突；如需查询站内冲突，请在设置中切换为 heavy 或在 Support 版调用 analyze_conflicts_advanced(level='heavy')";
        return page.finish(std::move(result));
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

AiChangeProposal makeProposal(const std::string& name, const O& args, const Doc& doc, const Doc& base, uint64_t seq) {
    AiChangeProposal p;
    p.sourceTool = name;
    const bool create = name == "propose_create_train";
    Train train;
    if (create) {
        train.id = "ai_train_" + std::to_string(seq);
        while (doc.trains.count(train.id) || base.trains.count(train.id)) train.id += "_";
        train.route = createRoute(doc,args);
        if (!doc.trainTypes.empty()) train.trainTypeId = sortedIds(doc.trainTypes).front();
    } else {
        p.kind = AiProposalKind::UpdateTrain;
        train = lookupTrain(doc,args);
        require(!(train.baseTrainId && train.syncWithBase),
            "该车次已绑定模板并开启自动同步，直接修改会在模板同步时被覆盖；请在 Support 版修改对应模板，或先解绑同步/调整偏移后再编辑");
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
    if (create) p.createdEntities = {{"createdTrainId",train.id},{"trainNumber",train.trainNumber}};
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

namespace {
using Macro = std::unique_ptr<MacroCommand>;

Macro proposalCommand(const AiChangeProposal& p, const Doc& doc, const LayoutID& layout) {
    if (p.kind == AiProposalKind::CustomMacro) {
        require(bool(p.customCommandBuilder),"提案缺少命令构造器");
        auto cmd = p.customCommandBuilder(doc,layout);
        require(cmd && !cmd->isEmpty(),"提案依赖的工程数据或布局已改变，请检查前置提案或重新提交");
        return cmd;
    }
    require(p.candidateTrain && !p.candidateTrain->isTemplateOnly,"仅支持可编辑车次");
    const auto& train = *p.candidateTrain;
    const auto current = doc.trains.find(train.id);
    auto cmd = std::make_unique<MacroCommand>("合并 AI 提案: " + p.title);
    if (p.kind == AiProposalKind::CreateTrain) {
        require(current == doc.trains.end() && !train.baseTrainId && !train.syncWithBase,
                "必须新建独立车次，且 ID 不可重复");
        cmd->addCommand(std::make_unique<CreateTrainCommand>(train));
    } else {
        require(current != doc.trains.end() && !current->second.isTemplateOnly && p.originalTrain &&
                p.originalTrain->id == train.id,"目标车次已不存在或不可修改");
        require(trainSnapshot(current->second) == trainSnapshot(*p.originalTrain),
                "目标车次已改变，请重新提交提案以免覆盖后续编辑");
        cmd->addCommand(std::make_unique<ReplaceTrainCommand>(train));
    }
    return cmd;
}

// A failed step, including a throwing extension, must leave its input untouched.
Doc replayStep(const AiChangeProposal& p, const Doc& before, const LayoutID& layout) {
    auto cmd = proposalCommand(p,before,layout);
    Doc after = before;
    auto result = cmd->execute(after);
    require(result.success,result.errorMessage.empty() ? "提案命令执行失败" : result.errorMessage);
    return after;
}

void compareConflicts(AiChangeProposal& p, const Doc& doc, const Doc& sandbox, const Policy& policy) {
    const auto opts = p.conflictOptions.value_or(options(policy));
    const auto before = ConflictChecker::checkAll(doc,opts);
    const auto after = ConflictChecker::checkAll(sandbox,opts);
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

// Only the review pass needs the conflict diff. Merge and dependency checks still
// execute the real command and check both project and single-train constraints.
std::optional<Doc> validateStep(AiChangeProposal& p, const Doc& before, const LayoutID& layout,
                                const Policy* policy, Macro* fresh = nullptr) {
    p.hasBlockingErrors = false;
    p.validationIssues.clear();
    if (policy) {
        p.conflictSummaryLines.clear();
        p.introducedConflictCount = p.resolvedConflictCount = 0;
    }
    try {
        Doc after = replayStep(p,before,layout);
        auto issues = Validator::validateAll(after,false);
        if (p.candidateTrain) {
            auto timings = TimetableService::validateTrainTimetable(after,*p.candidateTrain);
            issues.insert(issues.end(),timings.begin(),timings.end());
        }
        p.hasBlockingErrors = Validator::hasBlockingErrors(issues);
        if (p.hasBlockingErrors)
            std::stable_partition(issues.begin(),issues.end(),[](const auto& issue) {
                return Validator::hasBlockingErrors({issue});
            });
        for (const auto& issue : issues) {
            const auto& ids = issue.relatedEntityIds;
            if (p.candidateTrain && issue.severity == ValidationSeverity::BusinessWarning &&
                std::find(ids.begin(),ids.end(),p.candidateTrain->id) == ids.end()) continue;
            p.validationIssues.push_back(issue.errorCode + " " + issue.message);
        }
        if (!p.hasBlockingErrors) {
            if (policy) compareConflicts(p,before,after,*policy);
            // Never reuse an executed command. Its undo state belongs to the dry run.
            if (fresh) *fresh = proposalCommand(p,before,layout);
        }
        return after;
    } catch (const std::exception& ex) {
        p.validationIssues = {ex.what()};
    } catch (...) {
        p.validationIssues = {"重演提案时发生未知错误"};
    }
    p.hasBlockingErrors = true;
    return std::nullopt;
}

void checkDependency(AiChangeProposal& p, const Doc& base, const LayoutID& layout, bool hasEarlier) {
    p.dependsOnEarlierPending = false;
    if (hasEarlier && !p.hasBlockingErrors) {
        auto standalone = p;
        validateStep(standalone,base,layout,nullptr);
        p.dependsOnEarlierPending = standalone.hasBlockingErrors;
    }
}
}  // namespace

Doc AiBridgeService::buildEffectiveDocument(const Doc& base, const LayoutID& layout, size_t stop,
                                             std::vector<std::string>* errors) const {
    Doc sim = base;
    for (size_t i = 0; i < std::min(stop,pendingProposals_.size()); ++i) {
        const auto& p = pendingProposals_[i];
        try {
            sim = replayStep(p,sim,layout);
        } catch (const std::exception& ex) {
            if (errors) errors->push_back(p.id + ": " + ex.what());
        } catch (...) {
            if (errors) errors->push_back(p.id + ": 重演提案时发生未知错误");
        }
    }
    return sim;
}

void AiBridgeService::revalidateProposal(AiChangeProposal& p, const Doc& doc, const Policy& policy) const {
    validateStep(p,doc,{},&policy);
}

void AiBridgeService::revalidateAllProposals(const Doc& base, const LayoutID& layout, const Policy& policy) {
    if (pendingProposals_.empty()) return;
    Doc sim = base;
    for (size_t i = 0; i < pendingProposals_.size(); ++i) {
        auto& p = pendingProposals_[i];
        auto after = validateStep(p,sim,layout,&policy);
        checkDependency(p,base,layout,i > 0);
        if (after) sim = std::move(*after);
    }
}

bool AiBridgeService::updatePendingProposal(const AiChangeProposal& updated, const Doc& doc,
                                             const Policy& policy, const LayoutID& layout) {
    for (auto& p : pendingProposals_) {
        if (p.id != updated.id || p.kind != updated.kind || !updated.candidateTrain || !p.candidateTrain ||
            updated.candidateTrain->id != p.candidateTrain->id) continue;
        p.candidateTrain = updated.candidateTrain;
        p.title = (p.kind == AiProposalKind::CreateTrain ? "新建车次 " : "调整车次 ") + p.candidateTrain->trainNumber;
        if (p.kind == AiProposalKind::CreateTrain) p.createdEntities["trainNumber"] = p.candidateTrain->trainNumber;
        p.lastMergeError.clear();
        revalidateAllProposals(doc,layout,policy);
        return true;
    }
    return false;
}

void AiBridgeService::recordDiagnostic(std::string time, std::string category, std::string title, std::string message) const {
    if (time.empty()) {
        const auto now = std::time(nullptr);
        char buf[9]{};
        if (auto* local = std::localtime(&now)) std::strftime(buf,sizeof(buf),"%H:%M:%S",local);
        time = buf;
    }
    if (diagnostics_.size() == 30) diagnostics_.pop_front();
    diagnostics_.push_back({nextDiagnosticSeq_++,std::move(time),std::move(category),std::move(title),std::move(message)});
}

void AiBridgeService::recordMergeFailure(const std::string& id, const std::string& message) const {
    for (auto& p : pendingProposals_) {
        if (p.id != id) continue;
        p.lastMergeError = message;
        recordDiagnostic({},"merge_error",p.title,message);
        return;
    }
    recordDiagnostic({},"merge_error","无法合并 AI 提案",message);
}

Macro AiBridgeService::buildMergeProposalCommand(const std::string& id, const Doc& doc,
                                                  const LayoutID& layout, std::string* errorOut) const {
    if (errorOut) errorOut->clear();
    std::string error = "提案不存在或不可用";
    for (size_t i = 0; i < pendingProposals_.size(); ++i) {
        auto& p = pendingProposals_[i];
        if (p.id != id) continue;
        Macro cmd;
        auto standalone = p;
        validateStep(standalone,doc,layout,nullptr,&cmd);
        if (cmd) return cmd;
        error = standalone.validationIssues.empty() ? "提案校验失败" : standalone.validationIssues.front();
        if (i) {
            auto chained = p;
            validateStep(chained,buildEffectiveDocument(doc,layout,i),layout,nullptr);
            if (!chained.hasBlockingErrors)
                error = "该提案依赖前置未合并提案，请先合并前置提案或点击「合并全部」";
        }
        break;
    }
    recordMergeFailure(id,error);
    if (errorOut) *errorOut = error;
    return {};
}

Macro AiBridgeService::buildMergeAllProposalsCommand(const Doc& doc, const LayoutID& layout,
                                                      std::string* errorOut) {
    if (errorOut) errorOut->clear();
    if (pendingProposals_.empty()) {
        if (errorOut) *errorOut = "暂无待审 AI 提案";
        return {};
    }
    auto all = std::make_unique<MacroCommand>("合并全部 AI 提案 (" + std::to_string(pendingProposals_.size()) + " 项)");
    Doc sim = doc;
    for (auto& p : pendingProposals_) {
        Macro fresh;
        auto after = validateStep(p,sim,layout,nullptr,&fresh);
        if (!after || !fresh) {
            auto reason = p.title + "：" + (p.validationIssues.empty() ? "提案校验失败" : p.validationIssues.front());
            recordMergeFailure(p.id,reason);
            if (errorOut) *errorOut = reason;
            return {};
        }
        all->addCommand(std::move(fresh));
        sim = std::move(*after);
    }
    return all;
}

bool AiBridgeService::removePendingProposal(const std::string& id) {
    for (auto it=pendingProposals_.begin(); it!=pendingProposals_.end(); ++it) {
        if (it->id != id) continue;
        pendingProposals_.erase(it);
        return true;
    }
    return false;
}

namespace {
O relatedEntity(const Doc& doc, const std::string& id) {
    auto entity = [&](const char* kind, const std::string& name) {
        return O{{"id",id},{"kind",kind},{"name",name.empty() ? id : name}};
    };
    const auto& net = doc.railwayNetwork;
    if (auto* s = net.getStation(id)) return entity(stationKind(*s),s->name);
    if (auto* s = net.getSection(id))
        return entity("section",s->name.empty() ? stationName(doc,s->startStationId)+" → "+stationName(doc,s->endStationId) : s->name);
    if (net.lines().count(id)) return entity("line",net.lines().at(id).name);
    if (doc.trains.count(id)) {
        const auto& t = doc.trains.at(id);
        return entity("train",t.trainNumber.empty() ? t.trainName : t.trainNumber);
    }
    if (doc.trainTypes.count(id)) return entity("trainType",doc.trainTypes.at(id).name);
    if (doc.trainNumberRanges.count(id)) return entity("numberRange",doc.trainNumberRanges.at(id).label);
    return entity("unknown",id);
}

O diagnosticReport(const Doc& doc, const O& args, const AiBridgeService& service) {
    Page page(args);
    const auto limit = size_t(page.limit);
    const auto code = str(args,"errorCode");
    O counts, blockingCounts;
    const bool warnings = field(args,"includeWarnings").asBool(true);
    A issues, recent, pending;
    int blockingCount = 0, warningCount = 0;
    for (const auto& issue : Validator::validateAll(doc,warnings)) {
        const bool blocking = Validator::hasBlockingErrors({issue});
        if (!blocking && !warnings) continue;
        increment(counts,issue.errorCode);
        if (blocking) {
            ++blockingCount;
            increment(blockingCounts,issue.errorCode);
        } else ++warningCount;
        if ((!code.empty() && issue.errorCode != code) || !page.take()) continue;
        A entities;
        for (const auto& id : issue.relatedEntityIds) entities.emplace_back(relatedEntity(doc,id));
        const char* severity = issue.severity == ValidationSeverity::Basic ? "basic" :
            issue.severity == ValidationSeverity::Structural ? "structural" :
            issue.severity == ValidationSeverity::Global ? "global" : "warning";
        issues.emplace_back(O{{"severity",severity},{"isBlocking",blocking},{"errorCode",issue.errorCode},
                              {"message",issue.message},{"relatedEntities",entities},{"relatedEntityIds",arrayOf(issue.relatedEntityIds)}});
    }
    const auto& records = service.diagnostics();
    for (auto it = records.rbegin(); it != records.rend() && recent.size() < limit; ++it) {
        if (!warnings && it->category == "dialog_warning") continue;
        recent.emplace_back(O{{"seq",int64_t(it->seq)},{"time",it->time},{"category",it->category},
                              {"title",it->title},{"message",it->message}});
    }
    for (const auto& p : service.pendingProposals())
        if (p.hasBlockingErrors || !p.lastMergeError.empty()) pending.emplace_back(proposalInfo(p));
    return page.finish({{"countsByErrorCode",counts},{"blockingCountsByErrorCode",blockingCounts},
            {"totalReturnedIssues",int64_t(issues.size())},{"blockingErrorCount",blockingCount},{"warningCount",warningCount},{"validationIssues",issues},
            {"recentGuiErrors",recent},{"pendingProposalErrors",pending}},"totalMatchedIssues");
}
}  // namespace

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
            bool builtin = false;
            for (auto& entry : tools(policy,{})) {
                if (entry.find("name")->asString() != name) continue;
                builtin = true;
                validateArgs(args,*entry.find("inputSchema"));
                break;
            }
            const bool read = isReadTool(name);
            if (!read) require(policy.allowWriteProposals,"当前为只读模式，请先允许 AI 提交修改提案");
            if (name == "discard_pending_proposal") {
                const bool clear = field(args,"clearAll").asBool();
                require(clear != bool(args.count("proposalId")),"请指定 proposalId 或 clearAll=true，二者只能选一");
                const auto before = pendingProposals_.size();
                if (clear) clearPendingProposals();
                else require(removePendingProposal(required(args,"proposalId")),"提案不存在或不可用");
                revalidateAllProposals(doc,layout,policy);
                A remaining;
                for (const auto& p : pendingProposals_) remaining.emplace_back(proposalInfo(p));
                response["result"] = resultContent(O{{"removedCount",int64_t(before-pendingProposals_.size())},
                    {"remainingProposalCount",int64_t(pendingProposals_.size())},{"proposals",remaining}});
                return response;
            }
            if (args.count("includePendingDraft"))
                require(read && args.at("includePendingDraft").isBool(),"参数类型错误或不支持 includePendingDraft");
            const bool include = !read || field(args,"includePendingDraft").asBool(true);
            if (name == "list_pending_proposals" || name == "get_diagnostics_and_recent_errors")
                revalidateAllProposals(doc,layout,policy);
            std::optional<Doc> draft;
            if (include && !pendingProposals_.empty()) draft = buildEffectiveDocument(doc,layout);
            const auto& effective = draft ? *draft : doc;
            auto stage = [&](AiChangeProposal p) {
                require(!read && policy.allowWriteProposals,"当前为只读模式，无法提交提案");
                require(!p.isHighRisk || policy.allowDangerousOperations,"高危操作未获授权，请先在 AI 助手的权限设置中开启");
                // A pending deletion can hide a live ID from a batch allocator.
                if (auto ids = p.createdEntities.find("createdTrainIds"); ids != p.createdEntities.end())
                    for (const auto& id : ids->second.asArray())
                        require(!doc.trains.count(id.asString()),"生成的车次 ID 仍在正式工程中，请重新提交");
                p.id = "ai_prop_" + std::to_string(nextProposalSeq_++);
                p.baseDocumentRevision = revision;
                // The provider has already computed the macro's conflict diff during planning.
                validateStep(p,effective,layout,p.conflictOptions ? nullptr : &policy);
                checkDependency(p,doc,layout,!pendingProposals_.empty());
                pendingProposals_.push_back(std::move(p));
                return pendingProposals_.back().id;
            };
            J data;
            if (name == "propose_create_train" || name == "propose_update_train_schedule") {
                stage(makeProposal(name,args,effective,doc,nextProposalSeq_));
                const auto& p = pendingProposals_.back();
                data = proposalInfo(p);
                for (const auto& [key,value] : p.createdEntities) data[key] = value;
            } else if (name == "get_diagnostics_and_recent_errors") {
                data = diagnosticReport(effective,args,*this);
            } else if (builtin) data = queryTool(name,args,effective,policy,pendingProposals_,provider_);
            else {
                auto forwarded = args;
                forwarded.erase("includePendingDraft");
                auto extra = provider_.callExtraTool ?
                    provider_.callExtraTool(name,forwarded,effective,layout,policy,stage) : std::nullopt;
                require(extra.has_value(),"未知工具 " + name);
                data = std::move(*extra);
                if (!read && !pendingProposals_.empty() && data.find("proposalId") &&
                    data.find("proposalId")->asString() == pendingProposals_.back().id)
                    for (const auto& [key,value] : proposalInfo(pendingProposals_.back())) data[key] = value;
            }
            if (read) data["includingPendingProposals"] = int64_t(include ? pendingProposals_.size() : 0);
            response["result"] = resultContent(data);
        } catch (const std::exception& ex) {
            response["result"] = resultContent(O{{"error",ex.what()}},true);
        }
    } else return error(-32601,"Method not found");
    return response;
}

}  // namespace railweave::app
