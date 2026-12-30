#include "core/Data.h"
#include "core/Persistence.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include <algorithm>
#include "support/logic/SupportAiTools.h"
#include "core/Validation.h"
#include "support/logic/SupportStationYardTemplates.h"
#include "support/logic/AssistScheduler.h"
#include "logic/ConflictChecker.h"
#include "support/logic/MeetingAnalyzer.h"
#include "logic/RunTimeCalibrator.h"
#include "logic/DiagramService.h"
#include <chrono>
#include <cassert>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

using namespace topodia::core;
using namespace topodia::logic;

namespace {

Station makeStation(const std::string& id, const std::string& name, int level) {
    Station s;
    s.id = id;
    s.name = name;
    s.level = level;
    return s;
}

Section makeSection(const std::string& id,
                    const std::string& netId,
                    const std::string& a,
                    const std::string& b,
                    SectionDirection dir,
                    int64_t baseRunSec = 300,
                    std::optional<int64_t> minHeadwaySec = std::nullopt) {
    Section sec;
    sec.id = id;
    sec.name = id;
    sec.sectionNetId = netId;
    sec.startStationId = a;
    sec.endStationId = b;
    sec.direction = dir;
    sec.baseRunTime = Duration{baseRunSec};
    if (minHeadwaySec.has_value()) {
        sec.minHeadway = Duration{*minHeadwaySec};
    }
    return sec;
}

TrainType makeTrainType(const std::string& id,
                        const std::string& name,
                        int level,
                        int defaultStopLevel = 0) {
    TrainType tt;
    tt.id = id;
    tt.name = name;
    tt.diaName = name;
    tt.level = level;
    tt.defaultStopLevel = defaultStopLevel;
    return tt;
}

Train makeCustomTrain(const std::string& id,
                      const std::string& num,
                      const std::string& ttId,
                      const std::vector<StationID>& stIds,
                      const std::vector<SectionID>& secIds,
                      const std::vector<TraversalDirection>& dirs,
                      const std::vector<ScheduleRecord>& recs,
                      bool isTemplateOnly = false) {
    Train t;
    t.id = id;
    t.trainNumber = num;
    t.trainTypeId = ttId;
    t.isTemplateOnly = isTemplateOnly;
    t.route.sectionIds = secIds;
    t.route.directions = dirs;
    t.schedule.id = "sched_" + id;
    for (std::size_t i = 0; i < stIds.size(); ++i) {
        const OccurrenceID oid = id + "_occ_" + std::to_string(i);
        t.route.occurrences.push_back(RouteOccurrence{oid, stIds[i]});
        ScheduleRecord r = recs[i];
        r.occurrenceId = oid;
        r.stationId = stIds[i];
        t.schedule.records.push_back(std::move(r));
    }
    return t;
}

ScheduleRecord stopRec(std::optional<int64_t> arr,
                       std::optional<int64_t> dep,
                       const std::string& platform = "") {
    ScheduleRecord r;
    r.stopType = StopType::Stop;
    if (arr.has_value()) r.arrivalTime = ServiceTime{*arr};
    if (dep.has_value()) r.departureTime = ServiceTime{*dep};
    r.platform = platform;
    return r;
}

ScheduleRecord passRec(std::optional<int64_t> passTime) {
    ScheduleRecord r;
    r.stopType = StopType::Pass;
    if (passTime.has_value()) r.departureTime = ServiceTime{*passTime};
    return r;
}

ProjectDocument buildSingleTrackCorridorDoc() {
    ProjectDocument doc;
    auto& net = doc.railwayNetwork;

    SectionNet snet;
    snet.id = "net_single";
    snet.name = "SingleLineNet";
    snet.isDoubleLine = false;
    assert(net.addSectionNet(snet).success);

    assert(net.addStation(makeStation("st_A", "甲站", 5)).success);
    assert(net.addStation(makeStation("st_B", "乙站", 1)).success);  // 低等级小站
    assert(net.addStation(makeStation("st_C", "丙站", 4)).success);  // 可会车高等级站
    assert(net.addStation(makeStation("st_D", "丁站", 5)).success);

    assert(net.addSection(makeSection("sec_AB", "net_single", "st_A", "st_B",
                                      SectionDirection::Bidirectional, 300, 180)).success);
    assert(net.addSection(makeSection("sec_BC", "net_single", "st_B", "st_C",
                                      SectionDirection::Bidirectional, 300, 180)).success);
    assert(net.addSection(makeSection("sec_CD", "net_single", "st_C", "st_D",
                                      SectionDirection::Bidirectional, 300, 180)).success);

    Line line;
    line.id = "line_1";
    line.name = "单线走廊";
    line.stationIds = {"st_A", "st_B", "st_C", "st_D"};
    line.sectionIds = {"sec_AB", "sec_BC", "sec_CD"};
    assert(net.addLine(line).success);

    doc.trainTypes["tt_express"] = makeTrainType("tt_express", "特快", 10, 3);
    doc.trainTypes["tt_local"] = makeTrainType("tt_local", "普客", 2, 0);

    return doc;
}

void testRunTimeCalibrator() {
    std::cout << "[Test] RunTimeCalibrator...\n";
    ProjectDocument doc = buildSingleTrackCorridorDoc();

    const std::vector<StationID> st = {"st_A", "st_B", "st_C"};
    const std::vector<SectionID> sec = {"sec_AB", "sec_BC"};
    const std::vector<TraversalDirection> dirs = {
        TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};

    // Train 1: AB = 240s, BC = 360s (Pass at B)
    doc.trains["t1"] = makeCustomTrain(
        "t1", "K1", "tt_local", st, sec, dirs,
        {stopRec(std::nullopt, 8 * 3600), passRec(8 * 3600 + 240),
         stopRec(8 * 3600 + 600, std::nullopt)});

    // Train 2: AB = 300s, BC = 300s
    doc.trains["t2"] = makeCustomTrain(
        "t2", "K2", "tt_local", st, sec, dirs,
        {stopRec(std::nullopt, 9 * 3600), stopRec(9 * 3600 + 300, 9 * 3600 + 360),
         stopRec(9 * 3600 + 660, std::nullopt)});

    // Train 3: AB = 360s, BC = 420s
    doc.trains["t3"] = makeCustomTrain(
        "t3", "K3", "tt_local", st, sec, dirs,
        {stopRec(std::nullopt, 10 * 3600), stopRec(10 * 3600 + 360, 10 * 3600 + 420),
         stopRec(10 * 3600 + 840, std::nullopt)});

    // Train 4: AB = 420s, BC = 0s (0s invalid/ignored)
    doc.trains["t4"] = makeCustomTrain(
        "t4", "K4", "tt_local", st, sec, dirs,
        {stopRec(std::nullopt, 11 * 3600), stopRec(11 * 3600 + 420, 11 * 3600 + 420),
         stopRec(11 * 3600 + 420, std::nullopt)});

    // Template train: AB = 120s (ignored when sourceTrainIds is empty)
    doc.trains["t_tpl"] = makeCustomTrain(
        "t_tpl", "TPL", "tt_express", st, sec, dirs,
        {stopRec(std::nullopt, 7 * 3600), passRec(7 * 3600 + 120),
         stopRec(7 * 3600 + 240, std::nullopt)},
        true);

    // 1. All non-template trains, Median mode
    // sec_AB samples: [240, 300, 360, 420] -> min=240, median=(300+360)/2=330
    // sec_BC samples: [300, 360, 420] -> min=300, median=360
    const auto medEntries = RunTimeCalibrator::previewCalibration(doc, {}, CalibrationAggregate::Median);
    assert(medEntries.size() == 2);
    for (const auto& e : medEntries) {
        if (e.sectionId == "sec_AB") {
            assert(e.sampleCount == 4);
            assert(e.minSampleSec == 240);
            assert(e.medianSampleSec == 330);
            assert(e.proposedBaseRunTime.seconds == 330);
        } else if (e.sectionId == "sec_BC") {
            assert(e.sampleCount == 3);
            assert(e.minSampleSec == 300);
            assert(e.medianSampleSec == 360);
            assert(e.proposedBaseRunTime.seconds == 360);
        } else {
            assert(false);
        }
    }

    // 2. Minimum mode & explicit inclusion of template train
    const auto minEntries = RunTimeCalibrator::previewCalibration(
        doc, {"t1", "t_tpl"}, CalibrationAggregate::Minimum);
    assert(minEntries.size() == 2);
    for (const auto& e : minEntries) {
        if (e.sectionId == "sec_AB") {
            assert(e.sampleCount == 2);
            assert(e.minSampleSec == 120);
            assert(e.proposedBaseRunTime.seconds == 120);
        }
    }
}

void testConflictCheckerAllFourAndIncremental() {
    std::cout << "[Test] ConflictChecker...\n";
    ProjectDocument doc = buildSingleTrackCorridorDoc();

    const std::vector<StationID> fwdSt = {"st_A", "st_B", "st_C", "st_D"};
    const std::vector<SectionID> fwdSec = {"sec_AB", "sec_BC", "sec_CD"};
    const std::vector<TraversalDirection> fwdDir = {
        TraversalDirection::StartToEnd,
        TraversalDirection::StartToEnd,
        TraversalDirection::StartToEnd};

    const std::vector<StationID> revSt = {"st_D", "st_C", "st_B", "st_A"};
    const std::vector<SectionID> revSec = {"sec_CD", "sec_BC", "sec_AB"};
    const std::vector<TraversalDirection> revDir = {
        TraversalDirection::EndToStart,
        TraversalDirection::EndToStart,
        TraversalDirection::EndToStart};

    // Train A (slow): A(08:00) -> B(08:05/08:06, P1) -> C(08:11/08:12) -> D(08:25)
    doc.trains["tA"] = makeCustomTrain(
        "tA", "K101", "tt_local", fwdSt, fwdSec, fwdDir,
        {stopRec(std::nullopt, 8 * 3600),
         stopRec(8 * 3600 + 300, 8 * 3600 + 360, "P1"),
         stopRec(8 * 3600 + 660, 8 * 3600 + 720, "P1"),
         stopRec(8 * 3600 + 1500, std::nullopt)});

    // Train B (same dir fast):
    // - sec_AB: enters 08:01 (gap=60s < 180s HeadwayViolation), leaves 08:04 (exit gap=60s, IllegalOvertake? No, 08:01..08:04 vs 08:00..08:05 IS IllegalOvertake!)
    // - st_B: stops 08:04..08:07 at P1 -> PlatformOverlap with tA [08:05..08:06]!
    // - sec_BC: enters 08:07, leaves 08:10 (vs tA 08:06..08:11 -> HeadwayViolation + IllegalOvertake? Wait: 08:07>08:06 & 08:10<08:11 yes!)
    // - sec_CD: enters 08:16 (gap=240s >= 180s), leaves 08:22 (< tA 08:25) -> pure IllegalOvertake without entry/exit headway violation!
    doc.trains["tB"] = makeCustomTrain(
        "tB", "G102", "tt_express", fwdSt, fwdSec, fwdDir,
        {stopRec(std::nullopt, 8 * 3600 + 60),
         stopRec(8 * 3600 + 240, 8 * 3600 + 420, "P1"),
         stopRec(8 * 3600 + 600, 8 * 3600 + 960, "P2"),
         stopRec(8 * 3600 + 1320, std::nullopt)});

    // Train C (opposite dir): D(08:10) -> C(08:15, untimed Pass!) -> B(08:20) -> A(08:25)
    // Interpolated C at C = 08:15 -> sec_CD [08:10, 08:15] collides head-on with tA [08:12, 08:25]!
    doc.trains["tC"] = makeCustomTrain(
        "tC", "K201", "tt_local", revSt, revSec, revDir,
        {stopRec(std::nullopt, 8 * 3600 + 600),
         passRec(std::nullopt),
         stopRec(8 * 3600 + 1200, 8 * 3600 + 1260),
         stopRec(8 * 3600 + 1500, std::nullopt)});

    // Template train overlapping everything: MUST be excluded!
    doc.trains["t_tpl"] = makeCustomTrain(
        "t_tpl", "TPL1", "tt_local", fwdSt, fwdSec, fwdDir,
        {stopRec(std::nullopt, 8 * 3600 + 30),
         stopRec(8 * 3600 + 330, 8 * 3600 + 350, "P1"),
         stopRec(8 * 3600 + 650, 8 * 3600 + 710, "P1"),
         stopRec(8 * 3600 + 1400, std::nullopt)},
        true);

    ConflictCheckOptions opts;
    opts.checkPlatformOverlap = true;
    opts.defaultMinHeadwaySeconds = 180;

    const auto all = ConflictChecker::checkAll(doc, opts);
    bool hasHeadOn = false;
    bool hasHeadway = false;
    bool hasOvertake = false;
    bool hasPlatform = false;
    std::string firstKey;
    for (const auto& c : all) {
        assert(c.trainA != "t_tpl" && c.trainB != "t_tpl");
        assert(c.trainA <= c.trainB);
        if (firstKey.empty()) firstKey = c.conflictKey;
        if (c.type == GlobalConflictType::SingleTrackHeadOn && c.sectionId == "sec_CD") {
            hasHeadOn = true;
        }
        if (c.type == GlobalConflictType::HeadwayViolation && c.sectionId == "sec_AB") {
            hasHeadway = true;
        }
        if (c.type == GlobalConflictType::IllegalOvertake && c.sectionId == "sec_CD") {
            hasOvertake = true;
        }
        if (c.type == GlobalConflictType::PlatformOverlap && c.stationId == "st_B") {
            hasPlatform = true;
        }
    }
    assert(hasHeadOn);
    assert(hasHeadway);
    assert(hasOvertake);
    assert(hasPlatform);

    // Platform overlap disabled when checkPlatformOverlap == false
    ConflictCheckOptions noPlatOpts = opts;
    noPlatOpts.checkPlatformOverlap = false;
    const auto noPlat = ConflictChecker::checkAll(doc, noPlatOpts);
    for (const auto& c : noPlat) {
        assert(c.type != GlobalConflictType::PlatformOverlap);
    }

    // Incremental checkSections only returns conflicts for specified section/station
    const auto incOnlyAB = ConflictChecker::checkSections(doc, {"sec_AB"}, {}, opts);
    assert(!incOnlyAB.empty());
    for (const auto& c : incOnlyAB) {
        assert(c.sectionId == "sec_AB");
    }

    // Ignored conflict key filtering
    ConflictCheckOptions ignOpts = opts;
    ignOpts.ignoredConflictKeys.insert(firstKey);
    const auto filtered = ConflictChecker::checkAll(doc, ignOpts);
    assert(filtered.size() + 1 == all.size());
    for (const auto& c : filtered) {
        assert(c.conflictKey != firstKey);
    }
}

void testMeetingAnalyzer() {
    std::cout << "[Test] MeetingAnalyzer...\n";
    ProjectDocument doc = buildSingleTrackCorridorDoc();

    const std::vector<StationID> fwdSt = {"st_A", "st_B", "st_C", "st_D"};
    const std::vector<SectionID> fwdSec = {"sec_AB", "sec_BC", "sec_CD"};
    const std::vector<TraversalDirection> fwdDir = {
        TraversalDirection::StartToEnd,
        TraversalDirection::StartToEnd,
        TraversalDirection::StartToEnd};

    const std::vector<StationID> revSt = {"st_D", "st_C", "st_B", "st_A"};
    const std::vector<SectionID> revSec = {"sec_CD", "sec_BC", "sec_AB"};
    const std::vector<TraversalDirection> revDir = {
        TraversalDirection::EndToStart,
        TraversalDirection::EndToStart,
        TraversalDirection::EndToStart};

    // Train 1 (fwd): A(08:00) -> B(08:05/08:05) -> C(08:10/08:15) -> D(08:20)
    doc.trains["t1"] = makeCustomTrain(
        "t1", "1001", "tt_local", fwdSt, fwdSec, fwdDir,
        {stopRec(std::nullopt, 8 * 3600),
         passRec(8 * 3600 + 300),
         stopRec(8 * 3600 + 600, 8 * 3600 + 900),
         stopRec(8 * 3600 + 1200, std::nullopt)});

    // Train 2 (rev, valid meet at C): D(08:07) -> C(08:12/08:13) -> B(08:18) -> A(08:23)
    doc.trains["t2"] = makeCustomTrain(
        "t2", "1002", "tt_local", revSt, revSec, revDir,
        {stopRec(std::nullopt, 8 * 3600 + 420),
         stopRec(8 * 3600 + 720, 8 * 3600 + 780),
         passRec(8 * 3600 + 1080),
         stopRec(8 * 3600 + 1380, std::nullopt)});

    // Train 3 (rev, head-on collision with t1 in sec_BC): D(08:00) -> C(08:05/08:06) -> B(08:11) -> A(08:16)
    doc.trains["t3"] = makeCustomTrain(
        "t3", "1004", "tt_local", revSt, revSec, revDir,
        {stopRec(std::nullopt, 8 * 3600),
         stopRec(8 * 3600 + 300, 8 * 3600 + 360),
         passRec(8 * 3600 + 660),
         stopRec(8 * 3600 + 960, std::nullopt)});

    // minStationLevel = 3 (skips st_B level=1, recommends st_A level=5 on left & st_C level=4 on right!)
    const auto res = MeetingAnalyzer::analyzeLine(doc, "line_1", 3);
    assert(res.success);

    bool foundMeetAtC = false;
    bool foundCollisionBC = false;
    for (const auto& row : res.value) {
        if (row.kind == MeetingEventKind::StationMeet && row.stationId == "st_C") {
            foundMeetAtC = true;
        }
        if (row.kind == MeetingEventKind::SectionCollision && row.sectionId == "sec_BC") {
            foundCollisionBC = true;
            assert(row.candidateStations.size() == 2);
            assert(row.candidateStations[0].stationId == "st_A");
            assert(row.candidateStations[0].stationLevel >= 3);
            assert(row.candidateStations[1].stationId == "st_C");
            assert(row.candidateStations[1].stationLevel >= 3);
        }
    }
    assert(foundMeetAtC);
    assert(foundCollisionBC);
}

void testSlotIndex() {
    auto doc = buildSingleTrackCorridorDoc();
    constexpr int64_t start = 6 * 3600;
    for (int i = 0; i < 120; ++i) {
        const auto id = "service_" + std::to_string(i);
        const bool reverse = i % 4 == 1;
        const bool unrelated = i % 4 == 3;
        const auto from = unrelated ? "st_C" : reverse ? "st_B" : "st_A";
        const auto to = unrelated ? "st_D" : reverse ? "st_A" : "st_B";
        const auto depart = start + (i / 4) * 2100 + (i % 4 == 0 ? -60 : 60);
        const auto duration = i % 4 == 0 ? 720 : 300;
        doc.trains[id] = makeCustomTrain(id, id, "tt_local", {from, to},
            {unrelated ? "sec_CD" : "sec_AB"},
            {reverse ? TraversalDirection::EndToStart : TraversalDirection::StartToEnd},
            {stopRec({}, depart), stopRec(depart + duration, {})});
    }
    Train probe;
    probe.id = "__assist_slot_probe__";
    probe.trainTypeId = "tt_local";
    probe.route = doc.trains.at("service_0").route;
    ConflictCheckOptions opts;
    opts.checkPlatformOverlap = true;
    const auto begin = std::chrono::steady_clock::now();
    const auto slots = AssistScheduler::findConflictFreeSlots(doc, probe.route, probe.trainTypeId,
        ServiceTime{start}, ServiceTime{start + 18 * 3600}, 300, opts);
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    std::cout << "120 trains / 217 slots: " << std::chrono::duration<double, std::milli>(elapsed).count() << " ms\n";
    assert(slots.size() == 217 && elapsed < std::chrono::milliseconds(500));

    auto plan = DiagramService::buildDefaultSchedulePlan(doc, probe);
    DiagramService::applyStopPresetToPlan(doc, plan, 2, doc.trainTypes.at(probe.trainTypeId).defaultStopLevel);
    std::unordered_set<int64_t> times;
    std::unordered_set<GlobalConflictType> types;
    for (const auto& slot : slots) {
        const auto t = slot.departureTime.seconds;
        assert(t >= start && t <= start + 18 * 3600 && (t - start) % 300 == 0);
        assert(times.insert(t).second);
        plan.anchorTime = slot.departureTime;
        const auto schedule = DiagramService::generateScheduleFromPlan(doc, probe, plan);
        assert(schedule.success);
        probe.schedule = schedule.value;
        doc.trains[probe.id] = probe;
        int expected = 0;
        for (const auto& c : ConflictChecker::checkAll(doc, opts)) {
            if (c.trainA != probe.id && c.trainB != probe.id) continue;
            types.insert(c.type);
            ++expected;
        }
        assert(slot.conflictCount == expected);
    }
    assert(types.count(GlobalConflictType::HeadwayViolation));
    assert(types.count(GlobalConflictType::IllegalOvertake));
    assert(types.count(GlobalConflictType::SingleTrackHeadOn));
}

void testSupportAiTools(ProjectDocument sample) {
    using namespace topodia::app;
    using namespace topodia::json;
    using O = JsonObject;
    using A = JsonArray;
    std::cout << "[Test] Support AI tools and atomic proposal review...\n";
    auto custom = builtInSupportStationYardTemplates().front();
    custom.id = "user_yard";
    custom.isBuiltIn = false;
    custom.targetKind = StationYardTemplateTargetKind::Station;
    TrainNumberRange range;
    range.id = range.label = "numbers";
    range.prefix = "X";
    range.startNumber = 11;
    range.endNumber = 20;
    sample.trainNumberRanges[range.id] = range;
    assert(sample.railwayNetwork.addStation(makeStation("X","东站",3)).success);
    assert(sample.railwayNetwork.addStation(makeStation("Y","西站",3)).success);
    ProjectSession session;
    session.loadDocument(std::move(sample),false);
    const auto& live = session.document();
    const auto layout = session.activeLayoutId();
    auto snapshot = [&] { return topodia::persistence::ProjectWriter::serializeToString(live,0).value; };
    const auto original = snapshot();
    AiBridgeService service;
    AiBridgeAccessPolicy policy;
    policy.conflictLevel = ConflictAnalysisLevel::Heavy;
    service.setExternalToolProvider(createSupportAiToolProvider({
        [custom] { return std::vector<StationYardTemplate>{custom,custom,builtInSupportStationYardTemplates().front()}; },
        [] { return DoubleTrackHandedness::Right; }
    }));
    auto rpc = [&](const std::string& method, O params = {}) {
        auto r = service.handleJsonRpcRequest(O{{"jsonrpc","2.0"},{"id",17},{"method",method},{"params",params}},
                                               live,layout,policy,42);
        assert(r.find("result") && r.find("id")->asInt() == 17);
        return *r.find("result");
    };
    auto call = [&](const std::string& name, O args, bool error = false) {
        auto r = rpc("tools/call",{{"name",name},{"arguments",args}});
        if (r.find("isError")->asBool() != error) std::cerr << name << ": " << r.dump() << std::endl;
        assert(r.find("isError")->asBool() == error);
        JsonValue data;
        std::string reason;
        assert(JsonValue::parse(r.find("content")->asArray().at(0).find("text")->asString(),data,reason));
        assert(data.isObject() && snapshot() == original);
        return data;
    };
    auto list = rpc("tools/list");
    assert(list.find("tools")->asArray().size() == 26 + 2 + 4 + 2);
    for (const auto& entry : list.find("tools")->asArray())
        assert(entry.find("inputSchema")->find("properties")->find("timetableId"));
    auto analysis = call("analyze_conflicts_advanced",{{"sectionId","sec_BC"},{"limit",1}});
    assert(analysis.find("total")->asInt() == 1);
    const auto key = analysis.find("conflicts")->asArray().at(0).find("conflictKey")->asString();
    assert(!key.empty());
    assert(analysis.find("countsByType")->find("single_track_head_on")->asInt() == 1);
    assert(analysis.find("topSections")->asArray().at(0).find("sectionId")->asString() == "sec_BC");
    assert(analysis.find("topStations")->isArray() && !analysis.find("hasMore")->asBool());
    auto advancedPage = call("analyze_conflicts_advanced",{{"sectionId","sec_BC"},{"offset",1},{"limit",1}});
    assert(advancedPage.find("total")->asInt() == 1 && advancedPage.find("conflicts")->asArray().empty());
    assert(advancedPage.find("countsByType")->dump() == analysis.find("countsByType")->dump());
    const auto& train = analysis.find("conflicts")->asArray().at(0).find("trainA")->asString();
    const auto byTrain = call("analyze_conflicts_advanced",{{"trainId",train}});
    const auto byTrainCommon = call("list_conflicts",{{"trainId",train}});
    assert(byTrain.find("conflicts")->dump() == byTrainCommon.find("conflicts")->dump());
    for (const auto* level : {"light","heavy"}) {
        O args{{"level",level},{"safetyHeadwaySeconds",60},{"limit",1}};
        const auto result = call("analyze_conflicts_advanced",args);
        const auto opts = ConflictChecker::optionsForLevel(std::string(level) == "light" ?
            ConflictAnalysisLevel::Light : ConflictAnalysisLevel::Heavy,60);
        const auto full = ConflictChecker::checkAll(live,opts);
        assert(result.find("total")->asInt() == int64_t(full.size()));
        if (!full.empty()) assert(result.find("conflicts")->asArray().at(0).find("conflictKey")->asString() == full.front().conflictKey);
    }
    auto summary = call("analyze_conflicts_advanced",{{"conflictTypes",A{"single_track_head_on"}},
        {"conflictKey",key},{"summaryOnly",true}});
    assert(summary.find("summaryOnly")->asBool() && summary.find("conflicts")->asArray().empty());
    assert(summary.find("total")->asInt() == 1 && summary.find("topSections")->dump() == analysis.find("topSections")->dump());
    auto past = call("analyze_conflicts_advanced",{{"offset",1},{"limit",1},{"conflictKey",key}});
    assert(past.find("offset")->asInt() == 1 && past.find("appliedLimit")->asInt() == 1 &&
           past.find("conflicts")->asArray().empty() && past.find("total")->asInt() == 1);
    assert(call("analyze_conflicts_advanced",{{"conflictTypes",A{"platform_overlap"}},{"conflictKey",key}})
        .find("total")->asInt() == 0);
    call("analyze_conflicts_advanced",{{"conflictTypes",A{"bad"}}},true);
    auto slots = call("find_conflict_free_slots",{{"lineId","line_1"},{"lineDirection","backward"},
                      {"startTime","10:00"},{"endTime",37200},{"stepSeconds",60}});
    assert(!slots.find("slots")->asArray().empty());
    assert(slots.find("routeStationCount")->asInt() == 4 && slots.find("routeSectionCount")->asInt() == 3);
    assert(slots.find("fallbackRunTimeSectionCount")->asInt() == 0 && slots.find("warnings")->asArray().empty());
    auto events = call("analyze_single_track_meeting",{{"lineId","line_1"}});
    assert(!events.find("events")->asArray().empty());
    assert(events.find("analyzedSingleTrackSectionCount")->asInt() == 3);
    auto empty = call("analyze_single_track_meeting",{{"stationIds",A{"st_C","st_D"}},{"sectionIds",A{"sec_CD"}}});
    assert(empty.find("events")->asArray().empty() && empty.find("analyzedSingleTrackSectionCount")->asInt() == 1 &&
           !empty.find("emptyReason")->asString().empty());
    assert(!call("analyze_single_track_meeting",{{"stationIds",A{"st_A","st_B","st_C"}},
        {"sectionIds",A{"sec_AB","sec_BC"}}}).find("events")->asArray().empty());
    auto yards = call("list_support_yard_templates",{});
    assert(yards.find("templates")->asArray().size() ==
           builtInFreeStationYardTemplates().size() + builtInSupportStationYardTemplates().size() + 1);
    call("find_conflict_free_slots",{{"lineId","line_1"},{"startTime",0},{"endTime",60},{"stepSeconds",29}},true);
    call("analyze_single_track_meeting",{{"stationIds",A{"st_A","st_C"}},{"sectionIds",A{"sec_AB"}}},true);

    std::unordered_set<std::string> covered;
    auto exercise = [&](const std::string& name, O args, auto verify) {
        covered.insert(name);
        policy.allowWriteProposals = false;
        assert(call(name,args,true).find("error")->asString().find("只读") != std::string::npos);
        assert(service.pendingProposals().empty() && !session.canUndo());
        policy.allowWriteProposals = true;
        const bool deleting = name == "propose_batch_modify_or_delete_trains" && args.at("action").asString() == "delete";
        if (deleting) {
            assert(!policy.allowDangerousOperations);
            assert(call(name,args,true).find("error")->asString().find("允许高危操作") != std::string::npos);
            assert(service.pendingProposals().empty());
            policy.allowDangerousOperations = true;
        }
        const auto data = call(name,args);
        assert(data.find("isHighRisk")->asBool() == deleting);
        if (deleting) assert(!data.find("highRiskReason")->asString().empty());
        assert(service.pendingProposals().size() == 1 && !session.canUndo());
        const auto p = service.pendingProposals().front();
        assert(p.id == data.find("proposalId")->asString() && p.baseDocumentRevision == 42);
        assert(p.kind == AiProposalKind::CustomMacro && p.sourceTool == name && p.customCommandBuilder);
        assert(!p.createdEntities.empty());
        for (const auto& [key,value] : p.createdEntities)
            assert(data.find(key) && data.find(key)->dump() == value.dump());
        assert(!p.diffRows.empty() && !p.title.empty() && !p.summary.empty());
        if (p.hasBlockingErrors) std::cerr << name << ": " << data.dump() << std::endl;
        assert(!p.hasBlockingErrors);
        if (name == "propose_batch_generate_trains") {
            assert(p.introducedConflictCount > 0 && !p.conflictSummaryLines.empty());
            assert(data.find("introducedConflictCount")->asInt() == p.introducedConflictCount);
        }
        if (name == "propose_conflict_assist_fix") {
            assert(p.resolvedConflictCount == 1 && !p.introducedConflictCount && !p.conflictSummaryLines.empty());
            assert(data.find("candidateCount")->asInt() == int64_t(data.find("candidates")->asArray().size()));
            assert(data.find("selectedCandidate")->find("netReduction")->asInt() == 1);
        }
        if (name == "propose_apply_yard_template") {
            auto stale = live;
            auto station = *stale.railwayNetwork.getStation("X");
            station.yard.layers.push_back({"manual","手工编辑",0,{}});
            assert(stale.railwayNetwork.updateStation(station).success);
            assert(!p.customCommandBuilder(stale,layout));
        }
        if (name == "propose_batch_renumber_trains") {
            auto stale = live;
            ++stale.trainNumberRanges.at("numbers").step;
            assert(!p.customCommandBuilder(stale,layout));
        }
        if (name == "propose_batch_modify_or_delete_trains") {
            auto stale = live;
            stale.trains.at("t_loc").trainNumber = "edited";
            std::string staleError;
            assert(!p.customCommandBuilder(stale,layout));
            assert(!service.buildMergeProposalCommand(p.id,stale,layout,&staleError) && !staleError.empty());
            stale = live;
            stale.trains.at("t_loc").schedule.records[1].platform = "manual";
            assert(!p.customCommandBuilder(stale,layout));
            stale = live;
            auto other = stale.trains.at("t_loc");
            other.id = "unrelated";
            other.trainNumber = "K999";
            stale.trains.emplace(other.id,other);
            assert(p.customCommandBuilder(stale,layout));
            auto missing = p;
            missing.customCommandBuilder = {};
            service.revalidateProposal(missing,live,policy);
            assert(missing.hasBlockingErrors && !missing.validationIssues.empty());
        }
        std::string error;
        auto cmd = service.buildMergeProposalCommand(p.id,live,layout,&error);
        assert(cmd && error.empty() && snapshot() == original);
        assert(session.execute(std::move(cmd)).success && service.removePendingProposal(p.id));
        const auto changed = snapshot();
        assert(changed != original);
        verify();
        assert(session.undo().success && snapshot() == original && !session.canUndo());
        assert(session.redo().success && snapshot() == changed && !session.canRedo());
        verify();
        assert(session.undo().success && snapshot() == original);
    };
    exercise("propose_create_station",{{"name","新站"},{"templateId","support_double_6_hub"},{"level",3}},[&] {
        assert(live.railwayNetwork.stations().size() == 7);
        const auto& positions = live.networkLayouts.at(layout).stationLayouts;
        assert(positions.size() == 1);
        auto* station = live.railwayNetwork.getStation(positions.begin()->first);
        assert(station && station->name == "新站" && station->yard.tracks.size() == 6);
    });
    exercise("propose_apply_yard_template",{{"stationIds",A{"X","Y"}},{"templateId",custom.id},
             {"applyPlatformAppearances",false}},[&] {
        for (auto id : {"X","Y"}) assert(live.railwayNetwork.getStation(id)->hasStationYard());
    });
    exercise("propose_create_section",{{"fromStationId","X"},{"toStationId","Y"},{"newNetName","平行线"},
             {"newNetIsDoubleLine",true},{"minHeadwaySeconds",90}},[&] {
        const auto sections = live.railwayNetwork.getSectionsBetween("X","Y");
        assert(sections.size() == 2 && sections[0]->direction != sections[1]->direction);
        for (auto* s : sections) assert(s->minHeadway == Duration{90} && s->baseRunTime == Duration{180});
    });
    exercise("propose_create_section",{{"fromStationId","X"},{"toStationId","Y"},{"mode","single"}},[&] {
        assert(live.railwayNetwork.getSectionsBetween("X","Y").size() == 1);
    });
    exercise("propose_create_line",{{"name","支线"},{"originStationId","st_A"},{"destinationStationId","st_C"},
             {"viaStationIds",A{"st_B"}},{"color","#12ABcd"}},[&] { assert(live.railwayNetwork.lines().size() == 2); });
    exercise("propose_create_train_type_or_range",{{"entity","train_type"},{"name","快车"},{"runTimeFactor",0.9}},
             [&] { assert(live.trainTypes.size() == 3); });
    exercise("propose_create_train_type_or_range",{{"entity","number_range"},{"label","备用"},{"prefix","Q"},
             {"startNumber",1},{"endNumber",4}},[&] { assert(live.trainNumberRanges.size() == 2); });
    exercise("propose_batch_generate_trains",{{"baseTrainNumber","Z1"},{"startTime","08:00:00"},{"endTime","08:10"},
             {"intervalSeconds",600},{"numberingMode","number_range"},{"numberRangeId","numbers"}},[&] {
        assert(live.trains.size() == 4);
        for (const auto& [id,t] : live.trains) assert(!t.baseTrainId && !t.isTemplateOnly);
        assert(!ConflictChecker::checkAll(live).empty());
    });
    exercise("propose_batch_modify_or_delete_trains",{{"action","shift"},{"trainIds",A{"t_exp","t_loc"}},
             {"shiftSeconds",60}},[&] {
        assert(live.trains.at("t_exp").schedule.records.front().departureTime->seconds == 28860);
        assert(live.trains.at("t_loc").schedule.records.front().departureTime->seconds == 29280);
    });
    exercise("propose_batch_modify_or_delete_trains",{{"action","delete"},{"trainIds",A{"t_exp","t_loc"}}},
             [&] { assert(live.trains.empty()); });
    policy.allowDangerousOperations = false;
    exercise("propose_batch_renumber_trains",{{"numberRangeId","numbers"},{"parity","odd"}},[&] {
        assert(live.trains.at("t_exp").trainNumber == "X11" && live.trains.at("t_loc").trainNumber == "X13");
    });
    exercise("propose_conflict_assist_fix",{{"conflictKey",key},{"lockedTrainIds",A{"t_exp"}}},
             [&] { assert(ConflictChecker::checkAll(live).empty()); });
    assert(covered.size() == 9);
    {
        auto check = [](bool ok) { if (!ok) throw std::runtime_error("dependent AI type/range replay failed"); };
        const auto& queue = service.pendingProposals();
        auto add = [&](O args) {
            const auto reply = rpc("tools/call",{{"name","propose_create_train_type_or_range"},
                                                {"arguments",std::move(args)}});
            check(!reply.find("isError")->asBool() && !queue.back().hasBlockingErrors);
            return queue.back().id;
        };
        const auto kept = add({{"entity","train_type"},{"name","Keep"}});
        const auto before = service.effectiveDocumentSnapshot(live,layout,42);
        const auto parent = add({{"entity","train_type"},{"name","Parent"}});
        const auto parentType = queue.back().createdEntities.at("createdTrainTypeId").asString();
        add({{"entity","train_type"},{"name","Child"},{"parentTypeId",parentType}});
        const auto childType = queue.back().createdEntities.at("createdTrainTypeId").asString();
        check(queue.back().dependsOnEarlierPending && service.hasOnlyMetadataProposals());
        const auto types = service.effectiveDocumentSnapshot(live,layout,42);
        check(!before->trainTypes.count(parentType) && types->trainTypes.at(childType).parentTypeId == parentType);
        const auto rangeId = add({{"entity","number_range"},{"label","dependent"},{"prefix","Q"},
                                  {"startNumber",1},{"endNumber",4},{"defaultTrainTypeId",childType}});
        check(!service.hasOnlyMetadataProposals() && queue.back().dependsOnEarlierPending);
        const auto numberRange = queue.back().createdEntities.at("createdNumberRangeId").asString();
        auto merged = service.buildMergeAllProposalsCommand(live,layout);
        auto sandbox = live;
        check(merged && merged->execute(sandbox).success);
        check(sandbox.trainNumberRanges.at(numberRange).defaultTrainTypeId == childType);
        check(merged->undo(sandbox).success && !sandbox.trainTypes.count(parentType));
        check(service.removePendingProposal(parent));
        service.revalidateAllProposals(live,layout,policy,42);
        check(queue.size() == 3 && queue.front().id == kept && !queue.front().hasBlockingErrors &&
              queue[1].hasBlockingErrors && queue.back().id == rangeId && queue.back().hasBlockingErrors);
        check(!service.buildMergeAllProposalsCommand(live,layout) && queue.size() == 3);
        check(snapshot() == original && types->trainTypes.count(parentType));
        service.clearPendingProposals();
    }
    for (auto id : {"t_exp","t_loc"})
        call("propose_update_train_schedule",{{"trainId",id},{"shiftSeconds",std::string(id) == "t_exp" ? 430 : 10},
             {"updates",A{O{{"stationId","st_B"},{"platform","P1"}}}}});
    call("propose_batch_generate_trains",{{"baseTrainId","t_exp"},{"startTime","08:05"},{"endTime","08:16"},{"intervalSeconds",600}});
    auto hotspots = call("analyze_conflicts_advanced",{{"limit",1}});
    assert(hotspots.find("hasMore")->asBool() && hotspots.find("conflicts")->asArray().size() == 1);
    assert(hotspots.find("countsByType")->find("platform_overlap")->asInt() == 1);
    assert(hotspots.find("topStations")->asArray().at(0).find("stationId")->asString() == "st_B");
    service.clearPendingProposals();
    call("propose_create_station",{{"name","错误"},{"level",11}},true);
    call("propose_create_station",{{"name","错误"},{"x","0"}},true);
    call("propose_create_train_type_or_range",{{"entity","train_type"},{"name","错误"},{"runTimeFactor",0}},true);
    call("propose_batch_modify_or_delete_trains",{{"action","delete"},{"trainIds",A(201,"t_exp")}},true);
    call("propose_batch_modify_or_delete_trains",{{"action","shift"},{"trainIds",A{"t_exp"}}},true);
    call("propose_create_station",{{"name","错误"},{"kind","signalbox"},{"templateId",custom.id}},true);
    call("propose_apply_yard_template",{{"stationIds",A{"X","X"}},{"templateId",custom.id}},true);
    call("propose_create_section",{{"fromStationId","st_A"},{"toStationId","st_B"},{"netId","net_single"}},true);
    call("propose_batch_generate_trains",{{"baseTrainId","t_exp"},{"startTime",0},{"endTime",12000},{"intervalSeconds",60}},true);
    call("propose_batch_renumber_trains",{{"numberRangeId","numbers"},{"stepOverride",100}},true);
    call("propose_conflict_assist_fix",{{"conflictKey",key},{"candidateIndex",999}},true);
    assert(service.pendingProposals().empty() && !session.canUndo());

    // Every call checks the serialized live document against the original snapshot.
    const auto x = call("propose_create_station",{{"name","Draft X"}});
    const auto y = call("propose_create_station",{{"name","Draft Y"}});
    const auto xid = x.find("createdStationId")->asString(), yid = y.find("createdStationId")->asString();
    assert(xid != yid && xid == x.find("stationId")->asString());
    call("propose_apply_yard_template",{{"stationIds",A{xid}},{"templateId","support_double_6_hub"}});
    auto link = call("propose_create_section",{{"fromStationId",xid},{"toStationId",yid},
                     {"mode","double"},{"newNetName","Draft Net"}});
    const auto& sections = link.find("createdSectionIds")->asArray();
    assert(sections.size() == 2 && sections[0].asString() != sections[1].asString());
    assert(link.find("sectionNetId")->asString() == link.find("createdNetId")->asString());
    auto line = call("propose_create_line",{{"name","Draft XY"},{"stationIds",A{xid,yid}},{"sectionIds",A{sections[0]}}});
    const auto lineId = line.find("createdLineId")->asString();
    auto base = call("propose_create_train",{{"trainNumber","D901"},{"lineId",lineId},{"departureTime","10:00"}});
    const auto trainId = base.find("createdTrainId")->asString();
    O batch{{"baseTrainId",trainId},{"startTime","10:10"},{"endTime","10:20"},{"intervalSeconds",600}};
    auto tail = call("propose_batch_generate_trains",batch);
    assert(call("discard_pending_proposal",{{"proposalId",*tail.find("proposalId")}}).find("remainingProposalCount")->asInt() == 6);
    auto generated = call("propose_batch_generate_trains",batch);
    const auto& ids = generated.find("createdTrainIds")->asArray();
    const auto& numbers = generated.find("createdTrainNumbers")->asArray();
    assert(ids.size() == 2 && numbers.size() == 2 && ids[0].asString() != ids[1].asString());
    assert(call("list_stations",{{"query","Draft"}}).find("stations")->asArray().size() == 2);
    assert(call("list_lines",{}).dump().find(lineId) != std::string::npos);
    assert(call("list_trains",{{"lineId",lineId}}).find("total")->asInt() == 3);
    assert(call("list_support_yard_templates",{{"includePendingDraft",false}}).find("includingPendingProposals")->asInt() == 0);
    auto report = call("get_diagnostics_and_recent_errors",{});
    assert(report.find("includingPendingProposals")->asInt() == 7 && report.find("blockingErrorCount")->asInt() == 0);
    assert(report.find("pendingProposalErrors")->asArray().empty() && !session.canUndo());
    auto pending = call("list_pending_proposals",{});
    const auto& segment = pending.find("proposals")->asArray().at(3);
    assert(segment.find("dependsOnEarlierPending")->asBool() && !segment.find("hasBlockingErrors")->asBool());
    assert(segment.find("createdEntities")->find("createdSectionIds")->dump() == link.find("createdSectionIds")->dump());
    std::string reason;
    assert(!service.buildMergeProposalCommand(segment.find("proposalId")->asString(),live,layout,&reason));
    assert(reason.find("依赖前置") != std::string::npos);
    auto all = service.buildMergeAllProposalsCommand(live,layout,&reason);
    assert(all && reason.empty() && snapshot() == original && session.execute(std::move(all),false).success);
    const auto merged = snapshot();
    const auto& net = live.railwayNetwork;
    assert(net.getStation(xid)->yard.tracks.size() == 6 && net.getStation(yid));
    assert(net.getSectionNet(link.find("createdNetId")->asString()));
    for (const auto& id : sections) assert(net.getSection(id.asString()));
    assert(net.getLine(lineId) && live.trains.at(trainId).trainNumber == "D901");
    for (size_t i=0; i<ids.size(); ++i) assert(live.trains.at(ids[i].asString()).trainNumber == numbers[i].asString());
    assert(session.undo().success && snapshot() == original && !session.canUndo());
    assert(session.redo().success && snapshot() == merged && !session.canRedo());
    assert(session.undo().success && snapshot() == original);
    call("discard_pending_proposal",{{"proposalId",*x.find("proposalId")}});
    assert(service.pendingProposals().at(2).hasBlockingErrors);
    auto broken = call("get_diagnostics_and_recent_errors",{});
    bool found = false;
    for (const auto& failure : broken.find("pendingProposalErrors")->asArray())
        if (failure.find("proposalId")->asString() == link.find("proposalId")->asString())
            found = failure.find("hasBlockingErrors")->asBool();
    assert(found && !service.buildMergeAllProposalsCommand(live,layout,&reason) && snapshot() == original);
}

void testAssistSchedulerFixesAndSlots() {
    std::cout << "[Test] AssistScheduler...\n";
    ProjectDocument doc = buildSingleTrackCorridorDoc();

    const std::vector<StationID> fwdSt = {"st_A", "st_B", "st_C"};
    const std::vector<SectionID> fwdSec = {"sec_AB", "sec_BC"};
    const std::vector<TraversalDirection> fwdDir = {
        TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};

    const std::vector<StationID> revSt = {"st_C", "st_B", "st_A"};
    const std::vector<SectionID> revSec = {"sec_BC", "sec_AB"};
    const std::vector<TraversalDirection> revDir = {
        TraversalDirection::EndToStart, TraversalDirection::EndToStart};

    // High-priority express vs low-priority local colliding in sec_BC
    doc.trains["t_exp"] = makeCustomTrain(
        "t_exp", "Z1", "tt_express", fwdSt, fwdSec, fwdDir,
        {stopRec(std::nullopt, 8 * 3600),
         stopRec(8 * 3600 + 300, 8 * 3600 + 360),
         stopRec(8 * 3600 + 660, std::nullopt)});

    doc.trains["t_loc"] = makeCustomTrain(
        "t_loc", "K2", "tt_local", revSt, revSec, revDir,
        {stopRec(std::nullopt, 8 * 3600 + 420),
         stopRec(8 * 3600 + 720, 8 * 3600 + 780),
         stopRec(8 * 3600 + 1080, std::nullopt)});

    ConflictCheckOptions opts;
    opts.defaultMinHeadwaySeconds = 180;
    const auto initialConflicts = ConflictChecker::checkAll(doc, opts);
    assert(initialConflicts.size() == 1);
    assert(initialConflicts[0].type == GlobalConflictType::SingleTrackHeadOn);

    testSupportAiTools(doc);

    // 1. Both unlocked -> lower-priority t_loc should be preferred to yield
    const auto fixes = AssistScheduler::generateConflictFixes(doc, initialConflicts[0], {}, opts);
    assert(!fixes.empty());
    assert(fixes[0].conflictsBefore == 1);
    assert(fixes[0].conflictsAfter == 0);
    assert(fixes[0].netReduction == 1);
    assert(fixes[0].edits.size() == 1);
    assert(fixes[0].edits[0].trainId == "t_loc");

    for (const auto& fix : fixes) {
        auto applied = doc;
        for (const auto& edit : fix.edits) applied.trains.at(edit.trainId).schedule = edit.updatedSchedule;
        const auto after = ConflictChecker::checkAll(applied,opts);
        assert(fix.conflictsAfter == int(after.size()));
        assert(fix.netReduction == int(initialConflicts.size()) - int(after.size()));
        for (const auto& c : after) assert(c.conflictKey != initialConflicts.front().conflictKey);
    }
    AssistFixBudgetOptions limited;
    limited.maxCandidateEvaluations = 1;
    limited.timeBudgetMs = 0;
    limited.precomputedBaselineConflictCount = int(initialConflicts.size());
    const auto one = AssistScheduler::generateConflictFixes(doc,initialConflicts[0],{},opts,false,limited);
    assert(fixes.size() > 1 && one.size() == 1 && one.front().conflictsBefore == 1);

    // Verify applying fix[0] actually removes conflict
    ProjectDocument fixedDoc = doc;
    fixedDoc.trains[fixes[0].edits[0].trainId].schedule = fixes[0].edits[0].updatedSchedule;
    assert(ConflictChecker::checkAll(fixedDoc, opts).empty());

    // 2. Lock t_loc -> only t_exp can be moved!
    const auto lockedFixes = AssistScheduler::generateConflictFixes(
        doc, initialConflicts[0], {"t_loc"}, opts);
    assert(!lockedFixes.empty());
    for (const auto& f : lockedFixes) {
        assert(f.edits.size() == 1);
        assert(f.edits[0].trainId == "t_exp");
    }

    // 3. Both locked -> empty
    assert(AssistScheduler::generateConflictFixes(
               doc, initialConflicts[0], {"t_exp", "t_loc"}, opts)
               .empty());

    // 4. Headway violation fix test
    ProjectDocument hwDoc = buildSingleTrackCorridorDoc();
    hwDoc.trains["t_fast"] = makeCustomTrain(
        "t_fast", "G1", "tt_express", fwdSt, fwdSec, fwdDir,
        {stopRec(std::nullopt, 9 * 3600),
         passRec(9 * 3600 + 300),
         stopRec(9 * 3600 + 600, std::nullopt)});
    hwDoc.trains["t_slow"] = makeCustomTrain(
        "t_slow", "K1", "tt_local", fwdSt, fwdSec, fwdDir,
        {stopRec(std::nullopt, 9 * 3600 + 60),
         stopRec(9 * 3600 + 360, 9 * 3600 + 420),
         stopRec(9 * 3600 + 720, std::nullopt)});

    const auto hwConflicts = ConflictChecker::checkAll(hwDoc, opts);
    assert(!hwConflicts.empty());
    const auto hwFixes = AssistScheduler::generateConflictFixes(hwDoc, hwConflicts[0], {}, opts);
    assert(!hwFixes.empty());
    assert(hwFixes[0].netReduction > 0);
    assert(hwFixes[0].conflictsAfter < hwFixes[0].conflictsBefore);

    // 5. findConflictFreeSlots
    TrainRoute probeRoute;
    probeRoute.occurrences = {
        RouteOccurrence{"p_0", "st_A"},
        RouteOccurrence{"p_1", "st_B"},
        RouteOccurrence{"p_2", "st_C"}};
    probeRoute.sectionIds = {"sec_AB", "sec_BC"};
    probeRoute.directions = fwdDir;

    const auto slots = AssistScheduler::findConflictFreeSlots(
        fixedDoc, probeRoute, "tt_local",
        ServiceTime{8 * 3600}, ServiceTime{8 * 3600 + 3600}, 300, opts);
    assert(!slots.empty());
    assert(slots.front().conflictCount == 0);
    // Departure at 08:00 collides with t_exp (also 08:00), so it must NOT be conflictCount == 0
    bool eightOClockHasConflict = false;
    for (const auto& s : slots) {
        if (s.departureTime.seconds == 8 * 3600) {
            eightOClockHasConflict = (s.conflictCount > 0);
        }
    }
    assert(eightOClockHasConflict);
}

void testTemplateTools(ProjectDocument doc) {
    using namespace topodia::app;
    using namespace topodia::json;
    using O = JsonObject;
    using A = JsonArray;
    auto section = *doc.railwayNetwork.getSection("sec_CD");
    section.baseRunTime.reset();
    assert(doc.railwayNetwork.updateSection(section).success);
    ProjectSession session;
    session.loadDocument(std::move(doc),false);
    const auto& live = session.document();
    const auto layout = session.activeLayoutId();
    auto snapshot = [&] { return topodia::persistence::ProjectWriter::serializeToString(live,0).value; };
    const auto original = snapshot();
    AiBridgeService service;
    service.setExternalToolProvider(createSupportAiToolProvider({}));
    AiBridgeAccessPolicy policy;
    policy.conflictLevel = ConflictAnalysisLevel::Heavy;
    auto call = [&](const std::string& name, O args, bool error = false) {
        auto rpc = service.handleJsonRpcRequest(O{{"jsonrpc","2.0"},{"id",1},{"method","tools/call"},
            {"params",O{{"name",name},{"arguments",args}}}},live,layout,policy,1);
        const auto& r = *rpc.find("result");
        if (r.find("isError")->asBool() != error) std::cerr << name << r.dump() << std::endl;
        assert(r.find("isError")->asBool() == error && snapshot() == original);
        JsonValue data;
        std::string reason;
        assert(JsonValue::parse(r.find("content")->asArray().at(0).find("text")->asString(),data,reason));
        return data;
    };
    auto merge = [&](auto verify) {
        std::string reason;
        auto all = service.buildMergeAllProposalsCommand(live,layout,&reason);
        if (!all) std::cerr << reason << std::endl;
        assert(all && reason.empty() && session.execute(std::move(all),false).success);
        service.clearPendingProposals();
        verify();
        assert(session.undo().success && snapshot() == original && !session.canUndo());
        policy.allowDangerousOperations = false;
    };
    const std::string link = "propose_manage_train_template_link";
    const std::string batch = "propose_batch_modify_or_delete_trains";
    const std::string update = "propose_update_template_train";
    const A ids{"tr_loc_1"};
    auto dangerous = [&](const std::string& tool, O args) {
        assert(!policy.allowDangerousOperations);
        assert(call(tool,args,true).find("error")->asString().find("允许高危操作") != std::string::npos);
        assert(service.pendingProposals().empty());
        policy.allowDangerousOperations = true;
        auto data = call(tool,args);
        assert(data.find("isHighRisk")->asBool() && !data.find("highRiskReason")->asString().empty());
        const auto& p = service.pendingProposals().back();
        assert(p.isHighRisk && p.highRiskReason == data.find("highRiskReason")->asString());
        return p.highRiskReason;
    };
    auto slots = call("find_conflict_free_slots",{{"lineId","line_1"},{"startTime",36000},{"endTime",36100}});
    assert(slots.find("fallbackRunTimeSectionCount")->asInt() == 1 && slots.find("warnings")->asArray().size() == 1);
    auto list = call("list_template_trains",{{"query","tpl_"},{"trainTypeId","tt_local"},{"limit",1}});
    assert(list.find("total")->asInt() == 1 && list.find("templates")->asArray().at(0).find("syncedChildCount")->asInt() == 2);
    auto detail = call("get_template_train_detail",{{"trainNumber","TPL-L"},{"childrenLimit",1},{"childrenOffset",1}});
    assert(detail.find("totalChildren")->asInt() == 2 && !detail.find("childrenHasMore")->asBool());
    assert(detail.find("children")->asArray().at(0).find("trainId")->asString() == "tr_loc_2");
    assert(detail.find("route") && detail.find("validationIssues") && detail.find("stops")->asArray().size() == 3);
    assert(detail.find("validationDetails")->isArray());
    const auto firstChild = call("get_template_train_detail",{{"trainId","tpl_loc"},{"childrenLimit",1}});
    assert(firstChild.find("children")->asArray().at(0).find("trainId")->asString() == "tr_loc_1");
    assert(firstChild.find("childrenHasMore")->asBool());
    call("get_template_train_detail",{{"trainId","t_exp"}},true);
    call("list_template_trains",{{"limit",201}},true);
    auto trains = call("list_trains",{{"query","L101"}});
    assert(trains.find("trains")->asArray().at(0).find("templateLink")->find("baseTrainNumber")->asString() == "TPL-L");
    auto child = [&] { return call("get_train_timetable",{{"trainId","tr_loc_1"}}); };
    assert(child().find("templateLink")->find("baseTimeOffsetSeconds")->asInt() == 29220);
    policy.allowWriteProposals = true;
    call(update,{{"trainNumber","TPL-L"}},true);
    auto edit = call(update,{{"trainId","tpl_loc"},{"trainTypeId","tt_express"},{"shiftSeconds",60},
        {"updates",A{O{{"index",1},{"departure",430}}}}});
    assert(!edit.find("hasBlockingErrors")->asBool() && edit.find("affectedSyncedChildCount")->asInt() == 2);
    assert(edit.find("affectedSyncedChildNumbers")->asArray().size() == 2);
    assert(child().find("departure")->asString() == "08:08:00" && child().find("trainTypeId")->asString() == "tt_express");
    merge([&] {
        for (auto id : {"tpl_loc","tr_loc_1","tr_loc_2"}) {
            const auto& t = live.trains.at(id);
            assert(t.trainTypeId == "tt_express" && t.schedule.records[1].departureTime->seconds == t.baseTimeOffsetSeconds+430);
        }
    });
    auto first = [&]() -> const Train& { return live.trains.at("tr_loc_1"); };
    dangerous(link,{{"action","detach"},{"trainIds",ids}});
    auto syncedChildren = [&](bool draft) {
        const auto templates = call("list_template_trains",{{"query","tpl_loc"},{"includePendingDraft",draft}});
        return templates.find("templates")->asArray().at(0).find("syncedChildCount")->asInt();
    };
    const auto draftCount = syncedChildren(true);
    const auto liveCount = syncedChildren(false);
    const auto restoredDraftCount = syncedChildren(true);
    assert(draftCount == 1 && liveCount == 2 && restoredDraftCount == 1);
    call("propose_update_train_schedule",{{"trainId","tr_loc_1"},{"shiftSeconds",60}});
    assert(service.pendingProposals().back().dependsOnEarlierPending);
    merge([&] {
        assert(!first().syncWithBase && first().baseTrainId == "tpl_loc");
        assert(first().schedule.records.front().departureTime->seconds == 29280);
    });
    const auto restoredCount = syncedChildren(true);
    assert(restoredCount == 2);
    for (bool shift : {false,true}) {
        if (shift) call(batch,{{"action","shift"},{"trainIds",ids},{"shiftSeconds",90}});
        else call(link,{{"action","adjust_offset"},{"trainIds",ids},{"offsetDeltaSeconds",90}});
        auto preview = child();
        assert(preview.find("departure")->asString() == "08:08:30");
        assert(preview.find("templateLink")->find("baseTimeOffsetSeconds")->asInt() == 29310);
        merge([&] {
            assert(first().syncWithBase && first().baseTimeOffsetSeconds == 29310);
            assert(first().schedule.records.front().departureTime->seconds == 29310);
            assert(first().schedule.records.back().arrivalTime->seconds == 29970);
        });
    }
    dangerous(link,{{"action","detach"},{"trainIds",ids}});
    call(link,{{"action","adjust_offset"},{"trainIds",ids},{"baseTimeOffsetSeconds",29310}});
    assert(child().find("departure")->asString() == "08:08:30");
    call(link,{{"action","resync"},{"trainIds",ids}});
    merge([&] { assert(first().syncWithBase && first().schedule.records.front().departureTime->seconds == 29310); });
    dangerous(link,{{"action","detach"},{"trainIds",ids},{"clearBaseTrainId",true}});
    assert(!child().find("templateLink"));
    call(link,{{"action","attach"},{"baseTrainId","tpl_loc"},{"trainIds",ids},{"baseTimeOffsetSeconds",30000}});
    merge([&] { assert(first().syncWithBase && first().baseTrainId == "tpl_loc" &&
                       first().schedule.records.front().departureTime->seconds == 30000); });
    call(link,{{"action","attach"},{"baseTrainId","tr_loc_1"},{"trainIds",ids}},true);
    assert(dangerous(batch,{{"action","delete"},{"trainIds",A{"tpl_loc"}}}).find("2 趟") != std::string::npos);
    merge([&] { assert(!live.trains.count("tpl_loc") && !first().syncWithBase); });

    auto opts = ConflictChecker::optionsForLevel(policy.conflictLevel,policy.safetyHeadwaySeconds);
    const auto conflicts = ConflictChecker::checkAll(live,opts);
    assert(!conflicts.empty());
    const auto fixes = AssistScheduler::generateConflictFixes(live,conflicts.front(),{"t_exp"},opts,false);
    int local = -1;
    for (size_t i = 0; i < fixes.size(); ++i)
        for (const auto& e : fixes[i].edits)
            if (e.trainId == first().id && !e.baseOffsetDeltaSeconds &&
                e.updatedSchedule.records.front().departureTime == first().schedule.records.front().departureTime &&
                e.updatedSchedule.records[1].departureTime->seconds != 29580) local = int(i);
    assert(local >= 0);
    assert(dangerous("propose_conflict_assist_fix",{{"conflictKey",conflicts.front().conflictKey},
        {"lockedTrainIds",A{"t_exp"}},{"candidateIndex",local}}).find("L101") != std::string::npos);
    merge([&] { assert(!first().syncWithBase && first().schedule.records[1].departureTime->seconds != 29580); });
}

void testNimbyWriteBackCompatibleFixes() {
    std::cout << "[Test] AssistScheduler NIMBY write-back compatible mode...\n";
    ProjectDocument doc = buildSingleTrackCorridorDoc();

    const std::vector<StationID> fwdSt = {"st_A", "st_B", "st_C"};
    const std::vector<SectionID> fwdSec = {"sec_AB", "sec_BC"};
    const std::vector<TraversalDirection> fwdDir = {
        TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};

    const std::vector<StationID> revSt = {"st_C", "st_B", "st_A"};
    const std::vector<SectionID> revSec = {"sec_BC", "sec_AB"};
    const std::vector<TraversalDirection> revDir = {
        TraversalDirection::EndToStart, TraversalDirection::EndToStart};

    // 1. NIMBY 模板 + 同排班组两趟派生班次（operatingEntryIndex = 1）
    Train tpl = makeCustomTrain(
        "tpl_loc", "TPL-L", "tt_local", revSt, revSec, revDir,
        {stopRec(std::nullopt, 0),
         stopRec(300, 360),
         stopRec(660, std::nullopt)},
        true);
    {
        NimbyTrainSourceMeta meta;
        meta.scheduleId = "0x6000000000001";
        meta.lineId = "0x4000000000001";
        tpl.nimbySource = meta;
    }

    Train run1 = makeCustomTrain(
        "tr_loc_1", "L101", "tt_local", revSt, revSec, revDir,
        {stopRec(std::nullopt, 8 * 3600 + 420),
         stopRec(8 * 3600 + 720, 8 * 3600 + 780),
         stopRec(8 * 3600 + 1080, std::nullopt)},
        false);
    run1.baseTrainId = tpl.id;
    run1.syncWithBase = true;
    run1.baseTimeOffsetSeconds = 8 * 3600 + 420;
    {
        NimbyTrainSourceMeta meta;
        meta.scheduleId = "0x6000000000001";
        meta.lineId = "0x4000000000001";
        meta.operatingGroupId = "0x6000000009999";
        meta.operatingEntryIndex = 1;
        meta.operatingStackedIndex = -1;
        meta.dispatchIndex = 1;
        meta.importedFirstDeparture = ServiceTime{8 * 3600 + 420};
        run1.nimbySource = meta;
    }

    Train run2 = makeCustomTrain(
        "tr_loc_2", "L103", "tt_local", revSt, revSec, revDir,
        {stopRec(std::nullopt, 9 * 3600 + 420),
         stopRec(9 * 3600 + 720, 9 * 3600 + 780),
         stopRec(9 * 3600 + 1080, std::nullopt)},
        false);
    run2.baseTrainId = tpl.id;
    run2.syncWithBase = true;
    run2.baseTimeOffsetSeconds = 9 * 3600 + 420;
    {
        NimbyTrainSourceMeta meta;
        meta.scheduleId = "0x6000000000001";
        meta.lineId = "0x4000000000001";
        meta.operatingGroupId = "0x6000000009999";
        meta.operatingEntryIndex = 1;
        meta.operatingStackedIndex = -1;
        meta.dispatchIndex = 2;
        meta.importedFirstDeparture = ServiceTime{9 * 3600 + 420};
        run2.nimbySource = meta;
    }

    // 对向快车：与 tr_loc_1 在 sec_AB 相撞（tr_loc_1 08:13..08:18 进入 sec_AB，t_exp 08:10..08:15 在 sec_AB）
    // 这样 tr_loc_1 在前置停靠站 st_B（holdIdx=1）可以延长停站待避！
    Train expTrain = makeCustomTrain(
        "t_exp", "Z1", "tt_express", fwdSt, fwdSec, fwdDir,
        {stopRec(std::nullopt, 8 * 3600 + 600),
         stopRec(8 * 3600 + 900, 8 * 3600 + 960),
         stopRec(8 * 3600 + 1260, std::nullopt)},
        false);

    doc.trains[tpl.id] = tpl;
    doc.trains[run1.id] = run1;
    doc.trains[run2.id] = run2;
    doc.trains[expTrain.id] = expTrain;
    testTemplateTools(doc);

    ConflictCheckOptions opts;
    opts.defaultMinHeadwaySeconds = 180;
    const auto conflicts = ConflictChecker::checkAll(doc, opts);
    assert(conflicts.size() == 1);
    assert(conflicts[0].type == GlobalConflictType::SingleTrackHeadOn);
    assert(conflicts[0].sectionId == "sec_AB");

    const auto compatFixes = AssistScheduler::generateConflictFixes(
        doc, conflicts[0], {"t_exp"}, opts, true);
    assert(!compatFixes.empty());

    bool foundTemplateDwellFix = false;
    bool foundOpGroupShiftFix = false;
    for (const auto& f : compatFixes) {
        auto applied = doc;
        for (const auto& edit : f.edits) {
            topodia::app::ModifyScheduleCommand cmd(edit.trainId,edit.updatedSchedule);
            assert(cmd.execute(applied).success);
        }
        const auto after = ConflictChecker::checkAll(applied,opts);
        assert(f.conflictsAfter == int(after.size()) && f.netReduction == int(conflicts.size())-int(after.size()));
        for (const auto& c : after) assert(c.conflictKey != conflicts.front().conflictKey);
        if (f.edits.size() == 1 && f.edits[0].trainId == "tpl_loc") {
            foundTemplateDwellFix = true;
            assert(f.edits[0].baseOffsetDeltaSeconds == 0);
            assert(f.conflictsAfter == 0);
            assert(f.title.find("同步修改基底模板及全部 2 趟同线班次") != std::string::npos ||
                   f.rationale.find("同步修改基底模板及全部 2 趟同线班次") != std::string::npos);
            // 验证模板在 st_B 的停站时长确实延长了
            const auto& recB = f.edits[0].updatedSchedule.records[1];
            assert(recB.arrivalTime.has_value() && recB.departureTime.has_value());
            assert(recB.departureTime->seconds - recB.arrivalTime->seconds > 60);
        } else if (f.edits.size() == 2) {
            foundOpGroupShiftFix = true;
            assert(f.conflictsAfter == 0);
            assert(f.edits[0].trainId == "tr_loc_1" && f.edits[1].trainId == "tr_loc_2");
            assert(f.edits[0].baseOffsetDeltaSeconds != 0);
            assert(f.edits[0].baseOffsetDeltaSeconds == f.edits[1].baseOffsetDeltaSeconds);
            assert(f.title.find("同步平移排班指令 #1 下全部 2 趟班次") != std::string::npos ||
                   f.rationale.find("同步平移排班指令 #1 下全部 2 趟班次") != std::string::npos);
        } else {
            // 兼容模式下不应出现针对单趟派生车次的独立编辑
            assert(false);
        }
    }
    assert(foundTemplateDwellFix);
    assert(foundOpGroupShiftFix);

    // 2. 验证兼容模式下屏蔽策略 4a（Pass -> Stop）
    ProjectDocument passDoc = buildSingleTrackCorridorDoc();
    Train passRun = makeCustomTrain(
        "tr_pass", "L201", "tt_local", revSt, revSec, revDir,
        {stopRec(std::nullopt, 8 * 3600 + 420),
         passRec(8 * 3600 + 720),
         stopRec(8 * 3600 + 1020, std::nullopt)},
        false);
    {
        NimbyTrainSourceMeta meta;
        meta.scheduleId = "0x6000000000002";
        meta.lineId = "0x4000000000002";
        passRun.nimbySource = meta;
    }
    Train passOpp = makeCustomTrain(
        "t_exp_p", "Z2", "tt_express", fwdSt, fwdSec, fwdDir,
        {stopRec(std::nullopt, 8 * 3600 + 600),
         stopRec(8 * 3600 + 900, 8 * 3600 + 960),
         stopRec(8 * 3600 + 1260, std::nullopt)},
        false);
    passDoc.trains[passRun.id] = passRun;
    passDoc.trains[passOpp.id] = passOpp;

    const auto passConflicts = ConflictChecker::checkAll(passDoc, opts);
    assert(passConflicts.size() == 1);

    const auto nonCompatFixes = AssistScheduler::generateConflictFixes(
        passDoc, passConflicts[0], {"t_exp_p"}, opts, false);
    bool nonCompatHasPassToStop = false;
    for (const auto& f : nonCompatFixes) {
        for (const auto& ed : f.edits) {
            if (ed.trainId == "tr_pass" &&
                ed.updatedSchedule.records[1].stopType == StopType::Stop) {
                nonCompatHasPassToStop = true;
            }
        }
    }
    assert(nonCompatHasPassToStop);

    const auto compatPassFixes = AssistScheduler::generateConflictFixes(
        passDoc, passConflicts[0], {"t_exp_p"}, opts, true);
    for (const auto& f : compatPassFixes) {
        for (const auto& ed : f.edits) {
            if (ed.trainId == "tr_pass") {
                assert(ed.updatedSchedule.records[1].stopType == StopType::Pass);
            }
        }
    }
}

void testDepotExcludedFromMeetingAndAssistHold() {
    std::cout << "[Test] MeetingAnalyzer & AssistScheduler skip Depot...\n";
    ProjectDocument doc;
    auto& net = doc.railwayNetwork;

    SectionNet snet{"net_s", "Single", false, false};
    assert(net.addSectionNet(snet).success);
    assert(net.addStation(makeStation("st_A", "甲站", 5)).success);
    Station dep = makeStation("st_Dep", "车辆段", 8);
    dep.kind = StationKind::Depot;
    assert(net.addStation(dep).success);
    assert(net.addStation(makeStation("st_C", "丙站", 5)).success);

    assert(net.addSection(makeSection("s_AD", "net_s", "st_A", "st_Dep",
                                      SectionDirection::Bidirectional, 300)).success);
    assert(net.addSection(makeSection("s_DC", "net_s", "st_Dep", "st_C",
                                      SectionDirection::Bidirectional, 300)).success);

    doc.trainTypes["tt_exp"] = makeTrainType("tt_exp", "特快", 5, 4);
    doc.trainTypes["tt_loc"] = makeTrainType("tt_loc", "普通", 1, 0);

    const std::vector<StationID> fwdSt = {"st_A", "st_Dep", "st_C"};
    const std::vector<SectionID> fwdSec = {"s_AD", "s_DC"};
    const std::vector<TraversalDirection> fwdDir = {
        TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};
    const std::vector<StationID> revSt = {"st_C", "st_Dep", "st_A"};
    const std::vector<SectionID> revSec = {"s_DC", "s_AD"};
    const std::vector<TraversalDirection> revDir = {
        TraversalDirection::EndToStart, TraversalDirection::EndToStart};

    // Opposite trains collide in s_AD; revTrain passes st_Dep at 08:12 before entering s_AD
    doc.trains["t_fwd"] = makeCustomTrain(
        "t_fwd", "Z1", "tt_exp", fwdSt, fwdSec, fwdDir,
        {stopRec(std::nullopt, 8 * 3600 + 600),
         passRec(8 * 3600 + 900),
         stopRec(8 * 3600 + 1200, std::nullopt)});
    doc.trains["t_rev"] = makeCustomTrain(
        "t_rev", "K2", "tt_loc", revSt, revSec, revDir,
        {stopRec(std::nullopt, 8 * 3600 + 420),
         passRec(8 * 3600 + 720),
         stopRec(8 * 3600 + 1020, std::nullopt)});

    // 1. MeetingAnalyzer must NOT recommend st_Dep as candidate holding station
    const auto rows = MeetingAnalyzer::analyzeCorridor(
        doc, fwdSt, fwdSec, 0);
    assert(!rows.empty());
    bool sawCollision = false;
    for (const auto& r : rows) {
        if (r.kind == MeetingEventKind::SectionCollision) {
            sawCollision = true;
            for (const auto& cand : r.candidateStations) {
                assert(cand.stationId != "st_Dep");
            }
        }
        assert(r.stationId != "st_Dep");
    }
    assert(sawCollision);

    // 2. AssistScheduler must NOT convert Pass at st_Dep into Stop for holding
    ConflictCheckOptions opts;
    opts.defaultMinHeadwaySeconds = 180;
    const auto conflicts = ConflictChecker::checkAll(doc, opts);
    assert(!conflicts.empty());
    const auto fixes = AssistScheduler::generateConflictFixes(
        doc, conflicts[0], {"t_fwd"}, opts, false);
    assert(!fixes.empty());
    for (const auto& f : fixes) {
        for (const auto& ed : f.edits) {
            if (ed.trainId == "t_rev") {
                assert(ed.updatedSchedule.records[1].stationId == "st_Dep");
                assert(ed.updatedSchedule.records[1].stopType == StopType::Pass);
            }
        }
    }
}

void testSupportYardTemplates() {
    using topodia::validation::ProjectValidator;
    using Role = StationYardTemplateWiringRole;
    const auto& templates = builtInSupportStationYardTemplates();
    assert(templates.size() == 5);
    std::unordered_set<std::string> ids;
    for (const auto& tpl : templates) {
        assert(tpl.isBuiltIn && tpl.isSupportOnly && ids.insert(tpl.id).second);
        const bool depot = tpl.id == "support_depot_10_dual";
        const bool terminal = tpl.id == "support_terminal_6_hub";
        const bool cross = tpl.id == "support_two_level_cross";
        const bool express = tpl.id == "support_quad_6_express";
        assert(depot || terminal || cross || express || tpl.id == "support_double_6_hub");
        ProjectDocument doc;
        auto& net = doc.railwayNetwork;
        auto hub = makeStation("H", "枢纽", 5);
        if (depot) hub.kind = StationKind::Depot;
        assert(net.addStation(hub).success);
        assert(net.addStation(makeStation("A", "甲", 1)).success);
        assert(net.addSection(makeSection("AH", RailwayNetwork::kDefaultNetId, "A", "H",
                                          SectionDirection::Bidirectional)).success);
        if (!terminal && !depot) {
            assert(net.addStation(makeStation("B", "乙", 1)).success);
            assert(net.addSection(makeSection("HB", RailwayNetwork::kDefaultNetId, "H", "B",
                                              SectionDirection::Bidirectional)).success);
        }
        const auto result = applyStationYardTemplate(doc, {}, hub, tpl);
        hub.yard = result.yard;
        hub.platformAppearances = result.platformAppearances;
        assert(hub.yard.layers.size() == (depot || cross ? 2u : 1u));
        assert(hub.yard.tracks.size() == (depot ? 10u : cross ? 4u : 6u));
        assert(!hub.yard.links.empty());
        assert(hub.platformAppearances.size() == (depot ? 0u : terminal ? 3u : 2u));
        if (depot) {
            assert(hub.yard.tracks.back().code == "P1" && hub.yard.tracks.back().capabilities.canPassThrough);
            assert(tpl.layers[0].tracks[5].wiringRole == Role::DeadEndStorage);
            assert(tpl.layers[1].tracks[0].wiringRole == Role::BidirectionalThrough);
        } else if (terminal) {
            for (const auto& track : hub.yard.tracks)
                assert(track.endKind == StationTrackEndKind::DeadEndRight && track.capabilities.canStoreTrain);
        } else if (!cross) {
            const auto& tracks = tpl.layers.front().tracks;
            assert(tracks[1].wiringRole == (express ? Role::MainForward : Role::LoopForward));
            assert(tracks[1].capabilities.canPassThrough == express);
            assert(tracks[2].wiringRole == Role::BypassForward && tracks[3].wiringRole == Role::BypassBackward);
        }
        for (const auto& group : hub.platformAppearances) {
            assert(hub.yard.findLayer(group.layerId) && group.trackIds.size() == 2);
            assert(group.kind == (terminal ? StationPlatformKind::Bay : StationPlatformKind::Island));
            for (const auto& id : group.trackIds) {
                const auto* track = hub.yard.findTrack(id);
                assert(track && track->layerId == group.layerId && track->capabilities.canStopPassenger);
            }
        }
        assert(net.updateStation(hub).success);
        assert(!ProjectValidator::hasBlockingErrors(ProjectValidator::validateAll(doc, false)));
    }
}

void testCustomYardTemplateRoundTrip() {
    using Target = StationYardTemplateTargetKind;
    using Role = StationYardTemplateWiringRole;
    using End = StationTrackEndKind;
    using Dir = StationTrackDirection;
    auto station = makeStation("S", "来源", 3);
    station.yard.layers = {{"up", "高架", 3, ""}, {"g", "地面", 0, ""}};
    station.yard.tracks = {
        {"b", "up", "2", "通过", 3, {false, true, false, false}, Dir::RightToLeft, End::Through},
        {"a", "up", "1", "正线", 1, {true, true, true, false}, Dir::LeftToRight, End::Through},
        {"c", "g", "1", "尽头", 0, {true, false, true, true}, Dir::Bidirectional, End::DeadEndLeft}};
    station.platformAppearances = {{"i", "高架侧站台", "up", StationPlatformKind::Side, {"a"}, 1},
                                   {"p", "港湾", "g", StationPlatformKind::Bay, {"c"}, 0}};
    auto tpl = extractStationYardTemplateFromStation(station, "u", "多层", "换乘", "备注\n说明", Target::Both);
    assert(!tpl.isBuiltIn && tpl.isSupportOnly && tpl.layers.size() == 2);
    assert(tpl.layers[0].tracks[0].wiringRole == Role::DeadEndTerminal);
    assert(tpl.layers[1].tracks[0].wiringRole == Role::MainForward);
    assert(tpl.layers[1].tracks[1].wiringRole == Role::BypassBackward);
    assert(tpl.platformAppearances[1].layerId == "1" && tpl.platformAppearances[1].trackIds[0] == "L1:0");
    const auto json = serializeCustomYardTemplatesJson({tpl});
    const auto read = parseCustomYardTemplatesJson(json);
    assert(read.success && read.value.size() == 1 && serializeCustomYardTemplatesJson(read.value) == json);
    const auto& loaded = read.value.front();
    assert(!loaded.isBuiltIn && loaded.isSupportOnly && loaded.targetKind == Target::Both);
    const auto result = applyStationYardTemplate({}, {}, makeStation("T", "目标", 1), loaded);
    assert(result.yard.layers.size() == 2 && result.yard.tracks.size() == 3);
    assert(result.yard.layers[0].name == "地面" && result.yard.layers[1].name == "高架");
    for (const auto& track : result.yard.tracks) {
        const auto* old = station.yard.findTrack(track.name == "尽头" ? "c" : track.name == "正线" ? "a" : "b");
        assert(old && track.code == old->code && track.name == old->name && track.direction == old->direction);
        assert(track.capabilities == old->capabilities && track.endKind == old->endKind);
    }
    assert(result.platformAppearances.size() == 2);
    assert(result.platformAppearances[0].trackIds.front() == result.yard.tracks[0].id);
    assert(result.platformAppearances[1].trackIds.front() == result.yard.tracks[1].id);
    tpl.platformAppearances[0].layerId = "地面";
    tpl.platformAppearances[1].layerId = "tpl_layer_1";
    tpl.platformAppearances[1].trackIds = {"1", "L1:0", "L0:0", "无效"};
    tpl.platformAppearances.push_back({"bad", "", "1", StationPlatformKind::Side, {"L1:99"}, 2});
    const auto mixed = applyStationYardTemplate({}, {}, station, tpl);
    assert(mixed.platformAppearances == result.platformAppearances);
    tpl.id.clear();
    const auto missing = serializeCustomYardTemplatesJson({tpl, tpl});
    const auto generated = parseCustomYardTemplatesJson(missing);
    assert(generated.success && generated.value.size() == 2 && !generated.value[0].id.empty());
    assert(generated.value[0].id != generated.value[1].id);
    assert(generated.value[1].id == parseCustomYardTemplatesJson(missing).value[1].id);
    for (const auto* invalid : {"{", "{}", R"({"version":2,"templates":[]})",
             R"({"version":1,"templates":[{"name":"不完整"}]})", R"({"version":1,"templates":false})"}) {
        const auto error = parseCustomYardTemplatesJson(invalid);
        assert(!error.success && !error.errorCode.empty() && !error.errorMessage.empty() && error.value.empty());
    }
    tpl.layers[0].tracks[0].direction = Dir(9);
    assert(!parseCustomYardTemplatesJson(serializeCustomYardTemplatesJson({tpl})).success);
}

void testLargeScaleAiConflictFixAndCachePerformance() {
    using namespace topodia::app;
    using namespace topodia::json;
    using Clock = std::chrono::steady_clock;
    using O = JsonObject;

    std::cout << "[Test] Large-scale 2000-train AI conflict fix & cache performance...\n";

    ProjectDocument doc;
    auto& net = doc.railwayNetwork;

    SectionNet netSingle;
    netSingle.id = "net_single";
    netSingle.name = "SingleCorridor";
    netSingle.isDoubleLine = false;
    assert(net.addSectionNet(netSingle).success);

    SectionNet netDouble;
    netDouble.id = "net_double";
    netDouble.name = "DoubleCorridor";
    netDouble.isDoubleLine = true;
    assert(net.addSectionNet(netDouble).success);

    auto attachFourTrackYard = [](Station& st, int idx) {
        st.yard.layers.push_back(StationTrackLayer{"main", "地面", 0, ""});
        for (int t = 1; t <= 4; ++t) {
            StationTrack tr;
            tr.id = st.id + "_t" + std::to_string(t);
            tr.layerId = "main";
            tr.code = std::to_string(t);
            tr.name = std::to_string(t) + "番线";
            tr.order = t - 1;
            tr.capabilities = {true, true, true, false};
            tr.direction = StationTrackDirection::Bidirectional;
            tr.endKind = StationTrackEndKind::Through;
            st.yard.tracks.push_back(std::move(tr));
        }
        if (idx > 0) {
            const SectionID leftSec = "sec_" + std::to_string(idx - 1);
            st.yard.attachments.push_back(
                StationThroatAttachment{leftSec, "main", StationThroatSide::Left, 0});
            for (const auto& tr : st.yard.tracks) {
                st.yard.links.push_back(
                    StationThroatLink{leftSec, tr.id, StationThroatSide::Left});
            }
        }
        if (idx < 199) {
            const SectionID rightSec = "sec_" + std::to_string(idx);
            st.yard.attachments.push_back(
                StationThroatAttachment{rightSec, "main", StationThroatSide::Right, 0});
            for (const auto& tr : st.yard.tracks) {
                st.yard.links.push_back(
                    StationThroatLink{rightSec, tr.id, StationThroatSide::Right});
            }
        }
    };

    for (int i = 0; i < 200; ++i) {
        Station st = makeStation(
            "st_" + std::to_string(i),
            (i % 10 == 0 ? "待避站" : "车站") + std::to_string(i),
            5);
        attachFourTrackYard(st, i);
        assert(net.addStation(std::move(st)).success);
    }

    for (int i = 0; i < 199; ++i) {
        const std::string netId = ((i / 10) % 2 == 0) ? "net_single" : "net_double";
        assert(net.addSection(makeSection(
            "sec_" + std::to_string(i),
            netId,
            "st_" + std::to_string(i),
            "st_" + std::to_string(i + 1),
            SectionDirection::Bidirectional,
            120,
            180)).success);
    }

    NetworkLayout defaultLayout;
    defaultLayout.id = "layout_default";
    defaultLayout.name = "默认布局";
    doc.networkLayouts.emplace(defaultLayout.id, std::move(defaultLayout));
    doc.trainTypes["tt_exp"] = makeTrainType("tt_exp", "特急", 5, 3);
    doc.trainTypes["tt_loc"] = makeTrainType("tt_loc", "普通", 1, 0);

    auto makeCorridorTrain = [](const std::string& id,
                                const std::string& num,
                                const std::string& ttId,
                                int startSt,
                                int endSt,
                                int64_t startTimeSec,
                                int64_t runSec,
                                int64_t dwellSec,
                                bool isTemplateOnly = false) {
        std::vector<StationID> stIds;
        std::vector<SectionID> secIds;
        std::vector<TraversalDirection> dirs;
        std::vector<ScheduleRecord> recs;
        const int step = (startSt <= endSt) ? 1 : -1;
        int64_t t = startTimeSec;
        for (int s = startSt; ; s += step) {
            const bool isFirst = (s == startSt);
            const bool isLast = (s == endSt);
            stIds.push_back("st_" + std::to_string(s));
            if (isFirst) {
                recs.push_back(stopRec(std::nullopt, t));
            } else if (isLast) {
                recs.push_back(stopRec(t, std::nullopt));
            } else {
                recs.push_back(stopRec(t, t + dwellSec));
                t += dwellSec;
            }
            if (isLast) break;
            const int secIdx = (step > 0) ? s : (s - 1);
            secIds.push_back("sec_" + std::to_string(secIdx));
            dirs.push_back(step > 0 ? TraversalDirection::StartToEnd : TraversalDirection::EndToStart);
            t += runSec;
        }
        return makeCustomTrain(id, num, ttId, stIds, secIds, dirs, recs, isTemplateOnly);
    };

    // Group A: 1 template train + 16 synced child trains on st_0..st_9 (single-track)
    Train tpl = makeCorridorTrain("tpl_sync", "TPL-S", "tt_loc", 0, 9, 0, 120, 60, true);
    {
        NimbyTrainSourceMeta meta;
        meta.scheduleId = "0x6000000900001";
        meta.lineId = "0x4000000900001";
        tpl.nimbySource = meta;
    }
    doc.trains[tpl.id] = tpl;

    for (int k = 0; k < 16; ++k) {
        const int64_t offset = 7 * 3600 + k * 3600;
        Train child = makeCorridorTrain(
            "tr_sync_" + std::to_string(k),
            "L" + std::to_string(100 + k),
            "tt_loc", 0, 9, offset, 120, 60, false);
        child.baseTrainId = tpl.id;
        child.syncWithBase = true;
        child.baseTimeOffsetSeconds = offset;
        NimbyTrainSourceMeta meta;
        meta.scheduleId = "0x6000000900001";
        meta.lineId = "0x4000000900001";
        meta.operatingGroupId = "0x6000000909999";
        meta.operatingEntryIndex = 0;
        meta.operatingStackedIndex = -1;
        meta.dispatchIndex = k;
        meta.importedFirstDeparture = ServiceTime{offset};
        child.nimbySource = meta;
        doc.trains[child.id] = std::move(child);
    }
    // Rival express colliding head-on with tr_sync_0 in sec_4 (st_4->st_5: 07:12..07:14)
    doc.trains["tr_sync_rival"] = makeCorridorTrain(
        "tr_sync_rival", "Z10", "tt_exp", 9, 0, 7 * 3600 + 60, 120, 30);

    // Group B, C, D: 3 ultra-long 70-stop routes (65+ stops) with non-overlapping head-on conflicts
    // B: st_20..st_89 at 02:00 (reaches st_24->st_25 at 02:12..02:14)
    doc.trains["tr_long_b_slow"] = makeCorridorTrain(
        "tr_long_b_slow", "K201", "tt_loc", 20, 89, 2 * 3600, 120, 60);
    doc.trains["tr_long_b_fast"] = makeCorridorTrain(
        "tr_long_b_fast", "Z202", "tt_exp", 29, 20, 2 * 3600 + 60, 120, 30);

    // C: st_60..st_129 at 09:00 (reaches st_64->st_65 at 09:12..09:14)
    doc.trains["tr_long_c_slow"] = makeCorridorTrain(
        "tr_long_c_slow", "K301", "tt_loc", 60, 129, 9 * 3600, 120, 60);
    doc.trains["tr_long_c_fast"] = makeCorridorTrain(
        "tr_long_c_fast", "Z302", "tt_exp", 69, 60, 9 * 3600 + 60, 120, 30);

    // D: st_110..st_179 at 16:00 (reaches st_124->st_125 at 16:42..16:44)
    doc.trains["tr_long_d_slow"] = makeCorridorTrain(
        "tr_long_d_slow", "K401", "tt_loc", 110, 179, 16 * 3600, 120, 60);
    doc.trains["tr_long_d_fast"] = makeCorridorTrain(
        "tr_long_d_fast", "Z402", "tt_exp", 129, 120, 16 * 3600 + 1860, 120, 30);

    // Fill background trains across 00:00..23:59 away from target conflict sections 0..9, 24, 64, 124
    std::vector<int> bgSections;
    bgSections.reserve(186);
    for (int s = 10; s < 199; ++s) {
        if (s == 24 || s == 64 || s == 124) continue;
        bgSections.push_back(s);
    }
    for (int k = 0; k < 1980; ++k) {
        const int s = bgSections[static_cast<std::size_t>(k) % bgSections.size()];
        const int slot = k / static_cast<int>(bgSections.size());  // 0..10
        int64_t dep = 600 + slot * 7200 + ((s * 31) % 1800);
        if (dep > 23 * 3600 + 3000) dep = 23 * 3600 + 3000;
        const bool rev = (k % 2 == 1);
        const std::string id = "bg_" + std::to_string(k);
        doc.trains[id] = makeCorridorTrain(
            id, "B" + std::to_string(k), "tt_loc",
            rev ? s + 1 : s, rev ? s : s + 1, dep, 120, 30);
    }
    assert(doc.trains.size() >= 2000);
    assert(doc.trains.at("tr_long_b_slow").route.occurrences.size() >= 65);
    assert(doc.trains.at("tr_long_c_slow").route.occurrences.size() >= 65);
    assert(doc.trains.at("tr_long_d_slow").route.occurrences.size() >= 65);

    const ConflictCheckOptions heavyOpts =
        ConflictChecker::optionsForLevel(ConflictAnalysisLevel::Heavy, 180);
    const auto allConflicts = ConflictChecker::checkAll(doc, heavyOpts);
    auto findPairKey = [&](const std::string& a, const std::string& b, const std::string& sec) {
        for (const auto& c : allConflicts) {
            const bool pairOk = (c.trainA == a && c.trainB == b) || (c.trainA == b && c.trainB == a);
            if (pairOk && (sec.empty() || c.sectionId == sec)) {
                return c.conflictKey;
            }
        }
        return std::string{};
    };

    const std::string keyA = findPairKey("tr_sync_0", "tr_sync_rival", "");
    const std::string keyB = findPairKey("tr_long_b_slow", "tr_long_b_fast", "");
    const std::string keyC = findPairKey("tr_long_c_slow", "tr_long_c_fast", "");
    const std::string keyD = findPairKey("tr_long_d_slow", "tr_long_d_fast", "");
    assert(!keyA.empty() && !keyB.empty() && !keyC.empty() && !keyD.empty());

    ProjectSession session;
    session.loadDocument(std::move(doc), false);
    const auto& live = session.document();
    const auto layout = session.activeLayoutId();
    const auto originalSnapshot = topodia::persistence::ProjectWriter::serializeToString(live, 0).value;

    AiBridgeService service;
    service.setExternalToolProvider(createSupportAiToolProvider());
    AiBridgeAccessPolicy policy;
    policy.allowWriteProposals = true;
    policy.allowDangerousOperations = true;
    policy.conflictLevel = ConflictAnalysisLevel::Heavy;

    auto rpcCall = [&](const std::string& name, O args, double* elapsedMsOut = nullptr) {
        const auto t0 = Clock::now();
        auto resp = service.handleJsonRpcRequest(
            O{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
              {"params", O{{"name", name}, {"arguments", std::move(args)}}}},
            live, layout, policy, 1);
        const auto t1 = Clock::now();
        if (elapsedMsOut) {
            *elapsedMsOut = std::chrono::duration<double, std::milli>(t1 - t0).count();
        }
        assert(resp.find("result") != nullptr);
        return *resp.find("result");
    };

    struct FixTarget {
        std::string key;
        bool compat;
    };
    const std::vector<FixTarget> targets = {
        {keyA, true},
        {keyB, false},
        {keyC, false},
        {keyD, true}
    };
    double fixMs[4] = {};
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const auto res = rpcCall(
            "propose_conflict_assist_fix",
            O{{"conflictKey", targets[i].key},
              {"level", "heavy"},
              {"candidateIndex", 0},
              {"nimbyWriteBackCompatible", targets[i].compat}},
            &fixMs[i]);
        if (res.find("isError")->asBool()) {
            std::cerr << "Fix " << i << " failed: " << res.dump() << "\n";
        }
        assert(!res.find("isError")->asBool());
        assert(service.pendingProposals().size() == i + 1);
        assert(fixMs[i] < 2500.0);
    }

    const auto listRes = rpcCall("list_pending_proposals", O{});
    assert(!listRes.find("isError")->asBool());

    // Overlay twice (measure 2nd cache-hit call)
    (void)service.buildDraftVisualOverlay(live, layout, "", 1);
    const auto ovT0 = Clock::now();
    const auto overlay2 = service.buildDraftVisualOverlay(live, layout, "", 1);
    const double overlayHitMs = std::chrono::duration<double, std::milli>(Clock::now() - ovT0).count();
    assert(overlay2.hasAny);
    assert(overlayHitMs < 100.0);

    // Revalidate twice (measure 2nd cache-hit call)
    service.revalidateAllProposals(live, layout, policy, 1);
    const auto rvT0 = Clock::now();
    service.revalidateAllProposals(live, layout, policy, 1);
    const double revalidateHitMs = std::chrono::duration<double, std::milli>(Clock::now() - rvT0).count();
    assert(revalidateHitMs < 100.0);

    std::string mergeErr;
    auto mergeCmd = service.buildMergeAllProposalsCommand(live, layout, &mergeErr);
    if (!mergeCmd) {
        std::cerr << "Merge failed: " << mergeErr << "\n";
    }
    assert(mergeCmd && mergeErr.empty());
    assert(session.execute(std::move(mergeCmd), false).success);
    assert(topodia::persistence::ProjectWriter::serializeToString(live, 0).value != originalSnapshot);
    assert(session.undo().success);
    assert(topodia::persistence::ProjectWriter::serializeToString(live, 0).value == originalSnapshot);

    std::cout << "[Perf Synthetic 2000-Train] fix1=" << fixMs[0] << "ms"
              << " fix2=" << fixMs[1] << "ms"
              << " fix3=" << fixMs[2] << "ms"
              << " fix4=" << fixMs[3] << "ms"
              << " overlayHit=" << overlayHitMs << "ms"
              << " revalidateHit=" << revalidateHitMs << "ms\n";
}

void testBatchUpdateStationsAndTypesOrRanges() {
    using namespace topodia::app;
    using namespace topodia::json;
    using O = JsonObject;
    using A = JsonArray;
    std::cout << "[Test] Batch update stations, train types and number ranges...\n";

    ProjectDocument doc = buildSingleTrackCorridorDoc();
    Station s1 = makeStation("st_dep1", "基地甲", 3);
    s1.shortName = "基甲";
    Station s2 = makeStation("st_dep2", "基地乙", 2);
    s2.shortName = "基乙";
    assert(doc.railwayNetwork.addStation(s1).success);
    assert(doc.railwayNetwork.addStation(s2).success);

    // Train passing through st_B (no yard) -> blocks converting st_B to Depot, stops at st_B -> needs Pass for SignalBox
    doc.trains["t_pass_b"] = makeCustomTrain(
        "t_pass_b", "K501", "tt_local",
        {"st_A", "st_B", "st_C"},
        {"sec_AB", "sec_BC"},
        {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
        {stopRec(std::nullopt, 8 * 3600),
         stopRec(8 * 3600 + 300, 8 * 3600 + 360),
         stopRec(8 * 3600 + 660, std::nullopt)});

    // Flat train types for hierarchy reparenting tests
    doc.trainTypes["tt_parent"] = makeTrainType("tt_parent", "干线父种", 6, 2);
    doc.trainTypes["tt_c1"] = makeTrainType("tt_c1", "散列一", 1, 0);
    doc.trainTypes["tt_c2"] = makeTrainType("tt_c2", "散列二", 2, 0);
    doc.trainTypes["tt_c3"] = makeTrainType("tt_c3", "散列三", 3, 0);

    // Number ranges for hierarchy/update tests
    doc.trainNumberRanges["nr_root"] = TrainNumberRange{"nr_root", "K母段", "K", 1, 999, 1, 0, "tt_local", std::nullopt};
    doc.trainNumberRanges["nr_a"] = TrainNumberRange{"nr_a", "K子A", "K", 1, 199, 1, 0, std::nullopt, std::nullopt};
    doc.trainNumberRanges["nr_b"] = TrainNumberRange{"nr_b", "K子B", "K", 200, 399, 1, 0, "tt_express", std::nullopt};

    ProjectSession session;
    session.loadDocument(std::move(doc), false);
    const auto& live = session.document();
    const auto layout = session.activeLayoutId();
    auto snapshot = [&] { return topodia::persistence::ProjectWriter::serializeToString(live, 0).value; };
    const auto original = snapshot();

    AiBridgeService service;
    service.setExternalToolProvider(createSupportAiToolProvider());
    AiBridgeAccessPolicy policy;
    policy.allowWriteProposals = true;
    policy.conflictLevel = ConflictAnalysisLevel::Heavy;

    auto call = [&](const std::string& name, O args, bool error = false) {
        const auto beforeCall = snapshot();
        auto rpc = service.handleJsonRpcRequest(
            O{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
              {"params", O{{"name", name}, {"arguments", std::move(args)}}}},
            live, layout, policy, 10);
        const auto& r = *rpc.find("result");
        if (r.find("isError")->asBool() != error) {
            std::cerr << name << " unexpected result: " << r.dump() << std::endl;
        }
        assert(r.find("isError")->asBool() == error);
        JsonValue data;
        std::string parseErr;
        assert(JsonValue::parse(r.find("content")->asArray().at(0).find("text")->asString(), data, parseErr));
        assert(data.isObject() && snapshot() == beforeCall);
        return data;
    };

    auto mergeAndUndo = [&](const std::string& proposalId, auto verify) {
        std::string mergeErr;
        auto cmd = service.buildMergeProposalCommand(proposalId, live, layout, &mergeErr);
        if (!cmd) std::cerr << "merge failed: " << mergeErr << std::endl;
        assert(cmd && mergeErr.empty());
        assert(session.execute(std::move(cmd), false).success);
        service.removePendingProposal(proposalId);
        const auto changed = snapshot();
        assert(changed != original);
        verify();
        assert(session.undo().success && snapshot() == original && !session.canUndo());
    };

    // 1. Batch convert two stations to Depot + modify level/name/shortName (empty string clears shortName)
    {
        auto res = call("propose_batch_update_stations", O{
            {"stationIds", A{"st_dep1", "st_dep2"}},
            {"kind", "depot"},
            {"level", 0},
            {"shortName", ""}
        });
        assert(res.find("updatedCount")->asInt() == 2 && res.find("skippedCount")->asInt() == 0);
        assert(!res.find("isHighRisk")->asBool());
        const auto pid = res.find("proposalId")->asString();
        const auto p = service.pendingProposals().back();
        // Stale fingerprint blocks merge after manual edit
        {
            auto stale = live;
            auto edited = *stale.railwayNetwork.getStation("st_dep1");
            edited.name = "手工改名";
            assert(stale.railwayNetwork.updateStation(edited).success);
            assert(!p.customCommandBuilder(stale, layout));
        }
        mergeAndUndo(pid, [&] {
            for (const auto* id : {"st_dep1", "st_dep2"}) {
                const auto* st = live.railwayNetwork.getStation(id);
                assert(st && st->kind == StationKind::Depot && st->level == 0 && st->shortName.empty());
            }
        });

        // Per-station updates mode with rename + kind
        auto updRes = call("propose_batch_update_stations", O{
            {"updates", A{
                O{{"stationId", "st_dep1"}, {"kind", "depot"}, {"name", "新基地甲"}, {"level", 1}},
                O{{"stationId", "st_dep2"}, {"name", "乙站改"}, {"shortName", "乙改"}}
            }}
        });
        mergeAndUndo(updRes.find("proposalId")->asString(), [&] {
            const auto* d1 = live.railwayNetwork.getStation("st_dep1");
            const auto* d2 = live.railwayNetwork.getStation("st_dep2");
            assert(d1->kind == StationKind::Depot && d1->name == "新基地甲" && d1->level == 1);
            assert(d2->kind == StationKind::Station && d2->name == "乙站改" && d2->shortName == "乙改");
        });
    }

    // 2. Illegal transit blocks Depot conversion: skipBlocked=false rejects, skipBlocked=true skips st_B
    {
        auto err = call("propose_batch_update_stations", O{
            {"stationIds", A{"st_B", "st_dep1"}},
            {"kind", "depot"},
            {"skipBlocked", false}
        }, true);
        assert(err.find("error")->asString().find("t_pass_b") != std::string::npos);

        auto partial = call("propose_batch_update_stations", O{
            {"stationIds", A{"st_B", "st_dep1"}},
            {"kind", "depot"},
            {"skipBlocked", true}
        });
        assert(partial.find("updatedCount")->asInt() == 1);
        assert(partial.find("skippedCount")->asInt() == 1);
        const auto& sk = partial.find("skipped")->asArray().at(0);
        assert(sk.find("stationId")->asString() == "st_B");
        assert(sk.find("errorCode")->asString() == "DEPOT_AUTO_TRANSIT_CONFLICT");
        assert(sk.find("blockingTrainIds")->asArray().at(0).asString() == "t_pass_b");
        mergeAndUndo(partial.find("proposalId")->asString(), [&] {
            assert(live.railwayNetwork.getStation("st_B")->kind == StationKind::Station);
            assert(live.railwayNetwork.getStation("st_dep1")->kind == StationKind::Depot);
        });

        // All blocked with skipBlocked=true fails cleanly
        call("propose_batch_update_stations", O{
            {"stationIds", A{"st_B"}},
            {"kind", "depot"},
            {"skipBlocked", true}
        }, true);
    }

    // 3. Station -> SignalBox with stopping train: permission gate + high-risk flag + convert to Pass + undo
    {
        call("propose_batch_update_stations", O{
            {"stationIds", A{"st_B"}},
            {"kind", "signalbox"},
            {"convertStoppingTrainsToPass", false}
        }, true);
        policy.allowDangerousOperations = false;
        auto denied = call("propose_batch_update_stations", O{
            {"stationIds", A{"st_B"}},
            {"kind", "signalbox"},
            {"convertStoppingTrainsToPass", true}
        }, true);
        assert(denied.find("error")->asString().find("允许高危操作") != std::string::npos);
        assert(service.pendingProposals().empty());

        policy.allowDangerousOperations = true;
        auto risky = call("propose_batch_update_stations", O{
            {"stationIds", A{"st_B"}},
            {"kind", "signalbox"},
            {"convertStoppingTrainsToPass", true}
        });
        assert(risky.find("isHighRisk")->asBool());
        assert(!risky.find("highRiskReason")->asString().empty());
        assert(risky.find("trainIds")->asArray().at(0).asString() == "t_pass_b");
        mergeAndUndo(risky.find("proposalId")->asString(), [&] {
            assert(live.railwayNetwork.getStation("st_B")->kind == StationKind::SignalBox);
            assert(live.trains.at("t_pass_b").schedule.records[1].stopType == StopType::Pass);
        });
        policy.allowDangerousOperations = false;
    }

    // 4. Batch update train types: reparent, modify color/level/lineStyle, clear parentTypeId=null, 2-level limit & stale check
    {
        auto reparent = call("propose_batch_update_train_types_or_ranges", O{
            {"entity", "train_type"},
            {"trainTypeIds", A{"tt_c1", "tt_c2"}},
            {"parentTypeId", "tt_parent"},
            {"color", "#1D4ED8"},
            {"level", 5},
            {"lineStyle", "dashed"}
        });
        assert(reparent.find("updatedCount")->asInt() == 2);
        const auto pid = reparent.find("proposalId")->asString();
        const auto p = service.pendingProposals().back();
        // Stale check on parent type
        {
            auto stale = live;
            stale.trainTypes.at("tt_parent").name = "父改名";
            assert(!p.customCommandBuilder(stale, layout));
        }
        // Reject mixing number range params
        call("propose_batch_update_train_types_or_ranges", O{
            {"entity", "train_type"},
            {"trainTypeIds", A{"tt_c1"}},
            {"prefix", "G"}
        }, true);
        // Merge reparent
        std::string mergeErr;
        auto cmd = service.buildMergeProposalCommand(pid, live, layout, &mergeErr);
        assert(cmd && session.execute(std::move(cmd), false).success);
        service.removePendingProposal(pid);
        assert(live.trainTypes.at("tt_c1").parentTypeId == std::optional<TrainTypeID>("tt_parent"));
        assert(live.trainTypes.at("tt_c2").lineStyle == LineStyleEnum::Dashed);
        assert(live.trainTypes.at("tt_c1").color == "#1D4ED8" && live.trainTypes.at("tt_c1").level == 5);

        // 2-level depth limit: attaching tt_c3 under tt_c1 (already a child) must fail
        call("propose_batch_update_train_types_or_ranges", O{
            {"entity", "train_type"},
            {"trainTypeIds", A{"tt_c3"}},
            {"parentTypeId", "tt_c1"}
        }, true);
        // Attaching parent to tt_parent (already has children) must fail
        call("propose_batch_update_train_types_or_ranges", O{
            {"entity", "train_type"},
            {"trainTypeIds", A{"tt_parent"}},
            {"parentTypeId", "tt_c3"}
        }, true);
        // Clear parentTypeId with null back to root
        auto detach = call("propose_batch_update_train_types_or_ranges", O{
            {"entity", "train_type"},
            {"updates", A{O{{"trainTypeId", "tt_c1"}, {"parentTypeId", JsonValue()}}}}
        });
        auto detachCmd = service.buildMergeProposalCommand(detach.find("proposalId")->asString(), live, layout, &mergeErr);
        assert(detachCmd && session.execute(std::move(detachCmd), false).success);
        service.removePendingProposal(detach.find("proposalId")->asString());
        assert(!live.trainTypes.at("tt_c1").parentTypeId.has_value());
        // Undo detach, then undo reparent -> back to original
        assert(session.undo().success);
        assert(live.trainTypes.at("tt_c1").parentTypeId == std::optional<TrainTypeID>("tt_parent"));
        assert(session.undo().success && snapshot() == original);
    }

    // 5. Batch update number ranges: reparent, updates mode, null clearing, cycle rejection & stale check
    {
        auto res = call("propose_batch_update_train_types_or_ranges", O{
            {"entity", "number_range"},
            {"updates", A{
                O{{"numberRangeId", "nr_a"}, {"parentRangeId", "nr_root"}, {"zeroPadWidth", 3}, {"defaultTrainTypeId", "tt_c1"}},
                O{{"numberRangeId", "nr_b"}, {"parentRangeId", "nr_root"}, {"startNumber", 210}, {"endNumber", 350}, {"defaultTrainTypeId", JsonValue()}}
            }}
        });
        assert(res.find("updatedCount")->asInt() == 2);
        const auto pid = res.find("proposalId")->asString();
        const auto p = service.pendingProposals().back();
        // Stale check on target number range
        {
            auto stale = live;
            stale.trainNumberRanges.at("nr_a").label = "外改";
            assert(!p.customCommandBuilder(stale, layout));
        }
        // Reject mixing train type params
        call("propose_batch_update_train_types_or_ranges", O{
            {"entity", "number_range"},
            {"numberRangeIds", A{"nr_a"}},
            {"color", "#123456"}
        }, true);
        // Merge
        std::string mergeErr;
        auto cmd = service.buildMergeProposalCommand(pid, live, layout, &mergeErr);
        assert(cmd && session.execute(std::move(cmd), false).success);
        service.removePendingProposal(pid);
        assert(live.trainNumberRanges.at("nr_a").parentRangeId == std::optional<NumberRangeID>("nr_root"));
        assert(live.trainNumberRanges.at("nr_a").zeroPadWidth == 3);
        assert(live.trainNumberRanges.at("nr_a").defaultTrainTypeId == std::optional<TrainTypeID>("tt_c1"));
        assert(live.trainNumberRanges.at("nr_b").startNumber == 210 && live.trainNumberRanges.at("nr_b").endNumber == 350);
        assert(!live.trainNumberRanges.at("nr_b").defaultTrainTypeId.has_value());

        // Cycle rejection: nr_root -> parentRangeId = nr_a
        call("propose_batch_update_train_types_or_ranges", O{
            {"entity", "number_range"},
            {"numberRangeIds", A{"nr_root"}},
            {"parentRangeId", "nr_a"}
        }, true);

        // Clear parentRangeId & prefix with "" via null/empty string
        auto clearRes = call("propose_batch_update_train_types_or_ranges", O{
            {"entity", "number_range"},
            {"updates", A{O{{"numberRangeId", "nr_a"}, {"parentRangeId", JsonValue()}, {"prefix", ""}}}}
        });
        auto clearCmd = service.buildMergeProposalCommand(clearRes.find("proposalId")->asString(), live, layout, &mergeErr);
        assert(clearCmd && session.execute(std::move(clearCmd), false).success);
        service.removePendingProposal(clearRes.find("proposalId")->asString());
        assert(!live.trainNumberRanges.at("nr_a").parentRangeId.has_value());
        assert(live.trainNumberRanges.at("nr_a").prefix.empty());

        // Undo both back to original
        assert(session.undo().success && session.undo().success && snapshot() == original);
    }
}

}  // namespace

int main() {
    testSupportYardTemplates();
    testCustomYardTemplateRoundTrip();
    testDepotExcludedFromMeetingAndAssistHold();
    testRunTimeCalibrator();
    testConflictCheckerAllFourAndIncremental();
    testMeetingAnalyzer();
    testAssistSchedulerFixesAndSlots();
    testSlotIndex();
    testNimbyWriteBackCompatibleFixes();
    testBatchUpdateStationsAndTypesOrRanges();
    testLargeScaleAiConflictFixAndCachePerformance();
    std::cout << "All Stage6AssistLogicTests passed!\n";
    return 0;
}
