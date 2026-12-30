#include "app/AiBridgeService.h"
#include "app/AiProposalProbe.h"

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
#include <type_traits>
#include <unordered_map>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace topodia::app {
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
        if (key == "includeWarnings" || key == "includeConflicts" || key == "clearAll")
            property = {{"type","boolean"},{"default",key != "clearAll"}};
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
        tool("get_project_summary","工程计数与权限。includeConflicts=false 跳过冲突扫描并省略冲突统计，轻量查询请同时关闭健康概览","includeHealthOverview includeConflicts"),
        tool("list_stations","查询车站、信号场、列车所","kind minLevel query limit offset hasYard minConnectedSections"),
        tool("get_station_yard","查看站场层、股道与咽喉（返回顶层 layers、tracks、attachments、links）","stationId",{"stationId"}),
        tool("list_sections_and_nets","平行线网与区间运行秒数","netId stationId query summaryOnly limit offset"),
        tool("list_lines","线路站序与正反向区间",""),
        tool("list_train_types_and_ranges","列车种别与号段",""),
        tool("list_trains","查询车次，默认 50 条，最多 200 条","lineId trainTypeId query limit offset stationId sectionId hasConflict"),
        tool("get_train_timetable","按 ID 或车次号查看路径与时刻，validationDetails 提供单车路径和时刻错误码，跨车冲突请查 list_conflicts","trainId trainNumber includePassStops includeRoute"),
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

const char* severityName(ValidationSeverity level) {
    return level == ValidationSeverity::Basic ? "basic" :
           level == ValidationSeverity::Structural ? "structural" :
           level == ValidationSeverity::Global ? "global" : "warning";
}
}  // namespace

void AiBridgeService::appendTrainValidation(const Doc& doc, const Train& t, O& result) {
    A messages, details;
    auto append = [&](const ValidationResult& issue) {
        details.emplace_back(O{{"errorCode",issue.errorCode},{"severity",severityName(issue.severity)},
                               {"isBlocking",Validator::isBlockingError(issue)},{"message",issue.message},
                               {"relatedEntityIds",arrayOf(issue.relatedEntityIds)}});
    };
    // Preserve the original timetable messages and add the project's own
    // single-train rules (including the direction of each route hop).
    const auto projectIssues = Validator::validateTrain(doc,t);
    for (const auto& issue : projectIssues) append(issue);
    for (const auto& issue : TimetableService::validateTrainTimetable(doc,t)) {
        messages.emplace_back(issue.message);
        if (std::none_of(projectIssues.begin(),projectIssues.end(),[&](const auto& other) {
                return other.errorCode == issue.errorCode && other.relatedEntityIds == issue.relatedEntityIds;
            })) append(issue);
    }
    result["validationIssues"] = std::move(messages);
    result["validationDetails"] = std::move(details);
}

namespace {
O timetable(const Doc& doc, const Train& t, const O& args) {
    auto result = trainSummary(doc,t);
    if (field(args,"includeRoute").asBool(true)) result["route"] = pathInfo(doc,t.route);
    A stops;
    for (auto& r : t.schedule.records) {
        if (r.stopType == StopType::Pass && !field(args,"includePassStops").asBool(true)) continue;
        stops.emplace_back(O{{"stationId",r.stationId},{"stationName",stationName(doc,r.stationId)},
            {"occurrenceId",r.occurrenceId},{"stopType",stopName(r.stopType)},
            {"arrival",timeText(r.arrivalTime)},{"departure",timeText(r.departureTime)},
            {"trackId",optionalValue(r.trackId)},{"platform",r.platform}});
    }
    result["stops"] = std::move(stops);
    AiBridgeService::appendTrainValidation(doc,t,result);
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

AiProposalCategory proposalCategory(const std::string& toolName) {
    using Category = AiProposalCategory;
    if (toolName == "propose_create_station" || toolName == "propose_batch_update_stations")
        return Category::NetworkStations;
    if (toolName == "propose_apply_yard_template") return Category::StationYards;
    if (toolName == "propose_create_section") return Category::SectionsAndNets;
    if (toolName == "propose_create_line") return Category::Lines;
    if (toolName == "propose_create_train_type_or_range" ||
        toolName == "propose_batch_update_train_types_or_ranges")
        return Category::TypesAndRanges;
    if (toolName == "propose_conflict_assist_fix") return Category::ConflictFixes;
    return Category::TrainsAndTimetables;
}

O proposalInfo(const AiChangeProposal& p) {
    static constexpr const char* categories[]{"NetworkStations","StationYards","SectionsAndNets",
        "Lines","TrainsAndTimetables","TypesAndRanges","ConflictFixes"};
    return {{"proposalId",p.id},{"title",p.title},{"kind",int(p.kind)},{"status","pending_review"},
            {"reviewed",p.reviewed},{"category",categories[int(p.category)]},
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

struct ValidationReport {
    std::vector<ValidationResult> issues;
    O counts, blockingCounts, warningCounts;
    int64_t blockingCount = 0;
    bool withWarnings = false;
};

// Count owned capacity, including nested allocations, before retaining a result.
// The project itself and the temporary lists needed by a cold scan are not cached.
size_t stringBytes(const std::string& s) {
    return s.capacity() <= std::string{}.capacity() ? 0 : s.capacity()+1;
}

size_t extraBytes(const GlobalConflict& c) {
    return stringBytes(c.conflictKey) + stringBytes(c.sectionId) + stringBytes(c.stationId) +
           stringBytes(c.trainA) + stringBytes(c.trainB) + stringBytes(c.occA) + stringBytes(c.occB) +
           stringBytes(c.description) + stringBytes(c.trackLabel);
}

size_t extraBytes(const ValidationResult& issue) {
    auto bytes = stringBytes(issue.errorCode) + stringBytes(issue.message) +
                 issue.relatedEntityIds.capacity()*sizeof(std::string);
    for (const auto& id : issue.relatedEntityIds) bytes += stringBytes(id);
    return bytes;
}

template<class T>
bool fitsBudget(std::vector<T>& rows, size_t budget) {
    static_assert(std::is_nothrow_move_constructible_v<T>);
    if (rows.size() > budget/sizeof(T)) return false;
    for (const auto& row : rows) {
        const auto bytes = extraBytes(row);
        if (bytes > budget) return false;
        budget -= bytes;
    }
    if (rows.size() > budget/sizeof(T)) return false;
    if (rows.capacity() > budget/sizeof(T)) rows.shrink_to_fit();
    return rows.capacity() <= budget/sizeof(T);
}

struct ConflictFilter {
    TrainID train;
    StationID station;
    SectionID section;
    bool empty() const { return train.empty() && station.empty() && section.empty(); }
    bool operator==(const ConflictFilter& rhs) const {
        return train == rhs.train && station == rhs.station && section == rhs.section;
    }
};

std::vector<GlobalConflict> scanConflicts(const Doc& doc, const ConflictCheckOptions& opts,
                                          const ConflictFilter& filter) {
    if (filter.empty()) return ConflictChecker::checkAll(doc,opts);
    // Section and dwell scans are independent. The caller still applies every
    // predicate to the sorted result, just as it does on a full-cache hit.
    if (!filter.section.empty()) return ConflictChecker::checkSections(doc,{filter.section},{},opts);
    if (!filter.station.empty()) return ConflictChecker::checkSections(doc,{},{filter.station},opts);
    std::unordered_set<SectionID> sections;
    std::unordered_set<StationID> stations;
    for (const auto& [id,t] : doc.trains) {
        // ConflictChecker emits Train::id, even for a malformed map key.
        if (t.id != filter.train || t.isTemplateOnly) continue;
        sections.insert(t.route.sectionIds.begin(),t.route.sectionIds.end());
        if (opts.checkPlatformOverlap)
            for (const auto& record : t.schedule.records) stations.insert(record.stationId);
    }
    return ConflictChecker::checkSections(doc,sections,stations,opts);
}
}  // namespace

struct AiQueryCache {
    const Doc* base;
    uint64_t revision, pending;
    LayoutID layout;
    bool draft;
    ConflictAnalysisLevel level;
    int64_t headway;
    AiReadTools reader;
    std::optional<std::vector<TrainID>> trainIds;
    std::shared_ptr<ValidationReport> report;
    std::optional<O> health;
    std::optional<std::unordered_set<TrainID>> involvedTrains;
    std::shared_ptr<const std::vector<GlobalConflict>> conflicts;
    ConflictCheckOptions settings;
    ConflictFilter scope;

    const std::vector<TrainID>& sortedTrains(const Doc& doc) {
        if (!trainIds) {
            std::vector<TrainID> ids;
            ids.reserve(doc.trains.size());
            for (const auto& [id,t] : doc.trains) if (!t.isTemplateOnly) ids.push_back(id);
            std::sort(ids.begin(),ids.end());
            trainIds.emplace(std::move(ids));
        }
        return *trainIds;
    }

    std::shared_ptr<const ValidationReport> validation(const Doc& doc, bool warnings) {
        if (report && (!warnings || report->withWarnings)) return report;
        auto data = std::make_shared<ValidationReport>();
        data->withWarnings = warnings;
        if (report) {
            // validateAll appends business warnings after the first three levels.
            auto business = Validator::validateBusinessWarnings(doc);
            data->issues = std::move(report->issues);
            report.reset();
            data->issues.insert(data->issues.end(),std::make_move_iterator(business.begin()),
                                std::make_move_iterator(business.end()));
        } else data->issues = Validator::validateAll(doc,warnings);
        for (const auto& issue : data->issues) {
            increment(data->counts,issue.errorCode);
            if (Validator::isBlockingError(issue)) {
                increment(data->blockingCounts,issue.errorCode);
                ++data->blockingCount;
            } else increment(data->warningCounts,issue.errorCode);
        }
        if (fitsBudget(data->issues,128u*1024*1024)) report = data;
        return data;
    }

    std::shared_ptr<const std::vector<GlobalConflict>> lookup(
            const Doc& doc, const ConflictCheckOptions& opts, const O& args = {}) {
        ConflictFilter filter{str(args,"trainId"),str(args,"stationId"),str(args,"sectionId")};
        if (conflicts && (scope.empty() || scope == filter) &&
            opts.checkPlatformOverlap == settings.checkPlatformOverlap && opts.checkHeadway == settings.checkHeadway &&
            opts.defaultMinHeadwaySeconds == settings.defaultMinHeadwaySeconds &&
            opts.ignoredConflictKeys == settings.ignoredConflictKeys) return conflicts;
        conflicts.reset();
        auto rows = std::make_shared<std::vector<GlobalConflict>>(scanConflicts(doc,opts,filter));
        if (fitsBudget(*rows,1024u*1024*1024)) {
            scope = std::move(filter);
            settings = opts;
            conflicts = rows;
        }
        return rows;
    }
};

namespace {
O healthOverview(const Doc& doc, const std::vector<GlobalConflict>* conflicts, const ValidationReport& report) {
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
    O result{{"connectedComponents",O{{"count",count},{"topComponentSizes",arrayOf(sizes)}}},
        {"isolatedStationCount",isolated},{"duplicateStationNameCount",duplicates},{"asymmetricSectionCount",asymmetric},
        {"blockingErrorCount",report.blockingCount},{"blockingCountsByErrorCode",report.blockingCounts},
        {"warningCount",int64_t(report.issues.size())-report.blockingCount},{"warningCountsByCode",report.warningCounts}};
    if (conflicts) {
        O types{{"single_track_head_on",0},{"headway_violation",0},{"illegal_overtake",0},{"platform_overlap",0}};
        for (const auto& c : *conflicts) increment(types,conflictType(c.type));
        result["conflictCountsByType"] = std::move(types);
    }
    missing.append(result);
    return result;
}

O queryTool(const std::string& name, const O& args, const Doc& doc, const Policy& policy,
            const std::vector<AiChangeProposal>& pending, AiQueryCache& cache) {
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
        if (cache.trainIds) trains = int(cache.trainIds->size());
        else for (const auto& [id,t] : doc.trains) trains += !t.isTemplateOnly;
        O result{{"stations",stations},{"signalBoxes",boxes},{"depots",depots},{"trains",trains},
                {"sections",int64_t(net.sections().size())},{"nets",int64_t(net.sectionNets().size())},
                {"lines",int64_t(net.lines().size())},{"trainTypes",int64_t(doc.trainTypes.size())},
                {"numberRanges",int64_t(doc.trainNumberRanges.size())},
                {"allowDangerousOperations",policy.allowWriteProposals && policy.allowDangerousOperations},
                {"mode",policy.allowWriteProposals ? "propose_write" : "read_only"}};
        const bool includeConflicts = field(args,"includeConflicts").asBool(true);
        const auto conflicts = includeConflicts ? cache.lookup(doc,options(policy)) : nullptr;
        if (conflicts) result["conflicts"] = int64_t(conflicts->size());
        if (field(args,"includeHealthOverview").asBool()) {
            if (!cache.health || (includeConflicts && !cache.health->count("conflictCountsByType")))
                cache.health = healthOverview(doc,conflicts.get(),*cache.validation(doc,true));
            auto overview = *cache.health;
            if (!includeConflicts) overview.erase("conflictCountsByType");
            result["healthOverview"] = std::move(overview);
        }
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
        if (args.count("hasConflict") && !cache.involvedTrains) {
            std::unordered_set<TrainID> involved;
            const auto conflicts = cache.lookup(doc,options(policy));
            involved.reserve(doc.trains.size());
            for (const auto& c : *conflicts) {
                involved.insert(c.trainA);
                involved.insert(c.trainB);
            }
            cache.involvedTrains.emplace(std::move(involved));
        }
        const auto line = str(args,"lineId"), type = str(args,"trainTypeId");
        const auto& sorted = cache.sortedTrains(doc);
        auto append = [&](const Train& t) {
            auto item = trainSummary(doc,t);
            if (cache.reader.decorateTrainJson) cache.reader.decorateTrainJson(doc,t,item);
            rows.emplace_back(std::move(item));
        };
        if (line.empty() && type.empty() && query.empty() && station.empty() && section.empty() &&
            !args.count("hasConflict")) {
            page.total = int64_t(sorted.size());
            for (auto i = page.offset; i < page.total && i-page.offset < page.limit; ++i)
                append(doc.trains.at(sorted[size_t(i)]));
            return page.finish({{"trains",std::move(rows)}});
        }
        for (const auto& id : sorted) {
            const auto& t = doc.trains.at(id);
            if (t.isTemplateOnly || (!type.empty() && t.trainTypeId != type) ||
                (t.trainNumber.find(query) == std::string::npos && t.trainName.find(query) == std::string::npos)) continue;
            if (args.count("hasConflict") && bool(cache.involvedTrains->count(id)) != field(args,"hasConflict").asBool()) continue;
            if (!station.empty() && std::none_of(t.route.occurrences.begin(),t.route.occurrences.end(),
                    [&](const auto& occ) { return occ.stationId == station; })) continue;
            if (!section.empty() && std::find(t.route.sectionIds.begin(),t.route.sectionIds.end(),section)
                    == t.route.sectionIds.end()) continue;
            if (!line.empty()) {
                auto ids = RouteService::describeRoute(net,t.route).coveredLineIds;
                if (std::find(ids.begin(),ids.end(),line) == ids.end()) continue;
            }
            if (page.take()) append(t);
        }
        return page.finish({{"trains",rows}});
    }
    if (name == "get_train_timetable") {
        const auto& t = lookupTrain(doc,args);
        auto item = timetable(doc,t,args);
        if (cache.reader.decorateTrainJson) cache.reader.decorateTrainJson(doc,t,item);
        return item;
    }
    if (name == "find_route_and_tracks") return routeQuery(doc,args);
    if (name == "list_conflicts") {
        const auto train = str(args,"trainId"), station = str(args,"stationId"), section = str(args,"sectionId");
        const auto conflicts = cache.lookup(doc,options(policy),args);
        const bool fullPage = train.empty() && station.empty() && section.empty();
        for (const auto& c : *conflicts) {
            if (fullPage && int64_t(rows.size()) == page.limit) break;
            if ((!train.empty() && train != c.trainA && train != c.trainB) ||
                (!station.empty() && station != c.stationId) || (!section.empty() && section != c.sectionId)) continue;
            if (!page.take()) continue;
            rows.emplace_back(O{{"type",conflictType(c.type)},{"conflictKey",c.conflictKey},{"trainA",c.trainA},{"trainB",c.trainB},{"stationId",c.stationId},
                {"sectionId",c.sectionId},{"start",c.startSeconds},{"end",c.endSeconds},{"description",c.description}});
        }
        if (fullPage) page.total = int64_t(conflicts->size());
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
    if (create && args.count("lineId")) p.createdEntities["lineId"] = str(args,"lineId");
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

std::unique_ptr<MacroCommand> AiCreateTypeBuilder::operator()(const Doc& doc, const LayoutID&) const {
    if (!matches || !matches(doc)) return {};
    auto command = std::make_unique<MacroCommand>("合并 AI 提案: 新建种别 " + type.name);
    command->addCommand(std::make_unique<CreateTrainTypeCommand>(type));
    return command;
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
    AiProposalProbe probe("replay_build");
    auto cmd = proposalCommand(p,before,layout);
    probe.next("replay_copy");
    Doc after = before;
    probe.next("replay_execute");
    auto result = cmd->execute(after);
    require(result.success,result.errorMessage.empty() ? "提案命令执行失败" : result.errorMessage);
    return after;
}

bool trainRunChanged(const Train& a, const Train& b);

bool metadataOnly(const AiChangeProposal& p) {
    if (p.kind == AiProposalKind::CustomMacro)
        return !p.candidateTrain && p.customCommandBuilder.target<AiCreateTypeBuilder>();
    if (p.kind != AiProposalKind::UpdateTrain || !p.originalTrain || !p.candidateTrain) return false;
    const auto& a = *p.originalTrain;
    const auto& b = *p.candidateTrain;
    // Only trainName, formation and directionLabel can differ. Linked trains,
    // changes of number/type, timetable edits and generated batches use full replay.
    return a.id == b.id && !a.isTemplateOnly && !b.isTemplateOnly &&
           !a.syncWithBase && !b.syncWithBase && !a.baseTrainId && !b.baseTrainId &&
           a.baseTimeOffsetSeconds == b.baseTimeOffsetSeconds && a.nimbySource == b.nimbySource &&
           !a.schedule.id.empty() && a.schedule.id == b.schedule.id && !trainRunChanged(a,b);
}

void applyMetadata(const AiChangeProposal& p, Doc& doc, const LayoutID& layout) {
    auto result = proposalCommand(p,doc,layout)->execute(doc);
    require(result.success,result.errorMessage);
}
}  // namespace

void AiBridgeService::compareConflicts(AiChangeProposal& p, const Doc& doc, const Doc& sandbox,
                                       const ConflictCheckOptions& opts) {
    p.resolvedConflictCount = p.introducedConflictCount = 0;
    p.conflictSummaryLines.clear();
    std::unordered_set<SectionID> sections;
    std::unordered_set<StationID> stations;
    auto collect = [&](const Train& t) {
        if (t.isTemplateOnly) return;
        sections.insert(t.route.sectionIds.begin(), t.route.sectionIds.end());
        if (opts.checkPlatformOverlap)
            for (const auto& r : t.schedule.records) stations.insert(r.stationId);
    };
    auto changed = [&](const TrainID& id) {
        auto a = doc.trains.find(id), b = sandbox.trains.find(id);
        if (a != doc.trains.end() && b != sandbox.trains.end() &&
            a->second.isTemplateOnly == b->second.isTemplateOnly && !trainRunChanged(a->second,b->second)) return;
        if (a != doc.trains.end()) collect(a->second);
        if (b != sandbox.trains.end()) collect(b->second);
    };
    auto yardChanged = [&](const StationID& id) {
        if (!opts.checkPlatformOverlap) return;
        const auto* a = doc.railwayNetwork.getStation(id);
        const auto* b = sandbox.railwayNetwork.getStation(id);
        if (a && (!b || a->yard != b->yard)) stations.insert(id);
    };
    if (p.conflictScope) {
        for (const auto& id : p.conflictScope->trains) changed(id);
        for (const auto& id : p.conflictScope->yards) yardChanged(id);
    } else if (p.candidateTrain) {
        changed(p.candidateTrain->id);
        for (const auto& [id,t] : doc.trains)
            if (t.syncWithBase && t.baseTrainId == p.candidateTrain->id) changed(id);
    } else {
        // Extensions without an explicit scope can still add, delete or reschedule trains.
        for (const auto& [id,t] : doc.trains) changed(id);
        for (const auto& [id,t] : sandbox.trains) if (!doc.trains.count(id)) collect(t);
        for (const auto& [id,s] : doc.railwayNetwork.stations()) yardChanged(id);
    }
    if (sections.empty() && stations.empty()) return;
    const auto before = ConflictChecker::checkSections(doc,sections,stations,opts);
    const auto after = ConflictChecker::checkSections(sandbox,sections,stations,opts);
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

namespace {
void reportIssues(AiChangeProposal& p, std::vector<ValidationResult> issues, const Doc& after) {
    if (p.candidateTrain) {
        auto timings = TimetableService::validateTrainTimetable(after,*p.candidateTrain);
        issues.insert(issues.end(),timings.begin(),timings.end());
    }
    p.hasBlockingErrors = Validator::hasBlockingErrors(issues);
    if (p.hasBlockingErrors)
        std::stable_partition(issues.begin(),issues.end(),Validator::isBlockingError);
    for (const auto& issue : issues) {
        const auto& ids = issue.relatedEntityIds;
        if (p.candidateTrain && issue.severity == ValidationSeverity::BusinessWarning &&
            std::find(ids.begin(),ids.end(),p.candidateTrain->id) == ids.end()) continue;
        p.validationIssues.push_back(issue.errorCode + " " + issue.message);
    }
}

// A clean full baseline has no dangling type references. CreateTrainTypeCommand
// checks all constraints on the added type. Descriptive train fields are not
// inputs to project validation, but single-train timetable checks still apply.
// Both concrete commands validate before writing, so a failed step leaves the
// previous prefix intact. Unknown macros never enter this path.
bool validateMetadata(AiChangeProposal& p, const Doc& before, const LayoutID& layout,
                      const std::vector<ValidationResult>& baseline, Doc* simulation = nullptr,
                      Macro* fresh = nullptr) {
    AiProposalProbe probe("metadata_validation");
    p.validationIssues.clear();
    if (!fresh) {
        p.conflictSummaryLines.clear();
        p.introducedConflictCount = p.resolvedConflictCount = 0;
    }
    try {
        auto cmd = proposalCommand(p,before,layout);
        if (fresh) *fresh = proposalCommand(p,before,layout);
        // Appending must never write into a previously published draft. A
        // one-step sandbox needs only these commands' actual read/write sets.
        Doc scratch;
        if (!simulation) {
            scratch.trainTypes = before.trainTypes;
            if (p.candidateTrain) {
                const auto& id = p.candidateTrain->id;
                scratch.trains.emplace(id,before.trains.at(id));
            }
        }
        const auto result = cmd->execute(simulation ? *simulation : scratch);
        require(result.success,result.errorMessage);
        reportIssues(p,baseline,before);
        if (p.hasBlockingErrors && fresh) fresh->reset();
        return true;
    } catch (const std::exception& ex) {
        p.validationIssues = {ex.what()};
    } catch (...) {
        p.validationIssues = {"重演提案时发生未知错误"};
    }
    if (fresh) fresh->reset();
    p.hasBlockingErrors = true;
    return false;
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
        AiProposalProbe probe("replay_validation");
        reportIssues(p,Validator::validateAll(after,false),after);
        if (!p.hasBlockingErrors) {
            probe.next("replay_conflicts");
            if (policy) AiBridgeService::compareConflicts(p,before,after,p.conflictOptions.value_or(options(*policy)));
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

void checkDependency(AiChangeProposal& p, const Doc& base, const LayoutID& layout, bool hasEarlier,
                     const std::vector<ValidationResult>* baseline = nullptr) {
    p.dependsOnEarlierPending = false;
    if (hasEarlier && !p.hasBlockingErrors) {
        auto standalone = p;
        if (baseline) validateMetadata(standalone,base,layout,*baseline);
        else validateStep(standalone,base,layout,nullptr);
        p.dependsOnEarlierPending = standalone.hasBlockingErrors;
    }
}
}  // namespace

bool AiBridgeService::hasOnlyMetadataProposals() const {
    return std::all_of(pendingProposals_.begin(),pendingProposals_.end(),metadataOnly);
}

std::shared_ptr<const AiBridgeService::Issues> AiBridgeService::cleanBaseline(const Doc& doc, uint64_t rev) {
    const bool reusable = rev && rev != UINT64_MAX;
    if (reusable && baselineBase_ == &doc && baselineRevision_ == rev) return baselineIssues_;
    AiProposalProbe probe("metadata_baseline");
    auto issues = std::make_shared<Issues>();
    if (reusable && queryCache_ && !queryCache_->draft && queryCache_->base == &doc &&
        queryCache_->revision == rev && queryCache_->report) {
        for (const auto& issue : queryCache_->report->issues)
            if (issue.severity != ValidationSeverity::BusinessWarning) issues->push_back(issue);
    } else *issues = Validator::validateAll(doc,false);
    // A new type may repair a missing reference. In that case review the
    // actual result after every step, just as for any other uncertain change.
    if (Validator::hasBlockingErrors(*issues)) issues.reset();
    if (reusable) {
        baselineBase_ = &doc;
        baselineRevision_ = rev;
        baselineIssues_ = issues;
    }
    return issues;
}

void AiBridgeService::pendingChanged(bool reviewOnly, size_t retainedPrefix) {
    ++pendingVersion_;
    queryCache_.reset();
    // Review dots affect presentation only. Re-key the immutable replay and validation results.
    if (reviewOnly) {
        if (cachedEffectiveDoc_) cachedEffectivePendingVer_ = pendingVersion_;
        if (lastValidatedPendingVer_ == pendingVersion_ - 1) lastValidatedPendingVer_ = pendingVersion_;
        return;
    }
    cachedGeometry_ = {};
    if (lastValidatedPendingVer_ == pendingVersion_ - 1) {
        lastValidatedPendingVer_ = pendingVersion_;
        validatedCount_ = std::min(validatedCount_,retainedPrefix);
    }
    if (retainedPrefix && previousEffectiveDoc_ && cachedEffectiveCount_ == retainedPrefix + 1) {
        cachedEffectiveDoc_ = std::move(previousEffectiveDoc_);
        cachedEffectiveCount_ = retainedPrefix;
    }
    previousEffectiveDoc_.reset();
    if (!retainedPrefix || cachedEffectiveCount_ > retainedPrefix) cachedEffectiveDoc_.reset();
    if (cachedEffectiveDoc_) cachedEffectivePendingVer_ = pendingVersion_;
}

void AiBridgeService::cacheEffective(const Doc& base, std::shared_ptr<Doc> doc, const LayoutID& layout,
                                     uint64_t revision) const {
    queryCache_.reset();
    cachedGeometry_ = {};
    previousEffectiveDoc_.reset();
    cachedEffectiveBase_ = &base;
    cachedEffectiveDoc_ = std::move(doc);
    cachedEffectiveCount_ = pendingProposals_.size();
    cachedEffectiveLayout_ = layout;
    cachedEffectiveDocRev_ = revision;
    cachedEffectivePendingVer_ = pendingVersion_;
}

bool AiBridgeService::validationCurrent(const Doc& base, const LayoutID& layout, const Policy& policy, uint64_t rev) const {
    return rev && rev != UINT64_MAX && lastValidatedBase_ == &base &&
           lastValidatedDocRev_ == rev && lastValidatedPendingVer_ == pendingVersion_ &&
           lastValidatedLayout_ == layout && lastValidatedPolicyLevel_ == policy.conflictLevel &&
           lastValidatedHeadway_ == policy.safetyHeadwaySeconds;
}

void AiBridgeService::rememberValidation(const Doc& base, const LayoutID& layout, const Policy& policy, uint64_t rev) {
    validatedCount_ = pendingProposals_.size();
    lastValidatedBase_ = &base;
    lastValidatedDocRev_ = rev;
    lastValidatedPendingVer_ = pendingVersion_;
    lastValidatedLayout_ = layout;
    lastValidatedPolicyLevel_ = policy.conflictLevel;
    lastValidatedHeadway_ = policy.safetyHeadwaySeconds;
}

std::shared_ptr<const Doc> AiBridgeService::effectiveDocumentSnapshot(
    const Doc& base, const LayoutID& layout, uint64_t revision) const {
    if (revision && revision != UINT64_MAX && cachedEffectiveBase_ == &base &&
        cachedEffectiveDoc_ && cachedEffectiveDocRev_ == revision &&
        cachedEffectivePendingVer_ == pendingVersion_ && cachedEffectiveLayout_ == layout) {
        if (cachedEffectiveCount_ == pendingProposals_.size()) return cachedEffectiveDoc_;
        // Extend a private prefix only. Existing overlays and callers can hold
        // immutable snapshots across append, edit, removal and merge.
        auto begin = pendingProposals_.begin() + cachedEffectiveCount_;
        if (std::all_of(begin,pendingProposals_.end(),metadataOnly)) {
            auto next = cachedEffectiveDoc_.unique() ? std::move(cachedEffectiveDoc_)
                                                     : std::make_shared<Doc>(*cachedEffectiveDoc_);
            try {
                for (; begin != pendingProposals_.end(); ++begin) applyMetadata(*begin,*next,layout);
                cacheEffective(base,next,layout,revision);
                return next;
            } catch (...) {
                // Failed steps are skipped individually by the normal replay.
            }
        }
    }
    auto snapshot = std::make_shared<Doc>(buildEffectiveDocument(base,layout));
    if (revision && revision != UINT64_MAX) cacheEffective(base,snapshot,layout,revision);
    return snapshot;
}

Doc AiBridgeService::buildEffectiveDocument(const Doc& base, const LayoutID& layout, size_t stop,
                                             std::vector<std::string>* errors, uint64_t revision) const {
    // Prefix replay and explicit error collection have distinct semantics.
    if (!errors && revision != UINT64_MAX && stop >= pendingProposals_.size())
        return *effectiveDocumentSnapshot(base,layout,revision);
    Doc sim = base;
    for (size_t i = 0; i < std::min(stop,pendingProposals_.size()); ++i) {
        const auto& p = pendingProposals_[i];
        try {
            if (metadataOnly(p)) applyMetadata(p,sim,layout);
            else sim = replayStep(p,sim,layout);
        } catch (const std::exception& ex) {
            if (errors) errors->push_back(p.id + ": " + ex.what());
        } catch (...) {
            if (errors) errors->push_back(p.id + ": 重演提案时发生未知错误");
        }
    }
    return sim;
}

namespace {
bool trainRunChanged(const Train& a, const Train& b) {
    const auto& x = a.route;
    const auto& y = b.route;
    if (a.trainNumber != b.trainNumber || a.trainTypeId != b.trainTypeId ||
        x.sectionIds != y.sectionIds || x.directions != y.directions ||
        x.anchorOccurrenceIds != y.anchorOccurrenceIds) return true;
    if (!std::equal(x.occurrences.begin(), x.occurrences.end(), y.occurrences.begin(), y.occurrences.end(),
                    [](const auto& l, const auto& r) {
                        return l.occurrenceId == r.occurrenceId && l.stationId == r.stationId;
                    })) return true;
    auto stopKey = [](const ScheduleRecord& s) {
        return std::tie(s.occurrenceId, s.stationId, s.arrivalTime, s.departureTime,
                        s.stopType, s.platform, s.trackId);
    };
    return !std::equal(a.schedule.records.begin(), a.schedule.records.end(),
                       b.schedule.records.begin(), b.schedule.records.end(),
                       [&](const auto& l, const auto& r) { return stopKey(l) == stopKey(r); });
}
}  // namespace

AiDraftVisualOverlay AiBridgeService::buildDraftVisualOverlay(
    const Doc& base, const LayoutID& layout, const std::string& focusedProposalId, uint64_t revision) const {
    if (pendingProposals_.empty()) return {};
    AiDraftVisualOverlay overlay;
    overlay.effectiveDoc = effectiveDocumentSnapshot(base,layout,revision);
    if (hasOnlyMetadataProposals()) return overlay;
    const auto& doc = *overlay.effectiveDoc;
    const auto& net = doc.railwayNetwork;

    // A chain may touch the same entity more than once. Prefer the focused step,
    // otherwise show the last proposal affecting that entity.
    using Owners = std::unordered_map<std::string, const AiChangeProposal*>;
    Owners stations, sections, lines, trains;
    for (const auto& p : pendingProposals_) {
        auto link = [&](Owners& owners, const std::string& id) {
            if (id.empty()) return;
            auto& owner = owners[id];
            if (!owner || owner->id != focusedProposalId) owner = &p;
        };
        auto index = [&](Owners& owners, std::initializer_list<const char*> keys) {
            for (auto key : keys) {
                const auto& value = field(p.createdEntities, key);
                if (value.isString()) link(owners, value.asString());
                if (value.isArray())
                    for (const auto& id : value.asArray()) link(owners, id.asString());
            }
        };
        index(stations, {"createdStationId", "stationId", "stationIds"});
        index(sections, {"createdSectionIds", "sectionId"});
        index(lines, {"createdLineId"});
        index(trains, {"createdTrainId", "createdTrainIds", "trainId", "trainIds"});
        if (p.candidateTrain) link(trains, p.candidateTrain->id);
    }
    auto annotate = [&](auto& item, const Owners& owners, const std::string& id) {
        auto it = owners.find(id);
        if (it == owners.end()) return false;
        const auto& p = *it->second;
        item.proposalId = p.id;
        item.reviewed = p.reviewed;
        item.isFocused = p.id == focusedProposalId;
        return p.isHighRisk;
    };

    if (cachedGeometry_.effectiveDoc == overlay.effectiveDoc) {
        overlay = cachedGeometry_;
        for (auto& item : overlay.stations) item.isHighRisk = annotate(item,stations,item.stationId);
        for (auto& item : overlay.sections) annotate(item,sections,item.sectionId);
        for (auto& item : overlay.lines) annotate(item,lines,item.lineId);
        for (auto& item : overlay.trains) {
            item.isHighRisk = annotate(item,trains,item.trainId);
            const auto& t = (item.isDeleted ? base : doc).trains.at(item.trainId);
            if (t.syncWithBase && t.baseTrainId && !trains.count(t.id))
                item.isHighRisk = annotate(item,trains,*t.baseTrainId);
        }
        return overlay;
    }

    if (auto map = doc.networkLayouts.find(layout); map != doc.networkLayouts.end()) {
        const auto& positions = map->second.stationLayouts;
        const auto& tracks = map->second.sectionLayouts;
        for (const auto& [id, s] : net.stations()) {
            const auto* old = base.railwayNetwork.getStation(id);
            if (old && old->name == s.name && old->shortName == s.shortName &&
                old->kind == s.kind && old->level == s.level &&
                old->yard == s.yard && old->platformAppearances == s.platformAppearances) continue;
            auto pos = positions.find(id);
            if (pos == positions.end()) continue;
            auto& item = overlay.stations.emplace_back();
            item.stationId = id;
            item.name = s.name;
            item.shortName = s.shortName;
            item.kind = s.kind;
            item.level = s.level;
            item.pos = pos->second.pos;
            item.isNew = !old;
            item.isHighRisk = annotate(item, stations, id);
        }
        for (const auto& [id, s] : net.sections()) {
            if (base.railwayNetwork.getSection(id)) continue;
            auto a = positions.find(s.startStationId), b = positions.find(s.endStationId);
            if (a == positions.end() || b == positions.end()) continue;
            auto& item = overlay.sections.emplace_back();
            item.sectionId = id;
            item.name = s.name;
            item.startStationId = s.startStationId;
            item.endStationId = s.endStationId;
            item.startPos = a->second.pos;
            item.endPos = b->second.pos;
            item.direction = s.direction;
            if (auto it = tracks.find(id); it != tracks.end()) item.parallelOffset = it->second.parallelOffset;
            annotate(item, sections, id);
        }
        for (const auto& [id, l] : net.lines()) {
            if (base.railwayNetwork.getLine(id)) continue;
            AiDraftLineOverlay item;
            item.lineId = id;
            item.name = l.name;
            for (const auto& sid : l.stationIds) {
                auto it = positions.find(sid);
                if (it == positions.end()) break;
                item.polylinePoints.push_back(it->second.pos);
            }
            if (item.polylinePoints.size() != l.stationIds.size()) continue;
            annotate(item, lines, id);
            overlay.lines.push_back(std::move(item));
        }
    }
    auto addTrain = [&](const Train& t, bool created, bool deleted) {
        auto& item = overlay.trains.emplace_back();
        item.trainId = t.id;
        item.trainNumber = t.trainNumber;
        item.isNew = created;
        item.isDeleted = deleted;
        item.isModified = !created && !deleted;
        item.isHighRisk = annotate(item, trains, t.id);
        if (t.syncWithBase && t.baseTrainId && item.proposalId.empty())
            item.isHighRisk = annotate(item, trains, *t.baseTrainId);
    };
    for (const auto& [id, t] : doc.trains) {
        if (t.isTemplateOnly) continue;
        auto old = base.trains.find(id);
        if (old == base.trains.end()) addTrain(t, true, false);
        else if (trainRunChanged(old->second, t)) addTrain(t, false, false);
    }
    for (const auto& [id, t] : base.trains)
        if (!t.isTemplateOnly && !doc.trains.count(id)) addTrain(t, false, true);
    overlay.hasAny = !overlay.stations.empty() || !overlay.sections.empty() ||
                     !overlay.lines.empty() || !overlay.trains.empty();
    if (revision && revision != UINT64_MAX) cachedGeometry_ = overlay;
    return overlay;
}

bool AiBridgeService::markProposalReviewed(const std::string& id, bool reviewed) {
    for (auto& p : pendingProposals_) {
        if (p.id != id) continue;
        if (p.reviewed == reviewed) return false;
        p.reviewed = reviewed;
        pendingChanged(true);
        return true;
    }
    return false;
}

int AiBridgeService::markAllProposalsReviewed(bool reviewed) {
    int changed = 0;
    for (auto& p : pendingProposals_) {
        if (p.reviewed != reviewed) ++changed;
        p.reviewed = reviewed;
    }
    if (changed) pendingChanged(true);
    return changed;
}

AiDraftBadgeSummary AiBridgeService::computeDraftBadges() const {
    using State = AiReviewDotState;
    using Category = AiProposalCategory;
    AiDraftBadgeSummary badges;
    for (const auto& p : pendingProposals_) {
        ++badges.totalCount;
        if (!p.reviewed) ++badges.unreadCount;
        auto include = [&](State& state) {
            if (!p.reviewed) state = State::UnreadRed;
            else if (state == State::None) state = State::ReviewedGreen;
        };
        include(badges.overall);
        include(p.category >= Category::TrainsAndTimetables ?
                badges.schedulingWorkbench : badges.networkWorkbench);
        switch (p.category) {
        case Category::NetworkStations:
        case Category::StationYards: include(badges.stationsEntry); break;
        case Category::SectionsAndNets: include(badges.sectionsEntry); break;
        case Category::Lines: include(badges.linesEntry); break;
        case Category::TypesAndRanges: include(badges.typesEntry); break;
        case Category::ConflictFixes:
            include(badges.conflictsEntry);
            [[fallthrough]];
        case Category::TrainsAndTimetables:
            include(badges.trainsEntry);
            include(badges.timetableEntry);
            break;
        }
    }
    return badges;
}

std::optional<AiProposalJumpTarget> AiBridgeService::resolveProposalJumpTarget(
    const std::string& id, const Doc& base, const LayoutID& layout, uint64_t revision) const {
    const auto it = std::find_if(pendingProposals_.begin(),pendingProposals_.end(),
                                 [&](const auto& p) { return p.id == id; });
    if (it == pendingProposals_.end()) return std::nullopt;
    const auto snapshot = effectiveDocumentSnapshot(base,layout,revision);
    const auto& doc = *snapshot;
    const auto& net = doc.railwayNetwork;
    const auto& entities = it->createdEntities;
    auto firstId = [&](const char* key) {
        const auto& v = field(entities,key);
        if (v.isArray() && !v.asArray().empty()) return v.asArray().front().asString();
        return str(entities,key);
    };
    AiProposalJumpTarget target;
    target.category = it->category;
    target.description = it->title;
    target.preferSchedulingWorkbench = it->category >= AiProposalCategory::TrainsAndTimetables;
    if (!target.preferSchedulingWorkbench) {
        target.stationId = str(entities,"createdStationId",str(entities,"stationId",firstId("stationIds")));
        target.sectionId = str(entities,"sectionId",firstId("createdSectionIds"));
        target.lineId = str(entities,"createdLineId",str(entities,"lineId"));
        const auto map = doc.networkLayouts.find(layout);
        if (map == doc.networkLayouts.end()) return target;
        const auto& stations = map->second.stationLayouts;
        auto midpoint = [&](const StationID& from, const StationID& to) {
            auto a = stations.find(from), b = stations.find(to);
            if (a != stations.end() && b != stations.end())
                target.focusPoint = Point2D{(a->second.pos.x+b->second.pos.x)/2,
                                            (a->second.pos.y+b->second.pos.y)/2};
        };
        if (const auto* s = net.getSection(target.sectionId))
            midpoint(s->startStationId,s->endStationId);
        else if (const auto* line = net.getLine(target.lineId); line && !line->stationIds.empty())
            midpoint(line->stationIds.front(),line->stationIds.back());
        else if (auto s = stations.find(target.stationId); s != stations.end())
            target.focusPoint = s->second.pos;
        return target;
    }
    target.trainTypeId = str(entities,"createdTrainTypeId",str(entities,"trainTypeId"));
    if (auto r = doc.trainNumberRanges.find(str(entities,"createdNumberRangeId"));
        r != doc.trainNumberRanges.end() && target.trainTypeId.empty())
        target.trainTypeId = r->second.defaultTrainTypeId.value_or("");
    target.trainId = it->candidateTrain ? it->candidateTrain->id :
        str(entities,"trainId",str(entities,"createdTrainId",firstId("createdTrainIds")));
    if (target.trainId.empty()) target.trainId = firstId("trainIds");
    // A pending deletion still has a useful location in the live timetable.
    const auto& source = doc.trains.count(target.trainId) ? doc : base;
    if (auto t = source.trains.find(target.trainId); t != source.trains.end()) {
        const auto& train = t->second;
        target.trainTypeId = train.trainTypeId;
        const auto route = RouteService::describeRoute(source.railwayNetwork,train.route);
        target.lineId = str(entities,"lineId");
        if (target.lineId.empty() && !route.coveredLineIds.empty()) target.lineId = route.coveredLineIds.front();
        for (const auto& stop : train.schedule.records) {
            if (!stop.departureTime) continue;
            target.focusTime = stop.departureTime;
            break;
        }
    }
    return target;
}

void AiBridgeService::revalidateProposal(AiChangeProposal& p, const Doc& doc, const Policy& policy) const {
    validateStep(p,doc,{},&policy);
}

void AiBridgeService::revalidateAllProposals(const Doc& base, const LayoutID& layout, const Policy& policy,
                                              uint64_t revision) {
    const size_t first = validationCurrent(base,layout,policy,revision) ? validatedCount_ : 0;
    if (first == pendingProposals_.size()) return;
    const auto clean = hasOnlyMetadataProposals() ? cleanBaseline(base,revision) : nullptr;
    const bool cachedPrefix = first && cachedEffectiveBase_ == &base && cachedEffectiveDoc_ &&
        cachedEffectiveDocRev_ == revision && cachedEffectivePendingVer_ == pendingVersion_ &&
        cachedEffectiveLayout_ == layout && cachedEffectiveCount_ == first;
    Doc sim = cachedPrefix ? *cachedEffectiveDoc_ : buildEffectiveDocument(base,layout,first);
    for (size_t i = first; i < pendingProposals_.size(); ++i) {
        auto& p = pendingProposals_[i];
        if (clean) validateMetadata(p,sim,layout,*clean,&sim);
        else if (auto after = validateStep(p,sim,layout,&policy)) sim = std::move(*after);
        checkDependency(p,base,layout,i > 0,clean.get());
    }
    rememberValidation(base,layout,policy,revision);
    if (revision && revision != UINT64_MAX) cacheEffective(base,std::make_shared<Doc>(std::move(sim)),layout,revision);
}

bool AiBridgeService::updatePendingProposal(const AiChangeProposal& updated, const Doc& doc,
                                             const Policy& policy, const LayoutID& layout, uint64_t revision) {
    for (auto& p : pendingProposals_) {
        if (p.id != updated.id || p.kind != updated.kind || !updated.candidateTrain || !p.candidateTrain ||
            updated.candidateTrain->id != p.candidateTrain->id) continue;
        p.candidateTrain = updated.candidateTrain;
        p.title = (p.kind == AiProposalKind::CreateTrain ? "新建车次 " : "调整车次 ") + p.candidateTrain->trainNumber;
        if (p.kind == AiProposalKind::CreateTrain) p.createdEntities["trainNumber"] = p.candidateTrain->trainNumber;
        p.lastMergeError.clear();
        pendingChanged(false,static_cast<size_t>(&p - pendingProposals_.data()));
        revalidateAllProposals(doc,layout,policy,revision);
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
    lastValidatedDocRev_ = UINT64_MAX;
    auto all = std::make_unique<MacroCommand>("合并全部 AI 提案 (" + std::to_string(pendingProposals_.size()) + " 项)");
    // Merge has no trusted revision argument. Always validate the actual live
    // project again, including edits made since the draft was reviewed.
    const auto clean = hasOnlyMetadataProposals() ? cleanBaseline(doc,UINT64_MAX) : nullptr;
    Doc sim = doc;
    for (auto& p : pendingProposals_) {
        Macro fresh;
        if (clean) validateMetadata(p,sim,layout,*clean,&sim,&fresh);
        else if (auto after = validateStep(p,sim,layout,nullptr,&fresh)) sim = std::move(*after);
        if (!fresh) {
            auto reason = p.title + "：" + (p.validationIssues.empty() ? "提案校验失败" : p.validationIssues.front());
            recordMergeFailure(p.id,reason);
            if (errorOut) *errorOut = reason;
            return {};
        }
        all->addCommand(std::move(fresh));
    }
    return all;
}

bool AiBridgeService::removePendingProposal(const std::string& id) {
    for (auto it=pendingProposals_.begin(); it!=pendingProposals_.end(); ++it) {
        if (it->id != id) continue;
        const size_t prefix = it - pendingProposals_.begin();
        pendingProposals_.erase(it);
        pendingChanged(false,prefix);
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

O diagnosticReport(const Doc& doc, const O& args, const AiBridgeService& service, AiQueryCache& cache) {
    Page page(args);
    const auto limit = size_t(page.limit);
    const auto code = str(args,"errorCode");
    const bool warnings = field(args,"includeWarnings").asBool(true);
    const auto report = cache.validation(doc,warnings);
    const auto& counts = warnings ? report->counts : report->blockingCounts;
    const auto blockingCount = report->blockingCount;
    const auto warningCount = warnings ? int64_t(report->issues.size())-blockingCount : 0;
    A issues, recent, pending;
    for (const auto& issue : report->issues) {
        if (issues.size() == limit) break;
        const bool blocking = Validator::isBlockingError(issue);
        if (!blocking && !warnings) continue;
        if ((!code.empty() && issue.errorCode != code) || !page.take()) continue;
        A entities;
        for (const auto& id : issue.relatedEntityIds) entities.emplace_back(relatedEntity(doc,id));
        issues.emplace_back(O{{"severity",severityName(issue.severity)},{"isBlocking",blocking},{"errorCode",issue.errorCode},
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
    page.total = code.empty() ? blockingCount+warningCount : number(counts,code);
    return page.finish({{"countsByErrorCode",counts},{"blockingCountsByErrorCode",report->blockingCounts},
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
                revalidateAllProposals(doc,layout,policy,revision);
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
                revalidateAllProposals(doc,layout,policy,revision);
            std::shared_ptr<const Doc> draft;
            if (include && !pendingProposals_.empty()) draft = effectiveDocumentSnapshot(doc,layout,revision);
            const auto& effective = draft ? *draft : doc;
            std::shared_ptr<AiQueryCache> cache;
            if (read) {
                // 0 is also the default for callers without a revision source.
                const bool reusable = revision && revision != UINT64_MAX;
                if (!reusable || (queryCache_ && (queryCache_->base != &doc || queryCache_->revision != revision ||
                    queryCache_->pending != pendingVersion_ || queryCache_->layout != layout ||
                    queryCache_->draft != bool(draft) || queryCache_->level != policy.conflictLevel ||
                    queryCache_->headway != policy.safetyHeadwaySeconds))) queryCache_.reset();
                cache = queryCache_;
                if (!cache) {
                    cache = std::make_shared<AiQueryCache>();
                    cache->base = &doc;
                    cache->revision = revision;
                    cache->pending = pendingVersion_;
                    cache->layout = layout;
                    cache->draft = bool(draft);
                    cache->level = policy.conflictLevel;
                    cache->headway = policy.safetyHeadwaySeconds;
                    if (provider_.createReader) cache->reader = provider_.createReader();
                    else cache->reader.decorateTrainJson = provider_.decorateTrainJson;
                    if (reusable) queryCache_ = cache;
                }
            }
            auto stage = [&](AiChangeProposal p) {
                require(!read && policy.allowWriteProposals,"当前为只读模式，无法提交提案");
                require(!p.isHighRisk || policy.allowDangerousOperations,"高危操作未获授权，请先在 AI 助手的权限设置中开启");
                // A pending deletion can hide a live ID from a batch allocator.
                if (auto ids = p.createdEntities.find("createdTrainIds"); ids != p.createdEntities.end())
                    for (const auto& id : ids->second.asArray())
                        require(!doc.trains.count(id.asString()),"生成的车次 ID 仍在正式工程中，请重新提交");
                p.id = "ai_prop_" + std::to_string(nextProposalSeq_++);
                p.category = proposalCategory(p.sourceTool);
                p.reviewed = false;
                p.baseDocumentRevision = revision;
                const auto count = pendingProposals_.size();
                const bool reusable = revision && revision != UINT64_MAX;
                const bool validatedPrefix = !count || (validationCurrent(doc,layout,policy,revision) &&
                                                         validatedCount_ == count);
                const auto clean = reusable && validatedPrefix && metadataOnly(p) && hasOnlyMetadataProposals()
                    ? cleanBaseline(doc,revision) : nullptr;
                std::optional<Doc> after;
                bool applied = false;
                if (clean) applied = validateMetadata(p,effective,layout,*clean);
                else {
                    after = validateStep(p,effective,layout,&policy);
                    applied = after.has_value();
                }
                // Extension plans used to reject command failures in a separate
                // preview. Keep that behavior without replaying the same macro twice.
                if (p.conflictOptions && !applied)
                    throw std::invalid_argument(p.validationIssues.empty() ? "提案命令执行失败" : p.validationIssues.front());
                checkDependency(p,doc,layout,count != 0,clean.get());
                auto previous = reusable && after && draft && draft == cachedEffectiveDoc_
                    ? cachedEffectiveDoc_ : nullptr;
                pendingProposals_.push_back(std::move(p));
                pendingChanged(false,count);
                if (reusable && applied) {
                    if (after) {
                        cacheEffective(doc,std::make_shared<Doc>(std::move(*after)),layout,revision);
                        previousEffectiveDoc_ = std::move(previous);
                    }
                    if (validatedPrefix) rememberValidation(doc,layout,policy,revision);
                }
                return pendingProposals_.back().id;
            };
            J data;
            if (name == "propose_create_train" || name == "propose_update_train_schedule") {
                stage(makeProposal(name,args,effective,doc,nextProposalSeq_));
                const auto& p = pendingProposals_.back();
                data = proposalInfo(p);
                for (const auto& [key,value] : p.createdEntities) data[key] = value;
            } else if (name == "get_diagnostics_and_recent_errors") {
                data = diagnosticReport(effective,args,*this,*cache);
            } else if (builtin) data = queryTool(name,args,effective,policy,pendingProposals_,*cache);
            else {
                auto forwarded = args;
                forwarded.erase("includePendingDraft");
                std::optional<J> extra;
                if (read && cache->reader.call) {
                    extra = cache->reader.call(name,forwarded,effective,policy,
                        [&](const ConflictCheckOptions& opts,const O& filter) {
                            return cache->lookup(effective,opts,filter);
                        });
                } else if (provider_.callExtraTool)
                    extra = provider_.callExtraTool(name,forwarded,effective,layout,policy,stage);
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

}  // namespace topodia::app
