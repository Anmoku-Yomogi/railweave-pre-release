#include "support/logic/SupportAiTools.h"

#include "app/TrainCommands.h"
#include "core/Persistence.h"
#include "core/Validation.h"
#include "logic/RouteService.h"
#include "logic/TimeUtils.h"
#include "support/logic/AssistScheduler.h"
#include "support/logic/MeetingAnalyzer.h"
#include "support/logic/SupportStationYardTemplates.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace railweave::logic {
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
        {"numberingMode",{"sequential","number_range","custom_prefix"}},{"parity",{"any","odd","even"}}
    };
    static const std::unordered_set<std::string> flags{
        "onlySupport","applyPlatformAppearances","newNetIsDoubleLine","includeReverse",
        "markBaseAsTemplateOnly","syncChildrenWithBase","linkToBase","nimbyWriteBackCompatible"};
    static const std::unordered_set<std::string> positive{
        "baseRunSeconds","step","seqStep","stepOverride","limit"};
    static const std::unordered_set<std::string> nonnegative{
        "minStationLevel","safetyHeadwaySeconds","minHeadwaySeconds","startNumber","endNumber",
        "customStartSeq","candidateIndex"};
    if (key == "level" && tool != "propose_create_station")
        return {{"type","string"},{"enum",A{"light","medium","heavy"}}};
    if (choices.count(key)) return {{"type","string"},{"enum",choices.at(key)}};
    if (flags.count(key)) return {{"type","boolean"}};
    if (key == "startTime" || key == "endTime")
        return {{"type",A{"string","integer"}},{"description","HH:mm[:ss] 或非负秒数"}};
    if (key == "x" || key == "y" || key == "runTimeFactor") return {{"type","number"}};
    if (key.size() >= 3 && key.compare(key.size()-3,3,"Ids") == 0) {
        O spec{{"type","array"},{"items",O{{"type","string"}}}};
        if (key == "trainIds" || key == "stationIds" || key == "sectionIds")
            spec["minItems"] = key == "stationIds" && tool != "propose_apply_yard_template" ? 2 : 1;
        if (key == "trainIds") spec["maxItems"] = 200;
        return spec;
    }
    if (key == "level" || key == "minStationLevel") return {{"type","integer"},{"minimum",0},{"maximum",10}};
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
        tool("analyze_conflicts_advanced","按车次、车站或区间筛选冲突，默认 heavy，最多 200 条",
             "level safetyHeadwaySeconds trainId stationId sectionId limit"),
        tool("find_conflict_free_slots","按线路或起终点和途经站搜索候选发车时刻",
             "lineId lineDirection originStationId destinationStationId viaStationIds trainTypeId startTime endTime stepSeconds level",
             {"startTime","endTime"}),
        tool("analyze_single_track_meeting","分析单线会车和越行，指定线路或站序及区间序",
             "lineId stationIds sectionIds minStationLevel"),
        tool("list_support_yard_templates","查看可用的内置与自定义站场模板","targetKind onlySupport"),
        tool("propose_create_station","提议创建车站、信号场或列车所，可附站场模板",
             "name shortName kind level x y templateId",{"name"}),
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

void validate(const J& schema, const O& args) {
    for (const auto& key : schema.find("required")->asArray())
        check(args.count(key.asString()),"缺少参数 " + key.asString());
    for (const auto& [key,v] : args) {
        if (key == "timetableId" && v.isString()) continue;
        const auto* spec = schema.find("properties")->find(key);
        check(spec,"未知参数 " + key);
        const auto& type = *spec->find("type");
        const auto error = "参数类型或范围错误 " + key;
        if (type.isArray()) {
            check(v.isInt() || nonblank(v),error);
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
            check(v.isArray() && std::all_of(v.asArray().begin(),v.asArray().end(),nonblank),error);
            const auto size = int64_t(v.asArray().size());
            if (auto* min = spec->find("minItems")) check(size >= min->asInt(),error);
            if (auto* max = spec->find("maxItems")) check(size <= max->asInt(),error);
        } else {
            check(nonblank(v) || (v.isString() && (key == "prefix" || key == "summary" || key == "shortName" ||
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

J query(const std::string& name, const O& a, const Doc& doc, const Policy& policy,
        const SupportAiToolDeps& deps) {
    A rows;
    if (name == "analyze_conflicts_advanced") {
        const auto opts = options(a,policy,ConflictAnalysisLevel::Heavy);
        const int limit = std::min(200,integer(a,"limit",50));
        int total = 0;
        for (const auto& c : ConflictChecker::checkAll(doc,opts)) {
            if (!matches(c,a)) continue;
            if (++total > limit) continue;
            const char* kind = c.type == GlobalConflictType::SingleTrackHeadOn ? "single_track_head_on" :
                c.type == GlobalConflictType::HeadwayViolation ? "headway_violation" :
                c.type == GlobalConflictType::IllegalOvertake ? "illegal_overtake" : "platform_overlap";
            rows.emplace_back(O{{"conflictKey",c.conflictKey},{"type",kind},{"trainA",c.trainA},{"trainB",c.trainB},
                {"stationId",c.stationId},{"sectionId",c.sectionId},{"start",c.startSeconds},{"end",c.endSeconds},
                {"description",c.description}});
        }
        return O{{"conflicts",rows},{"total",total}};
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
        for (const auto& s : AssistScheduler::findConflictFreeSlots(doc,route(doc,a),type,start,end,step,
                options(a,policy,policy.conflictLevel)))
            rows.emplace_back(O{{"departureTime",s.departureTime.format(true)},{"departureSeconds",s.departureTime.seconds},
                {"conflictCount",s.conflictCount},{"summary",s.summary}});
        return O{{"slots",rows}};
    }
    if (name == "analyze_single_track_meeting") {
        std::vector<MeetingAnalysisRow> events;
        const auto minLevel = integer(a,"minStationLevel");
        if (a.count("lineId")) {
            check(!a.count("stationIds") && !a.count("sectionIds"),"线路与显式走廊不可混用");
            events = take(MeetingAnalyzer::analyzeLine(doc,text(a,"lineId"),minLevel));
        } else {
            auto stations = ids(a,"stationIds",false), sections = ids(a,"sectionIds",false);
            checkCorridor(doc.railwayNetwork,stations,sections);
            events = MeetingAnalyzer::analyzeCorridor(doc,stations,sections,minLevel);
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
        return O{{"events",rows}};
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
struct Plan {
    AiChangeProposal proposal;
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
    if (mode != "double") {
        s.direction = mode == "forward" ? SectionDirection::ForwardOnly :
            mode == "backward" ? SectionDirection::BackwardOnly : SectionDirection::Bidirectional;
        plan.add<CreateSectionCommand>(s,layout);
        return;
    }
    const auto back = newId(net.sections(),"section");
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
    plan.add<CreateLineCommand>(line,layout,text(a,"color"));
}

void typeOrRangePlan(Plan& plan, const O& a, const Doc& doc) {
    if (text(a,"entity") == "train_type") {
        for (auto key : {"label","prefix","startNumber","endNumber","step","parentRangeId","defaultTrainTypeId"})
            check(!a.count(key),"种别不接受号段参数 " + std::string(key));
        check(a.count("name"),"缺少种别名");
        TrainType t;
        t.id = newId(doc.trainTypes,"type");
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
        plan.add<CreateTrainTypeCommand>(t);
    } else {
        for (auto key : {"name","diaName","runTimeFactor","parentTypeId","color"})
            check(!a.count(key),"号段不接受种别参数 " + std::string(key));
        check(a.count("label") && a.count("startNumber") && a.count("endNumber"),"号段须提供名称和起止编号");
        TrainNumberRange r;
        r.id = newId(doc.trainNumberRanges,"range");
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
    for (int i=0; i<count; ++i) generated.push_back(newId(doc.trains,"train"));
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

void modifyPlan(Plan& plan, const O& a, const Doc& doc) {
    const bool shift = text(a,"action") == "shift";
    check(shift == bool(a.count("shiftSeconds")),"仅平移时必须提供 shiftSeconds");
    const int delta = integer(a,"shiftSeconds");
    check(!shift || delta,"平移量不能为零");
    plan.proposal.title = shift ? "批量平移车次" : "批量删除车次";
    const auto targets = ids(a,"trainIds");
    for (const auto& id : targets) {
        check(doc.trains.count(id),"车次不存在 " + id);
        const auto& train = doc.trains.at(id);
        if (shift) {
            check(!train.schedule.records.empty(),"无法平移空时刻表");
            check(!train.syncWithBase || !train.baseTrainId ||
                  std::find(targets.begin(),targets.end(),*train.baseTrainId) == targets.end(),
                  "同步子车次会随基底平移，请勿重复指定");
            plan.add<ShiftScheduleCommand>(id,delta,size_t(0),train.schedule.records.size()-1);
        } else plan.add<DeleteTrainCommand>(id);
        plan.row(train.trainNumber + " (" + id + ")",firstTime(train),
                 shift ? "平移 " + std::to_string(delta) + " 秒" : "删除");
    }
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
    for (const auto& item : changes.items)
        if (item.changed) plan.row(item.trainId,item.oldTrainNumber,item.newTrainNumber);
    plan.steps.emplace_back([changes](const Doc& live) { return take(buildBatchRenumberCommand(live,changes)); });
}

void fixPlan(Plan& plan, const O& a, const Doc& doc, const ConflictCheckOptions& opts) {
    const auto conflicts = ConflictChecker::checkAll(doc,opts);
    const auto target = std::find_if(conflicts.begin(),conflicts.end(),[&](const auto& c) { return matches(c,a); });
    check(target != conflicts.end(),"未找到匹配冲突，请重新分析");
    const auto locked = ids(a,"lockedTrainIds");
    for (const auto& id : locked) check(doc.trains.count(id),"锁定车次不存在 " + id);
    const auto fixes = AssistScheduler::generateConflictFixes(doc,*target,{locked.begin(),locked.end()},opts,
        field(a,"nimbyWriteBackCompatible").asBool());
    check(!fixes.empty(),"暂无可用消解方案，请检查锁定车次或调整运行条件");
    const auto index = size_t(integer(a,"candidateIndex"));
    check(index < fixes.size(),"候选方案序号越界");
    A candidates;
    for (const auto& fix : fixes)
        candidates.emplace_back(O{{"candidateIndex",int(candidates.size())},{"title",fix.title},{"rationale",fix.rationale},
            {"conflictsBefore",fix.conflictsBefore},{"conflictsAfter",fix.conflictsAfter},{"netReduction",fix.netReduction}});
    plan.response = {{"conflictKey",target->conflictKey},{"candidateCount",int(fixes.size())},{"candidateIndex",int(index)},
        {"selectedCandidate",candidates[index]},{"candidates",candidates}};
    const auto& selected = fixes[index];
    plan.proposal.title = "消解冲突 · " + selected.title;
    plan.row("冲突",target->description,selected.rationale);
    for (const auto& edit : selected.edits) {
        const auto& tr = doc.trains.at(edit.trainId);
        if (edit.baseOffsetDeltaSeconds)
            plan.add<SetTrainTemplateOptionsCommand>(tr.id,tr.isTemplateOnly,tr.baseTrainId,tr.syncWithBase,
                                                     tr.baseTimeOffsetSeconds + edit.baseOffsetDeltaSeconds);
        plan.add<ModifyScheduleCommand>(tr.id,edit.updatedSchedule,edit.summary);
        plan.row(tr.trainNumber,firstTime(tr),edit.summary);
    }
}


// A frozen plan must never overwrite edits made while the review dialog was closed.
// Ignore diagram windows and viewport changes, which are unrelated to the commands.
std::string dependencies(const Doc& doc, const std::string& name, const LayoutID& layout) {
    Doc relevant;
    const bool createStation = name == "propose_create_station";
    const bool createMetadata = name == "propose_create_train_type_or_range";
    const bool createLink = name == "propose_create_line" || name == "propose_create_section";
    if (!createStation && !createMetadata) relevant.railwayNetwork = doc.railwayNetwork;
    if (!createStation && !createLink) {
        relevant.trainTypes = doc.trainTypes;
        relevant.trainNumberRanges = doc.trainNumberRanges;
        if (!createMetadata) relevant.trains = doc.trains;
    }
    if (name == "propose_apply_yard_template" || createStation) {
        auto it = doc.networkLayouts.find(layout);
        if (it != doc.networkLayouts.end()) {
            auto& selected = relevant.networkLayouts[layout];
            selected.id = layout;
            selected.stationLayouts = it->second.stationLayouts;
        }
    }
    return persistence::ProjectWriter::serializeToString(relevant,0).value;
}

void preview(Plan& plan, const Doc& doc, const Factory& build, const ConflictCheckOptions& opts) {
    auto cmd = build(doc);
    check(cmd && !cmd->isEmpty(),"提案没有可执行的修改");
    Doc sandbox = doc;
    auto result = cmd->execute(sandbox);
    check(result.success,result.errorMessage);
    auto& p = plan.proposal;
    if (p.sourceTool == "propose_batch_generate_trains") {
        std::unordered_set<std::string> numbers;
        for (const auto& [id,t] : doc.trains) numbers.insert(t.trainNumber);
        for (const auto& [id,t] : sandbox.trains) {
            if (doc.trains.count(id)) continue;
            check(numbers.insert(t.trainNumber).second,"生成的车次号重复 " + t.trainNumber);
            plan.row(t.trainNumber,"无",firstTime(t));
        }
    }
    const auto issues = validation::ProjectValidator::validateAll(sandbox);
    p.hasBlockingErrors = validation::ProjectValidator::hasBlockingErrors(issues);
    for (const auto& issue : issues) p.validationIssues.push_back(issue.errorCode + " " + issue.message);
    const auto before = ConflictChecker::checkAll(doc,opts);
    const auto after = ConflictChecker::checkAll(sandbox,opts);
    auto difference = [&](const auto& from, const auto& to, const char* prefix) {
        std::unordered_set<std::string> keys;
        for (const auto& c : to) keys.insert(c.conflictKey);
        int count = 0;
        for (const auto& c : from) {
            if (keys.count(c.conflictKey)) continue;
            ++count;
            p.conflictSummaryLines.push_back(prefix + c.description);
        }
        return count;
    };
    p.resolvedConflictCount = difference(before,after,"消除 ");
    p.introducedConflictCount = difference(after,before,"新增 ");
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
    else if (name == "propose_create_section") sectionPlan(plan,a,doc,layout,deps);
    else if (name == "propose_create_line") linePlan(plan,a,doc,layout);
    else if (name == "propose_create_train_type_or_range") typeOrRangePlan(plan,a,doc);
    else if (name == "propose_batch_generate_trains") generatePlan(plan,a,doc);
    else if (name == "propose_batch_modify_or_delete_trains") modifyPlan(plan,a,doc);
    else if (name == "propose_batch_renumber_trains") renumberPlan(plan,a,doc);
    else if (name == "propose_conflict_assist_fix") {
        opts = options(a,policy,ConflictAnalysisLevel::Heavy);
        fixPlan(plan,a,doc,opts);
    } else throw std::invalid_argument("未知提案工具");
    p.summary = text(a,"summary",p.title);
    Factory build = [title=p.title,steps=std::move(plan.steps)](const Doc& live) {
        auto macro = std::make_unique<MacroCommand>("合并 AI 提案: " + title);
        for (const auto& make : steps) macro->addCommand(make(live));
        return macro;
    };
    preview(plan,doc,build,opts);
    const auto baseline = std::make_shared<const std::string>(dependencies(doc,name,layout));
    const bool usesLayout = name == "propose_create_station" || name == "propose_create_section" ||
                            name == "propose_create_line" || name == "propose_apply_yard_template";
    p.customCommandBuilder = [baseline,name,layout,usesLayout,build=std::move(build)](
            const Doc& live, const LayoutID& active) -> Macro {
        if (usesLayout && ((!active.empty() && active != layout) ||
            (!live.networkLayouts.empty() && !live.networkLayouts.count(layout)))) return {};
        if (dependencies(live,name,layout) != *baseline) return {};
        try { return build(live); }
        catch (const std::invalid_argument&) { return {}; }
    };
    auto& out = plan.response;
    out["title"] = p.title;
    out["kind"] = int(p.kind);
    out["status"] = "pending_review";
    out["hasBlockingErrors"] = p.hasBlockingErrors;
    out["validationIssues"] = A(p.validationIssues.begin(),p.validationIssues.end());
    out["resolvedConflictCount"] = p.resolvedConflictCount;
    out["introducedConflictCount"] = p.introducedConflictCount;
    out["conflictSummaryLines"] = A(p.conflictSummaryLines.begin(),p.conflictSummaryLines.end());
    out["proposalId"] = stage(std::move(p));
    return std::move(out);
}
}  // namespace

app::AiExternalToolProvider createSupportAiToolProvider(SupportAiToolDeps deps) {
    app::AiExternalToolProvider provider;
    provider.listExtraTools = [](const Policy&) { return catalog(); };
    provider.callExtraTool = [deps=std::move(deps)](const std::string& name, const O& args, const Doc& doc,
            const LayoutID& layout, const Policy& policy, std::function<std::string(AiChangeProposal)> stage)
            -> std::optional<J> {
        for (const auto& entry : catalog()) {
            if (entry.find("name")->asString() != name) continue;
            validate(*entry.find("inputSchema"),args);
            if (name.rfind("propose_",0) == 0) return propose(name,args,doc,layout,policy,deps,stage);
            return query(name,args,doc,policy,deps);
        }
        return std::nullopt;
    };
    return provider;
}
}  // namespace railweave::logic
