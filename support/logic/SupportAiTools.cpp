#include "support/logic/SupportAiTools.h"
#include "app/AiProposalProbe.h"

#include "app/TrainCommands.h"
#include "core/Validation.h"
#include "logic/RouteService.h"
#include "logic/TimeUtils.h"
#include "logic/TimetableService.h"
#include "support/logic/AssistScheduler.h"
#include "support/logic/MeetingAnalyzer.h"
#include "support/logic/SupportStationYardTemplates.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <type_traits>
#include <stdexcept>
#include <unordered_set>

namespace topodia::logic {
namespace {
using namespace core;
using namespace app;
using J = json::JsonValue;
using O = json::JsonObject;
using A = json::JsonArray;
using Ids = std::vector<std::string>;
using Doc = ProjectDocument;
using Policy = AiBridgeAccessPolicy;
using Macro = std::unique_ptr<MacroCommand>;
using Factory = std::function<Macro(const Doc&)>;

void check(bool valid, const std::string& message) {
    if (!valid) throw std::invalid_argument(message);
}

template<class T>
T take(OperationResult<T> result) {
    check(result.success,result.errorMessage);
    return std::move(result.value);
}

const J& field(const O& args, const std::string& key) {
    static const J missing;
    auto it = args.find(key);
    return it == args.end() ? missing : it->second;
}

std::string text(const O& args, const std::string& key, const std::string& fallback = {}) {
    return args.count(key) ? args.at(key).asString() : fallback;
}

int integer(const O& args, const std::string& key, int fallback = 0) {
    return static_cast<int>(field(args,key).asInt(fallback));
}

Ids ids(const O& args, const std::string& key, bool unique = true) {
    Ids result;
    std::unordered_set<std::string> seen;
    for (const auto& value : field(args,key).asArray()) {
        check(!unique || seen.insert(value.asString()).second,"重复的 ID " + value.asString());
        result.push_back(value.asString());
    }
    return result;
}

// One schema drives both tools/list and strict validation of the provider's own arguments.
O property(const std::string& key, const std::string& tool) {
    static const std::map<std::string,A> choices{
        {"lineDirection",{"forward","backward"}},{"targetKind",{"station","depot","both"}},
        {"kind",{"station","signalbox","depot"}},{"mode",{"single","double","forward","backward"}},
        {"entity",{"train_type","number_range"}},{"action",{"shift","delete"}},
        {"numberingMode",{"sequential","number_range","custom_prefix"}},{"parity",{"any","odd","even"}},
        {"lineStyle",{"solid","dashed","dotted","dashdot"}}
    };
    static const std::unordered_set<std::string> flags{
        "includeChildren","clearBaseTrainId","summaryOnly","onlySupport","applyPlatformAppearances","newNetIsDoubleLine","includeReverse",
        "markBaseAsTemplateOnly","syncChildrenWithBase","linkToBase","nimbyWriteBackCompatible",
        "convertStoppingTrainsToPass","skipBlocked"};
    static const std::unordered_set<std::string> positive{
        "baseRunSeconds","step","seqStep","stepOverride","limit"};
    static const std::unordered_set<std::string> nonnegative{
        "minStationLevel","safetyHeadwaySeconds","minHeadwaySeconds","startNumber","endNumber",
        "customStartSeq","candidateIndex","offset","childrenOffset","index","zeroPadWidth"};
    if (key == "action" && tool == "propose_manage_train_template_link")
        return {{"type","string"},{"enum",A{"detach","adjust_offset","attach","resync"}}};
    if (key == "childrenLimit" || (key == "limit" && tool == "list_template_trains"))
        return {{"type","integer"},{"minimum",1},{"maximum",200}};
    if (key == "conflictTypes")
        return {{"type","array"},{"items",O{{"type","string"},{"enum",A{"single_track_head_on",
            "headway_violation","illegal_overtake","platform_overlap"}}}}};
    if (key == "updates") {
        O props;
        A required;
        if (tool == "propose_batch_update_stations") {
            for (auto k : {"stationId","kind","level","name","shortName"})
                props[k] = property(k,tool);
            required = A{"stationId"};
        } else if (tool == "propose_batch_update_train_types_or_ranges") {
            for (auto k : {"trainTypeId","numberRangeId","name","diaName","level","defaultStopLevel",
                           "runTimeFactor","color","lineStyle","parentTypeId","label","prefix",
                           "startNumber","endNumber","step","zeroPadWidth","defaultTrainTypeId","parentRangeId"})
                props[k] = property(k,tool);
        } else {
            for (auto k : {"index","stationId","occurrenceId","stopType","arrival","departure","trackId","platform"})
                props[k] = property(k,tool);
        }
        O spec{{"type","array"},{"items",O{{"type","object"},{"properties",props},
            {"required",required},{"additionalProperties",false}}}};
        if (tool == "propose_batch_update_stations" || tool == "propose_batch_update_train_types_or_ranges") {
            spec["minItems"] = 1;
            spec["maxItems"] = 200;
        }
        return spec;
    }
    if (key == "stopType") return {{"type","string"},{"enum",A{"stop","pass","none"}}};
    if (key == "arrival" || key == "departure") return {{"type",A{"string","integer","null"}}};
    if ((key == "parentTypeId" || key == "defaultTrainTypeId" || key == "parentRangeId") &&
        tool == "propose_batch_update_train_types_or_ranges")
        return {{"type",A{"string","null"}}};
    if (key == "offsetDeltaSeconds" || key == "baseTimeOffsetSeconds") return {{"type","integer"}};
    if (key == "level" && tool != "propose_create_station" &&
        tool != "propose_batch_update_stations" &&
        tool != "propose_batch_update_train_types_or_ranges" &&
        tool != "propose_create_train_type_or_range")
        return {{"type","string"},{"enum",A{"light","medium","heavy"}}};
    if (choices.count(key)) return {{"type","string"},{"enum",choices.at(key)}};
    if (flags.count(key)) return {{"type","boolean"}};
    if (key == "startTime" || key == "endTime")
        return {{"type",A{"string","integer"}},{"description","HH:mm[:ss] 或非负秒数"}};
    if (key == "x" || key == "y" || key == "runTimeFactor") return {{"type","number"}};
    if (key.size() >= 3 && key.compare(key.size()-3,3,"Ids") == 0) {
        O spec{{"type","array"},{"items",O{{"type","string"}}}};
        if (key == "trainIds" || key == "stationIds" || key == "sectionIds")
            spec["minItems"] = key == "stationIds" &&
                tool != "propose_apply_yard_template" &&
                tool != "propose_batch_update_stations" ? 2 : 1;
        if (key == "trainIds" ||
            (key == "stationIds" && tool == "propose_batch_update_stations") ||
            ((key == "trainTypeIds" || key == "numberRangeIds") &&
             tool == "propose_batch_update_train_types_or_ranges")) {
            spec["minItems"] = 1;
            spec["maxItems"] = 200;
        }
        return spec;
    }
    if (key == "level" || key == "minStationLevel" || key == "defaultStopLevel")
        return {{"type","integer"},{"minimum",0},{"maximum",10}};
    if (key == "zeroPadWidth") return {{"type","integer"},{"minimum",0},{"maximum",12}};
    if (key == "stepSeconds") return {{"type","integer"},{"minimum",30},{"maximum",3600}};
    if (key == "intervalSeconds") return {{"type","integer"},{"minimum",60}};
    if (key == "shiftSeconds") return {{"type","integer"}};
    if (positive.count(key) || nonnegative.count(key))
        return {{"type","integer"},{"minimum",positive.count(key) ? 1 : 0}};
    return {{"type","string"}};
}

J tool(const std::string& name, const std::string& description, const std::string& keys, A required = {}) {
    O props;
    std::istringstream input(keys);
    for (std::string key; input >> key;) props[key] = property(key,name);
    if (name.rfind("propose_",0) == 0) props["summary"] = O{{"type","string"}};
    return O{{"name",name},{"description",description},{"inputSchema",O{
        {"type","object"},{"properties",props},{"required",required},{"additionalProperties",false}}}};
}

const A& catalog() {
    static const A tools{
        tool("list_template_trains","分页查询模板和有派生车次的基底","query trainTypeId limit offset"),
        tool("get_template_train_detail","按 ID 或车次号查看模板时刻与派生车次",
             "trainId trainNumber includeChildren childrenLimit childrenOffset"),
        tool("propose_update_template_train","修改模板或基底并同步派生车次，改号须指定 trainId，停站序号从 0 开始",
             "trainId trainNumber trainName trainTypeId formation directionLabel shiftSeconds updates"),
        tool("propose_manage_train_template_link","批量解绑（高危）、调整偏移、绑定或恢复模板同步",
             "action trainIds clearBaseTrainId offsetDeltaSeconds baseTimeOffsetSeconds baseTrainId",{"action","trainIds"}),
        tool("analyze_conflicts_advanced","按车次、车站或区间筛选冲突，默认 heavy，最多 200 条",
             "level safetyHeadwaySeconds trainId stationId sectionId conflictKey conflictTypes offset summaryOnly limit"),
        tool("find_conflict_free_slots","按线路或起终点和途经站搜索候选发车时刻",
             "lineId lineDirection originStationId destinationStationId viaStationIds trainTypeId startTime endTime stepSeconds level",
             {"startTime","endTime"}),
        tool("analyze_single_track_meeting","分析单线会车和越行，指定线路或站序及区间序",
             "lineId stationIds sectionIds minStationLevel"),
        tool("list_support_yard_templates","查看可用的内置与自定义站场模板","targetKind onlySupport"),
        tool("propose_create_station","提议创建车站、信号场或列车所，可附站场模板",
             "name shortName kind level x y templateId",{"name"}),
        tool("propose_batch_update_stations","提议批量修改车站/信号场/列车所属性（最多 200 座，支持统一或逐站差异化修改及受阻跳过）",
             "stationIds updates kind level name shortName convertStoppingTrainsToPass skipBlocked"),
        tool("propose_apply_yard_template","提议批量套用站场模板",
             "stationIds templateId applyPlatformAppearances",{"stationIds","templateId"}),
        tool("propose_create_section","提议创建区间，默认复线，可指定现有线网或新线网名",
             "fromStationId toStationId mode netId newNetName newNetIsDoubleLine name baseRunSeconds minHeadwaySeconds",
             {"fromStationId","toStationId"}),
        tool("propose_create_line","提议创建线路，指定站序或起终点和途经站",
             "name stationIds originStationId destinationStationId viaStationIds sectionIds includeReverse parentLineId color",{"name"}),
        tool("propose_create_train_type_or_range","提议创建种别（需 name）或号段（需 label、起止编号）",
             "entity name diaName runTimeFactor parentTypeId color label prefix startNumber endNumber step parentRangeId defaultTrainTypeId",
             {"entity"}),
        tool("propose_batch_update_train_types_or_ranges","提议批量修改列车种别或车次号段属性（最多 200 项，支持统一或逐项差异化修改）",
             "entity trainTypeIds numberRangeIds updates name diaName level defaultStopLevel runTimeFactor color lineStyle parentTypeId "
             "label prefix startNumber endNumber step zeroPadWidth defaultTrainTypeId parentRangeId",{"entity"}),
        tool("propose_batch_generate_trains","按基底 ID 或车次号提议生成最多 200 趟列车，默认独立复制",
             "baseTrainId baseTrainNumber startTime endTime intervalSeconds numberingMode numberRangeId customPrefix customStartSeq "
             "seqStep markBaseAsTemplateOnly syncChildrenWithBase linkToBase",{"startTime","endTime","intervalSeconds"}),
        tool("propose_batch_modify_or_delete_trains","提议批量平移（需 shiftSeconds）或删除车次",
             "action trainIds shiftSeconds",{"action","trainIds"}),
        tool("propose_batch_renumber_trains","按号段和筛选条件提议重新编号",
             "numberRangeId lineId trainTypeId directionLabel parity stepOverride excludedTrainIds",{"numberRangeId"}),
        tool("propose_conflict_assist_fix","按冲突键或车次、站、区间定位冲突，提议采用指定候选（从 0 起）",
             "conflictKey trainId stationId sectionId level safetyHeadwaySeconds candidateIndex lockedTrainIds nimbyWriteBackCompatible")
    };
    return tools;
}

bool nonblank(const J& v) {
    return v.isString() && v.asString().find_first_not_of(" \t\r\n") != std::string::npos;
}

void validate(const J& schema, const O& args, bool nested = false) {
    for (const auto& key : schema.find("required")->asArray())
        check(args.count(key.asString()),"缺少参数 " + key.asString());
    for (const auto& [key,v] : args) {
        if (key == "timetableId" && v.isString() && !nested) continue;
        const auto* spec = schema.find("properties")->find(key);
        check(spec,"未知参数 " + key);
        const auto& type = *spec->find("type");
        const auto error = "参数类型或范围错误 " + key;
        if (type.isArray()) {
            bool matched = false;
            const bool allowEmptyStr = (nested && (key == "arrival" || key == "departure"));
            for (const auto& allowed : type.asArray()) {
                const auto& t = allowed.asString();
                if (t == "null" && v.isNull()) { matched = true; break; }
                if (t == "integer" && v.isInt() &&
                    v.asInt() >= std::numeric_limits<int>::min() &&
                    v.asInt() <= std::numeric_limits<int>::max()) { matched = true; break; }
                if (t == "string" && (nonblank(v) || (allowEmptyStr && v.isString()))) { matched = true; break; }
            }
            check(matched, error);
        } else if (type.asString() == "integer") {
            check(v.isInt() && v.asInt() >= std::numeric_limits<int>::min() &&
                  v.asInt() <= std::numeric_limits<int>::max(),error);
            if (auto* min = spec->find("minimum")) check(v.asInt() >= min->asInt(),error);
            if (auto* max = spec->find("maximum")) check(v.asInt() <= max->asInt(),error);
        } else if (type.asString() == "number") {
            check(v.isNumber() && std::isfinite(v.asDouble()),error);
        } else if (type.asString() == "boolean") {
            check(v.isBool(),error);
        } else if (type.asString() == "array") {
            check(v.isArray(),error);
            const auto& item = *spec->find("items");
            for (const auto& entry : v.asArray()) {
                if (key == "updates") {
                    check(entry.isObject(),error);
                    validate(item,entry.asObject(),true);
                } else {
                    check(nonblank(entry),error);
                    if (auto* choices = item.find("enum"))
                        check(std::any_of(choices->asArray().begin(),choices->asArray().end(),
                            [&](const J& x) { return x.asString() == entry.asString(); }),error);
                }
            }
            const auto size = int64_t(v.asArray().size());
            if (auto* min = spec->find("minItems")) check(size >= min->asInt(),error);
            if (auto* max = spec->find("maxItems")) check(size <= max->asInt(),error);
        } else {
            check(nonblank(v) || (v.isString() && (key == "trackId" || key == "platform" ||
                  key == "trainName" || key == "formation" || key == "prefix" || key == "summary" || key == "shortName" ||
                  key == "diaName" || key == "directionLabel" || key == "customPrefix")),error);
            if (auto* options = spec->find("enum"))
                check(std::any_of(options->asArray().begin(),options->asArray().end(),
                    [&](const J& option) { return option.asString() == v.asString(); }),error);
            if (key == "color") {
                const auto& s = v.asString();
                check(s.size() == 7 && s[0] == '#' && s.find_first_not_of("0123456789abcdefABCDEF",1) == std::string::npos,error);
            }
        }
    }
}

ServiceTime timeArg(const J& v) {
    if (v.isInt()) {
        check(v.asInt() >= 0 && v.asInt() <= std::numeric_limits<int>::max(),"时刻秒数越界");
        return ServiceTime{v.asInt()};
    }
    const auto& s = v.asString();
    check((s.size() == 5 || s.size() == 8) && s[2] == ':' && (s.size() == 5 || s[5] == ':') &&
          s.find_first_not_of("0123456789:") == std::string::npos,"时刻请用 HH:mm[:ss] 或秒数");
    return take(TimeParser::parseServiceTime(s));
}

ConflictCheckOptions options(const O& a, const Policy& policy, ConflictAnalysisLevel fallback) {
    const auto level = text(a,"level");
    return ConflictChecker::optionsForLevel(level.empty() ? fallback :
        level == "light" ? ConflictAnalysisLevel::Light : level == "medium" ? ConflictAnalysisLevel::Medium :
        ConflictAnalysisLevel::Heavy,field(a,"safetyHeadwaySeconds").asInt(policy.safetyHeadwaySeconds));
}

bool matches(const GlobalConflict& c, const O& a) {
    const auto id = text(a,"trainId");
    return (id.empty() || id == c.trainA || id == c.trainB) &&
        (!a.count("stationId") || text(a,"stationId") == c.stationId) &&
        (!a.count("sectionId") || text(a,"sectionId") == c.sectionId) &&
        (!a.count("conflictKey") || text(a,"conflictKey") == c.conflictKey);
}

TrainRoute route(const Doc& doc, const O& a) {
    const auto& net = doc.railwayNetwork;
    if (a.count("lineId")) {
        check(!a.count("originStationId") && !a.count("destinationStationId") && !a.count("viaStationIds"),
              "线路与起终点不可混用");
        const auto* line = net.getLine(text(a,"lineId"));
        check(line && line->stationIds.size() >= 2,"线路不存在或站数不足");
        LineSpan span{line->id,line->stationIds.front(),line->stationIds.back()};
        if (text(a,"lineDirection") == "backward") std::swap(span.fromStationId,span.toStationId);
        return take(RouteService::buildFromLineSpan(net,span)).route;
    }
    check(!a.count("lineDirection") && a.count("originStationId") && a.count("destinationStationId"),
          "请指定线路或起终点");
    RouteRequest request;
    request.origin = text(a,"originStationId");
    request.destination = text(a,"destinationStationId");
    check(field(a,"viaStationIds").asArray().size() <= request.maxTotalHops,"途经站过多");
    for (const auto& id : ids(a,"viaStationIds",false)) request.vias.push_back({id,ViaKind::Mandatory,{}});
    return take(RouteService::buildFromWaypoints(net,request)).route;
}

std::vector<StationYardTemplate> templates(const SupportAiToolDeps& deps) {
    std::vector<StationYardTemplate> result;
    std::unordered_set<std::string> seen;
    auto add = [&](const auto& list) {
        for (const auto& t : list) if (seen.insert(t.id).second) result.push_back(t);
    };
    add(builtInFreeStationYardTemplates());
    add(builtInSupportStationYardTemplates());
    if (deps.extraYardTemplates) add(deps.extraYardTemplates());
    return result;
}

void checkCorridor(const RailwayNetwork& net, const Ids& stations, const Ids& sections) {
    check(stations.size() >= 2 && sections.size()+1 == stations.size(),"区间数量须比站数少一");
    for (size_t i=0; i<sections.size(); ++i) {
        const auto* s = net.getSection(sections[i]);
        check(s && net.getStation(stations[i]) && net.getStation(stations[i+1]) && stations[i] != stations[i+1] &&
              ((s->startStationId == stations[i] && s->endStationId == stations[i+1]) ||
               (s->endStationId == stations[i] && s->startStationId == stations[i+1])),"区间与站序不匹配");
    }
}

using Children = std::vector<const Train*>;
Children childrenOf(const Doc& doc, const Train& base) {
    Children children;
    for (const auto& [id,t] : doc.trains)
        if (id != base.id && t.baseTrainId == base.id) children.push_back(&t);
    std::sort(children.begin(),children.end(),[](auto a, auto b) { return a->id < b->id; });
    return children;
}

int syncedCount(const Children& children) {
    return int(std::count_if(children.begin(),children.end(),[](auto t) { return t->syncWithBase; }));
}

struct DerivedIndex {
    struct Family {
        Ids children;
        int synced = 0;
    };
    using Families = std::map<TrainID,Family>;
    std::optional<Families> families;

    const Families& all(const Doc& doc) {
        if (!families) {
            Families index;
            for (const auto& [id,t] : doc.trains) {
                if (t.isTemplateOnly) index.try_emplace(id);
                if (!t.baseTrainId || *t.baseTrainId == id || !doc.trains.count(*t.baseTrainId)) continue;
                auto& family = index[*t.baseTrainId];
                family.children.push_back(id);
                family.synced += t.syncWithBase;
            }
            for (auto& [id,family] : index)
                std::sort(family.children.begin(),family.children.end(),[&](const auto& a,const auto& b) {
                    return doc.trains.at(a).id < doc.trains.at(b).id;
                });
            families.emplace(std::move(index));
        }
        return *families;
    }

    const Family& family(const Doc& doc, const Train& t) {
        static const Family empty;
        const auto& index = all(doc);
        auto it = index.find(t.id);
        return it == index.end() ? empty : it->second;
    }
};

void decorateTrain(const Doc& doc, const Train& t, O& out, DerivedIndex& index) {
    if (t.baseTrainId) {
        auto base = doc.trains.find(*t.baseTrainId);
        out["templateLink"] = O{{"baseTrainId",*t.baseTrainId},
            {"baseTrainNumber",base == doc.trains.end() ? "" : base->second.trainNumber},
            {"syncWithBase",t.syncWithBase},{"baseTimeOffsetSeconds",t.baseTimeOffsetSeconds}};
    }
    const auto& family = index.family(doc,t);
    if (!family.children.empty()) {
        out["derivedChildCount"] = int(family.children.size());
        out["syncedChildCount"] = family.synced;
    }
}

const Train& templateTarget(const Doc& doc, const O& a, DerivedIndex* index = nullptr) {
    const Train* target = nullptr;
    if (a.count("trainId")) {
        auto it = doc.trains.find(text(a,"trainId"));
        if (it != doc.trains.end()) target = &it->second;
    } else {
        check(a.count("trainNumber"),"缺少参数 trainId 或 trainNumber");
        for (const auto& [id,t] : doc.trains) {
            if (t.trainNumber != text(a,"trainNumber")) continue;
            check(!target,"车次号重复，请改用 trainId");
            target = &t;
        }
    }
    check(target,"找不到车次");
    check(target->isTemplateOnly || (index ? !index->family(doc,*target).children.empty() :
        !childrenOf(doc,*target).empty()),"目标车次不是模板或基底车次");
    return *target;
}

J clockText(const std::optional<ServiceTime>& time) {
    return time ? J(time->format(true)) : J();
}

std::string stationLabel(const Doc& doc, const StationID& id) {
    const auto* s = doc.railwayNetwork.getStation(id);
    return s ? s->name : id;
}

O trainTimes(const Train& t) {
    const auto& r = t.schedule.records;
    return {{"trainId",t.id},{"trainNumber",t.trainNumber},
        {"departure",r.empty() ? J() : clockText(r.front().departureTime)},
        {"arrival",r.empty() ? J() : clockText(r.back().arrivalTime)}};
}

O templateSummary(const Doc& doc, const Train& t, int count, int synced) {
    auto out = trainTimes(t);
    const auto& r = t.schedule.records;
    const auto origin = r.empty() ? "" : r.front().stationId;
    const auto dest = r.empty() ? "" : r.back().stationId;
    out.insert({{"trainName",t.trainName},{"trainTypeId",t.trainTypeId},{"isTemplateOnly",t.isTemplateOnly},
        {"formation",t.formation},{"directionLabel",t.directionLabel},
        {"derivedChildCount",count},{"syncedChildCount",synced},
        {"originStationId",origin},{"origin",stationLabel(doc,origin)},
        {"destinationStationId",dest},{"destination",stationLabel(doc,dest)},
        {"stopCount",int64_t(TimetableService::computeSummary(t.schedule).stopCount)}});
    return out;
}

J templateList(const Doc& doc, const O& a, DerivedIndex& index) {
    const auto q = text(a,"query"), type = text(a,"trainTypeId");
    const int offset = integer(a,"offset"), limit = integer(a,"limit",50);
    A rows;
    int total = 0;
    for (const auto& [id,family] : index.all(doc)) {
        const auto& t = doc.trains.at(id);
        if (!type.empty() && type != t.trainTypeId) continue;
        if (id.find(q) == std::string::npos && t.trainNumber.find(q) == std::string::npos &&
            t.trainName.find(q) == std::string::npos) continue;
        if (total++ >= offset && int(rows.size()) < limit)
            rows.emplace_back(templateSummary(doc,t,int(family.children.size()),family.synced));
    }
    return O{{"templates",rows},{"total",total},{"offset",offset},{"appliedLimit",limit},{"hasMore",total-offset > limit}};
}

O stopInfo(const Doc& doc, const ScheduleRecord& r) {
    return {{"stationId",r.stationId},{"stationName",stationLabel(doc,r.stationId)},
        {"occurrenceId",r.occurrenceId},{"stopType",r.stopType == StopType::Stop ? "stop" :
            r.stopType == StopType::Pass ? "pass" : "none"},
        {"arrival",clockText(r.arrivalTime)},{"departure",clockText(r.departureTime)},
        {"trackId",r.trackId ? J(*r.trackId) : J()},{"platform",r.platform}};
}

J templateDetail(const Doc& doc, const O& a, DerivedIndex& index) {
    const auto& t = templateTarget(doc,a,&index);
    const auto& family = index.family(doc,t);
    const auto& children = family.children;
    auto out = templateSummary(doc,t,int(children.size()),family.synced);
    A stations, directions, stops;
    for (const auto& occ : t.route.occurrences)
        stations.emplace_back(O{{"stationId",occ.stationId},{"name",stationLabel(doc,occ.stationId)},
            {"occurrenceId",occ.occurrenceId}});
    for (auto d : t.route.directions) directions.emplace_back(d == TraversalDirection::StartToEnd ? "forward" : "backward");
    out["route"] = O{{"stations",stations},{"sectionIds",A(t.route.sectionIds.begin(),t.route.sectionIds.end())},
                     {"directions",directions}};
    for (const auto& r : t.schedule.records) stops.emplace_back(stopInfo(doc,r));
    out["stops"] = std::move(stops);
    AiBridgeService::appendTrainValidation(doc,t,out);
    if (field(a,"includeChildren").asBool(true)) {
        const int offset = integer(a,"childrenOffset"), limit = integer(a,"childrenLimit",50);
        A rows;
        for (size_t i = offset; i < children.size() && int(rows.size()) < limit; ++i) {
            const auto& child = doc.trains.at(children[i]);
            auto row = trainTimes(child);
            row["syncWithBase"] = child.syncWithBase;
            row["baseTimeOffsetSeconds"] = child.baseTimeOffsetSeconds;
            rows.emplace_back(std::move(row));
        }
        out["children"] = std::move(rows);
        out["totalChildren"] = int(children.size());
        out["childrenOffset"] = offset;
        out["childrenAppliedLimit"] = limit;
        out["childrenHasMore"] = int(children.size())-offset > limit;
    }
    return out;
}

A hotspots(const Doc& doc, const std::map<std::string,int>& counts, bool station) {
    std::vector<std::pair<std::string,int>> sorted(counts.begin(),counts.end());
    std::sort(sorted.begin(),sorted.end(),[](const auto& l, const auto& r) {
        return l.second != r.second ? l.second > r.second : l.first < r.first;
    });
    A rows;
    for (const auto& [id,n] : sorted) {
        const auto* section = station ? nullptr : doc.railwayNetwork.getSection(id);
        auto name = station ? stationLabel(doc,id) : section ? section->name : id;
        if (section && name.empty()) name = stationLabel(doc,section->startStationId) + " – " + stationLabel(doc,section->endStationId);
        rows.emplace_back(O{{station ? "stationId" : "sectionId",id},{"name",name},{"count",n}});
        if (rows.size() == 10) break;
    }
    return rows;
}

struct SupportReadIndex {
    DerivedIndex derived;
    // A weak reference cannot keep a large result alive after eviction.
    std::weak_ptr<const std::vector<GlobalConflict>> analyzed;
    std::string filter;
    O totals;
};

J query(const std::string& name, const O& a, const Doc& doc, const Policy& policy,
        const SupportAiToolDeps& deps, SupportReadIndex& index, const AiConflictLookup& lookup) {
    A rows;
    if (name == "list_template_trains") return templateList(doc,a,index.derived);
    if (name == "get_template_train_detail") return templateDetail(doc,a,index.derived);
    if (name == "analyze_conflicts_advanced") {
        const auto types = ids(a,"conflictTypes",false);
        const int offset = integer(a,"offset");
        const bool summary = field(a,"summaryOnly").asBool();
        O counts{{"single_track_head_on",0},{"headway_violation",0},{"illegal_overtake",0},{"platform_overlap",0}};
        std::map<std::string,int> stations, sections;
        const auto opts = options(a,policy,ConflictAnalysisLevel::Heavy);
        const int limit = std::min(200,integer(a,"limit",50));
        int total = 0;
        const auto conflicts = lookup(opts,a);
        auto filters = a;
        for (auto key : {"offset","limit","summaryOnly"}) filters.erase(key);
        const auto key = J(std::move(filters)).dump(0);
        const bool cached = index.analyzed.lock() == conflicts && index.filter == key;
        for (const auto& c : *conflicts) {
            if (cached && (summary || int(rows.size()) >= limit)) break;
            if (!matches(c,a)) continue;
            const char* kind = c.type == GlobalConflictType::SingleTrackHeadOn ? "single_track_head_on" :
                c.type == GlobalConflictType::HeadwayViolation ? "headway_violation" :
                c.type == GlobalConflictType::IllegalOvertake ? "illegal_overtake" : "platform_overlap";
            if (!types.empty() && std::find(types.begin(),types.end(),kind) == types.end()) continue;
            if (!cached) {
                counts[kind] = counts.at(kind).asInt()+1;
                if (!c.stationId.empty()) ++stations[c.stationId];
                if (!c.sectionId.empty()) ++sections[c.sectionId];
            }
            if (++total <= offset || summary || int(rows.size()) >= limit) continue;
            rows.emplace_back(O{{"conflictKey",c.conflictKey},{"type",kind},{"trainA",c.trainA},{"trainB",c.trainB},
                {"stationId",c.stationId},{"sectionId",c.sectionId},{"start",c.startSeconds},{"end",c.endSeconds},
                {"description",c.description}});
        }
        if (!cached) {
            index.totals = O{{"total",total},{"countsByType",counts},
                {"topStations",hotspots(doc,stations,true)},{"topSections",hotspots(doc,sections,false)}};
            index.filter = key;
            index.analyzed = conflicts;
        }
        auto result = index.totals;
        result.insert({{"conflicts",std::move(rows)},{"summaryOnly",summary},{"offset",offset},
            {"appliedLimit",limit},{"hasMore",result.at("total").asInt()-offset > limit}});
        return result;
    }
    if (name == "find_conflict_free_slots") {
        auto type = text(a,"trainTypeId");
        if (type.empty() && !doc.trainTypes.empty())
            type = std::min_element(doc.trainTypes.begin(),doc.trainTypes.end(),
                [](const auto& l, const auto& r) { return l.first < r.first; })->first;
        check(type.empty() || doc.trainTypes.count(type),"种别不存在");
        const auto start = timeArg(a.at("startTime")), end = timeArg(a.at("endTime"));
        const auto step = integer(a,"stepSeconds",300);
        check(end >= start && (end-start).seconds / step < 10000,"时间窗无效或超过 10000 个采样点");
        const auto path = route(doc,a);
        int fallback = 0;
        for (const auto& id : path.sectionIds) {
            const auto* section = doc.railwayNetwork.getSection(id);
            if (!section || !section->baseRunTime) ++fallback;
        }
        A warnings;
        if (fallback) warnings.emplace_back(std::to_string(fallback)+" 个区间缺少基准运行时分，已采用默认值，候选时刻仅供参考");
        for (const auto& s : AssistScheduler::findConflictFreeSlots(doc,path,type,start,end,step,
                options(a,policy,policy.conflictLevel)))
            rows.emplace_back(O{{"departureTime",s.departureTime.format(true)},{"departureSeconds",s.departureTime.seconds},
                {"conflictCount",s.conflictCount},{"summary",s.summary}});
        return O{{"slots",rows},{"routeStationCount",int(path.occurrences.size())},
            {"routeSectionCount",int(path.sectionIds.size())},{"fallbackRunTimeSectionCount",fallback},{"warnings",warnings}};
    }
    if (name == "analyze_single_track_meeting") {
        std::vector<MeetingAnalysisRow> events;
        Ids hops;
        const auto minLevel = integer(a,"minStationLevel");
        if (a.count("lineId")) {
            check(!a.count("stationIds") && !a.count("sectionIds"),"线路与显式走廊不可混用");
            events = take(MeetingAnalyzer::analyzeLine(doc,text(a,"lineId"),minLevel));
            hops = doc.railwayNetwork.getLine(text(a,"lineId"))->sectionIds;
        } else {
            auto stations = ids(a,"stationIds",false), sections = ids(a,"sectionIds",false);
            checkCorridor(doc.railwayNetwork,stations,sections);
            events = MeetingAnalyzer::analyzeCorridor(doc,stations,sections,minLevel);
            hops = std::move(sections);
        }
        for (const auto& e : events) {
            A candidates;
            for (const auto& c : e.candidateStations)
                candidates.emplace_back(O{{"stationId",c.stationId},{"stationName",c.stationName},
                    {"stationLevel",c.stationLevel},{"waitSeconds",c.waitSeconds},{"trainNeedsHoldIsA",c.trainNeedsHoldIsA}});
            rows.emplace_back(O{{"kind",e.kind == MeetingEventKind::StationMeet ? "station_meet" :
                e.kind == MeetingEventKind::SectionCollision ? "section_collision" : "same_dir_overtake"},
                {"sectionId",e.sectionId},{"stationId",e.stationId},{"trainA",e.trainA},{"trainB",e.trainB},
                {"time",e.timeSeconds},{"summary",e.summary},{"candidateStations",candidates}});
        }
        int single = 0;
        for (const auto& id : hops) {
            const auto* sec = doc.railwayNetwork.getSection(id);
            if (!sec) continue;
            const auto* net = doc.railwayNetwork.getSectionNet(sec->sectionNetId);
            if (sec->direction == SectionDirection::Bidirectional || (net && !net->isDoubleLine)) ++single;
        }
        O result{{"events",rows},{"analyzedSingleTrackSectionCount",single}};
        if (events.empty()) result["emptyReason"] = single ? "所选单线区间内无对向交会、区间冲突或同向越行事件" :
            "所选线路或走廊内无单线区间，均为复线或单向区间";
        return result;
    }
    for (const auto& t : templates(deps)) {
        const std::string target = t.targetKind == StationYardTemplateTargetKind::Station ? "station" :
            t.targetKind == StationYardTemplateTargetKind::Depot ? "depot" : "both";
        if (field(a,"onlySupport").asBool() && !t.isSupportOnly) continue;
        if (a.count("targetKind") && target != "both" && text(a,"targetKind") != target) continue;
        int count = 0;
        for (const auto& layer : t.layers) count += int(layer.tracks.size());
        rows.emplace_back(O{{"templateId",t.id},{"name",t.name},{"category",t.category},{"targetKind",target},
            {"isBuiltIn",t.isBuiltIn},{"isSupportOnly",t.isSupportOnly},{"trackCount",count},{"description",t.description}});
    }
    return O{{"templates",rows}};
}

// Freeze command inputs at submission. Each invocation creates fresh undo state.
struct DependencyScope {
    std::set<std::string> trains, types, ranges, stations, sections, nets, lines;
    std::unordered_set<TrainID> cascadeBases;
    LayoutID layout;
    bool checkLayout = false;
    bool renumber = false;
    bool createStation = false;
    bool deleting = false;
};

struct Plan {
    DependencyScope scope;
    AiChangeProposal proposal;
    std::optional<TrainType> createdType;
    O response;
    std::vector<std::function<std::unique_ptr<EditorCommand>(const Doc&)>> steps;
    void row(std::string label, std::string before, std::string after) {
        proposal.diffRows.push_back({std::move(label),std::move(before),std::move(after)});
    }
    template<class Command, class... Args>
    void add(const Args&... args) {
        steps.emplace_back([=](const Doc&) { return std::make_unique<Command>(args...); });
    }
};

template<class Map>
std::string newId(const Map& existing, const std::string& prefix) {
    static std::atomic<uint64_t> sequence{0};
    std::string id;
    do { id = "ai_" + prefix + "_" + std::to_string(++sequence); } while (existing.count(id));
    return id;
}

void stationPlan(Plan& plan, const O& a, const Doc& doc, const LayoutID& layout, const SupportAiToolDeps& deps) {
    std::vector<Station> targets;
    if (plan.proposal.sourceTool == "propose_create_station") {
        Station s;
        s.id = newId(doc.railwayNetwork.stations(),"station");
        plan.proposal.createdEntities = {{"createdStationId",s.id},{"stationId",s.id}};
        s.name = text(a,"name");
        s.shortName = text(a,"shortName");
        s.level = integer(a,"level");
        const auto kind = text(a,"kind","station");
        s.kind = kind == "signalbox" ? StationKind::SignalBox : kind == "depot" ? StationKind::Depot : StationKind::Station;
        check(!s.isSignalBox() || !a.count("templateId"),"信号场不能套用站场模板");
        Point2D pos{};
        auto it = doc.networkLayouts.find(layout);
        if (it != doc.networkLayouts.end() && !it->second.stationLayouts.empty()) {
            const auto& positions = it->second.stationLayouts;
            double right = positions.begin()->second.pos.x;
            double low = positions.begin()->second.pos.y, high = low;
            for (const auto& [id,sl] : positions) {
                right = std::max(right,sl.pos.x);
                low = std::min(low,sl.pos.y);
                high = std::max(high,sl.pos.y);
            }
            pos = {right+200,low/2+high/2};
        }
        pos.x = field(a,"x").asDouble(pos.x);
        pos.y = field(a,"y").asDouble(pos.y);
        plan.proposal.title = "新建站点 " + s.name;
        plan.row("站点","无",s.name + " (" + kind + ", L" + std::to_string(s.level) + ")");
        plan.row("位置","无",std::to_string(pos.x) + ", " + std::to_string(pos.y));
        plan.add<CreateStationCommand>(s,layout,pos);
        if (!a.count("templateId")) return;
        targets.push_back(s);
    } else {
        plan.proposal.title = "批量套用站场模板";
        plan.proposal.createdEntities["stationIds"] = a.at("stationIds");
        for (const auto& id : ids(a,"stationIds")) {
            const auto* s = doc.railwayNetwork.getStation(id);
            check(s,"站点不存在 " + id);
            targets.push_back(*s);
        }
    }
    const auto all = templates(deps);
    const auto tpl = std::find_if(all.begin(),all.end(),[&](const auto& t) { return t.id == text(a,"templateId"); });
    check(tpl != all.end() && !tpl->layers.empty(),"模板不存在或未配置站场层");
    for (auto& s : targets) {
        check(isTemplateApplicableToStation(*tpl,s.kind),"模板不适用于 " + s.name);
        auto applied = applyStationYardTemplate(doc,layout,s,*tpl);
        plan.row(s.name,std::to_string(s.yard.tracks.size()) + " 股道",tpl->name + " · " +
            std::to_string(applied.yard.tracks.size()) + " 股道，清空 " +
            std::to_string(applied.clearedRecordCount) + " 条股道绑定");
        s.yard = std::move(applied.yard);
        if (field(a,"applyPlatformAppearances").asBool(true) && !applied.platformAppearances.empty())
            s.platformAppearances = std::move(applied.platformAppearances);
        plan.add<UpdateStationYardCommand>(s,applied.reassignments);
    }
}

void sectionPlan(Plan& plan, const O& a, const Doc& doc, const LayoutID& layout, const SupportAiToolDeps& deps) {
    const auto& net = doc.railwayNetwork;
    Section s;
    s.id = newId(net.sections(),"section");
    s.startStationId = text(a,"fromStationId");
    s.endStationId = text(a,"toStationId");
    auto* from = net.getStation(s.startStationId);
    auto* to = net.getStation(s.endStationId);
    check(from && to && from != to,"区间两端必须为不同的既有站点");
    const auto mode = text(a,"mode","double");
    s.name = text(a,"name",from->name + "—" + to->name);
    s.baseRunTime = Duration{integer(a,"baseRunSeconds",180)};
    if (a.count("minHeadwaySeconds")) s.minHeadway = Duration{integer(a,"minHeadwaySeconds")};
    plan.proposal.title = "新建区间 " + s.name;
    if (a.count("newNetName")) {
        check(!a.count("netId"),"不能同时指定既有线网和新线网");
        SectionNet n;
        n.id = newId(net.sectionNets(),"net");
        plan.proposal.createdEntities["createdNetId"] = n.id;
        n.name = text(a,"newNetName");
        n.isDoubleLine = field(a,"newNetIsDoubleLine").asBool(mode != "single");
        plan.add<CreateSectionNetCommand>(n);
        plan.row("新线网","无",n.name + (n.isDoubleLine ? "（复线）" : "（单线）"));
        s.sectionNetId = n.id;
    } else {
        check(!a.count("newNetIsDoubleLine"),"请先指定新线网名");
        s.sectionNetId = text(a,"netId",RailwayNetwork::kDefaultNetId);
        check(net.getSectionNet(s.sectionNetId),"线网不存在");
        plan.row("所属线网","无",net.getSectionNet(s.sectionNetId)->name);
    }
    plan.row(from->name + "—" + to->name,"无",mode + " · " + std::to_string(s.baseRunTime->seconds) + " 秒");
    if (s.minHeadway) plan.row("最小追踪间隔","无",std::to_string(s.minHeadway->seconds) + " 秒");
    plan.proposal.createdEntities["sectionNetId"] = s.sectionNetId;
    plan.proposal.createdEntities["createdSectionIds"] = A{s.id};
    if (mode != "double") {
        s.direction = mode == "forward" ? SectionDirection::ForwardOnly :
            mode == "backward" ? SectionDirection::BackwardOnly : SectionDirection::Bidirectional;
        plan.add<CreateSectionCommand>(s,layout);
        return;
    }
    const auto back = newId(net.sections(),"section");
    plan.proposal.createdEntities["createdSectionIds"] = A{s.id,back};
    const auto hand = deps.doubleTrackHandedness ? deps.doubleTrackHandedness() : DoubleTrackHandedness::Left;
    plan.steps.emplace_back([=](const Doc& live) {
        return buildCreateDoubleTrackCommand(live,s.startStationId,s.endStationId,s.sectionNetId,
            s.id,back,s.name,s.baseRunTime,layout,hand);
    });
    if (s.minHeadway) {
        // Read the exact sections produced by the double-track builder before adding headway edits.
        Doc preview = doc;
        for (auto& step : plan.steps) {
            auto result = step(preview)->execute(preview);
            check(result.success,result.errorMessage);
        }
        for (const auto& id : {s.id,back}) {
            auto section = preview.railwayNetwork.sections().at(id);
            section.minHeadway = s.minHeadway;
            plan.add<ModifySectionCommand>(section);
        }
    }
}

void linePlan(Plan& plan, const O& a, const Doc& doc, const LayoutID& layout) {
    const auto& net = doc.railwayNetwork;
    Line line;
    line.id = newId(net.lines(),"line");
    plan.proposal.createdEntities = {{"createdLineId",line.id},{"lineId",line.id}};
    line.name = text(a,"name");
    if (a.count("parentLineId")) {
        line.parentLineId = text(a,"parentLineId");
        check(net.getLine(*line.parentLineId),"父线路不存在");
    }
    if (a.count("stationIds")) {
        check(!a.count("originStationId") && !a.count("destinationStationId") && !a.count("viaStationIds"),
              "站序与起终点不可混用");
        line.stationIds = ids(a,"stationIds",false);
        if (!a.count("sectionIds")) {
            for (size_t i=1; i<line.stationIds.size(); ++i) {
                const auto& from = line.stationIds[i-1];
                const auto& to = line.stationIds[i];
                const Section* selected = nullptr;
                for (auto* s : net.getSectionsBetween(from,to)) {
                    if (!net.canSectionLeaveStation(*s,from) || !net.canSectionEnterStation(*s,to)) continue;
                    check(!selected,"存在多条可用区间，请指定 sectionIds");
                    selected = s;
                }
                check(selected,"相邻站点之间没有可用区间");
                line.sectionIds.push_back(selected->id);
            }
        }
    } else {
        auto path = route(doc,a);
        for (const auto& occ : path.occurrences) line.stationIds.push_back(occ.stationId);
        line.sectionIds = std::move(path.sectionIds);
    }
    if (a.count("sectionIds")) line.sectionIds = ids(a,"sectionIds",false);
    checkCorridor(net,line.stationIds,line.sectionIds);
    populateLineReverseSections(net,line,field(a,"includeReverse").asBool(true));
    plan.proposal.title = "新建线路 " + line.name;
    for (size_t i=0; i<line.sectionIds.size(); ++i)
        plan.row("区间 " + line.sectionIds[i],"无",net.getStation(line.stationIds[i])->name +
            " → " + net.getStation(line.stationIds[i+1])->name);
    plan.scope.stations.insert(line.stationIds.begin(),line.stationIds.end());
    plan.scope.sections.insert(line.sectionIds.begin(),line.sectionIds.end());
    for (const auto& id : line.reverseSectionIds) if (id) plan.scope.sections.insert(*id);
    plan.add<CreateLineCommand>(line,layout,text(a,"color"));
}

void typeOrRangePlan(Plan& plan, const O& a, const Doc& doc) {
    if (text(a,"entity") == "train_type") {
        for (auto key : {"label","prefix","startNumber","endNumber","step","parentRangeId","defaultTrainTypeId"})
            check(!a.count(key),"种别不接受号段参数 " + std::string(key));
        check(a.count("name"),"缺少种别名");
        TrainType t;
        t.id = newId(doc.trainTypes,"type");
        plan.proposal.createdEntities["createdTrainTypeId"] = t.id;
        t.name = text(a,"name");
        t.diaName = text(a,"diaName",t.name);
        t.runTimeFactor = field(a,"runTimeFactor").asDouble(1.0);
        check(t.runTimeFactor > 0,"运行时间系数必须为正");
        t.color = text(a,"color",t.color);
        if (a.count("parentTypeId")) {
            t.parentTypeId = text(a,"parentTypeId");
            check(doc.trainTypes.count(*t.parentTypeId),"父种别不存在");
        }
        plan.proposal.title = "新建种别 " + t.name;
        plan.row("种别","无",t.name + " · " + t.diaName + " · " + t.color);
        plan.row("运行时间系数","无",std::to_string(t.runTimeFactor));
        plan.createdType = std::move(t);
    } else {
        for (auto key : {"name","diaName","runTimeFactor","parentTypeId","color"})
            check(!a.count(key),"号段不接受种别参数 " + std::string(key));
        check(a.count("label") && a.count("startNumber") && a.count("endNumber"),"号段须提供名称和起止编号");
        TrainNumberRange r;
        r.id = newId(doc.trainNumberRanges,"range");
        plan.proposal.createdEntities["createdNumberRangeId"] = r.id;
        r.label = text(a,"label");
        r.prefix = text(a,"prefix");
        r.startNumber = integer(a,"startNumber");
        r.endNumber = integer(a,"endNumber");
        r.step = integer(a,"step",1);
        check(r.startNumber <= r.endNumber && r.endNumber <= std::numeric_limits<int>::max()-r.step,
              "号段范围无效或递增后溢出");
        if (a.count("parentRangeId")) r.parentRangeId = text(a,"parentRangeId");
        if (a.count("defaultTrainTypeId")) {
            r.defaultTrainTypeId = text(a,"defaultTrainTypeId");
            check(doc.trainTypes.count(*r.defaultTrainTypeId),"默认种别不存在");
        }
        plan.proposal.title = "新建号段 " + r.label;
        plan.row("号段","无",formatTrainNumberRangeDisplay(r) + " · 步长 " + std::to_string(r.step));
        plan.add<CreateTrainNumberRangeCommand>(r);
    }
}

void markRisk(Plan& plan, const Policy& policy, const std::string& action, const std::string& reason);

std::string stationKindName(StationKind kind) {
    return kind == StationKind::SignalBox ? "signalbox" : kind == StationKind::Depot ? "depot" : "station";
}

StationKind parseStationKind(const std::string& value) {
    return value == "signalbox" ? StationKind::SignalBox : value == "depot" ? StationKind::Depot : StationKind::Station;
}

std::string lineStyleName(LineStyleEnum style) {
    switch (style) {
    case LineStyleEnum::Dashed: return "dashed";
    case LineStyleEnum::Dotted: return "dotted";
    case LineStyleEnum::DashDot: return "dashdot";
    default: return "solid";
    }
}

LineStyleEnum parseLineStyle(const std::string& value) {
    if (value == "dashed") return LineStyleEnum::Dashed;
    if (value == "dotted") return LineStyleEnum::Dotted;
    if (value == "dashdot") return LineStyleEnum::DashDot;
    return LineStyleEnum::Solid;
}

std::string formatStationSummary(const Station& s) {
    std::string out = s.name + " (" + stationKindName(s.kind) + ", L" + std::to_string(s.level);
    if (!s.shortName.empty()) out += ", 简称:" + s.shortName;
    return out + ")";
}

void batchUpdateStationsPlan(Plan& plan, const O& a, const Doc& doc, const Policy& policy) {
    check(a.count("stationIds") + a.count("updates") == 1,"stationIds 与 updates 必须二选一");
    const bool convertStopping = field(a,"convertStoppingTrainsToPass").asBool(false);
    const bool skipBlocked = field(a,"skipBlocked").asBool(false);
    struct Patch {
        StationID id;
        std::optional<StationKind> kind;
        std::optional<int> level;
        std::optional<std::string> name;
        std::optional<std::string> shortName;
    };
    auto readPatch = [](const StationID& id, const O& src) {
        Patch p;
        p.id = id;
        if (src.count("kind")) p.kind = parseStationKind(text(src,"kind"));
        if (src.count("level")) p.level = integer(src,"level");
        if (src.count("name")) p.name = text(src,"name");
        if (src.count("shortName")) p.shortName = text(src,"shortName");
        check(p.kind || p.level || p.name || p.shortName,"站点 " + id + " 至少需要指定一项修改字段");
        return p;
    };
    std::vector<Patch> patches;
    if (a.count("stationIds")) {
        for (const auto& id : ids(a,"stationIds")) patches.push_back(readPatch(id,a));
    } else {
        for (auto k : {"kind","level","name","shortName"})
            check(!a.count(k),"逐站差异化模式请在 updates 各项中指定修改字段 " + std::string(k));
        std::unordered_set<std::string> seen;
        for (const auto& entry : a.at("updates").asArray()) {
            const auto& obj = entry.asObject();
            const auto id = text(obj,"stationId");
            check(seen.insert(id).second,"重复的站点 ID " + id);
            patches.push_back(readPatch(id,obj));
        }
    }

    Doc preview = doc;
    A updatedIds, skippedArr;
    std::set<TrainID> affectedTrainIds;
    std::vector<StationID> passConvertedStations;
    for (const auto& patch : patches) {
        const auto* currentPtr = preview.railwayNetwork.getStation(patch.id);
        check(currentPtr,"站点不存在 " + patch.id);
        const Station before = *currentPtr;
        const bool kindChanging = patch.kind && *patch.kind != before.kind;
        if (kindChanging) {
            const auto targetKind = *patch.kind;
            const auto impact = inspectStationKindConversionImpact(preview,patch.id,targetKind);
            std::string errCode, reason;
            std::vector<TrainID> blocking;
            if (targetKind == StationKind::Depot && !impact.illegalTransitTrainIds.empty()) {
                errCode = "DEPOT_AUTO_TRANSIT_CONFLICT";
                reason = "存在 " + std::to_string(impact.illegalTransitTrainIds.size()) +
                         " 趟未经授权穿行且无通过股道的车次";
                blocking = impact.illegalTransitTrainIds;
            } else if (targetKind == StationKind::SignalBox && !impact.endpointTrainIds.empty()) {
                errCode = "SIGNAL_BOX_ENDPOINT_CONFLICT";
                reason = "存在 " + std::to_string(impact.endpointTrainIds.size()) +
                         " 趟以该站为始发/终到站的车次";
                blocking = impact.endpointTrainIds;
            } else if (targetKind == StationKind::SignalBox &&
                       !impact.stoppingTrainIds.empty() && !convertStopping) {
                errCode = "SIGNAL_BOX_STOP_CONFLICT";
                reason = "存在 " + std::to_string(impact.stoppingTrainIds.size()) +
                         " 趟中途停靠车次（如需自动转为通过，请开启 convertStoppingTrainsToPass）";
                blocking = impact.stoppingTrainIds;
            }
            if (!errCode.empty()) {
                if (skipBlocked) {
                    skippedArr.emplace_back(O{
                        {"stationId",patch.id},
                        {"stationName",before.name},
                        {"errorCode",errCode},
                        {"reason",reason},
                        {"blockingTrainIds",A(blocking.begin(),blocking.end())}
                    });
                    continue;
                }
                std::string detail;
                for (size_t i = 0; i < blocking.size() && i < 10; ++i) {
                    if (!detail.empty()) detail += "、";
                    detail += blocking[i];
                }
                throw std::invalid_argument("站点 " + before.name + " (" + patch.id + ") 无法转换为 " +
                    stationKindName(targetKind) + "：" + reason +
                    (detail.empty() ? "" : "，阻塞车次：" + detail));
            }
            if (targetKind == StationKind::SignalBox && convertStopping &&
                (!impact.stoppingTrainIds.empty() || !impact.trackReferenceTrainIds.empty())) {
                check(policy.allowDangerousOperations,
                      "将车站降级为信号场并将停站车次改为通过属于高危操作，请先在「AI 助手 → 权限设置」中开启「允许高危操作」后再重试");
                passConvertedStations.push_back(patch.id);
                affectedTrainIds.insert(impact.stoppingTrainIds.begin(),impact.stoppingTrainIds.end());
                affectedTrainIds.insert(impact.trackReferenceTrainIds.begin(),impact.trackReferenceTrainIds.end());
            }
            const int convLevel = patch.level.value_or(before.level);
            auto convCmd = take(buildConvertStationKindCommand(
                preview,patch.id,targetKind,convLevel,convertStopping));
            auto convRes = convCmd->execute(preview);
            check(convRes.success,convRes.errorMessage);
            plan.steps.emplace_back([id=patch.id,targetKind,convLevel,convertStopping](const Doc& live) {
                return take(buildConvertStationKindCommand(live,id,targetKind,convLevel,convertStopping));
            });
            for (const auto* sec : preview.railwayNetwork.getConnectedSections(patch.id))
                plan.scope.sections.insert(sec->id);

            const Station afterConv = *preview.railwayNetwork.getStation(patch.id);
            Station modified = afterConv;
            if (patch.name) modified.name = *patch.name;
            if (patch.shortName) modified.shortName = *patch.shortName;
            if (patch.level) modified.level = *patch.level;
            if (modified.name != afterConv.name || modified.shortName != afterConv.shortName ||
                modified.level != afterConv.level) {
                plan.add<ModifyStationCommand>(modified);
                check(preview.railwayNetwork.updateStation(modified).success,"修改站点属性失败 " + patch.id);
            }
        } else {
            Station modified = before;
            if (patch.name) modified.name = *patch.name;
            if (patch.shortName) modified.shortName = *patch.shortName;
            if (patch.level) modified.level = *patch.level;
            if (modified.name == before.name && modified.shortName == before.shortName &&
                modified.level == before.level) continue;
            plan.add<ModifyStationCommand>(modified);
            check(preview.railwayNetwork.updateStation(modified).success,"修改站点属性失败 " + patch.id);
        }
        const Station& after = *preview.railwayNetwork.getStation(patch.id);
        plan.row(before.name + " (" + patch.id + ")",formatStationSummary(before),formatStationSummary(after));
        updatedIds.emplace_back(patch.id);
    }
    check(!updatedIds.empty(),skippedArr.empty() ?
          "没有需要生效的站点修改（属性未发生变更）" :
          "跳过受阻站点后没有任何可生效的站点修改");
    if (!passConvertedStations.empty()) {
        markRisk(plan,policy,"将车站降级为信号场并将停站车次改为通过",
                 "将 " + std::to_string(passConvertedStations.size()) + " 座站点降级为信号场，并自动将 " +
                 std::to_string(affectedTrainIds.size()) + " 趟停站或引用股道的车次改为通过/清理股道引用");
    }
    plan.proposal.title = "批量修改站点属性（" + std::to_string(updatedIds.size()) + " 座" +
        (skippedArr.empty() ? "" : "，跳过 " + std::to_string(skippedArr.size()) + " 座") + "）";
    plan.proposal.createdEntities["stationIds"] = updatedIds;
    if (!affectedTrainIds.empty())
        plan.proposal.createdEntities["trainIds"] = A(affectedTrainIds.begin(),affectedTrainIds.end());
    plan.response = {{"updatedCount",int(updatedIds.size())},
                     {"skippedCount",int(skippedArr.size())},
                     {"skipped",std::move(skippedArr)},
                     {"stationIds",std::move(updatedIds)}};
}

std::string formatTrainTypeSummary(const TrainType& t) {
    return t.name + " (L" + std::to_string(t.level) + ", " + t.color + ", " +
           lineStyleName(t.lineStyle) + ", 父:" + (t.parentTypeId ? *t.parentTypeId : "无") + ")";
}

std::string formatNumberRangeSummary(const TrainNumberRange& r) {
    return r.label + " [" + formatTrainNumberRangeDisplay(r) + "] 步长:" + std::to_string(r.step) +
           " 默认种别:" + (r.defaultTrainTypeId ? *r.defaultTrainTypeId : "无") +
           " 父:" + (r.parentRangeId ? *r.parentRangeId : "无");
}

void batchUpdateTypesOrRangesPlan(Plan& plan, const O& a, const Doc& doc) {
    const std::string entity = text(a,"entity");
    if (entity == "train_type") {
        for (auto key : {"numberRangeIds","label","prefix","startNumber","endNumber","step",
                         "zeroPadWidth","defaultTrainTypeId","parentRangeId"})
            check(!a.count(key),"种别不接受号段参数 " + std::string(key));
        check(a.count("trainTypeIds") + a.count("updates") == 1,"trainTypeIds 与 updates 必须二选一");
        static const std::initializer_list<const char*> typeFields{
            "name","diaName","level","defaultStopLevel","runTimeFactor","color","lineStyle","parentTypeId"};
        auto hasAnyField = [&](const O& obj) {
            return std::any_of(typeFields.begin(),typeFields.end(),[&](const char* k) { return obj.count(k) > 0; });
        };
        std::vector<std::pair<TrainTypeID,O>> items;
        if (a.count("trainTypeIds")) {
            check(hasAnyField(a),"请至少指定一项种别修改字段");
            for (const auto& id : ids(a,"trainTypeIds")) items.emplace_back(id,a);
        } else {
            for (auto k : typeFields)
                check(!a.count(k),"逐项差异化模式请在 updates 各项中指定修改字段 " + std::string(k));
            std::unordered_set<std::string> seen;
            for (const auto& entry : a.at("updates").asArray()) {
                const auto& obj = entry.asObject();
                check(obj.count("trainTypeId"),"updates 各项必须包含 trainTypeId");
                for (auto key : {"numberRangeId","label","prefix","startNumber","endNumber","step",
                                 "zeroPadWidth","defaultTrainTypeId","parentRangeId"})
                    check(!obj.count(key),"种别 updates 不接受号段参数 " + std::string(key));
                const auto id = text(obj,"trainTypeId");
                check(seen.insert(id).second,"重复的种别 ID " + id);
                check(hasAnyField(obj),"种别 " + id + " 至少需要指定一项修改字段");
                items.emplace_back(id,obj);
            }
        }

        Doc preview = doc;
        A updatedIds;
        for (const auto& [id,patch] : items) {
            auto it = preview.trainTypes.find(id);
            check(it != preview.trainTypes.end(),"种别不存在 " + id);
            const TrainType before = it->second;
            TrainType updated = before;
            if (patch.count("name")) updated.name = text(patch,"name");
            if (patch.count("diaName")) updated.diaName = text(patch,"diaName");
            if (patch.count("level")) updated.level = integer(patch,"level");
            if (patch.count("defaultStopLevel")) updated.defaultStopLevel = integer(patch,"defaultStopLevel");
            if (patch.count("runTimeFactor")) {
                updated.runTimeFactor = field(patch,"runTimeFactor").asDouble();
                check(updated.runTimeFactor > 0,"运行时间系数必须为正");
            }
            if (patch.count("color")) updated.color = text(patch,"color");
            if (patch.count("lineStyle")) updated.lineStyle = parseLineStyle(text(patch,"lineStyle"));
            if (patch.count("parentTypeId")) {
                if (patch.at("parentTypeId").isNull()) {
                    updated.parentTypeId.reset();
                } else {
                    const auto pid = text(patch,"parentTypeId");
                    updated.parentTypeId = pid;
                    plan.scope.types.insert(pid);
                }
            }
            const bool changed =
                updated.name != before.name || updated.diaName != before.diaName ||
                updated.parentTypeId != before.parentTypeId || updated.level != before.level ||
                updated.defaultStopLevel != before.defaultStopLevel ||
                updated.runTimeFactor != before.runTimeFactor ||
                updated.color != before.color || updated.lineStyle != before.lineStyle;
            if (!changed) continue;
            ModifyTrainTypeCommand cmd(updated);
            auto res = cmd.execute(preview);
            check(res.success,"修改种别失败 " + id + "：" + res.errorMessage);
            plan.add<ModifyTrainTypeCommand>(updated);
            plan.row(before.name + " (" + id + ")",formatTrainTypeSummary(before),formatTrainTypeSummary(updated));
            updatedIds.emplace_back(id);
        }
        check(!updatedIds.empty(),"没有需要生效的种别修改（属性未发生变更）");
        plan.proposal.title = "批量修改列车种别（" + std::to_string(updatedIds.size()) + " 个）";
        plan.proposal.createdEntities["trainTypeIds"] = updatedIds;
        plan.response = {{"entity",entity},{"updatedCount",int(updatedIds.size())},
                         {"trainTypeIds",std::move(updatedIds)}};
    } else {
        for (auto key : {"trainTypeIds","name","diaName","level","defaultStopLevel",
                         "runTimeFactor","color","lineStyle","parentTypeId"})
            check(!a.count(key),"号段不接受种别参数 " + std::string(key));
        check(a.count("numberRangeIds") + a.count("updates") == 1,"numberRangeIds 与 updates 必须二选一");
        static const std::initializer_list<const char*> rangeFields{
            "label","prefix","startNumber","endNumber","step","zeroPadWidth","defaultTrainTypeId","parentRangeId"};
        auto hasAnyField = [&](const O& obj) {
            return std::any_of(rangeFields.begin(),rangeFields.end(),[&](const char* k) { return obj.count(k) > 0; });
        };
        std::vector<std::pair<NumberRangeID,O>> items;
        if (a.count("numberRangeIds")) {
            check(hasAnyField(a),"请至少指定一项号段修改字段");
            for (const auto& id : ids(a,"numberRangeIds")) items.emplace_back(id,a);
        } else {
            for (auto k : rangeFields)
                check(!a.count(k),"逐项差异化模式请在 updates 各项中指定修改字段 " + std::string(k));
            std::unordered_set<std::string> seen;
            for (const auto& entry : a.at("updates").asArray()) {
                const auto& obj = entry.asObject();
                check(obj.count("numberRangeId"),"updates 各项必须包含 numberRangeId");
                for (auto key : {"trainTypeId","name","diaName","level","defaultStopLevel",
                                 "runTimeFactor","color","lineStyle","parentTypeId"})
                    check(!obj.count(key),"号段 updates 不接受种别参数 " + std::string(key));
                const auto id = text(obj,"numberRangeId");
                check(seen.insert(id).second,"重复的号段 ID " + id);
                check(hasAnyField(obj),"号段 " + id + " 至少需要指定一项修改字段");
                items.emplace_back(id,obj);
            }
        }

        Doc preview = doc;
        A updatedIds;
        for (const auto& [id,patch] : items) {
            auto it = preview.trainNumberRanges.find(id);
            check(it != preview.trainNumberRanges.end(),"号段不存在 " + id);
            const TrainNumberRange before = it->second;
            TrainNumberRange updated = before;
            if (patch.count("label")) updated.label = text(patch,"label");
            if (patch.count("prefix")) updated.prefix = text(patch,"prefix");
            if (patch.count("startNumber")) updated.startNumber = integer(patch,"startNumber");
            if (patch.count("endNumber")) updated.endNumber = integer(patch,"endNumber");
            if (patch.count("step")) updated.step = integer(patch,"step");
            if (patch.count("zeroPadWidth")) updated.zeroPadWidth = integer(patch,"zeroPadWidth");
            if (patch.count("defaultTrainTypeId")) {
                if (patch.at("defaultTrainTypeId").isNull()) {
                    updated.defaultTrainTypeId.reset();
                } else {
                    const auto tid = text(patch,"defaultTrainTypeId");
                    check(preview.trainTypes.count(tid),"默认种别不存在 " + tid);
                    updated.defaultTrainTypeId = tid;
                    plan.scope.types.insert(tid);
                }
            }
            if (patch.count("parentRangeId")) {
                if (patch.at("parentRangeId").isNull()) {
                    updated.parentRangeId.reset();
                } else {
                    const auto pid = text(patch,"parentRangeId");
                    updated.parentRangeId = pid;
                    plan.scope.ranges.insert(pid);
                }
            }
            check(updated.step >= 1 && updated.startNumber <= updated.endNumber &&
                  updated.endNumber <= std::numeric_limits<int>::max() - updated.step,
                  "号段 " + id + " 范围无效、步长非法或递增后溢出");
            const bool changed =
                updated.label != before.label || updated.prefix != before.prefix ||
                updated.startNumber != before.startNumber || updated.endNumber != before.endNumber ||
                updated.step != before.step || updated.zeroPadWidth != before.zeroPadWidth ||
                updated.defaultTrainTypeId != before.defaultTrainTypeId ||
                updated.parentRangeId != before.parentRangeId;
            if (!changed) continue;
            ModifyTrainNumberRangeCommand cmd(updated);
            auto res = cmd.execute(preview);
            check(res.success,"修改号段失败 " + id + "：" + res.errorMessage);
            plan.add<ModifyTrainNumberRangeCommand>(updated);
            plan.row(before.label + " (" + id + ")",formatNumberRangeSummary(before),formatNumberRangeSummary(updated));
            updatedIds.emplace_back(id);
        }
        check(!updatedIds.empty(),"没有需要生效的号段修改（属性未发生变更）");
        plan.proposal.title = "批量修改车次号段（" + std::to_string(updatedIds.size()) + " 个）";
        plan.proposal.createdEntities["numberRangeIds"] = updatedIds;
        plan.response = {{"entity",entity},{"updatedCount",int(updatedIds.size())},
                         {"numberRangeIds",std::move(updatedIds)}};
    }
}

void generatePlan(Plan& plan, const O& a, const Doc& doc) {
    check(a.count("baseTrainId") + a.count("baseTrainNumber") == 1,"请指定基底车次 ID 或车次号之一");
    auto base = text(a,"baseTrainId");
    if (a.count("baseTrainNumber")) {
        for (const auto& [id,t] : doc.trains) {
            if (t.trainNumber != text(a,"baseTrainNumber")) continue;
            check(base.empty(),"车次号重复，请用基底车次 ID");
            base = id;
        }
    }
    check(doc.trains.count(base),"基底车次不存在");
    plan.scope.trains.insert(base);
    const auto& train = doc.trains.at(base);
    const auto start = timeArg(a.at("startTime")), end = timeArg(a.at("endTime"));
    const auto interval = integer(a,"intervalSeconds");
    check(end >= start,"结束时间早于开始时间");
    const auto count = (end-start).seconds / interval + 1;
    check(count <= 200,"单次最多生成 200 趟");
    const auto key = text(a,"numberingMode","sequential");
    const auto mode = key == "number_range" ? BatchNumberingMode::FromNumberRange :
        key == "custom_prefix" ? BatchNumberingMode::CustomPrefix : BatchNumberingMode::SequentialFromBase;
    const auto range = text(a,"numberRangeId"), prefix = text(a,"customPrefix");
    check((key == "number_range") == bool(a.count("numberRangeId")),"仅按号段编号时须指定号段");
    check(key == "custom_prefix" || (!a.count("customPrefix") && !a.count("customStartSeq")),
          "自定义前缀和起始编号仅适用于 custom_prefix");
    const auto first = integer(a,"customStartSeq",1), step = integer(a,"seqStep",1);
    const auto max = std::numeric_limits<int>::max();
    if (key == "number_range") {
        check(doc.trainNumberRanges.count(range),"号段不存在");
        const auto& r = doc.trainNumberRanges.at(range);
        check(r.step > 0 && r.endNumber <= max-r.step,"号段递增可能溢出");
    } else if (key == "custom_prefix") {
        check(first + count*step <= max,"自定义编号溢出");
    } else {
        const auto& number = train.trainNumber;
        const auto digits = number.substr(number.find_last_not_of("0123456789")+1);
        if (!digits.empty()) {
            const int64_t last = std::stoll(digits);
            check(last <= max && (count+1+int64_t(doc.trains.size()))*step <= max-last,"顺延车次号溢出");
        }
    }
    const bool mark = field(a,"markBaseAsTemplateOnly").asBool();
    const bool sync = field(a,"syncChildrenWithBase").asBool();
    const bool link = field(a,"linkToBase").asBool();
    check(link || (!mark && !sync),"设为模板或同步子车次时须开启 linkToBase");
    Ids generated;
    for (int i=0; i<count; ++i) generated.push_back(newId(doc.trains,"batch_train"));
    plan.proposal.createdEntities["createdTrainIds"] = A(generated.begin(),generated.end());
    plan.proposal.title = "按 " + train.trainNumber + " 批量生成 " + std::to_string(count) + " 趟车次";
    plan.row("生成方式","无",sync ? "跟随基底同步" : link ? "关联基底" : "独立复制");
    if (mark && !train.isTemplateOnly) plan.row(train.trainNumber,"运行车次","仅模板");
    plan.steps.emplace_back([=](const Doc& live) {
        return take(buildBatchGenerateByTimeRangeCommand(live,base,start,end,interval,mode,generated,
                    range,prefix,first,step,mark,sync,link));
    });
}

std::string firstTime(const Train& t) {
    for (const auto& r : t.schedule.records) {
        if (r.departureTime) return r.departureTime->format(true);
        if (r.arrivalTime) return r.arrivalTime->format(true);
    }
    return "未定时";
}

std::optional<ServiceTime> editTime(const J& v) {
    if (v.isNull() || (v.isString() && v.asString().empty())) return {};
    return v.isInt() ? timeArg(v) : take(TimeParser::parseServiceTime(v.asString()));
}

std::string describeStop(const ScheduleRecord& r) {
    std::string label = r.stopType == StopType::Stop ? "停车" : r.stopType == StopType::Pass ? "通过" : "未设";
    if (r.arrivalTime) label += " 到 "+r.arrivalTime->format(true);
    if (r.departureTime) label += " 发 "+r.departureTime->format(true);
    if (r.trackId) label += " 股道 "+*r.trackId;
    if (!r.platform.empty()) label += " 站台 "+r.platform;
    return label;
}

void updateTemplatePlan(Plan& plan, const O& a, const Doc& doc) {
    const auto& t = templateTarget(doc,a);
    plan.proposal.title = "修改模板或基底车次 " + t.trainNumber;
    plan.proposal.createdEntities["trainId"] = t.id;
    auto changed = [&](const char* key, const char* label, const std::string& old) {
        auto value = text(a,key,old);
        if (old != value) plan.row(label,old,value);
        return value;
    };
    auto number = changed("trainNumber","车次号",t.trainNumber);
    auto name = changed("trainName","车次名",t.trainName);
    auto type = changed("trainTypeId","种别",t.trainTypeId);
    auto formation = changed("formation","编组",t.formation);
    auto direction = changed("directionLabel","方向",t.directionLabel);
    check(type == t.trainTypeId || doc.trainTypes.count(type),"种别不存在");
    if (!plan.proposal.diffRows.empty())
        plan.add<ModifyTrainCommand>(t.id,number,name,type,formation,direction);

    const int delta = integer(a,"shiftSeconds");
    const A noUpdates;
    const auto it = a.find("updates");
    const auto& updates = it == a.end() ? noUpdates : it->second.asArray();
    const size_t n = t.schedule.records.size();
    if (delta || !updates.empty()) {
        check(n > 0,"模板时刻表为空");
        auto schedule = delta ? take(TimetableService::shiftSchedule(t.schedule,delta,0,n-1)) : t.schedule;
        std::unordered_set<size_t> edited;
        for (const auto& item : updates) {
            const auto& e = item.asObject();
            check(e.count("index") || e.count("stationId") || e.count("occurrenceId"),"请指定停站位置");
            size_t index = n;
            for (size_t i = 0; i < n; ++i) {
                const auto& r = schedule.records[i];
                if ((e.count("index") && size_t(integer(e,"index")) != i) ||
                    (e.count("stationId") && text(e,"stationId") != r.stationId) ||
                    (e.count("occurrenceId") && text(e,"occurrenceId") != r.occurrenceId)) continue;
                check(index == n,"停站定位不唯一，请指定 index 或 occurrenceId");
                index = i;
            }
            check(index < n,"未找到指定停站");
            check(edited.insert(index).second,"同一停站重复指定");
            auto& r = schedule.records[index];
            if (e.count("stopType")) r.stopType = text(e,"stopType") == "stop" ? StopType::Stop :
                text(e,"stopType") == "pass" ? StopType::Pass : StopType::None;
            if (e.count("arrival")) r.arrivalTime = editTime(e.at("arrival"));
            if (e.count("departure")) r.departureTime = editTime(e.at("departure"));
            if (e.count("trackId")) {
                r.trackId = text(e,"trackId");
                if (r.trackId->empty()) r.trackId.reset();
            }
            if (e.count("platform")) r.platform = text(e,"platform");
            TimetableService::normalizeRecord(r,index == 0,index+1 == n);
        }
        bool modified = false;
        for (size_t i = 0; i < n; ++i) {
            const auto& before = t.schedule.records[i];
            const auto& after = schedule.records[i];
            if (before.arrivalTime == after.arrivalTime && before.departureTime == after.departureTime &&
                before.stopType == after.stopType && before.platform == after.platform && before.trackId == after.trackId) continue;
            modified = true;
            if (edited.count(i)) plan.row(stationLabel(doc,before.stationId)+"（第 "+std::to_string(i+1)+" 站）",
                                          describeStop(before),describeStop(after));
        }
        if (modified) {
            if (delta) plan.row("模板整体平移（秒）","0",std::to_string(delta));
            if (updates.empty()) plan.add<ShiftScheduleCommand>(t.id,delta,size_t(0),n-1);
            else plan.add<ModifyScheduleCommand>(t.id,schedule,"修改模板时刻");
        }
    }
    check(!plan.steps.empty(),"请提供至少一项有效改动");
    A numbers;
    std::string sample;
    int count = 0;
    for (auto* child : childrenOf(doc,t)) {
        if (!child->syncWithBase) continue;
        if (++count <= 5) {
            numbers.emplace_back(child->trainNumber);
            if (!sample.empty()) sample += "、";
            sample += child->trainNumber;
        }
    }
    plan.row("受影响同步子车次: "+std::to_string(count)+" 趟",t.trainNumber,sample);
    plan.response = {{"affectedSyncedChildCount",count},{"affectedSyncedChildNumbers",numbers}};
}

void markRisk(Plan& plan, const Policy& policy, const std::string& action, const std::string& reason) {
    check(policy.allowDangerousOperations,action+"属于高危操作，请先在「AI 助手 → 权限设置」中开启「允许高危操作」后再重试");
    plan.proposal.isHighRisk = true;
    plan.proposal.highRiskReason = reason;
}

void checkBase(const Doc& doc, const Train& t, const TrainID& baseId) {
    std::unordered_set<TrainID> visited{t.id};
    auto id = baseId;
    for (;;) {
        check(visited.insert(id).second,"模板绑定不能循环引用");
        check(doc.trains.count(id),"基底车次不存在 "+id);
        const auto& base = doc.trains.at(id);
        if (id == baseId) {
            check(t.route.occurrences.size() == base.schedule.records.size(),"基底与子车次停站数不一致");
            for (size_t i = 0; i < t.route.occurrences.size(); ++i)
                check(t.route.occurrences[i].stationId == base.schedule.records[i].stationId,"基底与子车次站序不一致");
        }
        if (!base.baseTrainId) break;
        id = *base.baseTrainId;
    }
}

void adjustOffset(Plan& plan, const Doc& doc, const Train& t, int64_t delta) {
    check(delta != 0,"偏移量未改变");
    if (t.syncWithBase) checkBase(doc,t,*t.baseTrainId);
    const auto offset = t.baseTimeOffsetSeconds + delta;
    plan.add<SetTrainTemplateOptionsCommand>(t.id,false,t.baseTrainId,t.syncWithBase,offset);
    // Synchronized trains are rebuilt by SetTrainTemplateOptionsCommand itself.
    if (!t.syncWithBase && !t.schedule.records.empty())
        plan.add<ShiftScheduleCommand>(t.id,delta,size_t(0),t.schedule.records.size()-1);
    plan.row(t.trainNumber+" 相对偏移（秒）",std::to_string(t.baseTimeOffsetSeconds),std::to_string(offset));
}

void linkPlan(Plan& plan, const O& a, const Doc& doc, const Policy& policy) {
    const auto action = text(a,"action");
    const bool detach = action == "detach", adjust = action == "adjust_offset", attach = action == "attach";
    const auto targets = ids(a,"trainIds");
    if (detach) markRisk(plan,policy,"解绑模板车次","将解除 "+std::to_string(targets.size())+
        " 趟子车次与模板车次的自动同步绑定，后续模板修改将不再同步到这些车次");
    check(detach || !a.count("clearBaseTrainId"),"仅解绑时可指定 clearBaseTrainId");
    check(attach == bool(a.count("baseTrainId")),"仅绑定时必须指定 baseTrainId");
    check(adjust || !a.count("offsetDeltaSeconds"),"仅调整偏移时可指定 offsetDeltaSeconds");
    check(attach || adjust || !a.count("baseTimeOffsetSeconds"),"仅绑定或调整偏移时可指定 baseTimeOffsetSeconds");
    check(!adjust || a.count("offsetDeltaSeconds")+a.count("baseTimeOffsetSeconds") == 1,
          "offsetDeltaSeconds 与 baseTimeOffsetSeconds 必须二选一");
    plan.proposal.title = detach ? "解绑模板车次" : adjust ? "调整模板偏移" : attach ? "绑定模板车次" : "恢复模板同步";
    plan.proposal.createdEntities["trainIds"] = a.at("trainIds");
    for (const auto& id : targets) {
        check(doc.trains.count(id),"车次不存在 "+id);
        const auto& t = doc.trains.at(id);
        check(!t.isTemplateOnly,"目标不能是模板专用车次");
        check(attach || t.baseTrainId,"车次尚未绑定基底 "+id);
        if (detach) {
            const bool clear = field(a,"clearBaseTrainId").asBool();
            plan.add<SetTrainTemplateOptionsCommand>(id,false,clear ? std::nullopt : t.baseTrainId,false,
                clear ? 0 : t.baseTimeOffsetSeconds);
            plan.row(t.trainNumber,*t.baseTrainId,clear ? "解除同步并清除基底" : "停止同步，保留基底");
        } else if (adjust) {
            adjustOffset(plan,doc,t,a.count("offsetDeltaSeconds") ? integer(a,"offsetDeltaSeconds") :
                         integer(a,"baseTimeOffsetSeconds")-t.baseTimeOffsetSeconds);
        } else {
            const auto base = attach ? text(a,"baseTrainId") : *t.baseTrainId;
            checkBase(doc,t,base);
            const auto offset = a.count("baseTimeOffsetSeconds") ? integer(a,"baseTimeOffsetSeconds") : t.baseTimeOffsetSeconds;
            plan.add<SetTrainTemplateOptionsCommand>(id,false,std::optional<TrainID>{base},true,offset);
            plan.row(t.trainNumber,t.baseTrainId.value_or("无"),"同步至 "+base+"，偏移 "+std::to_string(offset)+" 秒");
        }
    }
}

void modifyPlan(Plan& plan, const O& a, const Doc& doc, const Policy& policy) {
    const bool shift = text(a,"action") == "shift";
    check(shift == bool(a.count("shiftSeconds")),"仅平移时必须提供 shiftSeconds");
    const int delta = integer(a,"shiftSeconds");
    check(!shift || delta,"平移量不能为零");
    if (!shift) markRisk(plan,policy,"批量删除车次","将删除 "+std::to_string(a.at("trainIds").asArray().size())+" 趟车次");
    int detached = 0;
    bool deletesBase = false;
    plan.proposal.title = shift ? "批量平移车次" : "批量删除车次";
    const auto targets = ids(a,"trainIds");
    plan.proposal.createdEntities["trainIds"] = a.at("trainIds");
    for (const auto& id : targets) {
        check(doc.trains.count(id),"车次不存在 " + id);
        const auto& train = doc.trains.at(id);
        if (shift) {
            check(!train.schedule.records.empty(),"无法平移空时刻表");
            check(!train.syncWithBase || !train.baseTrainId ||
                  std::find(targets.begin(),targets.end(),*train.baseTrainId) == targets.end(),
                  "同步子车次会随基底平移，请勿重复指定");
            if (train.syncWithBase && train.baseTrainId) adjustOffset(plan,doc,train,delta);
            else plan.add<ShiftScheduleCommand>(id,delta,size_t(0),train.schedule.records.size()-1);
            const int synced = syncedCount(childrenOf(doc,train));
            if (synced) plan.row("连带同步子车次: "+std::to_string(synced)+" 趟",train.trainNumber,"随基底平移");
        } else {
            const auto children = childrenOf(doc,train);
            deletesBase |= train.isTemplateOnly || !children.empty();
            for (auto* child : children)
                if (child->syncWithBase && std::find(targets.begin(),targets.end(),child->id) == targets.end()) ++detached;
            plan.add<DeleteTrainCommand>(id);
        }
        plan.row(train.trainNumber + " (" + id + ")",firstTime(train),
                 shift ? "平移 " + std::to_string(delta) + " 秒" : "删除");
    }
    if (deletesBase) plan.proposal.highRiskReason += "，包含模板或基底，将连带解除 "+std::to_string(detached)+" 趟派生子车次的同步绑定";
}

void renumberPlan(Plan& plan, const O& a, const Doc& doc) {
    BatchRenumberFilter filter;
    if (a.count("lineId")) filter.lineId = text(a,"lineId");
    if (a.count("trainTypeId")) {
        filter.trainTypeId = text(a,"trainTypeId");
        check(doc.trainTypes.count(*filter.trainTypeId),"种别不存在");
    }
    filter.directionLabel = text(a,"directionLabel");
    for (const auto& id : ids(a,"excludedTrainIds")) {
        check(doc.trains.count(id),"排除车次不存在 " + id);
        filter.excludedTrainIds.insert(id);
    }
    BatchRenumberOptions opts;
    opts.numberRangeId = text(a,"numberRangeId");
    if (a.count("stepOverride")) opts.stepOverride = integer(a,"stepOverride");
    const auto parity = text(a,"parity");
    opts.parity = parity == "odd" ? TrainNumberParity::Odd : parity == "even" ? TrainNumberParity::Even : TrainNumberParity::Any;
    const auto changes = buildBatchRenumberPlan(doc,filter,opts);
    check(!changes.hasBlockingIssues(),changes.issues.empty() ? "号段容量不足" : changes.issues.front());
    check(changes.changedCount,"没有需要改号的车次");
    plan.proposal.title = "批量重新编号";
    A changed;
    for (const auto& item : changes.items) {
        if (!item.changed) continue;
        changed.emplace_back(item.trainId);
        plan.row(item.trainId,item.oldTrainNumber,item.newTrainNumber);
    }
    plan.proposal.createdEntities["trainIds"] = std::move(changed);
    plan.steps.emplace_back([changes](const Doc& live) { return take(buildBatchRenumberCommand(live,changes)); });
}

void fixPlan(Plan& plan, const O& a, const Doc& doc, const ConflictCheckOptions& opts, const Policy& policy) {
    AiProposalProbe probe("fix_lookup");
    std::unordered_set<SectionID> sections;
    std::unordered_set<StationID> stations;
    const auto key = text(a,"conflictKey");
    const auto sep = key.find('|');
    const auto end = sep == std::string::npos ? sep : key.find('|',sep+1);
    if (a.count("sectionId")) sections.insert(text(a,"sectionId"));
    else if (a.count("stationId")) stations.insert(text(a,"stationId"));
    else if (end != std::string::npos && std::count(key.begin(),key.end(),'|') == 5) {
        const auto entity = key.substr(sep+1,end-sep-1);
        if (key.substr(0,sep) == "PLATFORM") stations.insert(entity);
        else sections.insert(entity);
    } else if (a.count("trainId")) {
        auto it = doc.trains.find(text(a,"trainId"));
        check(it != doc.trains.end(),"未找到匹配冲突，请重新分析");
        const auto& route = it->second.route;
        sections.insert(route.sectionIds.begin(),route.sectionIds.end());
        for (const auto& occ : route.occurrences) stations.insert(occ.stationId);
    }
    const bool local = !sections.empty() || !stations.empty();
    const auto conflicts = local ? ConflictChecker::checkSections(doc,sections,stations,opts)
                                 : ConflictChecker::checkAll(doc,opts);
    const auto target = std::find_if(conflicts.begin(),conflicts.end(),[&](const auto& c) { return matches(c,a); });
    check(target != conflicts.end(),"未找到匹配冲突，请重新分析");
    const auto locked = ids(a,"lockedTrainIds");
    for (const auto& id : locked) check(doc.trains.count(id),"锁定车次不存在 " + id);
    plan.scope.trains.insert(target->trainA);
    plan.scope.trains.insert(target->trainB);
    AssistFixBudgetOptions budget;
    budget.precomputedBaselineConflictCount = int(conflicts.size());
    probe.next("fix_candidates");
    const auto fixes = AssistScheduler::generateConflictFixes(doc,*target,{locked.begin(),locked.end()},opts,
        field(a,"nimbyWriteBackCompatible").asBool(),budget);
    probe.next("fix_plan");
    check(!fixes.empty(),"暂无可用消解方案，请检查锁定车次或调整运行条件");
    const auto index = size_t(integer(a,"candidateIndex"));
    check(index < fixes.size(),"候选方案序号越界");
    A candidates;
    for (const auto& fix : fixes)
        candidates.emplace_back(O{{"candidateIndex",int(candidates.size())},{"title",fix.title},{"rationale",fix.rationale},
            {"conflictsBefore",fix.conflictsBefore},{"conflictsAfter",fix.conflictsAfter},{"netReduction",fix.netReduction}});
    plan.response = {{"baselineScope",local ? "local" : "network"},{"conflictKey",target->conflictKey},{"candidateCount",int(fixes.size())},{"candidateIndex",int(index)},
        {"selectedCandidate",candidates[index]},{"candidates",candidates}};
    const auto& selected = fixes[index];
    plan.proposal.title = "消解冲突 · " + selected.title;
    plan.row("冲突",target->description,selected.rationale);
    A affected;
    for (const auto& edit : selected.edits) {
        affected.emplace_back(edit.trainId);
        const auto& tr = doc.trains.at(edit.trainId);
        if (tr.baseTrainId && tr.syncWithBase && !edit.baseOffsetDeltaSeconds) {
            check(policy.allowDangerousOperations,"该冲突消解方案需要取消同步子车次的模板绑定（高危操作），请开启「允许高危操作」或改用 nimbyWriteBackCompatible=true / 改选其他候选方案。权限入口为「AI 助手 → 权限设置」");
            plan.proposal.isHighRisk = true;
            plan.proposal.highRiskReason += "将自动取消 "+tr.trainNumber+" 与模板的同步，以保留局部消解改动。";
            plan.add<SetTrainTemplateOptionsCommand>(tr.id,tr.isTemplateOnly,tr.baseTrainId,false,tr.baseTimeOffsetSeconds);
            plan.row(tr.trainNumber,"随模板同步","已自动取消与模板同步以保留本次消解改动");
        }
        if (edit.baseOffsetDeltaSeconds)
            plan.add<SetTrainTemplateOptionsCommand>(tr.id,tr.isTemplateOnly,tr.baseTrainId,tr.syncWithBase,
                                                     tr.baseTimeOffsetSeconds + edit.baseOffsetDeltaSeconds);
        plan.add<ModifyScheduleCommand>(tr.id,edit.updatedSchedule,edit.summary);
        plan.row(tr.trainNumber,firstTime(tr),edit.summary);
    }
    plan.proposal.createdEntities["trainIds"] = std::move(affected);
}


// Collect IDs while the plan is still available, including IDs allocated by builders.
void finishScope(Plan& plan, const O& args, const Doc& doc, const LayoutID& layout) {
    auto& scope = plan.scope;
    auto& p = plan.proposal;
    auto& impact = p.conflictScope.emplace();
    const auto& created = p.createdEntities;
    const auto& net = doc.railwayNetwork;
    auto add = [](auto& set, const O& source, std::initializer_list<const char*> keys) {
        for (const auto* key : keys) {
            const auto it = source.find(key);
            if (it == source.end()) continue;
            const auto& value = it->second;
            if (value.isString() && !value.asString().empty()) set.insert(value.asString());
            if (value.isArray()) for (const auto& id : value.asArray()) set.insert(id.asString());
        }
    };
    scope.createStation = created.count("createdStationId");
    scope.renumber = p.sourceTool == "propose_batch_renumber_trains";
    scope.deleting = text(args,"action") == "delete";
    add(scope.types,args,{"trainTypeId","parentTypeId","defaultTrainTypeId"});
    add(scope.types,created,{"createdTrainTypeId","trainTypeIds"});
    add(scope.ranges,args,{"numberRangeId","parentRangeId"});
    add(scope.ranges,created,{"createdNumberRangeId","numberRangeIds"});
    add(scope.lines,args,{"lineId","parentLineId"});
    add(scope.lines,created,{"createdLineId"});
    add(scope.stations,args,{"fromStationId","toStationId"});
    add(scope.stations,created,{"createdStationId","stationIds"});
    add(scope.sections,created,{"createdSectionIds"});
    add(scope.nets,created,{"sectionNetId","createdNetId"});
    if (p.sourceTool == "propose_apply_yard_template") {
        add(impact.yards,created,{"stationIds"});
        for (const auto& id : impact.yards)
            for (const auto* s : net.getConnectedSections(id)) scope.sections.insert(s->id);
    } else if (p.sourceTool == "propose_batch_update_stations") {
        add(impact.yards,created,{"stationIds"});
    }
    for (const auto& id : scope.sections) {
        if (const auto* s = net.getSection(id)) {
            scope.nets.insert(s->sectionNetId);
            scope.stations.insert(s->startStationId);
            scope.stations.insert(s->endStationId);
        }
    }
    const bool usesLayout = p.sourceTool == "propose_create_station" || p.sourceTool == "propose_create_section" ||
                            p.sourceTool == "propose_create_line" || p.sourceTool == "propose_apply_yard_template";
    if (usesLayout && (!scope.stations.empty() || !scope.lines.empty())) {
        scope.layout = layout;
        scope.checkLayout = true;
    }
    if (!scope.renumber) {
        add(scope.trains,created,{"trainId","trainIds","createdTrainIds"});
        add(scope.trains,args,{"baseTrainId"});
        add(scope.cascadeBases,created,{"trainId","trainIds"});
        // A generated batch can turn an existing running train into a template.
        for (const auto& id : std::vector<TrainID>(scope.trains.begin(),scope.trains.end())) {
            auto it = doc.trains.find(id);
            if (it != doc.trains.end() && it->second.baseTrainId) scope.trains.insert(*it->second.baseTrainId);
        }
        if (!scope.trains.empty()) {
            const auto roots = scope.trains;
            for (const auto& [id,t] : doc.trains)
                if (t.baseTrainId && roots.count(*t.baseTrainId) && (t.syncWithBase || scope.deleting))
                    scope.trains.insert(id);
            impact.trains.insert(scope.trains.begin(),scope.trains.end());
            for (const auto& id : scope.trains) {
                auto it = doc.trains.find(id);
                if (it == doc.trains.end()) continue;
                const auto& t = it->second;
                scope.types.insert(t.trainTypeId);
                if (auto r = doc.findMostSpecificNumberRange(t.trainNumber)) scope.ranges.insert(*r);
            }
        }
    }
    for (auto id : std::vector<NumberRangeID>(scope.ranges.begin(),scope.ranges.end())) {
        for (size_t depth = 0; depth < doc.trainNumberRanges.size(); ++depth) {
            auto it = doc.trainNumberRanges.find(id);
            if (it == doc.trainNumberRanges.end()) break;
            const auto& r = it->second;
            if (r.defaultTrainTypeId) scope.types.insert(*r.defaultTrainTypeId);
            if (!r.parentRangeId || !scope.ranges.insert(*r.parentRangeId).second) break;
            id = *r.parentRangeId;
        }
    }
    for (const auto& id : std::vector<TrainTypeID>(scope.types.begin(),scope.types.end())) {
        auto it = doc.trainTypes.find(id);
        if (it != doc.trainTypes.end() && it->second.parentTypeId) scope.types.insert(*it->second.parentTypeId);
    }
}

// In-process FNV-1a. Frame variable length fields and optionals, never hash object padding.
struct Fingerprint {
    uint64_t value = 14695981039346656037ULL;
    void bytes(const void* data, size_t size) {
        auto p = static_cast<const unsigned char*>(data);
        while (size--) value = (value ^ *p++) * 1099511628211ULL;
    }
    template<class T> void add(const T& v) {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
        bytes(&v,sizeof(v));
    }
    void add(const std::string& v) { add(v.size()); bytes(v.data(),v.size()); }
    void add(ServiceTime t) { add(t.seconds); }
    void add(Duration t) { add(t.seconds); }
    template<class T> void add(const std::optional<T>& v) {
        add(v.has_value());
        if (v) add(*v);
    }
    template<class T> void add(const std::vector<T>& v) {
        add(v.size());
        for (const auto& item : v) add(item);
    }
    template<class... T> void operator()(const T&... fields) { (add(fields), ...); }

    void train(const Train& t) {
        auto& h = *this;
        h(t.id,t.trainNumber,t.trainName,t.trainTypeId,t.formation,t.directionLabel,t.isTemplateOnly,
          t.baseTrainId,t.syncWithBase,t.baseTimeOffsetSeconds,t.route.sectionIds,t.route.directions,
          t.route.anchorOccurrenceIds,t.route.occurrences.size());
        for (const auto& o : t.route.occurrences) h(o.occurrenceId,o.stationId);
        h(t.schedule.id,t.schedule.records.size());
        for (const auto& r : t.schedule.records)
            h(r.occurrenceId,r.stationId,r.arrivalTime,r.departureTime,r.stopType,r.platform,r.trackId);
        h(t.nimbySource.has_value());
        if (!t.nimbySource) return;
        const auto& m = *t.nimbySource;
        h(m.scheduleId,m.lineId,m.legIndex,m.operatingGroupId,m.operatingEntryIndex,m.operatingStackedIndex,
          m.operatingOrderId,m.dispatchIndex,m.importedTemplateCycleSec,m.importedFirstDeparture,
          m.importedStopBaselines.size());
        for (const auto& b : m.importedStopBaselines)
            h(b.occurrenceId,b.stationId,b.rawStopIndex,b.dwellSec,b.runFromPrevSec);
    }

    void station(const Station& s) {
        auto& h = *this;
        const auto& y = s.yard;
        h(s.id,s.name,s.shortName,s.level,s.notes,s.kind,s.depotDataJson,s.forbiddenTransitions.size(),
          y.layers.size(),y.tracks.size(),y.attachments.size(),y.links.size(),s.platformAppearances.size());
        for (const auto& t : s.forbiddenTransitions) h(t.fromSectionId,t.toSectionId);
        for (const auto& l : y.layers) h(l.id,l.name,l.order,l.notes);
        for (const auto& t : y.tracks) {
            const auto& c = t.capabilities;
            h(t.id,t.layerId,t.code,t.name,t.order,t.direction,t.endKind,
              c.canStopPassenger,c.canPassThrough,c.canTurnback,c.canStoreTrain);
        }
        for (const auto& a : y.attachments) h(a.sectionId,a.layerId,a.side,a.order);
        for (const auto& l : y.links) h(l.sectionId,l.trackId,l.side);
        for (const auto& a : s.platformAppearances) h(a.id,a.name,a.layerId,a.kind,a.trackIds,a.order);
    }
};

uint64_t dependencyFingerprint(const Doc& doc, const DependencyScope& scope) {
    Fingerprint h;
    const auto& net = doc.railwayNetwork;
    auto visit = [&](const auto& keys, const auto& map, auto hash) {
        for (const auto& id : keys) {
            auto it = map.find(id);
            h(it != map.end());
            if (it != map.end()) hash(it->second);
        }
    };
    visit(scope.trains,doc.trains,[&](const Train& t) { h.train(t); });
    visit(scope.types,doc.trainTypes,[&](const TrainType& t) {
        h(t.id,t.name,t.diaName,t.parentTypeId,t.level,t.defaultStopLevel,t.runTimeFactor,t.color,t.lineStyle);
    });
    visit(scope.ranges,doc.trainNumberRanges,[&](const TrainNumberRange& r) {
        h(r.id,r.label,r.prefix,r.startNumber,r.endNumber,r.step,r.zeroPadWidth,r.defaultTrainTypeId,r.parentRangeId);
    });
    if (scope.renumber) {
        // Copies and rehashes may reorder an unordered_map. Combine independent row hashes.
        uint64_t rows = 0;
        for (const auto& [id,t] : doc.trains) {
            Fingerprint row;
            row(id,t.trainNumber,t.trainTypeId);
            rows ^= row.value;
        }
        h(doc.trains.size(),rows);
    }
    visit(scope.stations,net.stations(),[&](const Station& s) { h.station(s); });
    visit(scope.sections,net.sections(),[&](const Section& s) {
        h(s.id,s.name,s.startStationId,s.endStationId,s.baseRunTime,s.direction,s.sectionNetId,s.minHeadway);
    });
    visit(scope.nets,net.sectionNets(),[&](const SectionNet& n) { h(n.id,n.name,n.isDoubleLine,n.isDefault); });
    visit(scope.lines,net.lines(),[&](const Line& l) {
        h(l.id,l.name,l.stationIds,l.sectionIds,l.parentLineId,l.reverseSectionIds);
    });
    if (scope.checkLayout) {
        auto it = doc.networkLayouts.find(scope.layout);
        h(it != doc.networkLayouts.end());
        if (it != doc.networkLayouts.end()) {
            const auto& map = it->second;
            if (scope.createStation) h(map.stationLayouts.size());
            visit(scope.stations,map.stationLayouts,[&](const StationLayout& l) {
                h(l.stationId,l.pos.x,l.pos.y,l.labelOffset.x,l.labelOffset.y,l.visible,l.locked);
            });
            visit(scope.sections,map.sectionLayouts,[&](const SectionLayout& l) {
                h(l.sectionId,l.parallelOffset,l.color,l.visible,l.waypoints.size());
                for (const auto& pt : l.waypoints) h(pt.x,pt.y);
            });
            visit(scope.lines,map.lineLayouts,[&](const LineLayout& l) {
                h(l.lineId,l.color,l.width,l.visible,l.useParentColor);
            });
        }
    }
    return h.value;
}

// Only these two operations need to inspect the result before staging.
// The bridge runs project validation and conflict comparison on its own replay.
void inspectBatch(Plan& plan, const Doc& doc, const Factory& build) {
    AiProposalProbe probe("preview_build");
    auto cmd = build(doc);
    check(cmd && !cmd->isEmpty(),"提案没有可执行的修改");
    probe.next("preview_copy");
    Doc sandbox = doc;
    probe.next("preview_execute");
    auto result = cmd->execute(sandbox);
    check(result.success,result.errorMessage);
    auto& p = plan.proposal;
    if (p.sourceTool == "propose_batch_generate_trains") {
        std::unordered_set<std::string> numbers;
        for (const auto& [id,t] : doc.trains) numbers.insert(t.trainNumber);
        A createdNumbers;
        for (const auto& id : p.createdEntities.at("createdTrainIds").asArray()) {
            const auto& t = sandbox.trains.at(id.asString());
            check(numbers.insert(t.trainNumber).second,"生成的车次号重复 " + t.trainNumber);
            createdNumbers.emplace_back(t.trainNumber);
            plan.row(t.trainNumber,"无",firstTime(t));
        }
        p.createdEntities["createdTrainNumbers"] = std::move(createdNumbers);
    }
    if (p.sourceTool == "propose_batch_modify_or_delete_trains") {
        for (const auto& value : p.createdEntities.at("trainIds").asArray()) {
            const auto& before = doc.trains.at(value.asString());
            if (!before.syncWithBase || !before.baseTrainId || !sandbox.trains.count(before.id)) continue;
            const auto& after = sandbox.trains.at(before.id);
            const auto delta = after.baseTimeOffsetSeconds-before.baseTimeOffsetSeconds;
            const auto expected = take(TimetableService::shiftSchedule(before.schedule,delta,0,before.schedule.records.size()-1));
            check(after.schedule.records.size() == expected.records.size(),"同步子车次停站数发生变化");
            for (size_t i = 0; i < expected.records.size(); ++i) {
                const auto& r = expected.records[i];
                const auto& actual = after.schedule.records[i];
                check(r.arrivalTime == actual.arrivalTime && r.departureTime == actual.departureTime,
                      "子车次 "+before.trainNumber+" 与基底时刻不一致，无法精确平移，请先重新同步");
            }
        }
    }
}

J propose(const std::string& name, const O& a, const Doc& doc, const LayoutID& layout,
          const Policy& policy, const SupportAiToolDeps& deps, const std::function<std::string(AiChangeProposal)>& stage) {
    check(policy.allowWriteProposals,"当前为只读模式，无法提交修改提案");
    Plan plan;
    auto& p = plan.proposal;
    p.kind = AiProposalKind::CustomMacro;
    p.sourceTool = name;
    auto opts = ConflictChecker::optionsForLevel(policy.conflictLevel,policy.safetyHeadwaySeconds);
    if (name == "propose_create_station" || name == "propose_apply_yard_template")
        stationPlan(plan,a,doc,layout,deps);
    else if (name == "propose_batch_update_stations") batchUpdateStationsPlan(plan,a,doc,policy);
    else if (name == "propose_create_section") sectionPlan(plan,a,doc,layout,deps);
    else if (name == "propose_create_line") linePlan(plan,a,doc,layout);
    else if (name == "propose_create_train_type_or_range") typeOrRangePlan(plan,a,doc);
    else if (name == "propose_batch_update_train_types_or_ranges") batchUpdateTypesOrRangesPlan(plan,a,doc);
    else if (name == "propose_batch_generate_trains") generatePlan(plan,a,doc);
    else if (name == "propose_update_template_train") updateTemplatePlan(plan,a,doc);
    else if (name == "propose_manage_train_template_link") linkPlan(plan,a,doc,policy);
    else if (name == "propose_batch_modify_or_delete_trains") modifyPlan(plan,a,doc,policy);
    else if (name == "propose_batch_renumber_trains") renumberPlan(plan,a,doc);
    else if (name == "propose_conflict_assist_fix") {
        opts = options(a,policy,ConflictAnalysisLevel::Heavy);
        fixPlan(plan,a,doc,opts,policy);
    } else throw std::invalid_argument("未知提案工具");
    p.summary = text(a,"summary",p.title);
    Factory build = [title=p.title,steps=std::move(plan.steps)](const Doc& live) {
        auto macro = std::make_unique<MacroCommand>("合并 AI 提案: " + title);
        for (const auto& make : steps) macro->addCommand(make(live));
        return macro;
    };
    finishScope(plan,a,doc,layout);
    if (name == "propose_batch_generate_trains" || name == "propose_batch_modify_or_delete_trains")
        inspectBatch(plan,doc,build);
    p.conflictOptions = opts;
    const auto scope = std::make_shared<const DependencyScope>(std::move(plan.scope));
    const auto baseline = dependencyFingerprint(doc,*scope);
    const bool usesLayout = name == "propose_create_station" || name == "propose_create_section" ||
                            name == "propose_create_line" || name == "propose_apply_yard_template";
    if (plan.createdType) {
        p.customCommandBuilder = AiCreateTypeBuilder{std::move(*plan.createdType), [baseline,scope](const Doc& live) {
            return dependencyFingerprint(live,*scope) == baseline;
        }};
    } else p.customCommandBuilder = [baseline,scope,layout,usesLayout,build=std::move(build)](
            const Doc& live, const LayoutID& active) -> Macro {
        if (usesLayout && ((!active.empty() && active != layout) ||
            (!live.networkLayouts.empty() && !live.networkLayouts.count(layout)))) return {};
        if (dependencyFingerprint(live,*scope) != baseline) return {};
        // A newly attached child was not in the original snapshot. Never overwrite it by cascade.
        if (!scope->cascadeBases.empty()) {
            for (const auto& [id,t] : live.trains)
                if (t.baseTrainId && (t.syncWithBase || scope->deleting) &&
                    scope->cascadeBases.count(*t.baseTrainId) && !scope->trains.count(id)) return {};
        }
        try { return build(live); }
        catch (const std::invalid_argument&) { return {}; }
    };
    auto& out = plan.response;
    out.insert(p.createdEntities.begin(),p.createdEntities.end());
    out["isHighRisk"] = p.isHighRisk;
    out["highRiskReason"] = p.highRiskReason;
    out["title"] = p.title;
    out["kind"] = int(p.kind);
    out["status"] = "pending_review";
    // The service appends the definitive validation and conflict fields to the reply.
    out["proposalId"] = stage(std::move(p));
    return std::move(out);
}
}  // namespace

app::AiExternalToolProvider createSupportAiToolProvider(SupportAiToolDeps deps) {
    app::AiExternalToolProvider provider;
    provider.listExtraTools = [](const Policy&) { return catalog(); };
    provider.createReader = [deps] {
        auto index = std::make_shared<SupportReadIndex>();
        AiReadTools reader;
        reader.decorateTrainJson = [index](const Doc& doc,const Train& t,O& row) {
            decorateTrain(doc,t,row,index->derived);
        };
        reader.call = [index,deps](const std::string& name, const O& args, const Doc& doc,
                                   const Policy& policy, const AiConflictLookup& lookup) -> std::optional<J> {
            for (const auto& entry : catalog()) {
                if (entry.find("name")->asString() != name) continue;
                validate(*entry.find("inputSchema"),args);
                return query(name,args,doc,policy,deps,*index,lookup);
            }
            return std::nullopt;
        };
        return reader;
    };
    provider.callExtraTool = [deps=std::move(deps)](const std::string& name, const O& args, const Doc& doc,
            const LayoutID& layout, const Policy& policy, std::function<std::string(AiChangeProposal)> stage)
            -> std::optional<J> {
        for (const auto& entry : catalog()) {
            if (entry.find("name")->asString() != name) continue;
            validate(*entry.find("inputSchema"),args);
            if (name.rfind("propose_",0) == 0) return propose(name,args,doc,layout,policy,deps,stage);
            return std::nullopt;
        }
        return std::nullopt;
    };
    return provider;
}
}  // namespace topodia::logic
