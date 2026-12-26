#include "core/Data.h"
#include "logic/DiagramService.h"
#include "logic/PathFinder.h"
#include "logic/RouteService.h"
#include "logic/TimetableService.h"

#include <cassert>
#include <iostream>

using namespace railweave::core;
using namespace railweave::logic;

namespace {

Station makeSt(const std::string& id, const std::string& name, int level = 1) {
    Station st;
    st.id = id;
    st.name = name;
    st.level = level;
    return st;
}

Section makeSec(const std::string& id,
                const std::string& netId,
                const std::string& a,
                const std::string& b,
                SectionDirection dir,
                int64_t runSec = 180) {
    Section s;
    s.id = id;
    s.name = id;
    s.sectionNetId = netId;
    s.startStationId = a;
    s.endStationId = b;
    s.direction = dir;
    s.baseRunTime = Duration{runSec};
    return s;
}

Train makeTimedTrain(const std::string& id,
                     const std::string& num,
                     const std::string& ttId,
                     const std::vector<StationID>& stIds,
                     const std::vector<SectionID>& secIds,
                     const std::vector<TraversalDirection>& dirs,
                     int64_t startSec,
                     int64_t hopSec) {
    Train t;
    t.id = id;
    t.trainNumber = num;
    t.trainTypeId = ttId;
    t.route.sectionIds = secIds;
    t.route.directions = dirs;
    t.schedule.id = "sched_" + id;
    for (std::size_t i = 0; i < stIds.size(); ++i) {
        const OccurrenceID oid = id + "_occ_" + std::to_string(i);
        t.route.occurrences.push_back(RouteOccurrence{oid, stIds[i]});
        ScheduleRecord rec;
        rec.occurrenceId = oid;
        rec.stationId = stIds[i];
        rec.stopType = StopType::Stop;
        const int64_t arrival = startSec + static_cast<int64_t>(i) * (hopSec + 60);
        if (i == 0) {
            rec.departureTime = ServiceTime{startSec};
        } else if (i + 1 == stIds.size()) {
            rec.arrivalTime = ServiceTime{arrival - 60};
        } else {
            rec.arrivalTime = ServiceTime{arrival - 60};
            rec.departureTime = ServiceTime{arrival};
        }
        t.schedule.records.push_back(rec);
    }
    return t;
}

void buildMixedCorridorDoc(ProjectDocument& doc) {
    auto& net = doc.railwayNetwork;
    assert(net.addStation(makeSt("st_A", "甲站", 5)).success);
    assert(net.addStation(makeSt("st_B", "乙站", 2)).success);
    assert(net.addStation(makeSt("st_C", "丙站", 4)).success);
    assert(net.addStation(makeSt("st_D", "丁站", 6)).success);

    // A <-> B: 复线单向 (AB_fwd ForwardOnly, BA_bwd ForwardOnly B->A)
    assert(net.addSection(makeSec("sec_AB_fwd", RailwayNetwork::kDefaultNetId, "st_A", "st_B",
                                  SectionDirection::ForwardOnly, 180))
               .success);
    assert(net.addSection(makeSec("sec_BA_bwd", RailwayNetwork::kDefaultNetId, "st_B", "st_A",
                                  SectionDirection::ForwardOnly, 180))
               .success);

    // B <-> C: 双向单线 (BC_bi Bidirectional)
    assert(net.addSection(makeSec("sec_BC_bi", RailwayNetwork::kDefaultNetId, "st_B", "st_C",
                                  SectionDirection::Bidirectional, 240))
               .success);

    // A -> D 直达支线 (用于自定义寻路测试)
    assert(net.addSection(makeSec("sec_CD_bi", RailwayNetwork::kDefaultNetId, "st_C", "st_D",
                                  SectionDirection::Bidirectional, 300))
               .success);

    Line line1;
    line1.id = "line_main";
    line1.name = "甲丙干线";
    line1.stationIds = {"st_A", "st_B", "st_C"};
    line1.sectionIds = {"sec_AB_fwd", "sec_BC_bi"};
    assert(net.addLine(line1).success);

    TrainType ttExp;
    ttExp.id = "tt_exp";
    ttExp.name = "特快";
    ttExp.diaName = "特";
    ttExp.defaultStopLevel = 4;
    ttExp.runTimeFactor = 0.8;
    ttExp.color = "#E60033";
    doc.trainTypes["tt_exp"] = ttExp;

    // 正向列车 A -> B -> C
    doc.trains["tr_fwd"] = makeTimedTrain(
        "tr_fwd", "K101", "tt_exp", {"st_A", "st_B", "st_C"},
        {"sec_AB_fwd", "sec_BC_bi"},
        {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
        8 * 3600, 180);

    // 反向列车 C -> B -> A（经双向单线 BC_bi 与复线对向轨道 BA_bwd）
    doc.trains["tr_rev"] = makeTimedTrain(
        "tr_rev", "K102", "tt_exp", {"st_C", "st_B", "st_A"},
        {"sec_BC_bi", "sec_BA_bwd"},
        {TraversalDirection::EndToStart, TraversalDirection::StartToEnd},
        8 * 3600 + 120, 180);
}

void testRelatedTrains() {
    ProjectDocument doc;
    buildMixedCorridorDoc(doc);
    auto& net = doc.railwayNetwork;
    const auto axis = DiagramService::buildAxisFromLine(net, "line_main").value;
    DiagramRenderOptions opts;
    opts.checkHeadway = false;
    opts.includeOtherParallelNets = true;
    auto display = [&] { return DiagramService::buildDisplayData(doc, axis, opts); };
    auto analyze = [&] { return DiagramService::analyzeRelatedTrains(doc, display(), "tr_fwd"); };
    using Kind = TrainRelationKind;
    auto data = display();
    assert(DiagramService::analyzeRelatedTrains(doc, data, "").empty());
    assert(DiagramService::analyzeRelatedTrains(doc, data, "missing").empty());
    data.conflicts.push_back(data.conflicts.at(0));
    auto result = DiagramService::analyzeRelatedTrains(doc, data, "tr_fwd");
    assert(result.size() == 1 && result[0].primaryKind == Kind::Conflict);
    assert(result[0].events.size() == 1 && result[0].events[0].locationName == "乙站 → 丙站");
    assert(result[0].events[0].sectionId == "sec_BC_bi");
    data.trainRuns.clear();
    assert(DiagramService::analyzeRelatedTrains(doc, data, "tr_fwd").empty());

    constexpr int64_t start = 8 * 3600;
    const auto fwd = TraversalDirection::StartToEnd;
    auto& reverse = doc.trains.at("tr_rev");
    reverse = makeTimedTrain("tr_rev", "K102", "tt_exp", {"st_C", "st_B", "st_A"},
        {"sec_BC_bi", "sec_BA_bwd"}, {TraversalDirection::EndToStart, fwd}, start, 180);
    result = analyze();
    assert(result.size() == 1 && result[0].primaryKind == Kind::NormalMeeting);
    assert(result[0].events.size() == 1);
    const auto meeting = result[0].events.front();
    assert(meeting.stationId == "st_B" && meeting.sectionId == "sec_BC_bi");
    assert(meeting.locationName == "乙站" && meeting.timeSeconds == start + 180 &&
           meeting.reason == "单线正常交会");
    reverse = makeTimedTrain("tr_rev", "K102", "tt_exp", {"st_C", "st_B"},
        {"sec_BC_bi"}, {TraversalDirection::EndToStart}, start - 540, 180);
    result = analyze();
    assert(result.size() == 1 && result[0].events.at(0).timeSeconds == start + 240);
    reverse.schedule.records.back().arrivalTime = ServiceTime{start - 361};
    assert(analyze().empty());
    reverse = makeTimedTrain("tr_rev", "K102", "tt_exp", {"st_B", "st_A"},
        {"sec_BA_bwd"}, {fwd}, start + 210, 180);
    assert(display().trainRuns.size() == 2 && analyze().empty());

    doc.trains.erase("tr_rev");
    auto fast = makeTimedTrain("fast", "K103", "tt_exp", {"st_A", "st_B", "st_C"},
        {"sec_AB_fwd", "sec_BC_bi"}, {fwd, fwd}, start + 30, 180);
    auto& pass = fast.schedule.records[1];
    pass.stopType = StopType::Pass;
    pass.departureTime = pass.arrivalTime;
    fast.schedule.records.back().arrivalTime = ServiceTime{start + 390};
    doc.trains[fast.id] = fast;
    result = analyze();
    assert(result.size() == 1 && result[0].primaryKind == Kind::Overtake);
    const auto overtaking = result[0].events.at(0);
    assert(overtaking.locationName == "乙站" && overtaking.timeSeconds == start + 210 &&
           overtaking.reason == "站内待避越行");
    SectionNet parallel;
    parallel.id = "nimby_net_2";
    parallel.name = "平行线";
    assert(net.addSectionNet(parallel).success);
    assert(net.addSection(makeSec("ab2", parallel.id, "st_A", "st_B", SectionDirection::ForwardOnly)).success);
    assert(net.addSection(makeSec("bc2", parallel.id, "st_B", "st_C", SectionDirection::Bidirectional)).success);
    doc.trains.at("fast").route.sectionIds = {"ab2", "bc2"};
    assert(display().trainRuns.size() == 2 && analyze().empty());
}

void testConflictLevels() {
    ProjectDocument doc;
    buildMixedCorridorDoc(doc);
    const auto axis = DiagramService::buildAxisFromLine(doc.railwayNetwork, "line_main").value;
    DiagramRenderOptions opts;
    opts.checkHeadway = false;
    auto scan = [&] { return DiagramService::buildDisplayData(doc, axis, opts).conflicts; };
    auto conflicts = scan();
    assert(conflicts.size() == 1 && conflicts.front().reason == "同一物理区间对向占用冲突");
    doc.trains.erase("tr_rev");
    auto& next = doc.trains["next"];
    next = makeTimedTrain("next", "K103", "tt_exp", {"st_A", "st_B", "st_C"},
                          {"sec_AB_fwd", "sec_BC_bi"},
                          {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
                          8 * 3600 + 30, 180);
    auto& middle = next.schedule.records[1];
    middle.platform = doc.trains.at("tr_fwd").schedule.records[1].platform = "1";
    assert(scan().empty());
    opts.checkPlatformOverlap = true;
    conflicts = scan();
    assert(conflicts.size() == 1 && conflicts[0].isStationConflict && conflicts[0].hopIndex == 1);
    opts.checkPlatformOverlap = false;
    opts.checkHeadway = true;
    opts.safetyHeadwaySeconds = 31;
    conflicts = scan();
    assert(conflicts.size() == 2);
    for (const auto& c : conflicts)
        assert(!c.isStationConflict && c.reason == "同向追踪间隔不足");
    opts.safetyHeadwaySeconds = 30;
    assert(scan().empty());
    middle.arrivalTime->seconds -= 10;
    conflicts = scan();
    assert(conflicts.size() == 1 && conflicts[0].hopIndex == 0 && conflicts[0].reason == "同向追踪间隔不足");
    opts.checkHeadway = false;
    middle.arrivalTime->seconds -= 30;
    conflicts = scan();
    assert(conflicts.size() == 1 && conflicts[0].reason == "同一物理区间非法越行");
    assert(conflicts[0].startSeconds <= conflicts[0].endSeconds);
}

void testAxisModesAndOppositeTrackRule() {
    ProjectDocument doc;
    buildMixedCorridorDoc(doc);

    // 1. 按线路建轴 (ByLine: A -> B -> C)
    auto lineAxisRes = DiagramService::buildAxisFromLine(doc.railwayNetwork, "line_main");
    assert(lineAxisRes.success);
    const DiagramAxis& axis = lineAxisRes.value;
    assert(axis.occurrences.size() == 3);
    assert(!axis.hopIsBidirectionalSingleTrack[0]);  // A-B 是复线单向
    assert(axis.hopIsBidirectionalSingleTrack[1]);   // B-C 是双向单线
    assert(axis.oppositeSectionIds[0].size() == 1 &&
           axis.oppositeSectionIds[0][0] == "sec_BA_bwd");

    // 1a. 关闭“同时绘制对向车道”时：
    //     - tr_fwd (A->B->C) 完整绘制 (2 跳, 4 个时空点: A发, B到, B发, C到)
    //     - tr_rev (C->B->A) 仅绘制 B-C 双向单线段 (C发, B到)，绝不绘制 B-A 复线对向段！
    DiagramRenderOptions optsNoOpp;
    optsNoOpp.includeOppositeTrack = false;
    auto dispNoOpp = DiagramService::buildDisplayData(doc, axis, optsNoOpp);
    assert(dispNoOpp.trainRuns.size() == 2);

    const DiagramTrainRun* revRunNoOpp = nullptr;
    for (const auto& r : dispNoOpp.trainRuns) {
        if (r.trainId == "tr_rev") revRunNoOpp = &r;
    }
    assert(revRunNoOpp != nullptr);
    assert(revRunNoOpp->segments.size() == 1);
    assert(revRunNoOpp->segments[0].points.size() == 2);
    assert(revRunNoOpp->segments[0].points[0].stationIndex == 2);  // C
    assert(revRunNoOpp->segments[0].points[1].stationIndex == 1);  // B

    // 验证双向单线上的相向占用冲突被精确检测出来（tr_fwd 与 tr_rev 在 sec_BC_bi 时间重叠）
    assert(!dispNoOpp.conflicts.empty());
    assert(dispNoOpp.conflicts[0].sectionId == "sec_BC_bi");

    // 1b. 开启“同时绘制对向车道”时：tr_rev 完整绘制 C -> B -> A（2 跳全部命中）
    DiagramRenderOptions optsWithOpp;
    optsWithOpp.includeOppositeTrack = true;
    auto dispWithOpp = DiagramService::buildDisplayData(doc, axis, optsWithOpp);
    const DiagramTrainRun* revRunWithOpp = nullptr;
    for (const auto& r : dispWithOpp.trainRuns) {
        if (r.trainId == "tr_rev") revRunWithOpp = &r;
    }
    assert(revRunWithOpp != nullptr);
    assert(revRunWithOpp->segments.size() == 1);
    assert(revRunWithOpp->segments[0].points.size() == 4);  // C发, B到, B发, A到
    assert(revRunWithOpp->segments[0].points.front().stationIndex == 2);
    assert(revRunWithOpp->segments[0].points.back().stationIndex == 0);

    // 2. 倒置线路测试
    const DiagramAxis inv = DiagramService::invertAxis(doc.railwayNetwork, axis);
    assert(inv.inverted);
    assert(inv.occurrences[0].stationId == "st_C");
    assert(inv.occurrences[1].stationId == "st_B");
    assert(inv.occurrences[2].stationId == "st_A");
    assert(inv.sectionIds[0] == "sec_BC_bi");
    assert(inv.sectionIds[1] == "sec_BA_bwd");  // 自动切换到反向主区间！
    assert(inv.hopIsBidirectionalSingleTrack[0]);
    assert(!inv.hopIsBidirectionalSingleTrack[1]);

    // 倒置后关闭对向车道：tr_rev 完整绘制（现为正方向），tr_fwd 仅保留双向单线 BC 段！
    auto dispInvNoOpp = DiagramService::buildDisplayData(doc, inv, optsNoOpp);
    assert(dispInvNoOpp.stationRows[0].stationId == "st_C");
    assert(dispInvNoOpp.stationRows[2].stationId == "st_A");
    assert(dispInvNoOpp.timetableColumns.size() == 2);
    const DiagramTrainRun* fwdAfterInv = nullptr;
    for (const auto& r : dispInvNoOpp.trainRuns) {
        if (r.trainId == "tr_fwd") fwdAfterInv = &r;
    }
    assert(fwdAfterInv != nullptr);
    assert(fwdAfterInv->segments[0].points.size() == 2);  // 仅 A->B->C 中的 B->C 双向单线段

    // 二次倒置恢复原状
    const DiagramAxis restored = DiagramService::invertAxis(doc.railwayNetwork, inv);
    assert(!restored.inverted);
    assert(restored.occurrences[0].stationId == "st_A");
    assert(restored.sectionIds[0] == "sec_AB_fwd");

    // 3. 按车次绘制 (ByTrain) 与自定义起终点寻路 (CustomOriginDest)
    auto trainAxisRes = DiagramService::buildAxisFromTrain(doc.railwayNetwork, doc.trains.at("tr_rev"));
    assert(trainAxisRes.success);
    assert(trainAxisRes.value.occurrences.front().stationId == "st_C");
    assert(trainAxisRes.value.occurrences.back().stationId == "st_A");

    PathFinder::RouteRequest req;
    req.origin = "st_A";
    req.destination = "st_D";
    auto customRes = DiagramService::buildAxesFromCustomEndpoints(doc.railwayNetwork, req);
    assert(customRes.success && !customRes.value.empty());
    assert(customRes.value[0].occurrences.size() == 4);
    assert(customRes.value[0].occurrences.back().stationId == "st_D");
}

void testPerStationCustomScheduling() {
    ProjectDocument doc;
    buildMixedCorridorDoc(doc);

    PathFinder::RouteRequest req;
    req.origin = "st_A";
    req.destination = "st_D";
    auto candRes = RouteService::buildFromWaypoints(doc.railwayNetwork, req);
    assert(candRes.success);

    Train customTrain;
    customTrain.id = "tr_custom";
    customTrain.trainNumber = "G88";
    customTrain.trainTypeId = "tt_exp";
    customTrain.route = candRes.value.route;
    customTrain.schedule = TimetableService::initializeSchedule(
        doc, customTrain.route, customTrain.trainTypeId, ScheduleInitMode::AllStop, "sched_custom");

    TrainSchedulePlan plan = DiagramService::buildDefaultSchedulePlan(doc, customTrain);
    plan.anchorTime = ServiceTime{9 * 3600};
    plan.defaultDwellSeconds = 60;
    plan.stopAccelDecelPenaltySeconds = 20;
    plan.roundingSeconds = 30;

    // 自定义单站设置：B 站通过（Pass），C 站停车并设置定制停站 180 秒，C->D 覆盖运行时分 420 秒
    plan.stationRules[1].stopType = StopType::Pass;
    plan.stationRules[2].stopType = StopType::Stop;
    plan.stationRules[2].customDwellSeconds = 180;
    plan.stationRules[3].overrideRunTimeSeconds = 420;
    plan.stationRules[2].platform = "3";

    auto genRes = DiagramService::generateScheduleFromPlan(doc, customTrain, plan);
    assert(genRes.success);
    const auto& recs = genRes.value.records;
    assert(recs.size() == 4);

    // A: 09:00 发
    assert(!recs[0].arrivalTime.has_value());
    assert(recs[0].departureTime->seconds == 9 * 3600);
    // B: Pass（无到达时刻，出发记录通过时刻）
    assert(recs[1].stopType == StopType::Pass);
    assert(!recs[1].arrivalTime.has_value());
    assert(recs[1].departureTime.has_value());
    // C: Stop，停站时长应精确为 180 秒，站台为 "3"
    assert(recs[2].stopType == StopType::Stop);
    assert(recs[2].platform == "3");
    assert(recs[2].departureTime->seconds - recs[2].arrivalTime->seconds == 180);
    // C->D: 覆盖区间运行时分为 420 秒
    assert(recs[3].arrivalTime->seconds - recs[2].departureTime->seconds == 420);
    assert(!recs[3].departureTime.has_value());

    // 测试按终到时刻倒推
    plan.anchorByArrival = true;
    plan.anchorTime = ServiceTime{10 * 3600};
    auto backRes = DiagramService::generateScheduleFromPlan(doc, customTrain, plan);
    assert(backRes.success);
    assert(backRes.value.records.back().arrivalTime->seconds == 10 * 3600);
    assert(backRes.value.records[2].departureTime->seconds == 10 * 3600 - 420);
    assert(backRes.value.records[2].arrivalTime->seconds == 10 * 3600 - 420 - 180);
}

void testDiagramExcludesTemplateOnlyTrains() {
    ProjectDocument doc;
    doc.railwayNetwork.addStation(makeSt("A", "A"));
    doc.railwayNetwork.addStation(makeSt("B", "B"));
    SectionNet net1;
    net1.id = "net1";
    net1.name = "N1";
    doc.railwayNetwork.addSectionNet(net1);
    doc.railwayNetwork.addSection(makeSec("sec1", "net1", "A", "B", SectionDirection::Bidirectional, 300));

    TrainType tt;
    tt.id = "tt";
    tt.diaName = "G";
    tt.name = "HighSpeed";
    tt.color = "#FF0000";
    tt.defaultStopLevel = 1;
    tt.runTimeFactor = 1.0;
    doc.trainTypes.emplace(tt.id, tt);

    Train tmpl = makeTimedTrain("tr_tmpl", "G100", "tt", {"A", "B"}, {"sec1"},
                                {TraversalDirection::StartToEnd}, 28800, 300);
    tmpl.isTemplateOnly = true;
    doc.trains.emplace(tmpl.id, tmpl);

    Train realTr = makeTimedTrain("tr_real", "G101", "tt", {"A", "B"}, {"sec1"},
                                  {TraversalDirection::StartToEnd}, 32400, 300);
    realTr.isTemplateOnly = false;
    doc.trains.emplace(realTr.id, realTr);

    PathFinder::RouteRequest req;
    req.origin = "A";
    req.destination = "B";
    auto axesRes = DiagramService::buildAxesFromCustomEndpoints(doc.railwayNetwork, req);
    assert(axesRes.success && !axesRes.value.empty());

    auto disp = DiagramService::buildDisplayData(doc, axesRes.value.front());
    assert(disp.trainRuns.size() == 1);
    assert(disp.trainRuns[0].trainId == "tr_real");
    assert(disp.timetableColumns.size() == 1);
    assert(disp.timetableColumns[0].trainId == "tr_real");
}

void testUntimedPassSegmentDrawing() {
    ProjectDocument doc;
    doc.railwayNetwork.addStation(makeSt("A", "A站", 5));
    doc.railwayNetwork.addStation(makeSt("B", "B站", 1));
    doc.railwayNetwork.addStation(makeSt("C", "C站", 1));
    doc.railwayNetwork.addStation(makeSt("D", "D站", 5));

    // A-B (180s), B-C (360s, 双向单线), C-D (180s) -> 总基准时分 720s
    doc.railwayNetwork.addSection(
        makeSec("sec_AB", RailwayNetwork::kDefaultNetId, "A", "B", SectionDirection::Bidirectional, 180));
    doc.railwayNetwork.addSection(
        makeSec("sec_BC", RailwayNetwork::kDefaultNetId, "B", "C", SectionDirection::Bidirectional, 360));
    doc.railwayNetwork.addSection(
        makeSec("sec_CD", RailwayNetwork::kDefaultNetId, "C", "D", SectionDirection::Bidirectional, 180));

    TrainType tt;
    tt.id = "tt_exp";
    tt.diaName = "G";
    tt.name = "高铁";
    tt.color = "#DC2626";
    doc.trainTypes[tt.id] = tt;

    // 仅起终点 A(08:00 发) 与 D(08:12 到) 有时刻，中间 B、C 为无明确时刻的 StopType::Pass
    Train passTr;
    passTr.id = "tr_pass";
    passTr.trainNumber = "G1";
    passTr.trainTypeId = "tt_exp";
    passTr.route.occurrences = {{"o1", "A"}, {"o2", "B"}, {"o3", "C"}, {"o4", "D"}};
    passTr.route.sectionIds = {"sec_AB", "sec_BC", "sec_CD"};
    passTr.route.directions = {TraversalDirection::StartToEnd,
                               TraversalDirection::StartToEnd,
                               TraversalDirection::StartToEnd};
    passTr.schedule.id = "sched_pass";
    passTr.schedule.records = {
        {"o1", "A", std::nullopt, ServiceTime{28800}, StopType::Stop, ""},
        {"o2", "B", std::nullopt, std::nullopt, StopType::Pass, ""},
        {"o3", "C", std::nullopt, std::nullopt, StopType::Pass, ""},
        {"o4", "D", ServiceTime{29520}, std::nullopt, StopType::Stop, ""},
    };
    doc.trains.emplace(passTr.id, passTr);

    PathFinder::RouteRequest fullReq;
    fullReq.origin = "A";
    fullReq.destination = "D";
    auto fullAxes = DiagramService::buildAxesFromCustomEndpoints(doc.railwayNetwork, fullReq);
    assert(fullAxes.success && !fullAxes.value.empty());

    DiagramDisplayData fullDisp = DiagramService::buildDisplayData(doc, fullAxes.value.front());
    assert(fullDisp.trainRuns.size() == 1);
    assert(fullDisp.trainRuns[0].segments.size() == 1);
    const auto& pts = fullDisp.trainRuns[0].segments[0].points;
    assert(pts.size() == 4);
    assert(pts[0].timeSeconds == 28800);
    assert(pts[1].timeSeconds == 28980 && pts[1].stopType == StopType::Pass);
    assert(pts[2].timeSeconds == 29340 && pts[2].stopType == StopType::Pass);
    assert(pts[3].timeSeconds == 29520 && pts[3].stopType == StopType::Stop);
    // 原时刻表矩阵不得伪造无时间通过站的打印时刻
    assert(!fullDisp.timetableColumns[0].cells[1].departure.has_value());
    assert(!fullDisp.timetableColumns[0].cells[2].departure.has_value());

    // 在部分子轴 B -> C -> D 上（首锚点 A 不在当前轴内），仍可连续绘出 B->C->D
    PathFinder::RouteRequest subReq;
    subReq.origin = "B";
    subReq.destination = "D";
    auto subAxes = DiagramService::buildAxesFromCustomEndpoints(doc.railwayNetwork, subReq);
    assert(subAxes.success && !subAxes.value.empty());
    DiagramDisplayData subDisp = DiagramService::buildDisplayData(doc, subAxes.value.front());
    assert(subDisp.trainRuns.size() == 1);
    assert(subDisp.trainRuns[0].segments.size() == 1);
    assert(subDisp.trainRuns[0].segments[0].points.size() == 3);
    assert(subDisp.trainRuns[0].segments[0].points[0].timeSeconds == 28980);
    assert(subDisp.timetableColumns[0].sortTimeSeconds == 29520);

    // 在纯无时刻通过段子轴 B -> C 上（两端锚点 A、D 均不在轴内），仍可绘出 B->C 且排序键回退到有效插值时刻
    PathFinder::RouteRequest bcReq;
    bcReq.origin = "B";
    bcReq.destination = "C";
    auto bcAxes = DiagramService::buildAxesFromCustomEndpoints(doc.railwayNetwork, bcReq);
    assert(bcAxes.success && !bcAxes.value.empty());
    DiagramDisplayData bcDisp = DiagramService::buildDisplayData(doc, bcAxes.value.front());
    assert(bcDisp.trainRuns.size() == 1);
    assert(bcDisp.trainRuns[0].segments.size() == 1);
    assert(bcDisp.trainRuns[0].segments[0].points.size() == 2);
    assert(bcDisp.trainRuns[0].segments[0].points[0].timeSeconds == 28980);
    assert(bcDisp.trainRuns[0].segments[0].points[1].timeSeconds == 29340);
    assert(bcDisp.timetableColumns[0].sortTimeSeconds == 28980);

    // 对向列车在双向单线 B<->C 与无时间通过线段重叠，应检测出冲突
    Train oppTr = makeTimedTrain("tr_opp", "G2", "tt_exp", {"C", "B"}, {"sec_BC"},
                                 {TraversalDirection::EndToStart}, 29040, 180);
    doc.trains.emplace(oppTr.id, oppTr);
    DiagramDisplayData conflictDisp = DiagramService::buildDisplayData(doc, fullAxes.value.front());
    assert(!conflictDisp.conflicts.empty());
}

void testInactiveTailOnBranch() {
    ProjectDocument doc;
    auto& net = doc.railwayNetwork;
    for (const auto* id : {"A", "B", "C", "D", "E"}) net.addStation(makeSt(id, id, 5));
    for (std::string id : {"AB", "BC", "CD", "BE"})
        net.addSection(makeSec(id, RailwayNetwork::kDefaultNetId, id.substr(0, 1), id.substr(1),
                               SectionDirection::Bidirectional, 600));
    net.addLine(Line{"branch", "branch", {"A", "B", "E"}, {"AB", "BE"}, std::nullopt, {}});
    auto tr = makeTimedTrain("tail", "G1", "tt_local", {"A", "B", "C", "D"}, {"AB", "BC", "CD"},
                             {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd,
                              TraversalDirection::StartToEnd}, 28800, 600);
    for (int i : {2, 3}) {
        auto& rec = tr.schedule.records[i];
        rec.stopType = StopType::None;
        rec.arrivalTime.reset();
        rec.departureTime.reset();
    }
    doc.trains[tr.id] = tr;
    auto axis = DiagramService::buildAxisFromLine(net, "branch");
    assert(axis.success);
    auto data = DiagramService::buildDisplayData(doc, axis.value, DiagramRenderOptions{});
    assert(data.timetableColumns.size() == 1);
    const auto& col = data.timetableColumns.front();
    assert(col.destinationStationId == "B" && col.destinationStationName == "B");
    assert(col.spans.size() == 1 && col.spans.front().exitAxisRow == 1 &&
           !col.spans.front().endsOutsideAxis);
}

void testSignalBoxAndOuterEndpointSpans() {
    // 拓扑：Z - A - SB[信] - B - D，且 SB - C 支线
    ProjectDocument doc;
    doc.railwayNetwork.addStation(makeSt("Z", "外线始发Z", 5));
    doc.railwayNetwork.addStation(makeSt("A", "A站", 8));
    Station sb = makeSt("SB", "中继信号场", 0);
    sb.kind = StationKind::SignalBox;
    doc.railwayNetwork.addStation(sb);
    doc.railwayNetwork.addStation(makeSt("B", "B站", 8));
    doc.railwayNetwork.addStation(makeSt("C", "C支线站", 5));
    doc.railwayNetwork.addStation(makeSt("D", "外线终到D", 5));

    doc.railwayNetwork.addSection(
        makeSec("sec_ZA", RailwayNetwork::kDefaultNetId, "Z", "A", SectionDirection::Bidirectional, 300));
    doc.railwayNetwork.addSection(
        makeSec("sec_ASB", RailwayNetwork::kDefaultNetId, "A", "SB", SectionDirection::Bidirectional, 180));
    doc.railwayNetwork.addSection(
        makeSec("sec_SBB", RailwayNetwork::kDefaultNetId, "SB", "B", SectionDirection::Bidirectional, 180));
    doc.railwayNetwork.addSection(
        makeSec("sec_BD", RailwayNetwork::kDefaultNetId, "B", "D", SectionDirection::Bidirectional, 300));
    doc.railwayNetwork.addSection(
        makeSec("sec_SBC", RailwayNetwork::kDefaultNetId, "SB", "C", SectionDirection::Bidirectional, 240));

    Line mainAxisLine{"L_AXIS", "主轴", {"A", "SB", "B"}, {"sec_ASB", "sec_SBB"}, std::nullopt, {}};
    doc.railwayNetwork.addLine(mainAxisLine);

    TrainType tt;
    tt.id = "tt_g";
    tt.diaName = "G";
    tt.name = "高铁";
    tt.color = "#2563EB";
    doc.trainTypes[tt.id] = tt;

    // 1. 排图计划不可将 SB 设为停站
    Train planTrain;
    planTrain.id = "tr_plan";
    planTrain.trainNumber = "G10";
    planTrain.trainTypeId = "tt_g";
    planTrain.route.occurrences = {{"o1", "A"}, {"o2", "SB"}, {"o3", "B"}};
    planTrain.route.sectionIds = {"sec_ASB", "sec_SBB"};
    planTrain.route.directions = {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};
    TrainSchedulePlan plan = DiagramService::buildDefaultSchedulePlan(doc, planTrain);
    assert(plan.stationRules[1].stopType == StopType::Pass);
    DiagramService::applyStopPresetToPlan(doc, plan, 0, 0);  // 全停预设也必须保持 SB 为 Pass
    assert(plan.stationRules[1].stopType == StopType::Pass);
    plan.anchorTime = ServiceTime{36000};
    auto schedRes = DiagramService::generateScheduleFromPlan(doc, planTrain, plan);
    assert(schedRes.success);
    assert(schedRes.value.records[1].stopType == StopType::Pass);
    assert(!schedRes.value.records[1].arrivalTime.has_value());

    // 2. 四种外线进出表情形：
    // 情况 A + D: Z -> A -> SB -> B -> D (enterRow=0 startsOutside, exitRow=2 endsOutside)
    Train trAD = makeTimedTrain("tr_AD", "G101", "tt_g", {"Z", "A", "SB", "B", "D"},
                                {"sec_ZA", "sec_ASB", "sec_SBB", "sec_BD"},
                                {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd,
                                 TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
                                28800, 300);
    trAD.schedule.records[2].stopType = StopType::Pass;
    trAD.schedule.records[2].arrivalTime = std::nullopt;
    doc.trains[trAD.id] = trAD;

    // 情况 B: C -> SB -> B (enterRow=1 startsOutside, ends on axis at B)
    Train trCB = makeTimedTrain("tr_CB", "G102", "tt_g", {"C", "SB", "B"},
                                {"sec_SBC", "sec_SBB"},
                                {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
                                30000, 240);
    trCB.schedule.records[1].stopType = StopType::Pass;
    trCB.schedule.records[1].arrivalTime = std::nullopt;
    doc.trains[trCB.id] = trCB;

    // 情况 C: A -> SB -> C (starts on axis at A, exitRow=1 endsOutside)
    Train trAC = makeTimedTrain("tr_AC", "G103", "tt_g", {"A", "SB", "C"},
                                {"sec_ASB", "sec_SBC"},
                                {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
                                31200, 240);
    trAC.schedule.records[1].stopType = StopType::Pass;
    trAC.schedule.records[1].arrivalTime = std::nullopt;
    doc.trains[trAC.id] = trAC;

    auto axisRes = DiagramService::buildAxisFromLine(doc.railwayNetwork, "L_AXIS");
    assert(axisRes.success);
    DiagramRenderOptions opts;
    opts.showSignalBoxes = true;
    DiagramDisplayData disp = DiagramService::buildDisplayData(doc, axisRes.value, opts);
    assert(disp.stationRows.size() == 3);
    assert(!disp.stationRows[0].isSignalBox);
    assert(disp.stationRows[1].isSignalBox);
    assert(!disp.stationRows[2].isSignalBox);

    assert(disp.timetableColumns.size() == 3);
    // G101: Z->D
    const auto& colAD = disp.timetableColumns[0];
    assert(colAD.trainId == "tr_AD");
    assert(colAD.spans.size() == 1);
    assert(colAD.spans[0].enterAxisRow == 0 && colAD.spans[0].startsOutsideAxis);
    assert(colAD.spans[0].exitAxisRow == 2 && colAD.spans[0].endsOutsideAxis);
    assert(colAD.spans[0].originStationName == "外线始发Z");
    assert(colAD.spans[0].destinationStationName == "外线终到D");

    // G102: C->B
    const auto& colCB = disp.timetableColumns[1];
    assert(colCB.trainId == "tr_CB");
    assert(colCB.isPartialOnAxis);
    assert(colCB.spans.size() == 1);
    assert(colCB.spans[0].enterAxisRow == 1 && colCB.spans[0].startsOutsideAxis);
    assert(colCB.spans[0].exitAxisRow == 2 && !colCB.spans[0].endsOutsideAxis);

    // G103: A->C
    const auto& colAC = disp.timetableColumns[2];
    assert(colAC.trainId == "tr_AC");
    assert(colAC.isPartialOnAxis);
    assert(colAC.spans.size() == 1);
    assert(colAC.spans[0].enterAxisRow == 0 && !colAC.spans[0].startsOutsideAxis);
    assert(colAC.spans[0].exitAxisRow == 1 && colAC.spans[0].endsOutsideAxis);

    // 检查运行图线段起末端头标注派生
    auto findRun = [&](const TrainID& tid) -> const DiagramTrainRun* {
        for (const auto& r : disp.trainRuns) {
            if (r.trainId == tid) return &r;
        }
        return nullptr;
    };
    const auto* runAD = findRun("tr_AD");
    assert(runAD && runAD->segments.size() == 1);
    assert(runAD->segments[0].startsOutsideAxis && runAD->segments[0].originLabel == "外线始发Z");
    assert(runAD->segments[0].endsOutsideAxis && runAD->segments[0].destinationLabel == "外线终到D");

    const auto* runCB = findRun("tr_CB");
    assert(runCB && runCB->segments.size() == 1);
    assert(runCB->segments[0].startsOutsideAxis && !runCB->segments[0].endsOutsideAxis);

    // showSignalBoxes = false + proportionalY = false 仍保持索引对齐与均分插值
    DiagramRenderOptions hiddenOpts;
    hiddenOpts.showSignalBoxes = false;
    hiddenOpts.proportionalY = false;
    DiagramDisplayData hiddenDisp = DiagramService::buildDisplayData(doc, axisRes.value, hiddenOpts);
    assert(hiddenDisp.stationRows.size() == 3);
    assert(std::abs(hiddenDisp.stationRows[0].yNormalized - 0.0) < 1e-9);
    assert(std::abs(hiddenDisp.stationRows[1].yNormalized - 0.5) < 1e-9);
    assert(std::abs(hiddenDisp.stationRows[2].yNormalized - 1.0) < 1e-9);
    assert(hiddenDisp.stationRows[0].nextHopSectionId == "sec_ASB");
    assert(!hiddenDisp.stationRows[0].nextHopHasParallelNets);

    // 仅信号场后的物理区间可切换；折叠与倒置后仍须定位到同一段。
    auto& net = doc.railwayNetwork;
    assert(net.addSectionNet(SectionNet{"n2", "平行复线网 2"}).success);
    assert(net.addSection(makeSec("sec_BSB_2", "n2", "B", "SB",
                                  SectionDirection::BackwardOnly)).success);
    auto axis = axisRes.value;
    const auto expanded = DiagramService::buildDisplayData(doc, axis, opts);
    assert(!expanded.stationRows[0].nextHopHasParallelNets);
    assert(expanded.stationRows[1].nextHopHasParallelNets);
    assert(DiagramService::switchAxisAllParallelHopsToNet(net, axis, "n2") == 1);
    assert(axis.sectionIds == (std::vector<SectionID>{"sec_ASB", "sec_BSB_2"}));
    assert(axis.directions[1] == TraversalDirection::EndToStart);
    assert(!axis.hopIsBidirectionalSingleTrack[1] && axis.oppositeSectionIds[1].empty());
    const auto inverted = DiagramService::invertAxis(net, axis);
    for (const auto& view : {axis, inverted}) {
        const auto folded = DiagramService::buildDisplayData(doc, view, hiddenOpts);
        const auto& row = folded.stationRows.front();
        assert(row.nextHopSectionId == "sec_BSB_2");
        assert(row.nextHopHasParallelNets && row.nextHopSectionNetId == "n2");
        assert(row.nextHopSectionNetName == "平行复线网 2");
    }
    auto reverse = DiagramService::invertAxis(net, axisRes.value);
    assert(DiagramService::switchAxisHopSectionNet(net, reverse, 0, "n2"));
    assert(reverse.sectionIds == inverted.sectionIds && reverse.directions == inverted.directions);
    assert(DiagramService::switchAxisHopSectionNet(net, reverse, 0, RailwayNetwork::kDefaultNetId));
    assert(reverse.hopIsBidirectionalSingleTrack[0]);
}

void testParallelNetsSymmetryAndInvert() {
    ProjectDocument doc;
    auto& net = doc.railwayNetwork;
    assert(net.addStation(makeSt("st_A", "甲站", 5)).success);
    assert(net.addStation(makeSt("st_B", "乙站", 3)).success);
    assert(net.addStation(makeSt("st_C", "丙站", 5)).success);

    SectionNet net2;
    net2.id = "nimby_net_2";
    net2.name = "平行复线网2";
    assert(net.addSectionNet(net2).success);

    // 复复线走廊：DefaultNet 与 nimby_net_2 各自拥有正反向单向区间
    assert(net.addSection(makeSec("sec_def_AB", RailwayNetwork::kDefaultNetId, "st_A", "st_B",
                                  SectionDirection::ForwardOnly, 180))
               .success);
    assert(net.addSection(makeSec("sec_def_BA", RailwayNetwork::kDefaultNetId, "st_B", "st_A",
                                  SectionDirection::ForwardOnly, 180))
               .success);
    assert(net.addSection(makeSec("sec_def_BC", RailwayNetwork::kDefaultNetId, "st_B", "st_C",
                                  SectionDirection::ForwardOnly, 240))
               .success);
    assert(net.addSection(makeSec("sec_def_CB", RailwayNetwork::kDefaultNetId, "st_C", "st_B",
                                  SectionDirection::ForwardOnly, 240))
               .success);

    assert(net.addSection(makeSec("sec_n2_AB", "nimby_net_2", "st_A", "st_B",
                                  SectionDirection::ForwardOnly, 180))
               .success);
    assert(net.addSection(makeSec("sec_n2_BA", "nimby_net_2", "st_B", "st_A",
                                  SectionDirection::ForwardOnly, 180))
               .success);
    assert(net.addSection(makeSec("sec_n2_BC", "nimby_net_2", "st_B", "st_C",
                                  SectionDirection::ForwardOnly, 240))
               .success);
    assert(net.addSection(makeSec("sec_n2_CB", "nimby_net_2", "st_C", "st_B",
                                  SectionDirection::ForwardOnly, 240))
               .success);

    Line defLine;
    defLine.id = "line_quad_def";
    defLine.name = "默认网主线";
    defLine.stationIds = {"st_A", "st_B", "st_C"};
    defLine.sectionIds = {"sec_def_AB", "sec_def_BC"};
    assert(net.addLine(defLine).success);

    TrainType tt;
    tt.id = "tt_quad";
    tt.name = "快速";
    tt.diaName = "快";
    tt.color = "#2563EB";
    doc.trainTypes[tt.id] = tt;

    // DefaultNet 正/反向 2 趟车 + nimby_net_2 正/反向 2 趟车，共 4 趟车
    doc.trains["tr_def_fwd"] = makeTimedTrain(
        "tr_def_fwd", "D101", "tt_quad", {"st_A", "st_B", "st_C"},
        {"sec_def_AB", "sec_def_BC"},
        {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd}, 8 * 3600, 180);
    doc.trains["tr_def_rev"] = makeTimedTrain(
        "tr_def_rev", "D102", "tt_quad", {"st_C", "st_B", "st_A"},
        {"sec_def_CB", "sec_def_BA"},
        {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd}, 8 * 3600 + 300, 180);
    doc.trains["tr_n2_fwd"] = makeTimedTrain(
        "tr_n2_fwd", "C201", "tt_quad", {"st_A", "st_B", "st_C"},
        {"sec_n2_AB", "sec_n2_BC"},
        {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd}, 9 * 3600, 180);
    doc.trains["tr_n2_rev"] = makeTimedTrain(
        "tr_n2_rev", "C202", "tt_quad", {"st_C", "st_B", "st_A"},
        {"sec_n2_CB", "sec_n2_BA"},
        {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd}, 9 * 3600 + 300, 180);

    auto axisRes = DiagramService::buildAxisFromLine(net, "line_quad_def");
    assert(axisRes.success);
    const DiagramAxis& axis = axisRes.value;

    // oppositeSectionIds 仅包含同网对向区间，绝不混入 nimby_net_2
    assert(axis.oppositeSectionIds.size() == 2);
    assert(axis.oppositeSectionIds[0] == std::vector<SectionID>{"sec_def_BA"});
    assert(axis.oppositeSectionIds[1] == std::vector<SectionID>{"sec_def_CB"});

    auto hasTrain = [](const DiagramDisplayData& d, const TrainID& tid) {
        for (const auto& r : d.trainRuns) {
            if (r.trainId == tid) return true;
        }
        return false;
    };

    // 1. includeOtherParallelNets == false：仅显示 DefaultNet 正/反向 2 趟车（正反向严格对称，绝不漏出 nimby_net_2 反向车）
    DiagramRenderOptions optsOwnNet;
    optsOwnNet.includeOppositeTrack = true;
    optsOwnNet.includeOtherParallelNets = false;
    auto dispOwn = DiagramService::buildDisplayData(doc, axis, optsOwnNet);
    assert(dispOwn.trainRuns.size() == 2);
    assert(hasTrain(dispOwn, "tr_def_fwd"));
    assert(hasTrain(dispOwn, "tr_def_rev"));
    assert(!hasTrain(dispOwn, "tr_n2_fwd"));
    assert(!hasTrain(dispOwn, "tr_n2_rev"));

    // 2. includeOtherParallelNets == true：正/反向全部 4 趟车完整显示
    DiagramRenderOptions optsAllNets;
    optsAllNets.includeOppositeTrack = true;
    optsAllNets.includeOtherParallelNets = true;
    auto dispAll = DiagramService::buildDisplayData(doc, axis, optsAllNets);
    assert(dispAll.trainRuns.size() == 4);
    assert(hasTrain(dispAll, "tr_def_fwd"));
    assert(hasTrain(dispAll, "tr_def_rev"));
    assert(hasTrain(dispAll, "tr_n2_fwd"));
    assert(hasTrain(dispAll, "tr_n2_rev"));
    for (const auto& r : dispAll.trainRuns) {
        assert(r.segments.size() == 1);
        assert(r.segments[0].points.size() == 4);
    }

    // 3. 倒置纵轴后仍严格对称：关闭平行网仅 2 趟 DefaultNet，开启平行网全部 4 趟完整显示
    const DiagramAxis inv = DiagramService::invertAxis(net, axis);
    assert(inv.sectionIds == (std::vector<SectionID>{"sec_def_CB", "sec_def_BA"}));
    assert(inv.oppositeSectionIds.size() == 2);
    assert(inv.oppositeSectionIds[0] == std::vector<SectionID>{"sec_def_BC"});
    assert(inv.oppositeSectionIds[1] == std::vector<SectionID>{"sec_def_AB"});

    auto dispInvOwn = DiagramService::buildDisplayData(doc, inv, optsOwnNet);
    assert(dispInvOwn.trainRuns.size() == 2);
    assert(hasTrain(dispInvOwn, "tr_def_fwd"));
    assert(hasTrain(dispInvOwn, "tr_def_rev"));
    assert(!hasTrain(dispInvOwn, "tr_n2_fwd"));
    assert(!hasTrain(dispInvOwn, "tr_n2_rev"));

    auto dispInvAll = DiagramService::buildDisplayData(doc, inv, optsAllNets);
    assert(dispInvAll.trainRuns.size() == 4);
    assert(hasTrain(dispInvAll, "tr_def_fwd"));
    assert(hasTrain(dispInvAll, "tr_def_rev"));
    assert(hasTrain(dispInvAll, "tr_n2_fwd"));
    assert(hasTrain(dispInvAll, "tr_n2_rev"));
    for (const auto& r : dispInvAll.trainRuns) {
        assert(r.segments.size() == 1);
        assert(r.segments[0].points.size() == 4);
    }

    const auto& first = dispOwn.stationRows.front();
    assert(first.nextHopSectionId == "sec_def_AB" && first.nextHopHasParallelNets);
    assert(first.nextHopSectionNetId == RailwayNetwork::kDefaultNetId);
    assert(first.nextHopSectionNetName == RailwayNetwork::kDefaultNetName);
    assert(dispOwn.stationRows.back().nextHopSectionNetId.empty());
    assert(!dispOwn.stationRows.back().nextHopHasParallelNets);

    auto switched = axis;
    assert(!DiagramService::switchAxisHopSectionNet(net, switched, 2, net2.id));
    assert(!DiagramService::switchAxisHopSectionNet(net, switched, 0, "missing"));
    assert(DiagramService::switchAxisHopSectionNet(net, switched, 0, net2.id));
    assert(switched.sectionIds == (std::vector<SectionID>{"sec_n2_AB", "sec_def_BC"}));
    assert(switched.oppositeSectionIds[0] == std::vector<SectionID>{"sec_n2_BA"});
    assert(switched.oppositeSectionIds[1] == axis.oppositeSectionIds[1]);
    const auto mixedInv = DiagramService::invertAxis(net, switched);
    assert(mixedInv.sectionIds == (std::vector<SectionID>{"sec_def_CB", "sec_n2_BA"}));
    const auto mixedRows = DiagramService::buildDisplayData(doc, mixedInv).stationRows;
    assert(mixedRows[0].nextHopSectionNetId == RailwayNetwork::kDefaultNetId);
    assert(mixedRows[1].nextHopSectionNetId == net2.id);
    assert(DiagramService::switchAxisAllParallelHopsToNet(net, switched, net2.id) == 1);
    assert(DiagramService::switchAxisAllParallelHopsToNet(net, switched, net2.id) == 0);
    const auto inv2 = DiagramService::invertAxis(net, switched);
    assert(inv2.sectionIds == (std::vector<SectionID>{"sec_n2_CB", "sec_n2_BA"}));
    for (const auto& view : {switched, inv2}) {
        const auto data = DiagramService::buildDisplayData(doc, view, optsOwnNet);
        assert(data.trainRuns.size() == 2 && data.timetableColumns.size() == 2);
        assert(hasTrain(data, "tr_n2_fwd") && hasTrain(data, "tr_n2_rev"));
        assert(data.stationRows.front().nextHopSectionNetName == net2.name);
        assert(data.stationRows.front().nextHopSectionId == view.sectionIds.front());
        assert(data.stationRows.front().nextHopHasParallelNets);
    }
    assert(DiagramService::switchAxisAllParallelHopsToNet(net, switched, RailwayNetwork::kDefaultNetId) == 2);
    assert(switched.sectionIds == axis.sectionIds && switched.oppositeSectionIds == axis.oppositeSectionIds);

    // 指定偏好后，默认网衔接段不阻断寻路，也不应覆盖后续平行走廊的偏好。
    assert(net.addStation(makeSt("st_Z", "接入站")).success);
    assert(net.addSection(makeSec("sec_ZA", RailwayNetwork::kDefaultNetId, "st_Z", "st_A",
                                  SectionDirection::Bidirectional)).success);
    PathFinder::RouteRequest req;
    req.origin = "st_Z";
    req.destination = "st_C";
    req.constraints.preferredNets.push_back(net2.id);
    const auto axes = DiagramService::buildAxesFromCustomEndpoints(net, req);
    assert(axes.success && !axes.value.empty());
    assert(axes.value.front().sectionIds ==
           (std::vector<SectionID>{"sec_ZA", "sec_n2_AB", "sec_n2_BC"}));
}

void testDepotVisibilityMatrixAndSchedulePlanPreset() {
    ProjectDocument doc;
    auto& net = doc.railwayNetwork;
    assert(net.addSectionNet({"net_alt", "辅线网", true, false}).success);

    assert(net.addStation(makeSt("st_A", "甲站", 5)).success);
    Station sb = makeSt("sb_1", "一号信号场", 0);
    sb.kind = StationKind::SignalBox;
    assert(net.addStation(sb).success);

    Station dep = makeSt("dep_1", "甲车辆段", 8);
    dep.kind = StationKind::Depot;
    dep.yard.layers = {{"L0", "存车场", 0, ""}};
    dep.yard.tracks = {
        {"T_store", "L0", "1", "存车1", 0, {false, false, true, true}},
        {"T_pass", "L0", "2", "通过线", 1, {false, true, false, false}},
    };
    assert(net.addStation(dep).success);
    assert(net.addStation(makeSt("st_B", "乙站", 5)).success);

    // Run times: A->SB = 120s, SB->D = 180s, D->B = 300s (total 600s)
    assert(net.addSection(makeSec("s_a_sb", RailwayNetwork::kDefaultNetId, "st_A", "sb_1",
                                  SectionDirection::Bidirectional, 120)).success);
    assert(net.addSection(makeSec("s_sb_d", RailwayNetwork::kDefaultNetId, "sb_1", "dep_1",
                                  SectionDirection::Bidirectional, 180)).success);
    assert(net.addSection(makeSec("s_sb_d_alt", "net_alt", "sb_1", "dep_1",
                                  SectionDirection::Bidirectional, 180)).success);
    assert(net.addSection(makeSec("s_d_b", RailwayNetwork::kDefaultNetId, "dep_1", "st_B",
                                  SectionDirection::Bidirectional, 300)).success);

    dep.yard.attachments = {{"s_sb_d", "L0", StationThroatSide::Left, 0},
                            {"s_d_b", "L0", StationThroatSide::Right, 0}};
    dep.yard.links = {
        {"s_sb_d", "T_store", StationThroatSide::Left},
        {"s_d_b", "T_store", StationThroatSide::Right},
        {"s_sb_d", "T_pass", StationThroatSide::Left},
        {"s_d_b", "T_pass", StationThroatSide::Right},
    };
    assert(net.updateStation(dep).success);

    Line line;
    line.id = "L_dep";
    line.name = "含库干线";
    line.stationIds = {"st_A", "sb_1", "dep_1", "st_B"};
    line.sectionIds = {"s_a_sb", "s_sb_d", "s_d_b"};
    assert(net.addLine(line).success);

    auto axisRes = DiagramService::buildAxisFromLine(net, "L_dep");
    assert(axisRes.success);
    const DiagramAxis& axis = axisRes.value;

    auto near = [](double a, double b) { return std::abs(a - b) < 1e-6; };

    // 1. All 4 combinations of (showSignalBoxes, showDepots) in equal-spacing & proportional modes
    // 1a. (true, true)
    {
        DiagramRenderOptions eqOpts;
        eqOpts.proportionalY = false;
        eqOpts.showSignalBoxes = true;
        eqOpts.showDepots = true;
        auto dEq = DiagramService::buildDisplayData(doc, axis, eqOpts);
        assert(dEq.stationRows.size() == 4);
        assert(!dEq.stationRows[0].isSignalBox && !dEq.stationRows[0].isDepot);
        assert(dEq.stationRows[1].isSignalBox && !dEq.stationRows[1].isDepot);
        assert(!dEq.stationRows[2].isSignalBox && dEq.stationRows[2].isDepot);
        assert(near(dEq.stationRows[0].yNormalized, 0.0));
        assert(near(dEq.stationRows[1].yNormalized, 1.0 / 3.0));
        assert(near(dEq.stationRows[2].yNormalized, 2.0 / 3.0));
        assert(near(dEq.stationRows[3].yNormalized, 1.0));
    }
    // 1b. (false, true): visible = {0, 2, 3} -> y = {0, 0.2, 0.5, 1.0}
    {
        DiagramRenderOptions opts;
        opts.proportionalY = false;
        opts.showSignalBoxes = false;
        opts.showDepots = true;
        auto d = DiagramService::buildDisplayData(doc, axis, opts);
        assert(d.stationRows.size() == 4);
        assert(near(d.stationRows[0].yNormalized, 0.0));
        assert(near(d.stationRows[1].yNormalized, 0.5 * (120.0 / 300.0)));
        assert(near(d.stationRows[2].yNormalized, 0.5));
        assert(near(d.stationRows[3].yNormalized, 1.0));
        assert(d.stationRows[0].nextHopHasParallelNets);
        assert(d.stationRows[0].nextHopSectionId == "s_sb_d");
    }
    // 1c. (true, false): visible = {0, 1, 3} -> y = {0, 0.5, 0.5 + 0.5*(180/480), 1.0}
    {
        DiagramRenderOptions opts;
        opts.proportionalY = false;
        opts.showSignalBoxes = true;
        opts.showDepots = false;
        auto d = DiagramService::buildDisplayData(doc, axis, opts);
        assert(d.stationRows.size() == 4);
        assert(near(d.stationRows[0].yNormalized, 0.0));
        assert(near(d.stationRows[1].yNormalized, 0.5));
        assert(near(d.stationRows[2].yNormalized, 0.5 + 0.5 * (180.0 / 480.0)));
        assert(near(d.stationRows[3].yNormalized, 1.0));
    }
    // 1d. (false, false): consecutive hidden SB + Depot -> visible = {0, 3} -> interpolated across 600s
    {
        DiagramRenderOptions opts;
        opts.proportionalY = false;
        opts.showSignalBoxes = false;
        opts.showDepots = false;
        auto d = DiagramService::buildDisplayData(doc, axis, opts);
        assert(d.stationRows.size() == 4);
        assert(near(d.stationRows[0].yNormalized, 0.0));
        assert(near(d.stationRows[1].yNormalized, 120.0 / 600.0));
        assert(near(d.stationRows[2].yNormalized, 300.0 / 600.0));
        assert(near(d.stationRows[3].yNormalized, 1.0));
        assert(d.stationRows[0].nextHopHasParallelNets);
        assert(d.stationRows[0].nextHopSectionId == "s_sb_d");

        opts.proportionalY = true;
        auto dProp = DiagramService::buildDisplayData(doc, axis, opts);
        assert(near(dProp.stationRows[1].yNormalized, 120.0 / 600.0));
        assert(near(dProp.stationRows[2].yNormalized, 300.0 / 600.0));
    }

    // 2. Schedule plan & stop presets: never auto-stop intermediate Depot, keep explicit operational Stop + trackId
    TrainType tt;
    tt.id = "tt_local";
    tt.name = "各停";
    tt.diaName = "各";
    tt.defaultStopLevel = 0;
    doc.trainTypes[tt.id] = tt;

    Train tr;
    tr.id = "tr_plan";
    tr.trainNumber = "K88";
    tr.trainTypeId = "tt_local";
    tr.route.occurrences = {{"o0", "st_A"}, {"o1", "sb_1"}, {"o2", "dep_1"}, {"o3", "st_B"}};
    tr.route.sectionIds = {"s_a_sb", "s_sb_d", "s_d_b"};
    tr.route.directions.assign(3, TraversalDirection::StartToEnd);

    // Empty schedule -> default plan sets intermediate Depot to Pass
    auto plan = DiagramService::buildDefaultSchedulePlan(doc, tr);
    assert(plan.stationRules[0].stopType == StopType::Stop);
    assert(plan.stationRules[1].stopType == StopType::Pass);
    assert(plan.stationRules[2].stopType == StopType::Pass);
    assert(plan.stationRules[3].stopType == StopType::Stop);

    // Apply all-stop (0) and level-based (1/2) presets -> intermediate Depot stays Pass!
    for (int preset : {0, 1, 2, 3}) {
        DiagramService::applyStopPresetToPlan(doc, plan, preset, 0);
        assert(plan.stationRules[2].stopType == StopType::Pass);
    }

    // User explicitly sets operational Stop + trackId on intermediate Depot -> preserved!
    tr.schedule.id = "sc_plan";
    tr.schedule.records = {
        {"o0", "st_A", {}, ServiceTime(28800), StopType::Stop, ""},
        {"o1", "sb_1", {}, ServiceTime(28920), StopType::Pass, ""},
        {"o2", "dep_1", ServiceTime(29100), ServiceTime(29220), StopType::Stop, "1", "T_store"},
        {"o3", "st_B", ServiceTime(29520), {}, StopType::Stop, ""},
    };
    auto explicitPlan = DiagramService::buildDefaultSchedulePlan(doc, tr);
    assert(explicitPlan.stationRules[2].stopType == StopType::Stop);
    assert(explicitPlan.stationRules[2].trackId == std::optional<StationTrackID>("T_store"));
    auto genRes = DiagramService::generateScheduleFromPlan(doc, tr, explicitPlan);
    assert(genRes.success);
    assert(genRes.value.records[2].stopType == StopType::Stop);
    assert(genRes.value.records[2].trackId == std::optional<StationTrackID>("T_store"));
}

}  // namespace

int main() {
    testDepotVisibilityMatrixAndSchedulePlanPreset();
    testRelatedTrains();
    testConflictLevels();
    testAxisModesAndOppositeTrackRule();
    testPerStationCustomScheduling();
    testDiagramExcludesTemplateOnlyTrains();
    testUntimedPassSegmentDrawing();
    testInactiveTailOnBranch();
    testSignalBoxAndOuterEndpointSpans();
    testParallelNetsSymmetryAndInvert();
    std::cout << "DiagramServiceTests: ALL PASSED\n";
    return 0;
}
