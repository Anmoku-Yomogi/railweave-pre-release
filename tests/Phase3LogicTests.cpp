#include "core/Data.h"
#include "logic/DiagramService.h"
#include "logic/PathFinder.h"
#include "logic/RouteService.h"

#include <cassert>
#include <chrono>
#include <iostream>
#include <string>
#include <unordered_set>
#include <vector>

using namespace railweave::core;
using namespace railweave::logic;

namespace {

void addStationChecked(RailwayNetwork& net, const std::string& id, const std::string& name, int level = 5) {
    auto res = net.addStation(Station{id, name, id, level, ""});
    assert(res.success);
}

void addNetChecked(RailwayNetwork& net, const std::string& id, const std::string& name, bool isDoubleLine) {
    SectionNet sn;
    sn.id = id;
    sn.name = name;
    sn.isDoubleLine = isDoubleLine;
    sn.isDefault = false;
    auto res = net.addSectionNet(sn);
    assert(res.success);
}

void addSectionChecked(RailwayNetwork& net,
                       const std::string& id,
                       const std::string& from,
                       const std::string& to,
                       SectionDirection dir,
                       const std::string& netId = RailwayNetwork::kDefaultNetId) {
    Section sec;
    sec.id = id;
    sec.name = id;
    sec.startStationId = from;
    sec.endStationId = to;
    sec.direction = dir;
    sec.sectionNetId = netId;
    sec.baseRunTime = Duration(600);  // Deliberately distinct or uniform; PathFinder must ignore it
    auto res = net.addSection(sec);
    assert(res.success);
}

std::vector<StationID> extractStations(const TrainRoute& route) {
    std::vector<StationID> out;
    out.reserve(route.occurrences.size());
    for (const auto& occ : route.occurrences) {
        out.push_back(occ.stationId);
    }
    return out;
}

void assertRouteValidNoBlocking(const RailwayNetwork& net,
                               const TrainRoute& route,
                               const std::unordered_set<OccurrenceID>& turnbacks = {}) {
    auto vrs = RouteService::validateRoute(net, route, turnbacks);
    for (const auto& vr : vrs) {
        assert(vr.severity != ValidationSeverity::Basic &&
               vr.severity != ValidationSeverity::Structural);
    }
}

void testSingleAndDoubleTrackAndTieBreaking() {
    RailwayNetwork net;
    addNetChecked(net, "net_fast", "快线网", true);
    addNetChecked(net, "net_local", "普线网", true);
    addNetChecked(net, "net_single", "单线网", false);

    addStationChecked(net, "A", "Station A");
    addStationChecked(net, "B", "Station B");
    addStationChecked(net, "C", "Station C");
    addStationChecked(net, "D", "Station D");

    // Parallel sections A-B: one in net_local, one in net_fast
    addSectionChecked(net, "sec_ab_local", "A", "B", SectionDirection::Bidirectional, "net_local");
    addSectionChecked(net, "sec_ab_fast", "A", "B", SectionDirection::Bidirectional, "net_fast");

    // Parallel sections B-C: one in net_local, one in net_fast
    addSectionChecked(net, "sec_bc_local", "B", "C", SectionDirection::Bidirectional, "net_local");
    addSectionChecked(net, "sec_bc_fast", "B", "C", SectionDirection::Bidirectional, "net_fast");

    // Single-track section C-D (with huge baseRunTime to prove PathFinder ignores weights)
    Section secCD;
    secCD.id = "sec_cd";
    secCD.name = "CD";
    secCD.startStationId = "C";
    secCD.endStationId = "D";
    secCD.direction = SectionDirection::Bidirectional;
    secCD.sectionNetId = "net_single";
    secCD.baseRunTime = Duration(999999);
    assert(net.addSection(secCD).success);

    // 1) Without preferredNets: lexicographically smallest sectionId wins on hop 0 ("sec_ab_fast"),
    //    then hop 1 prefers same net as prev ("net_fast" -> "sec_bc_fast").
    PathFinder::RouteRequest req;
    req.origin = "A";
    req.destination = "D";
    auto res1 = PathFinder::findRoutes(net, req);
    assert(res1.success);
    assert(res1.value.size() == 1);  // Parallel edges deduplicated by station sequence!
    const auto& c1 = res1.value[0];
    assert((extractStations(c1.route) == std::vector<StationID>{"A", "B", "C", "D"}));
    assert(c1.totalHops == 3);
    assert(c1.route.sectionIds[0] == "sec_ab_fast");
    assert(c1.route.sectionIds[1] == "sec_bc_fast");
    assert(c1.route.sectionIds[2] == "sec_cd");
    assert(c1.hopHasAlternatives == (std::vector<bool>{true, true, false}));
    assert(c1.occurrenceIsAutoFilled == (std::vector<bool>{false, true, true, false}));
    assertRouteValidNoBlocking(net, c1.route);

    // 2) With preferredNets = {"net_local"}: chooses net_local on both A-B and B-C
    req.constraints.preferredNets = {"net_local"};
    auto res2 = PathFinder::findRoutes(net, req);
    assert(res2.success);
    assert(res2.value[0].route.sectionIds[0] == "sec_ab_local");
    assert(res2.value[0].route.sectionIds[1] == "sec_bc_local");

    // 3) Same net continuity: force sec_ab_local via requiredSectionId on via B without preferredNets
    req.constraints.preferredNets.clear();
    req.vias = {WaypointItem{"B", ViaKind::Mandatory, std::string("sec_ab_local")}};
    auto res3 = PathFinder::findRoutes(net, req);
    assert(res3.success);
    assert(res3.value[0].route.sectionIds[0] == "sec_ab_local");
    // Hop 1 should prefer same net ("net_local") over lexicographical ("sec_bc_fast")!
    assert(res3.value[0].route.sectionIds[1] == "sec_bc_local");
    assert(res3.value[0].occurrenceIsAutoFilled == (std::vector<bool>{false, false, true, false}));

    // 4) Unweighted BFS vs baseRunTime: add shortcut A->D with baseRunTime=100000, still wins as 1 hop
    Section shortcut;
    shortcut.id = "sec_ad_slow";
    shortcut.name = "AD";
    shortcut.startStationId = "A";
    shortcut.endStationId = "D";
    shortcut.direction = SectionDirection::ForwardOnly;
    shortcut.sectionNetId = RailwayNetwork::kDefaultNetId;
    shortcut.baseRunTime = Duration(100000);
    assert(net.addSection(shortcut).success);

    PathFinder::RouteRequest reqDirect{"A", {}, "D", {}, false, false, 5, 500};
    auto res4 = PathFinder::findRoutes(net, reqDirect);
    assert(res4.success);
    assert(res4.value.size() == 2);  // [A, D] (1 hop) and [A, B, C, D] (3 hops)
    assert(res4.value[0].totalHops == 1);
    assert(res4.value[1].totalHops == 3);
}

void testRoundTripLoopAndTriangleAndBranches() {
    // Dead-end single-track cannot form a loop
    {
        RailwayNetwork deadEnd;
        addStationChecked(deadEnd, "S0", "S0");
        addStationChecked(deadEnd, "S1", "S1");
        addSectionChecked(deadEnd, "e01", "S0", "S1", SectionDirection::Bidirectional);

        PathFinder::RouteRequest req;
        req.origin = "S0";
        req.destination = "S0";
        req.allowRoundTripLoop = true;
        auto res = PathFinder::findRoutes(deadEnd, req);
        assert(!res.success);
    }

    // Double-track 2-hop loop S0 -> S1 -> S0 using distinct parallel tracks
    {
        RailwayNetwork dbl;
        addStationChecked(dbl, "S0", "S0");
        addStationChecked(dbl, "S1", "S1");
        addSectionChecked(dbl, "e_down", "S0", "S1", SectionDirection::ForwardOnly);
        addSectionChecked(dbl, "e_up", "S1", "S0", SectionDirection::ForwardOnly);

        PathFinder::RouteRequest req;
        req.origin = "S0";
        req.destination = "S0";
        req.allowRoundTripLoop = true;
        auto res = PathFinder::findRoutes(dbl, req);
        assert(res.success);
        assert(res.value.size() == 1);
        assert((extractStations(res.value[0].route) == std::vector<StationID>{"S0", "S1", "S0"}));
        assert(res.value[0].route.sectionIds[0] == "e_down");
        assert(res.value[0].route.sectionIds[1] == "e_up");
        assertRouteValidNoBlocking(dbl, res.value[0].route);
    }

    // Triangle loop + branch turnback
    {
        RailwayNetwork tri;
        addStationChecked(tri, "A", "A");
        addStationChecked(tri, "B", "B");
        addStationChecked(tri, "C", "C");
        addStationChecked(tri, "D", "D");
        addSectionChecked(tri, "ab", "A", "B", SectionDirection::Bidirectional);
        addSectionChecked(tri, "bc", "B", "C", SectionDirection::Bidirectional);
        addSectionChecked(tri, "ca", "C", "A", SectionDirection::Bidirectional);
        addSectionChecked(tri, "cd", "C", "D", SectionDirection::Bidirectional);

        // Round-trip loop on triangle
        PathFinder::RouteRequest loopReq;
        loopReq.origin = "A";
        loopReq.destination = "A";
        loopReq.allowRoundTripLoop = true;
        auto loopRes = PathFinder::findRoutes(tri, loopReq);
        assert(loopRes.success);
        assert(loopRes.value.size() == 2);  // A-B-C-A and A-C-B-A
        assert(loopRes.value[0].totalHops == 3);
        assert(loopRes.value[1].totalHops == 3);
        assertRouteValidNoBlocking(tri, loopRes.value[0].route);

        // Branch reversal with explicit Turnback at D: A -> C -> D(turnback) -> B
        PathFinder::RouteRequest tbReq;
        tbReq.origin = "A";
        tbReq.vias = {WaypointItem{"D", ViaKind::Turnback, std::nullopt}};
        tbReq.destination = "B";
        auto tbRes = PathFinder::findRoutes(tri, tbReq);
        assert(tbRes.success);
        const auto& cand = tbRes.value[0];
        assert((extractStations(cand.route) == std::vector<StationID>{"A", "C", "D", "C", "B"}));
        assert(cand.turnbackIndices == std::vector<std::size_t>{2});
        std::unordered_set<OccurrenceID> tbOccs{cand.route.occurrences[2].occurrenceId};
        // With turnbackOccs passed, UNMARKED_TURNBACK warning is suppressed
        auto vrs = RouteService::validateRoute(tri, cand.route, tbOccs);
        for (const auto& vr : vrs) {
            assert(vr.errorCode != "UNMARKED_TURNBACK");
        }
        // Without turnbackOccs, C->D->C triggers UNMARKED_TURNBACK warning
        auto vrsWarn = RouteService::validateRoute(tri, cand.route);
        bool sawTurnbackWarn = false;
        for (const auto& vr : vrsWarn) {
            if (vr.errorCode == "UNMARKED_TURNBACK") {
                sawTurnbackWarn = true;
            }
        }
        assert(sawTurnbackWarn);
    }
}

void testYenDeduplicationAndKWayMerge() {
    RailwayNetwork net;
    addNetChecked(net, "net_alt", "ParallelNet", true);
    for (const char* id : {"S0", "S1", "S2", "S3", "S4", "S5"}) {
        addStationChecked(net, id, id);
    }
    // S0 -> S3 has multiple paths:
    // 2 hops: S0 - S1 - S3 (with 2 parallel tracks on S0-S1 in distinct SectionNets!)
    // 2 hops: S0 - S2 - S3
    // 3 hops: S0 - S1 - S4 - S3
    // 4 hops: S0 - S2 - S4 - S5 - S3
    addSectionChecked(net, "e01_a", "S0", "S1", SectionDirection::Bidirectional);
    addSectionChecked(net, "e01_b", "S0", "S1", SectionDirection::Bidirectional, "net_alt");
    addSectionChecked(net, "e13", "S1", "S3", SectionDirection::Bidirectional);
    addSectionChecked(net, "e02", "S0", "S2", SectionDirection::Bidirectional);
    addSectionChecked(net, "e23", "S2", "S3", SectionDirection::Bidirectional);
    addSectionChecked(net, "e14", "S1", "S4", SectionDirection::Bidirectional);
    addSectionChecked(net, "e43", "S4", "S3", SectionDirection::Bidirectional);
    addSectionChecked(net, "e24", "S2", "S4", SectionDirection::Bidirectional);
    addSectionChecked(net, "e45", "S4", "S5", SectionDirection::Bidirectional);
    addSectionChecked(net, "e53", "S5", "S3", SectionDirection::Bidirectional);

    PathFinder::RouteRequest req;
    req.origin = "S0";
    req.destination = "S3";
    req.maxCandidates = 5;
    auto res = PathFinder::findRoutes(net, req);
    assert(res.success);
    assert(res.value.size() == 5);

    // Every candidate must have a distinct station sequence (e01_a/e01_b do not consume slots!)
    std::unordered_set<std::string> seenSeqs;
    for (std::size_t i = 0; i < res.value.size(); ++i) {
        std::string key;
        for (const auto& st : extractStations(res.value[i].route)) {
            key += st + ",";
        }
        assert(seenSeqs.insert(key).second);
        if (i > 0) {
            assert(res.value[i].totalHops >= res.value[i - 1].totalHops);
        }
    }
    assert(res.value[0].totalHops == 2);
    assert(res.value[1].totalHops == 2);
    assert(res.value[2].totalHops == 3);
    assert(res.value[3].totalHops == 3);
    assert(res.value[4].totalHops == 4);

    // Multi-segment K-way merge test: S0 -> via S3 -> S5
    PathFinder::RouteRequest multiReq;
    multiReq.origin = "S0";
    multiReq.vias = {WaypointItem{"S3", ViaKind::Mandatory, std::nullopt}};
    multiReq.destination = "S5";
    multiReq.maxCandidates = 4;
    auto mRes = PathFinder::findRoutes(net, multiReq);
    assert(mRes.success);
    assert(mRes.value.size() == 4);
    for (std::size_t i = 1; i < mRes.value.size(); ++i) {
        assert(mRes.value[i].totalHops >= mRes.value[i - 1].totalHops);
    }
}

void testUnorderedViasAndValidationRejections() {
    RailwayNetwork net;
    for (int i = 0; i < 10; ++i) {
        addStationChecked(net, "N" + std::to_string(i), "N" + std::to_string(i));
    }
    for (int i = 0; i < 9; ++i) {
        addSectionChecked(net, "s" + std::to_string(i),
                          "N" + std::to_string(i), "N" + std::to_string(i + 1),
                          SectionDirection::Bidirectional);
    }

    // Unordered vias <= 6: origin N0, vias {N5, N2}, dest N7 -> optimal order is N2 then N5 (7 hops)
    PathFinder::RouteRequest req;
    req.origin = "N0";
    req.vias = {
        WaypointItem{"N5", ViaKind::Mandatory, std::nullopt},
        WaypointItem{"N2", ViaKind::Mandatory, std::nullopt}};
    req.destination = "N7";
    req.unorderedVias = true;
    auto res = PathFinder::findRoutes(net, req);
    assert(res.success);
    assert(res.value[0].totalHops == 7);
    assert((extractStations(res.value[0].route) ==
            std::vector<StationID>{"N0", "N1", "N2", "N3", "N4", "N5", "N6", "N7"}));

    // Reject > 6 unordered vias
    PathFinder::RouteRequest tooManyUnordered = req;
    tooManyUnordered.vias = {
        {"N1", ViaKind::Mandatory, std::nullopt},
        {"N2", ViaKind::Mandatory, std::nullopt},
        {"N3", ViaKind::Mandatory, std::nullopt},
        {"N4", ViaKind::Mandatory, std::nullopt},
        {"N5", ViaKind::Mandatory, std::nullopt},
        {"N6", ViaKind::Mandatory, std::nullopt},
        {"N7", ViaKind::Mandatory, std::nullopt}};
    tooManyUnordered.destination = "N8";
    auto badUnordered = PathFinder::findRoutes(net, tooManyUnordered);
    assert(!badUnordered.success && badUnordered.errorCode == "TOO_MANY_UNORDERED_VIAS");

    // Reject > 50 vias
    PathFinder::RouteRequest tooManyVias;
    tooManyVias.origin = "N0";
    tooManyVias.destination = "N9";
    for (int i = 0; i < 51; ++i) {
        WaypointItem item;
        item.stationId = "N" + std::to_string((i % 8) + 1);
        tooManyVias.vias.push_back(item);
    }
    auto bad51 = PathFinder::findRoutes(net, tooManyVias);
    assert(!bad51.success && bad51.errorCode == "TOO_MANY_VIAS");

    // Reject adjacent duplicate waypoint
    PathFinder::RouteRequest adjDup;
    adjDup.origin = "N0";
    adjDup.vias = {
        WaypointItem{"N1", ViaKind::Mandatory, std::nullopt},
        WaypointItem{"N1", ViaKind::Mandatory, std::nullopt}};
    adjDup.destination = "N2";
    auto badAdj = PathFinder::findRoutes(net, adjDup);
    assert(!badAdj.success && badAdj.errorCode == "ADJACENT_DUPLICATE_WAYPOINT");

    // Reject missing station
    PathFinder::RouteRequest missing;
    missing.origin = "N0";
    missing.destination = "NO_SUCH";
    auto badMissing = PathFinder::findRoutes(net, missing);
    assert(!badMissing.success && badMissing.errorCode == "STATION_NOT_FOUND");

    // Reject maxTotalHops exceeded
    PathFinder::RouteRequest maxHopsReq;
    maxHopsReq.origin = "N0";
    maxHopsReq.destination = "N5";
    maxHopsReq.maxTotalHops = 3;
    auto badHops = PathFinder::findRoutes(net, maxHopsReq);
    assert(!badHops.success && badHops.errorCode == "MAX_HOPS_EXCEEDED");
}

void testDiagnosticsAndOptimalViaInsert() {
    RailwayNetwork net;
    addNetChecked(net, "net_a", "NetA", true);
    addNetChecked(net, "net_b", "NetB", true);

    for (const char* id : {"A", "B", "C", "D", "E", "ISO"}) {
        addStationChecked(net, id, id);
    }
    addSectionChecked(net, "ab", "A", "B", SectionDirection::ForwardOnly, "net_a");
    addSectionChecked(net, "bc_oneway_rev", "C", "B", SectionDirection::ForwardOnly, "net_a");  // only C->B!
    addSectionChecked(net, "cd", "C", "D", SectionDirection::Bidirectional, "net_b");
    addSectionChecked(net, "de", "D", "E", SectionDirection::Bidirectional, "net_a");

    // 1) BLOCKED_BY_DIRECTION on segment 1 (B -> C)
    PathFinder::RouteRequest reqDir;
    reqDir.origin = "A";
    reqDir.vias = {WaypointItem{"B", ViaKind::Mandatory, std::nullopt}};
    reqDir.destination = "C";
    auto resDir = PathFinder::findRoutes(net, reqDir);
    assert(!resDir.success);
    assert(resDir.errorCode == "BLOCKED_BY_DIRECTION");
    assert(resDir.errorMessage.find("Segment 1") != std::string::npos);
    assert(resDir.errorMessage.find("B -> C") != std::string::npos);

    auto reachDir = PathFinder::checkReachability(net, "B", "C");
    assert(!reachDir.reachable && reachDir.reasonCode == "BLOCKED_BY_DIRECTION");

    // With ignoreDirection = true, succeeds
    reqDir.constraints.ignoreDirection = true;
    auto resDirIgnored = PathFinder::findRoutes(net, reqDir);
    assert(resDirIgnored.success);

    // 2) EXCLUDED_BY_CONSTRAINT
    PathFinder::RouteRequest reqCons;
    reqCons.origin = "C";
    reqCons.destination = "E";
    reqCons.constraints.forbiddenNets.insert("net_b");
    auto resCons = PathFinder::findRoutes(net, reqCons);
    assert(!resCons.success);
    assert(resCons.errorCode == "EXCLUDED_BY_CONSTRAINT");

    auto reachCons = PathFinder::checkReachability(net, "C", "E", reqCons.constraints);
    assert(!reachCons.reachable && reachCons.reasonCode == "EXCLUDED_BY_CONSTRAINT");

    // 3) DISCONNECTED
    auto reachDisc = PathFinder::checkReachability(net, "A", "ISO");
    assert(!reachDisc.reachable && reachDisc.reasonCode == "DISCONNECTED");

    // 4) findOptimalViaInsertIndex
    // Build chain X0 - X1 - X2 - X3 and side station X1_SIDE attached to X1
    RailwayNetwork insNet;
    for (const char* id : {"X0", "X1", "X2", "X3", "X1_SIDE"}) {
        addStationChecked(insNet, id, id);
    }
    addSectionChecked(insNet, "x01", "X0", "X1", SectionDirection::Bidirectional);
    addSectionChecked(insNet, "x12", "X1", "X2", SectionDirection::Bidirectional);
    addSectionChecked(insNet, "x23", "X2", "X3", SectionDirection::Bidirectional);
    addSectionChecked(insNet, "x1s", "X1", "X1_SIDE", SectionDirection::Bidirectional);

    PathFinder::RouteRequest curReq;
    curReq.origin = "X0";
    curReq.vias = {
        WaypointItem{"X1", ViaKind::Mandatory, std::nullopt},
        WaypointItem{"X2", ViaKind::Mandatory, std::nullopt}};
    curReq.destination = "X3";
    // Segments: 0 (X0->X1), 1 (X1->X2), 2 (X2->X3)
    // Inserting X1_SIDE into segment 0 (X0->X1_SIDE->X1: +2 hops) or segment 1 (X1->X1_SIDE->X2: +2 hops),
    // earliest minimal detour is index 0! Now remove X1 via so segments are 0: X0->X2, 1: X2->X3.
    curReq.vias = {WaypointItem{"X2", ViaKind::Mandatory, std::nullopt}};
    // Segment 0 (X0->X2): old 2 hops, via X1_SIDE = X0->X1->X1_SIDE->X1->X2 = 4 hops (delta = +2)
    // Segment 1 (X2->X3): old 1 hop, via X1_SIDE = X2->X1->X1_SIDE->X1->X2->X3 = 5 hops (delta = +4)
    auto optIdx = PathFinder::findOptimalViaInsertIndex(insNet, curReq, "X1_SIDE");
    assert(optIdx.has_value() && *optIdx == 0);
}

void testRouteServiceBuildersAlignDiffAndLineOps() {
    RailwayNetwork net;
    addNetChecked(net, "main_net", "主线网", true);
    addNetChecked(net, "branch_net", "支线网", false);

    for (const char* id : {"S1", "S2", "S3", "S4", "B1", "ALT"}) {
        addStationChecked(net, id, id);
    }
    // Main line: S1 -> S2 -> S3 -> S4
    // S1->S2: double track (one-way down + one-way up)
    addSectionChecked(net, "m12_down", "S1", "S2", SectionDirection::ForwardOnly, "main_net");
    addSectionChecked(net, "m12_up", "S2", "S1", SectionDirection::ForwardOnly, "main_net");
    // S2->S3: bidirectional
    addSectionChecked(net, "m23", "S2", "S3", SectionDirection::Bidirectional, "main_net");
    // S3->S4: ONLY one-way ForwardOnly (unmappable in reverse!)
    addSectionChecked(net, "m34_oneway", "S3", "S4", SectionDirection::ForwardOnly, "main_net");
    // Bypass for fallback: S4 -> ALT -> S3
    addSectionChecked(net, "alt4a", "S4", "ALT", SectionDirection::ForwardOnly, "branch_net");
    addSectionChecked(net, "alta3", "ALT", "S3", SectionDirection::ForwardOnly, "branch_net");
    // Branch line: S2 - B1
    addSectionChecked(net, "br2b", "S2", "B1", SectionDirection::Bidirectional, "branch_net");

    Line mainLine;
    mainLine.id = "L_MAIN";
    mainLine.name = "主线";
    mainLine.stationIds = {"S1", "S2", "S3", "S4"};
    mainLine.sectionIds = {"m12_down", "m23", "m34_oneway"};
    assert(net.addLine(mainLine).success);

    Line branchLine;
    branchLine.id = "L_BRANCH";
    branchLine.name = "支线";
    branchLine.stationIds = {"S2", "B1"};
    branchLine.sectionIds = {"br2b"};
    branchLine.parentLineId = "L_MAIN";
    assert(net.addLine(branchLine).success);

    // 1) buildFromLineSpan forward
    auto fwdRes = RouteService::buildFromLineSpan(net, {"L_MAIN", "S1", "S4"});
    assert(fwdRes.success);
    assert((extractStations(fwdRes.value.route) == std::vector<StationID>{"S1", "S2", "S3", "S4"}));
    assert(RouteService::deriveDirectionLabel(net, fwdRes.value.route, "L_MAIN") == "顺向");

    // 2) buildFromLineSpan reverse (S3 -> S1): maps m12_down to m12_up!
    auto revSpanRes = RouteService::buildFromLineSpan(net, {"L_MAIN", "S3", "S1"});
    assert(revSpanRes.success);
    assert((extractStations(revSpanRes.value.route) == std::vector<StationID>{"S3", "S2", "S1"}));
    assert(revSpanRes.value.route.sectionIds[0] == "m23");
    assert(revSpanRes.value.route.sectionIds[1] == "m12_up");
    assert(RouteService::deriveDirectionLabel(net, revSpanRes.value.route, "L_MAIN") == "逆向");

    // 3) buildFromLineSpan reverse failure on unmappable one-way section m34_oneway
    auto revFail = RouteService::buildFromLineSpan(net, {"L_MAIN", "S4", "S1"}, false);
    assert(!revFail.success);
    assert(revFail.errorCode == "UNMAPPABLE_ONE_WAY_SECTION");
    assert(revFail.errorMessage.find("m34_oneway") != std::string::npos);

    // With fallbackToPathFinder = true, succeeds via ALT!
    auto revFallback = RouteService::buildFromLineSpan(net, {"L_MAIN", "S4", "S1"}, true);
    assert(revFallback.success);
    assert((extractStations(revFallback.value.route) ==
            std::vector<StationID>{"S4", "ALT", "S3", "S2", "S1"}));

    // 4) buildFromLineSequence splice without duplicating junction S2
    auto seqRes = RouteService::buildFromLineSequence(
        net, {{"L_MAIN", "S1", "S2"}, {"L_BRANCH", "S2", "B1"}});
    assert(seqRes.success);
    assert((extractStations(seqRes.value.route) == std::vector<StationID>{"S1", "S2", "B1"}));
    assert(seqRes.value.route.occurrences.size() == 3);
    assertRouteValidNoBlocking(net, seqRes.value.route);

    // Disconnected line sequence fails
    auto seqFail = RouteService::buildFromLineSequence(
        net, {{"L_MAIN", "S1", "S3"}, {"L_BRANCH", "S2", "B1"}});
    assert(!seqFail.success && seqFail.errorCode == "DISCONNECTED_LINE_SEQUENCE");

    // 5) buildFromStations auto-fill
    auto stRes = RouteService::buildFromStations(net, {"S1", "S4"});
    assert(stRes.success);
    assert((extractStations(stRes.value.route) == std::vector<StationID>{"S1", "S2", "S3", "S4"}));
    assert(stRes.value.occurrenceIsAutoFilled == (std::vector<bool>{false, true, true, false}));

    // 6) findJunctionStations
    auto junctions = RouteService::findJunctionStations(net, "L_MAIN", "L_BRANCH");
    assert((junctions == std::vector<StationID>{"S2"}));

    // 7) describeRoute
    auto desc = RouteService::describeRoute(net, seqRes.value.route);
    assert(desc.originStationId == "S1");
    assert(desc.destinationStationId == "B1");
    assert(desc.hopCount == 2);
    assert((desc.usedSectionNets == std::vector<SectionNetID>{"main_net", "branch_net"}));
    assert(desc.repeatedStations.empty());
    assert((desc.coveredLineIds == std::vector<LineID>{"L_BRANCH", "L_MAIN"}));
    assert(desc.visitOrderPerOccurrence.at(seqRes.value.route.occurrences[0].occurrenceId) == 1);

    // 8) buildLineFromRoute: accept simple route, reject repeated station
    auto newLineRes = RouteService::buildLineFromRoute(seqRes.value.route, "L_NEW", "跨线");
    assert(newLineRes.success);
    assert(newLineRes.value.stationIds == (std::vector<StationID>{"S1", "S2", "B1"}));
    assert(newLineRes.value.sectionIds == seqRes.value.route.sectionIds);

    // 9) alignAndDiff + replaceSegment preserving occurrenceIds (including repeated station!)
    // Construct oldRoute: S1 -> S2 -> B1 -> S2 -> S3 (visits S2 twice!)
    TrainRoute oldRoute;
    oldRoute.occurrences = {
        {"old_1", "S1"},
        {"old_2", "S2"},
        {"old_3", "B1"},
        {"old_4", "S2"},
        {"old_5", "S3"}};
    oldRoute.sectionIds = {"m12_down", "br2b", "br2b", "m23"};
    oldRoute.directions = {
        TraversalDirection::StartToEnd,
        TraversalDirection::StartToEnd,
        TraversalDirection::EndToStart,
        TraversalDirection::StartToEnd};

    // Align new route where first S1->S2->B1 loop was removed: S1 -> S2 -> S3
    TrainRoute prunedRoute;
    prunedRoute.occurrences = {{"x1", "S1"}, {"x2", "S2"}, {"x3", "S3"}};
    prunedRoute.sectionIds = {"m12_down", "m23"};
    prunedRoute.directions = {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};
    auto diff = RouteService::alignAndDiff(oldRoute, prunedRoute);
    assert(prunedRoute.occurrences[0].occurrenceId == "old_1");
    assert(prunedRoute.occurrences[2].occurrenceId == "old_5");
    assert(diff.kept.size() == 3);
    assert(diff.removed.size() == 2);
    assert(diff.added.empty());

    // Now test replaceSegment on S1->S2->S3->S4 replacing [S2, S3] with S2->B1->S2->S3
    TrainRoute rep;
    rep.occurrences = {{"r1", "S2"}, {"r2", "B1"}, {"r3", "S2"}, {"r4", "S3"}};
    rep.sectionIds = {"br2b", "br2b", "m23"};
    rep.directions = {
        TraversalDirection::StartToEnd,
        TraversalDirection::EndToStart,
        TraversalDirection::StartToEnd};
    RouteService::RouteDiff repDiff;
    auto repRes = RouteService::replaceSegment(
        net, fwdRes.value.route,
        fwdRes.value.route.occurrences[1].occurrenceId,
        fwdRes.value.route.occurrences[2].occurrenceId,
        rep, repDiff);
    assert(repRes.success);
    // S1, S2, S3, S4 kept their original occurrenceIds; B1 + extra S2 got fresh non-colliding IDs
    assert(repRes.value.occurrences[0].occurrenceId == fwdRes.value.route.occurrences[0].occurrenceId);
    assert(repRes.value.occurrences.back().occurrenceId == fwdRes.value.route.occurrences.back().occurrenceId);
    assert(repDiff.kept.size() == 4);
    assert(repDiff.added.size() == 2);
    assert(repDiff.removed.empty());

    // Reject repeated-station route in buildLineFromRoute
    auto badLine = RouteService::buildLineFromRoute(repRes.value, "L_BAD", "Bad");
    assert(!badLine.success && badLine.errorCode == "REPEATED_STATION_IN_ROUTE");

    // reverseRoute on S1->S2->S3 succeeds, on S1->S2->S3->S4 fails at m34_oneway
    TrainRoute s123;
    s123.occurrences = {{"o1", "S1"}, {"o2", "S2"}, {"o3", "S3"}};
    s123.sectionIds = {"m12_down", "m23"};
    s123.directions = {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};
    auto revOk = RouteService::reverseRoute(net, s123);
    assert(revOk.success);
    assert((extractStations(revOk.value) == std::vector<StationID>{"S3", "S2", "S1"}));
    assert(revOk.value.sectionIds[1] == "m12_up");

    auto revErr = RouteService::reverseRoute(net, fwdRes.value.route);
    assert(!revErr.success && revErr.errorCode == "UNMAPPABLE_ONE_WAY_SECTION");
}

void testValidateRouteWarnings() {
    RailwayNetwork net;
    addStationChecked(net, "A", "A");
    addStationChecked(net, "B", "B");
    addSectionChecked(net, "ab", "A", "B", SectionDirection::Bidirectional);

    // 1) Empty / 1-station incomplete route warning
    TrainRoute emptyRoute;
    auto emptyWarn = RouteService::validateRoute(net, emptyRoute);
    assert(!emptyWarn.empty() && emptyWarn[0].errorCode == "INCOMPLETE_ROUTE");

    // 2) > 4 visits to same station + B->A->B unmarked turnback
    TrainRoute zigZag;
    zigZag.occurrences = {
        {"o1", "A"}, {"o2", "B"}, {"o3", "A"}, {"o4", "B"}, {"o5", "A"},
        {"o6", "B"}, {"o7", "A"}, {"o8", "B"}, {"o9", "A"}};
    for (int i = 0; i < 8; ++i) {
        zigZag.sectionIds.push_back("ab");
        zigZag.directions.push_back(
            (i % 2 == 0) ? TraversalDirection::StartToEnd : TraversalDirection::EndToStart);
    }
    auto zzWarn = RouteService::validateRoute(net, zigZag);
    bool sawExcessive = false;
    bool sawTurnback = false;
    for (const auto& vr : zzWarn) {
        assert(vr.severity == ValidationSeverity::BusinessWarning);
        if (vr.errorCode == "EXCESSIVE_STATION_VISITS" && vr.relatedEntityIds[0] == "A") {
            sawExcessive = true;
        }
        if (vr.errorCode == "UNMARKED_TURNBACK") {
            sawTurnback = true;
        }
    }
    assert(sawExcessive && sawTurnback);

    // 3) Adjacent duplicate station A -> A warning
    TrainRoute adjDup;
    adjDup.occurrences = {{"o1", "A"}, {"o2", "A"}};
    adjDup.sectionIds = {"ab"};
    adjDup.directions = {TraversalDirection::StartToEnd};
    auto adjWarn = RouteService::validateRoute(net, adjDup);
    bool sawAdj = false;
    for (const auto& vr : adjWarn) {
        if (vr.errorCode == "ADJACENT_DUPLICATE_STATION") {
            sawAdj = true;
        }
    }
    assert(sawAdj);
}

void test500StationPerformance() {
    RailwayNetwork net;
    addNetChecked(net, "net_parallel", "ParallelNet", true);
    constexpr int kStations = 500;
    for (int i = 0; i < kStations; ++i) {
        addStationChecked(net, "ST_" + std::to_string(i), "Station " + std::to_string(i));
    }

    int secCounter = 0;
    // Backbone chain 0..499 + cross-links every 10 stations + parallel tracks every 5 hops
    for (int i = 0; i + 1 < kStations; ++i) {
        addSectionChecked(net, "sec_" + std::to_string(secCounter++),
                          "ST_" + std::to_string(i),
                          "ST_" + std::to_string(i + 1),
                          SectionDirection::Bidirectional);
        if (i % 5 == 0) {
            addSectionChecked(net, "sec_" + std::to_string(secCounter++),
                              "ST_" + std::to_string(i),
                              "ST_" + std::to_string(i + 1),
                              SectionDirection::Bidirectional,
                              "net_parallel");
        }
        if (i + 10 < kStations && i % 5 == 0) {
            addSectionChecked(net, "sec_" + std::to_string(secCounter++),
                              "ST_" + std::to_string(i),
                              "ST_" + std::to_string(i + 10),
                              SectionDirection::Bidirectional);
        }
        if (i + 25 < kStations && i % 25 == 0) {
            addSectionChecked(net, "sec_" + std::to_string(secCounter++),
                              "ST_" + std::to_string(i),
                              "ST_" + std::to_string(i + 25),
                              SectionDirection::Bidirectional);
        }
    }

    PathFinder::RouteRequest req;
    req.origin = "ST_0";
    req.vias = {{"ST_247", ViaKind::Mandatory, std::nullopt}};
    req.destination = "ST_499";
    req.maxCandidates = 5;

    const auto start = std::chrono::steady_clock::now();
    auto res = PathFinder::findRoutes(net, req);
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();

    assert(res.success);
    assert(res.value.size() == 5);
    assertRouteValidNoBlocking(net, res.value[0].route);
    std::cout << "[Perf] 500-station 5-candidate search completed in "
              << elapsedMs << " ms" << std::endl;
    assert(elapsedMs < 500);
}

void testSignalBoxAndStationInterlockingRouting() {
    // 1. A - SignalBox(SB) - B + C, 禁止 A->C，允许 A->B，且四线快慢分流
    RailwayNetwork net;
    addNetChecked(net, "net_fast", "快线", true);
    addNetChecked(net, "net_slow", "慢线", true);

    addStationChecked(net, "A", "A站", 8);
    Station sb{"SB", "甲信号场", "SB", 0, "", StationKind::SignalBox};
    assert(net.addStation(sb).success);
    addStationChecked(net, "B", "B站", 8);
    addStationChecked(net, "C", "C站", 5);

    // A ==(fast, slow)==> SB ==(fast, slow)==> B
    addSectionChecked(net, "a_sb_fast", "A", "SB", SectionDirection::Bidirectional, "net_fast");
    addSectionChecked(net, "a_sb_slow", "A", "SB", SectionDirection::Bidirectional, "net_slow");
    addSectionChecked(net, "sb_b_fast", "SB", "B", SectionDirection::Bidirectional, "net_fast");
    addSectionChecked(net, "sb_b_slow", "SB", "B", SectionDirection::Bidirectional, "net_slow");
    // SB <-> C 从慢线分岔
    addSectionChecked(net, "sb_c", "SB", "C", SectionDirection::Bidirectional, "net_slow");

    // 禁止 SB 上快线跨慢线与除 a_sb_slow 以外去往 C 支线的进路
    Station sbRules = *net.getStation("SB");
    sbRules.forbiddenTransitions = {
        {"a_sb_fast", "sb_b_slow"},
        {"a_sb_slow", "sb_b_fast"},
        {"a_sb_fast", "sb_c"},
        {"sb_b_fast", "sb_c"},
        {"sb_b_slow", "sb_c"},
    };
    assert(net.updateStation(sbRules).success);

    // A -> C 必须从慢线 a_sb_slow 进入 SB 再走 sb_c!
    PathFinder::RouteRequest acReq;
    acReq.origin = "A";
    acReq.destination = "C";
    auto acRes = PathFinder::findRoutes(net, acReq);
    assert(acRes.success && !acRes.value.empty());
    assert((extractStations(acRes.value[0].route) == std::vector<StationID>{"A", "SB", "C"}));
    assert(acRes.value[0].route.sectionIds[0] == "a_sb_slow");
    assert(acRes.value[0].route.sectionIds[1] == "sb_c");

    // 禁止 a_sb_slow -> sb_c 后，A -> C 应失败并诊断为 NODE_TURN_FORBIDDEN
    sbRules.forbiddenTransitions.push_back({"a_sb_slow", "sb_c"});
    assert(net.updateStation(sbRules).success);
    auto acBlocked = PathFinder::findRoutes(net, acReq);
    assert(!acBlocked.success && acBlocked.errorCode == "NODE_TURN_FORBIDDEN");
    auto reachAc = PathFinder::checkReachability(net, "A", "C");
    assert(!reachAc.reachable && reachAc.reasonCode == "NODE_TURN_FORBIDDEN");
    // 而 A -> B 仍可达且保持快线直通
    PathFinder::RouteRequest abReq;
    abReq.origin = "A";
    abReq.destination = "B";
    auto abRes = PathFinder::findRoutes(net, abReq);
    assert(abRes.success);
    assert(abRes.value[0].route.sectionIds[0] == "a_sb_fast");
    assert(abRes.value[0].route.sectionIds[1] == "sb_b_fast");

    // SignalBox 作为起终点或折返点应直接拦截
    PathFinder::RouteRequest sbOrigin;
    sbOrigin.origin = "SB";
    sbOrigin.destination = "B";
    auto sbOriginRes = PathFinder::findRoutes(net, sbOrigin);
    assert(!sbOriginRes.success && sbOriginRes.errorCode == "SIGNAL_BOX_ENDPOINT_FORBIDDEN");

    PathFinder::RouteRequest sbTb;
    sbTb.origin = "A";
    sbTb.vias = {{"SB", ViaKind::Turnback, std::nullopt}};
    sbTb.destination = "B";
    auto sbTbRes = PathFinder::findRoutes(net, sbTb);
    assert(!sbTbRes.success && sbTbRes.errorCode == "SIGNAL_BOX_TURNBACK_FORBIDDEN");

    // 用只有一组平行线的闭环排除其他绕行方案，忽略方向时仍执行联锁。
    RailwayNetwork loop;
    addStationChecked(loop, "A", "起点", 2);
    assert(loop.addStation(sb).success);
    addSectionChecked(loop, "in", "A", "SB", SectionDirection::ForwardOnly, "default");
    addSectionChecked(loop, "out", "A", "SB", SectionDirection::BackwardOnly, "default");
    for (bool ignoreDirection : {false, true}) {
        PathFinder::RouteRequest req;
        req.origin = req.destination = "A";
        req.constraints.ignoreDirection = ignoreDirection;
        req.allowRoundTripLoop = true;
        loop.setAllowSignalBoxTurnback(false);
        assert(!PathFinder::findRoutes(loop, req).success);
        req.vias = {{"SB", ViaKind::Turnback, std::nullopt}};
        assert(PathFinder::findRoutes(loop, req).errorCode == "SIGNAL_BOX_TURNBACK_FORBIDDEN");
        loop.setAllowSignalBoxTurnback(true);
        const auto turned = PathFinder::findRoutes(loop, req);
        assert(turned.success);
        assert((turned.value.front().route.sectionIds == std::vector<SectionID>{"in", "out"}));
        req.vias.clear();
        assert(PathFinder::findRoutes(loop, req).success);
    }
    sb.forbiddenTransitions = {{"in", "out"}};
    assert(loop.updateStation(sb).success);
    sbTb.destination = "A";
    assert(!PathFinder::findRoutes(loop, sbTb).success);
    sbOrigin.destination = "A";
    assert(PathFinder::findRoutes(loop, sbOrigin).errorCode == "SIGNAL_BOX_ENDPOINT_FORBIDDEN");

    // 2. 普通车站站内信号场：A - Hub(Station) - B + C，禁止 A->C，允许 A->B 及 B 折返
    RailwayNetwork hubNet;
    addStationChecked(hubNet, "A", "A");
    Station hub{"H", "H枢纽", "H", 8, ""};
    assert(hubNet.addStation(hub).success);
    addStationChecked(hubNet, "B", "B");
    addStationChecked(hubNet, "C", "C");
    addSectionChecked(hubNet, "ah", "A", "H", SectionDirection::Bidirectional);
    addSectionChecked(hubNet, "hb", "H", "B", SectionDirection::Bidirectional);
    addSectionChecked(hubNet, "hc", "H", "C", SectionDirection::Bidirectional);

    Station hRules = *hubNet.getStation("H");
    hRules.forbiddenTransitions = {{"ah", "hc"}};
    assert(hubNet.updateStation(hRules).success);

    // 多段途经点拼接也必须拦截 A -> H(Mandatory) -> C
    PathFinder::RouteRequest viaBlocked;
    viaBlocked.origin = "A";
    viaBlocked.vias = {{"H", ViaKind::Mandatory, std::nullopt}};
    viaBlocked.destination = "C";
    auto viaBlockedRes = PathFinder::findRoutes(hubNet, viaBlocked);
    assert(!viaBlockedRes.success && viaBlockedRes.errorCode == "NODE_TURN_FORBIDDEN");

    // RouteService::validateRoute & reverseRoute 检查
    TrainRoute manualBad;
    manualBad.occurrences = {{"o1", "A"}, {"o2", "H"}, {"o3", "C"}};
    manualBad.sectionIds = {"ah", "hc"};
    manualBad.directions = {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};
    auto valBad = RouteService::validateRoute(hubNet, manualBad);
    bool hasTurnErr = false;
    for (const auto& vr : valBad) {
        if (vr.errorCode == "NODE_TRANSITION_FORBIDDEN") hasTurnErr = true;
    }
    assert(hasTurnErr);

    // B -> H -> A 允许，但 H 禁止 hc -> ah 时反转 A->H->C (if reversed) 拦截
    hRules.forbiddenTransitions = {{"hc", "ah"}};
    assert(hubNet.updateStation(hRules).success);
    auto revFail = RouteService::reverseRoute(hubNet, manualBad);
    assert(!revFail.success && revFail.errorCode == "NODE_TURN_FORBIDDEN");

    // 普通车站显式 ViaKind::Turnback 允许同轨掉头
    PathFinder::RouteRequest stTb;
    stTb.origin = "A";
    stTb.vias = {{"B", ViaKind::Turnback, std::nullopt}};
    stTb.destination = "C";
    // H: ah->hb & hb->hc are both allowed
    auto stTbRes = PathFinder::findRoutes(hubNet, stTb);
    assert(stTbRes.success);
    assert((extractStations(stTbRes.value[0].route) ==
            std::vector<StationID>{"A", "H", "B", "H", "C"}));
}

void testExplicitReverseSectionPriority() {
    RailwayNetwork net;
    assert(net.addStation({"X", "X站", "X", 5, "", StationKind::Station, {}}).success);
    assert(net.addStation({"Y", "Y站", "Y", 5, "", StationKind::Station, {}}).success);
    assert(net.addSectionNet({"net_b", "备线网", true, false}).success);

    // 四线并行 Corridor：DefaultNet 与 net_b 各有对向双线，且故意使 net_b ID 排序或拓扑不同
    assert(net.addSection({"sec_def_f", "默认正", "X", "Y", Duration{180},
                           SectionDirection::ForwardOnly, RailwayNetwork::kDefaultNetId,
                           std::nullopt})
               .success);
    assert(net.addSection({"sec_def_b", "默认反", "X", "Y", Duration{180},
                           SectionDirection::BackwardOnly, RailwayNetwork::kDefaultNetId,
                           std::nullopt})
               .success);
    assert(net.addSection({"sec_b_f", "备正", "X", "Y", Duration{180},
                           SectionDirection::ForwardOnly, "net_b", std::nullopt})
               .success);
    assert(net.addSection({"sec_b_b", "备反", "X", "Y", Duration{180},
                           SectionDirection::BackwardOnly, "net_b", std::nullopt})
               .success);

    // 若线路显式绑定反向轨道为 sec_b_b，则 DiagramService 与 RouteService 应优先选用 sec_b_b
    Line line{"L_PREF_REV",
              "混合绑轨",
              {"X", "Y"},
              {"sec_def_f"},
              std::nullopt,
              {std::string("sec_b_b")}};
    assert(net.addLine(line).success);

    auto axisRes = DiagramService::buildAxisFromLine(net, "L_PREF_REV");
    assert(axisRes.success);
    assert(axisRes.value.oppositeSectionIds.size() == 1);
    assert(!axisRes.value.oppositeSectionIds[0].empty());
    assert(axisRes.value.oppositeSectionIds[0].front() == "sec_b_b");

    RouteService::LineSpan revSpan{"L_PREF_REV", "Y", "X"};
    auto routeRes = RouteService::buildFromLineSpan(net, revSpan, false);
    assert(routeRes.success);
    assert(routeRes.value.route.sectionIds == std::vector<SectionID>{"sec_b_b"});
}

void testDepotRoutingAndRouteServiceConsistency() {
    using Side = StationThroatSide;
    RailwayNetwork net;
    addStationChecked(net, "A", "甲站", 5);
    addStationChecked(net, "B", "乙站", 5);
    addStationChecked(net, "C", "丙站", 4);
    addStationChecked(net, "E", "丁站", 4);

    Station depot{"D", "车辆段", "段", 0, "", StationKind::Depot};
    assert(net.addStation(depot).success);

    // Shorter path A - D - B (2 hops) vs longer bypass A - C - E - B (3 hops)
    addSectionChecked(net, "s_ad", "A", "D", SectionDirection::Bidirectional);
    addSectionChecked(net, "s_db", "D", "B", SectionDirection::Bidirectional);
    addSectionChecked(net, "s_ac", "A", "C", SectionDirection::Bidirectional);
    addSectionChecked(net, "s_ce", "C", "E", SectionDirection::Bidirectional);
    addSectionChecked(net, "s_eb", "E", "B", SectionDirection::Bidirectional);

    // 1. Auto-routing avoids empty Depot D and takes 3-hop bypass A -> C -> E -> B
    {
        PathFinder::RouteRequest req;
        req.origin = "A";
        req.destination = "B";
        auto res = PathFinder::findRoutes(net, req);
        assert(res.success && !res.value.empty());
        assert((extractStations(res.value[0].route) ==
                std::vector<StationID>{"A", "C", "E", "B"}));
        assert(res.value[0].route.anchorOccurrenceIds ==
               (std::vector<OccurrenceID>{"occ_1", "occ_4"}));
    }

    // 2. Explicit ViaKind::Mandatory through empty Depot succeeds & records Depot in anchorOccurrenceIds
    {
        PathFinder::RouteRequest req;
        req.origin = "A";
        req.vias = {{"D", ViaKind::Mandatory, std::nullopt}};
        req.destination = "B";
        auto res = PathFinder::findRoutes(net, req);
        assert(res.success && !res.value.empty());
        const auto& route = res.value[0].route;
        assert((extractStations(route) == std::vector<StationID>{"A", "D", "B"}));
        assert(route.anchorOccurrenceIds == (std::vector<OccurrenceID>{"occ_1", "occ_2", "occ_3"}));
        assertRouteValidNoBlocking(net, route);

        // Removing D from anchorOccurrenceIds makes RouteService::validateRoute reject it
        TrainRoute unanchored = route;
        unanchored.anchorOccurrenceIds = {"occ_1", "occ_3"};
        const auto errs = RouteService::validateRoute(net, unanchored);
        bool sawForbidden = false;
        for (const auto& vr : errs) {
            if (vr.errorCode == "NODE_TRANSITION_FORBIDDEN") sawForbidden = true;
        }
        assert(sawForbidden);

        // reverseRoute preserves anchorOccurrenceIds and succeeds for anchored Depot
        auto rev = RouteService::reverseRoute(net, route);
        assert(rev.success);
        assert((extractStations(rev.value) == std::vector<StationID>{"B", "D", "A"}));
        assert(rev.value.anchorOccurrenceIds ==
               (std::vector<OccurrenceID>{"occ_1", "occ_2", "occ_3"}));
        assertRouteValidNoBlocking(net, rev.value);

        // reverseRoute rejects unanchored Depot without through track
        auto revFail = RouteService::reverseRoute(net, unanchored);
        assert(!revFail.success && revFail.errorCode == "NODE_TURN_FORBIDDEN");
    }

    // 3. Depot as origin/destination and ViaKind::Turnback
    {
        PathFinder::RouteRequest outReq;
        outReq.origin = "D";
        outReq.destination = "B";
        auto outRes = PathFinder::findRoutes(net, outReq);
        assert(outRes.success && !outRes.value.empty());
        assert((extractStations(outRes.value[0].route) == std::vector<StationID>{"D", "B"}));
        assertRouteValidNoBlocking(net, outRes.value[0].route);

        PathFinder::RouteRequest tbReq;
        tbReq.origin = "A";
        tbReq.vias = {{"D", ViaKind::Turnback, std::nullopt}};
        tbReq.destination = "C";
        auto tbRes = PathFinder::findRoutes(net, tbReq);
        assert(tbRes.success && !tbRes.value.empty());
        assert((extractStations(tbRes.value[0].route) ==
                std::vector<StationID>{"A", "D", "A", "C"}));
        assertRouteValidNoBlocking(net, tbRes.value[0].route,
                                   {tbRes.value[0].route.occurrences[1].occurrenceId});
    }

    // 4. Configure yard on Depot with connected canPassThrough track -> auto-routing transits D
    {
        Station dYard = *net.getStation("D");
        dYard.yard.layers = {{"L0", "库区", 0, ""}};
        dYard.yard.tracks = {
            {"T_store", "L0", "1", "存车1", 0, defaultTrackCapabilitiesForKind(StationKind::Depot)},
            {"T_pass", "L0", "2", "通过线", 1, {false, true, false, false}},
        };
        dYard.yard.attachments = {{"s_ad", "L0", Side::Left, 0}, {"s_db", "L0", Side::Right, 0}};
        dYard.yard.links = {
            {"s_ad", "T_store", Side::Left}, {"s_db", "T_store", Side::Right},
            {"s_ad", "T_pass", Side::Left}, {"s_db", "T_pass", Side::Right},
        };
        assert(net.updateStation(dYard).success);

        PathFinder::RouteRequest req;
        req.origin = "A";
        req.destination = "B";
        auto res = PathFinder::findRoutes(net, req);
        assert(res.success && !res.value.empty());
        assert((extractStations(res.value[0].route) == std::vector<StationID>{"A", "D", "B"}));
        // Auto-transited D is NOT an anchor, yet still passes validation via canPassThrough track
        assert(res.value[0].route.anchorOccurrenceIds ==
               (std::vector<OccurrenceID>{"occ_1", "occ_3"}));
        assertRouteValidNoBlocking(net, res.value[0].route);
    }

    // 5. buildFromStations, alignAndDiff, replaceSegment preserve & remap anchorOccurrenceIds
    {
        // Remove through track so D requires explicit anchor
        Station dNoPass = *net.getStation("D");
        dNoPass.yard.tracks.pop_back();
        dNoPass.yard.links.resize(2);
        assert(net.updateStation(dNoPass).success);

        auto built = RouteService::buildFromStations(net, {"A", "D", "B"});
        assert(built.success);
        assert(built.value.route.anchorOccurrenceIds ==
               (std::vector<OccurrenceID>{"occ_1", "occ_2", "occ_3"}));
        assertRouteValidNoBlocking(net, built.value.route);

        // alignAndDiff remaps anchorOccurrenceIds to matched old IDs
        TrainRoute oldRoute = built.value.route;
        oldRoute.occurrences[0].occurrenceId = "keep_a";
        oldRoute.occurrences[1].occurrenceId = "keep_d";
        oldRoute.occurrences[2].occurrenceId = "keep_b";
        oldRoute.anchorOccurrenceIds = {"keep_a", "keep_d", "keep_b"};

        TrainRoute newRoute = built.value.route;
        RouteService::alignAndDiff(oldRoute, newRoute);
        assert(newRoute.anchorOccurrenceIds ==
               (std::vector<OccurrenceID>{"keep_a", "keep_d", "keep_b"}));
        assertRouteValidNoBlocking(net, newRoute);

        // replaceSegment replacing A->C->E->B segment with A->D(anchor)->B preserves D anchor
        auto longBuilt = RouteService::buildFromStations(net, {"A", "B"});
        assert(longBuilt.success);
        assert((extractStations(longBuilt.value.route) ==
                std::vector<StationID>{"A", "C", "E", "B"}));
        RouteService::RouteDiff diff;
        auto repRes = RouteService::replaceSegment(
            net, longBuilt.value.route,
            longBuilt.value.route.occurrences.front().occurrenceId,
            longBuilt.value.route.occurrences.back().occurrenceId,
            built.value.route, diff);
        assert(repRes.success);
        assert((extractStations(repRes.value) == std::vector<StationID>{"A", "D", "B"}));
        assert(repRes.value.anchorOccurrenceIds.size() == 3);
        assertRouteValidNoBlocking(net, repRes.value);
    }
}

}  // namespace

int main() {
    testDepotRoutingAndRouteServiceConsistency();
    testSingleAndDoubleTrackAndTieBreaking();
    testRoundTripLoopAndTriangleAndBranches();
    testYenDeduplicationAndKWayMerge();
    testUnorderedViasAndValidationRejections();
    testDiagnosticsAndOptimalViaInsert();
    testRouteServiceBuildersAlignDiffAndLineOps();
    testValidateRouteWarnings();
    test500StationPerformance();
    testSignalBoxAndStationInterlockingRouting();
    testExplicitReverseSectionPriority();

    std::cout << "All Phase3LogicTests passed!" << std::endl;
    return 0;
}
